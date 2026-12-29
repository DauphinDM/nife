#!/usr/bin/env python3
"""Build the native Nife Installation Manager (Neat UI) app directory.

Builds nifec, neatui, and nifeinstall, compiles manager-native/src/main.nife,
stages libneatui.so and libnifeinstall.so beside the executable with the UI
markup, stylesheet, and icon, and validates that no WebFrame library or pack
is staged. The output directory is portable (AppDir-style with AppRun and a
desktop entry). Optional --appimage uses a caller-supplied cached appimagetool;
the script never downloads tools or assets.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
VERSION = (REPO / "VERSION").read_text(encoding="utf-8").strip()
DIST = REPO / "dist"
TMP_BASE = Path("/tmp/opencode") if Path("/tmp/opencode").is_dir() else None

MANAGER_NAME = "nife-installation-manager-native"
NEAT_NAME = "libneatui.so"
HELPER_NAME = "libnifeinstall.so"
FORBIDDEN_NAMES = ("libnifeweb.so", "nifeweb.dll", "libnifeweb", "nifewebpack")
FORBIDDEN_SUFFIXES = (".nwap",)
NEAT_EXPORTS = (
    "neatui_abi_version",
    "neatui_host_create",
    "neatui_host_wait",
    "neatui_poll_event",
    "neatui_host_poll_message",
    "neatui_host_send_buffer",
    "neatui_host_destroy",
)
HELPER_EXPORTS = (
    "nifeinstall_abi_version",
    "nifeinstall_create",
    "nifeinstall_send",
    "nifeinstall_poll",
    "nifeinstall_last_error",
    "nifeinstall_destroy",
)

DESKTOP_ENTRY = """[Desktop Entry]
Type=Application
Name=Nife Installation Manager (Native)
GenericName=Nife Toolchain Manager
Comment=Install and manage Nife releases, components, and libraries with native Neat UI
Exec=AppRun
Icon=nife-installation-manager-native
Terminal=false
Categories=Development;Utility;
Keywords=nife;compiler;toolchain;installer;manager;native;neat;
StartupNotify=true
"""

APPRUN = """#!/bin/sh
set -eu

HERE="${APPDIR:-$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)}"
export NIFE_MANAGER_ICON="$HERE/nife-installation-manager-native.png"
exec "$HERE/nife-installation-manager-native" "$HERE/app.ui.xml" "$HERE/app.ui.css" "$@"
"""

APPIMAGETOOL_SHA256 = "ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0"


def log(message: str) -> None:
    print(f"[build_native_manager] {message}", flush=True)


def run(
    cmd: list[str | Path],
    *,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
    capture: bool = False,
    timeout: float | None = None,
) -> subprocess.CompletedProcess[str]:
    argv = [str(part) for part in cmd]
    if not capture:
        log("$ " + " ".join(argv))
    try:
        result = subprocess.run(
            argv,
            cwd=str(cwd) if cwd else None,
            env=env,
            text=True,
            capture_output=capture,
            timeout=timeout,
        )
    except FileNotFoundError as exc:
        raise SystemExit(f"missing required tool: {argv[0]}") from exc
    except subprocess.TimeoutExpired as exc:
        raise SystemExit(f"command timed out after {timeout}s: {' '.join(argv)}") from exc
    if result.returncode != 0:
        if capture:
            output = ((result.stdout or "") + (result.stderr or "")).strip()
            if output:
                print(output[-6000:], file=sys.stderr)
        raise SystemExit(f"command failed ({result.returncode}): {' '.join(argv)}")
    return result


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def display_path(path: Path) -> str:
    try:
        return str(path.resolve().relative_to(REPO))
    except ValueError:
        return str(path)


def readelf_needed(path: Path) -> set[str] | None:
    readelf = shutil.which("readelf")
    if not readelf:
        return None
    result = run([readelf, "-d", str(path)], capture=True, timeout=30)
    needed: set[str] = set()
    for line in result.stdout.splitlines():
        match = re.search(r"\(NEEDED\).*\[([^\]]+)\]", line)
        if match:
            needed.add(match.group(1))
    return needed


def readelf_runpaths(path: Path) -> list[str] | None:
    readelf = shutil.which("readelf")
    if not readelf:
        return None
    result = run([readelf, "-d", str(path)], capture=True, timeout=30)
    paths: list[str] = []
    for line in result.stdout.splitlines():
        match = re.search(r"\((?:RUNPATH|RPATH)\).*\[([^\]]*)\]", line)
        if match:
            paths.extend(part for part in match.group(1).split(":") if part)
    return paths


def defined_exports(path: Path) -> set[str] | None:
    nm = shutil.which("nm")
    if not nm:
        return None
    result = run([nm, "-D", "--defined-only", str(path)], capture=True, timeout=30)
    names: set[str] = set()
    for line in result.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3:
            names.add(parts[-1].split("@")[0])
    return names


def dynamic_undefined(path: Path) -> set[str] | None:
    nm = shutil.which("nm")
    if not nm:
        return None
    result = run([nm, "-D", "--undefined-only", str(path)], capture=True, timeout=30)
    names: set[str] = set()
    for line in result.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2:
            names.add(parts[-1].split("@")[0])
    return names


def find_native_library(build: Path, name: str) -> Path:
    candidates = (
        build / "share" / "nife" / "native" / "linux-x64" / name,
        build / name,
        build / "native" / "neat" / name,
        build / "native" / "installer" / name,
    )
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    matches = sorted(path for path in build.rglob(name) if path.is_file())
    if matches:
        return matches[0]
    raise SystemExit(
        f"could not find {name} under {build}; build nifec, neatui, and nifeinstall "
        "or pass --build-dir"
    )


def prepare_build(args: argparse.Namespace, work: Path) -> Path:
    if args.build_dir:
        build = Path(args.build_dir).expanduser().resolve()
    else:
        repo_build = REPO / "build"
        build = repo_build if (repo_build / "CMakeCache.txt").is_file() else work / "build"

    if args.skip_build:
        if not build.is_dir():
            raise SystemExit(f"--skip-build: build directory does not exist: {build}")
    else:
        configure = ["cmake", "-S", str(REPO), "-B", str(build)]
        if not (build / "CMakeCache.txt").is_file():
            configure += ["-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=OFF"]
        run(configure)
        run([
            "cmake", "--build", str(build),
            "--target", "nifec", "neatui", "nifeinstall",
            "--parallel",
        ])

    if not (build / "nifec").is_file():
        raise SystemExit(f"missing build artifact {build / 'nifec'}")
    return build


def validate_helper(path: Path, exports: tuple[str, ...]) -> None:
    if not path.read_bytes().startswith(b"\x7fELF"):
        raise SystemExit(f"{path} is not an ELF shared library")
    names = defined_exports(path)
    if names is not None:
        missing = sorted(set(exports) - names)
        if missing:
            raise SystemExit(f"{path.name} is missing required exports: {', '.join(missing)}")


def stage_native(build: Path, work: Path) -> Path:
    native = work / "native" / "linux-x64"
    native.mkdir(parents=True, exist_ok=True)
    for name, exports in ((NEAT_NAME, NEAT_EXPORTS), (HELPER_NAME, HELPER_EXPORTS)):
        source = find_native_library(build, name)
        destination = native / name
        shutil.copy2(source, destination)
        validate_helper(destination, exports)
        log(f"staged {name} from {source}")
    needed = readelf_needed(native / NEAT_NAME)
    if needed is None:
        data = (native / NEAT_NAME).read_bytes()
        if b"libgtk-3.so.0" not in data:
            raise SystemExit("libneatui.so is the unsupported stub (missing libgtk-3.so.0)")
    elif "libgtk-3.so.0" not in needed:
        raise SystemExit("libneatui.so is the unsupported stub (missing libgtk-3.so.0)")
    return native


def check_png_icon(path: Path) -> None:
    data = path.read_bytes()
    if not data.startswith(b"\x89PNG\r\n\x1a\n") or len(data) < 24:
        raise SystemExit(f"{path} is not a PNG icon")
    width, height = struct.unpack(">II", data[16:24])
    if width != 256 or height != 256:
        raise SystemExit(f"{path} is {width}x{height}, expected 256x256")


def validate_appdir(appdir: Path, native: Path) -> None:
    required = [
        appdir / "AppRun",
        appdir / "app.ui.xml",
        appdir / "app.ui.css",
        appdir / "icon.png",
        appdir / MANAGER_NAME,
        appdir / NEAT_NAME,
        appdir / HELPER_NAME,
        appdir / "nife-installation-manager-native.png",
        appdir / "nife-installation-manager-native.desktop",
    ]
    for path in required:
        if not path.is_file():
            raise SystemExit(f"app directory is missing {path.relative_to(appdir)}")
    for path in (appdir / "AppRun", appdir / MANAGER_NAME):
        if (path.stat().st_mode & 0o111) != 0o111:
            raise SystemExit(f"{path.relative_to(appdir)} is not executable")
    executable = appdir / MANAGER_NAME
    if not executable.read_bytes().startswith(b"\x7fELF"):
        raise SystemExit(f"{executable.relative_to(appdir)} is not an ELF executable")
    for name in (NEAT_NAME, HELPER_NAME):
        staged = appdir / name
        if staged.read_bytes() != (native / name).read_bytes():
            raise SystemExit(f"{staged.relative_to(appdir)} differs from the verified helper")
    needed = readelf_needed(executable)
    if needed is None:
        data = executable.read_bytes()
        missing_libs = [name for name in (NEAT_NAME, HELPER_NAME) if name.encode() not in data]
        if b"$ORIGIN" not in data:
            raise SystemExit("packaged manager lacks an $ORIGIN RUNPATH")
        if b"libnifeweb" in data.lower():
            raise SystemExit("packaged manager references libnifeweb")
    else:
        missing_libs = [name for name in (NEAT_NAME, HELPER_NAME) if name not in needed]
        if any("webframe" in name.lower() or "nifeweb" in name.lower() for name in needed):
            raise SystemExit(f"packaged manager links a WebFrame library: {sorted(needed)}")
        runpaths = readelf_runpaths(executable) or []
        if "$ORIGIN" not in runpaths:
            raise SystemExit(f"packaged manager RUNPATH is {runpaths!r}, expected $ORIGIN")
    if missing_libs:
        raise SystemExit("packaged manager lacks DT_NEEDED entries: " + ", ".join(missing_libs))
    undefined = dynamic_undefined(executable)
    if undefined is not None and any("nifeweb" in name.lower() for name in undefined):
        raise SystemExit("packaged manager has undefined WebFrame symbols")
    for entry in appdir.rglob("*"):
        name = entry.name.lower()
        if any(token in name for token in FORBIDDEN_NAMES) or name.endswith(FORBIDDEN_SUFFIXES):
            raise SystemExit(f"forbidden WebFrame artifact staged: {entry.relative_to(appdir)}")
    check_png_icon(appdir / "icon.png")
    check_png_icon(appdir / "nife-installation-manager-native.png")
    desktop = (appdir / "nife-installation-manager-native.desktop").read_text(encoding="utf-8")
    for line in ("Name=Nife Installation Manager (Native)", "Exec=AppRun", "Terminal=false"):
        if line not in desktop.splitlines():
            raise SystemExit(f"desktop entry is missing {line!r}")
    xml = (appdir / "app.ui.xml").read_text(encoding="utf-8")
    for node_id in ("release-0", "release-7", "comp-compiler", "comp-lib-47", "progress", "install"):
        if f'id="{node_id}"' not in xml:
            raise SystemExit(f"app.ui.xml is missing required id {node_id!r}")
    log("validated app directory: native manager links Neat + installer helpers, no WebFrame assets")


def resolve_output(args: argparse.Namespace) -> Path:
    if args.output:
        output = Path(args.output).expanduser()
        if not output.is_absolute():
            output = REPO / output
        return output.resolve()
    return (DIST / "linux" / "nife-installation-manager-native").resolve()


def validate_output_target(output: Path) -> None:
    repo = REPO.resolve()
    home = Path.home().resolve()
    if output == Path(output.anchor) or output == repo or output == home:
        raise SystemExit(f"refusing unsafe --output path: {output}")
    if output in repo.parents or output in home.parents:
        raise SystemExit(f"refusing --output path containing the repository or home: {output}")
    if output.is_symlink():
        raise SystemExit(f"refusing symlink --output path: {output}")
    if output.exists():
        if not output.is_dir():
            raise SystemExit(f"--output exists and is not a directory: {output}")
        if any(output.iterdir()):
            recognized = (
                output / "AppRun",
                output / "nife-installation-manager-native.desktop",
                output / MANAGER_NAME,
            )
            if not all(path.is_file() for path in recognized):
                raise SystemExit(
                    f"refusing to replace existing non-manager directory {output}; "
                    "choose a new or empty --output directory"
                )


def publish_appdir(stage: Path, output: Path) -> None:
    output.parent.mkdir(parents=True, exist_ok=True)
    temp_dest = Path(tempfile.mkdtemp(prefix=f".{output.name}-", dir=str(output.parent)))
    try:
        final = temp_dest / "app"
        shutil.copytree(stage, final)
        if output.exists():
            shutil.rmtree(output)
        os.replace(final, output)
    finally:
        shutil.rmtree(temp_dest, ignore_errors=True)


def build_appdir(appdir: Path, build: Path, native: Path, work: Path) -> None:
    appdir.mkdir(parents=True)

    executable = appdir / MANAGER_NAME
    run([
        str(build / "nifec"),
        "--target", "linux-x64",
        "--lib-dir", str(REPO / "lib"),
        "--native-dir", str(native),
        "-o", str(executable),
        str(REPO / "manager-native" / "src" / "main.nife"),
        str(REPO / "manager-native" / "src" / "manager_core.nife"),
    ], cwd=REPO, timeout=300)
    if not executable.is_file():
        raise SystemExit(f"nifec did not produce {executable}")
    os.chmod(executable, 0o755)

    for name in (NEAT_NAME, HELPER_NAME):
        shutil.copy2(native / name, appdir / name)
        os.chmod(appdir / name, 0o644)

    for name in ("app.ui.xml", "app.ui.css"):
        source = REPO / "manager-native" / name
        if not source.is_file():
            raise SystemExit(f"missing manager-native asset: {source}")
        shutil.copy2(source, appdir / name)
        os.chmod(appdir / name, 0o644)

    icon_source = REPO / "manager-native" / "icon.png"
    if not icon_source.is_file():
        icon_source = REPO / "manager" / "desktop" / "nife-installation-manager.png"
    for destination in (appdir / "icon.png", appdir / "nife-installation-manager-native.png"):
        shutil.copy2(icon_source, destination)
        os.chmod(destination, 0o644)

    desktop = appdir / "nife-installation-manager-native.desktop"
    desktop.write_text(DESKTOP_ENTRY, encoding="utf-8")
    os.chmod(desktop, 0o644)
    apprun = appdir / "AppRun"
    apprun.write_text(APPRUN, encoding="utf-8")
    os.chmod(apprun, 0o755)
    validate_appdir(appdir, native)


def make_appimage(appdir: Path, output: Path, tool: Path) -> None:
    actual = sha256_file(tool)
    if actual != APPIMAGETOOL_SHA256:
        raise SystemExit(
            f"appimagetool sha256 mismatch: got {actual}, expected {APPIMAGETOOL_SHA256}"
        )
    if not os.access(tool, os.X_OK):
        os.chmod(tool, 0o755)
    if output.exists():
        output.unlink()
    output.parent.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["ARCH"] = "x86_64"
    env["APPIMAGE_EXTRACT_AND_RUN"] = "1"
    run([str(tool), "--no-appstream", str(appdir), str(output)], env=env, timeout=600)
    if not output.is_file():
        raise SystemExit(f"appimagetool did not produce {output}")
    os.chmod(output, 0o755)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, help="existing CMake build directory")
    parser.add_argument("--output", type=Path, help="output app directory (default dist/linux/nife-installation-manager-native)")
    parser.add_argument("--skip-build", "--no-build", dest="skip_build", action="store_true",
                        help="skip CMake configure/build and use existing artifacts")
    parser.add_argument("--appimage", type=Path, help="optional output AppImage path (requires --appimagetool)")
    parser.add_argument("--appimagetool", type=Path, help="cached appimagetool AppImage path for --appimage")
    parser.add_argument("--keep-temp", action="store_true", help="keep temporary staging directory")
    args = parser.parse_args()
    if args.appimage and not args.appimagetool:
        raise SystemExit("--appimage requires --appimagetool PATH (no network download)")

    if TMP_BASE is not None:
        TMP_BASE.mkdir(parents=True, exist_ok=True)
    temp = Path(tempfile.mkdtemp(prefix="nife-native-manager-", dir=str(TMP_BASE) if TMP_BASE else None))
    try:
        build = prepare_build(args, temp)
        native = stage_native(build, temp)
        output = resolve_output(args)
        validate_output_target(output)
        stage = temp / "AppDir"
        build_appdir(stage, build, native, temp)
        publish_appdir(stage, output)
        log(f"wrote portable app directory {display_path(output)}")
        if args.appimage:
            appimage = Path(args.appimage).expanduser()
            if not appimage.is_absolute():
                appimage = REPO / appimage
            appimage = appimage.resolve()
            tool = Path(args.appimagetool).expanduser()
            if not tool.is_absolute():
                tool = REPO / tool
            make_appimage(output, appimage, tool.resolve())
            log(f"wrote AppImage {display_path(appimage)}")
        print(output)
        return 0
    finally:
        if args.keep_temp:
            log(f"kept temporary directory {temp}")
        else:
            shutil.rmtree(temp, ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
