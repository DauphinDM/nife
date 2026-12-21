#!/usr/bin/env python3
"""Build the Nife Installation Manager AppImage.

Configures/builds the Linux toolchain targets (nifec, nifeweb, nifeweb-pack,
nifeinstall), packs manager/web into an NWPK, compiles manager/manager.nife,
stages the native helpers next to the executable, and runs the pinned
appimagetool to produce dist/appimage/NifeInstallationManager-<VERSION>-x86_64.AppImage.
"""

from __future__ import annotations

import argparse
import hashlib
import json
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

APPIMAGETOOL_URL = (
    "https://github.com/AppImage/appimagetool/releases/download/1.9.1/"
    "appimagetool-x86_64.AppImage"
)
APPIMAGETOOL_SHA256 = "ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0"

MANAGER_NAME = "nife-installation-manager"
PACK_NAME = "manager.nwap"
HELPER_NAME = "libnifeinstall.so"
WEBFRAME_NAME = "libnifeweb.so"
HELPER_EXPORTS = (
    "nifeinstall_abi_version",
    "nifeinstall_create",
    "nifeinstall_send",
    "nifeinstall_poll",
    "nifeinstall_last_error",
    "nifeinstall_destroy",
)
WEBFRAME_SYSTEM_NEEDED = ("libwebkit2gtk-4.1.so.0", "libgtk-3.so.0")
BUNDLED_RUNTIME_NAMES = (
    "libcef.",
    "chrome",
    "chromium",
    "icudtl.dat",
    "libnode.",
    "node",
    "nodejs",
    "webview2loader.dll",
    "libwebkit",
    "libjavascriptcore",
)

DESKTOP_ENTRY = """[Desktop Entry]
Type=Application
Name=Nife Installation Manager
GenericName=Nife Toolchain Manager
Comment=Install and manage Nife releases, components, and libraries
Exec=AppRun
Icon=nife-installation-manager
Terminal=false
Categories=Development;Utility;
Keywords=nife;compiler;toolchain;installer;manager;
StartupNotify=true
"""

APPRUN = """#!/bin/sh
set -eu

HERE="${APPDIR:-$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)}"
PACK="$HERE/usr/share/nife/installation-manager/manager.nwap"
export NIFE_MANAGER_ICON="$HERE/usr/share/icons/hicolor/256x256/apps/nife-installation-manager.png"
exec "$HERE/usr/bin/nife-installation-manager" "$PACK" "$@"
"""


def log(message: str) -> None:
    print(f"[build_manager] {message}", flush=True)


def run(
    cmd: list[str | Path],
    *,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
    capture: bool = False,
    timeout: float | None = None,
) -> subprocess.CompletedProcess[str]:
    argv = [str(part) for part in cmd]
    pretty = " ".join(argv)
    if not capture:
        log(f"$ {pretty}")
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
        raise SystemExit(f"command timed out after {timeout}s: {pretty}") from exc
    if result.returncode != 0:
        if capture:
            output = ((result.stdout or "") + (result.stderr or "")).strip()
            if output:
                print(output[-6000:], file=sys.stderr)
        raise SystemExit(f"command failed ({result.returncode}): {pretty}")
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


def find_native_library(build: Path, name: str) -> Path:
    candidates = (
        build / "share" / "nife" / "native" / "linux-x64" / name,
        build / name,
        build / "native" / "installer" / name,
        build / "native" / "webframe" / name,
    )
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    matches = sorted(path for path in build.rglob(name) if path.is_file())
    if matches:
        return matches[0]
    raise SystemExit(
        f"could not find {name} under {build}; build the Linux targets with "
        "nifeinstall/webframe support (WP-L1/WP-L2) or pass --build-dir"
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
        configure += ["-DNIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON"]
        run(configure)
        run([
            "cmake", "--build", str(build),
            "--target", "nifec", "nifeweb", "nifeweb-pack", "nifeinstall",
            "--parallel",
        ])

    for name in ("nifec", "nifeweb-pack"):
        if not (build / name).is_file():
            raise SystemExit(
                f"missing build artifact {build / name}; "
                + ("run without --skip-build" if args.skip_build else "build failed")
            )
    return build


def stage_native(build: Path, work: Path) -> Path:
    native = work / "native" / "linux-x64"
    if native.exists():
        shutil.rmtree(native)
    native.mkdir(parents=True)

    for name in (WEBFRAME_NAME, HELPER_NAME):
        source = find_native_library(build, name)
        destination = native / name
        shutil.copy2(source, destination)
        if not destination.read_bytes().startswith(b"\x7fELF"):
            raise SystemExit(f"{destination} is not an ELF library (source: {source})")
        log(f"staged {name} from {source}")

    needed = readelf_needed(native / WEBFRAME_NAME)
    if needed is None:
        data = (native / WEBFRAME_NAME).read_bytes()
        missing = [name for name in WEBFRAME_SYSTEM_NEEDED if name.encode() not in data]
    else:
        missing = [name for name in WEBFRAME_SYSTEM_NEEDED if name not in needed]
    if missing:
        raise SystemExit(
            "libnifeweb.so is the unsupported stub (missing system "
            f"{', '.join(missing)}); install WebKitGTK 4.1 and GTK 3 development "
            "packages and rebuild with -DNIFE_WEBFRAME_REQUIRE_WEBKITGTK=ON"
        )

    exports = defined_exports(native / HELPER_NAME)
    if exports is not None:
        absent = sorted(set(HELPER_EXPORTS) - exports)
        if absent:
            raise SystemExit(
                f"{HELPER_NAME} does not export required installer symbols: {', '.join(absent)}"
            )
    return native


def pack_manager_web(pack_tool: Path, work: Path) -> Path:
    pack = work / PACK_NAME
    run([str(pack_tool), "pack", "manager", "-o", str(pack)], cwd=REPO, timeout=120)
    if not pack.is_file():
        raise SystemExit(f"nifeweb-pack did not write {pack}")
    if not pack.read_bytes().startswith(b"NWPK"):
        raise SystemExit(f"{pack} is not an NWPK asset pack")

    inspected = run([str(pack_tool), "inspect", str(pack), "--json"], cwd=work, capture=True, timeout=60)
    try:
        info = json.loads(inspected.stdout)
    except json.JSONDecodeError as exc:
        raise SystemExit(f"nifeweb-pack inspect returned invalid JSON: {exc}") from exc
    if info.get("entry") != "index.html":
        raise SystemExit(f"manager pack entry is {info.get('entry')!r}, expected 'index.html'")
    paths = {entry.get("path") for entry in info.get("entries", []) if isinstance(entry, dict)}
    required = {"index.html", "app.css", "app.js", "icon.svg"}
    missing = sorted(required - paths)
    if missing:
        raise SystemExit(f"manager pack is missing assets: {', '.join(missing)}")
    log(f"packed manager web: {pack.stat().st_size} bytes, {len(paths)} entries")
    return pack


def assemble_appdir(work: Path, build: Path, native: Path) -> Path:
    appdir = work / "AppDir"
    if appdir.exists():
        shutil.rmtree(appdir)

    usr_bin = appdir / "usr" / "bin"
    usr_share = appdir / "usr" / "share"
    applications = usr_share / "applications"
    icons = usr_share / "icons" / "hicolor" / "256x256" / "apps"
    manager_share = usr_share / "nife" / "installation-manager"
    for directory in (usr_bin, applications, icons, manager_share):
        directory.mkdir(parents=True, exist_ok=True)

    pack = pack_manager_web(build / "nifeweb-pack", work)
    shutil.copy2(pack, manager_share / PACK_NAME)
    os.chmod(manager_share / PACK_NAME, 0o644)

    executable = usr_bin / MANAGER_NAME
    run([
        str(build / "nifec"),
        "--target", "linux-x64",
        "--lib-dir", str(REPO / "lib"),
        "--native-dir", str(native),
        "-o", str(executable),
        str(REPO / "manager" / "manager.nife"),
    ], cwd=REPO, timeout=300)
    if not executable.is_file():
        raise SystemExit(f"nifec did not produce {executable}")
    os.chmod(executable, 0o755)

    # nifec stages imported native libraries beside the output; copy the
    # verified helpers explicitly so staging layout changes cannot drop them.
    for name in (WEBFRAME_NAME, HELPER_NAME):
        destination = usr_bin / name
        shutil.copy2(native / name, destination)
        os.chmod(destination, 0o644)

    icon_source = REPO / "manager" / "desktop" / "nife-installation-manager.png"
    if not icon_source.is_file():
        raise SystemExit(f"missing manager icon: {icon_source}")
    for destination in (appdir / "nife-installation-manager.png", icons / "nife-installation-manager.png"):
        shutil.copy2(icon_source, destination)
        os.chmod(destination, 0o644)

    for destination in (
        appdir / "nife-installation-manager.desktop",
        applications / "nife-installation-manager.desktop",
    ):
        destination.write_text(DESKTOP_ENTRY, encoding="utf-8")
        os.chmod(destination, 0o644)

    apprun = appdir / "AppRun"
    apprun.write_text(APPRUN, encoding="utf-8")
    os.chmod(apprun, 0o755)
    return appdir


def check_png_icon(path: Path) -> None:
    data = path.read_bytes()
    if not data.startswith(b"\x89PNG\r\n\x1a\n") or len(data) < 24:
        raise SystemExit(f"{path} is not a PNG icon")
    width, height = struct.unpack(">II", data[16:24])
    if width != 256 or height != 256:
        raise SystemExit(f"{path} is {width}x{height}, expected 256x256")


def check_no_bundled_runtime(root: Path) -> None:
    for entry in root.rglob("*"):
        if not entry.is_file():
            continue
        name = entry.name.lower()
        if any(pattern in name for pattern in BUNDLED_RUNTIME_NAMES):
            raise SystemExit(f"bundled runtime artifact found: {entry}")


def validate_appdir(appdir: Path, native: Path) -> None:
    required = [
        appdir / "AppRun",
        appdir / "nife-installation-manager.desktop",
        appdir / "nife-installation-manager.png",
        appdir / "usr" / "bin" / MANAGER_NAME,
        appdir / "usr" / "bin" / WEBFRAME_NAME,
        appdir / "usr" / "bin" / HELPER_NAME,
        appdir / "usr" / "share" / "nife" / "installation-manager" / PACK_NAME,
        appdir / "usr" / "share" / "applications" / "nife-installation-manager.desktop",
        appdir / "usr" / "share" / "icons" / "hicolor" / "256x256" / "apps" / "nife-installation-manager.png",
    ]
    for path in required:
        if not path.is_file():
            raise SystemExit(f"AppDir is missing {path.relative_to(appdir)}")

    for path, mode in ((appdir / "AppRun", 0o111), (appdir / "usr" / "bin" / MANAGER_NAME, 0o111)):
        if (path.stat().st_mode & mode) != mode:
            raise SystemExit(f"{path.relative_to(appdir)} is not executable")

    executable = appdir / "usr" / "bin" / MANAGER_NAME
    if not executable.read_bytes().startswith(b"\x7fELF"):
        raise SystemExit(f"{executable.relative_to(appdir)} is not an ELF executable")
    pack = appdir / "usr" / "share" / "nife" / "installation-manager" / PACK_NAME
    if not pack.read_bytes().startswith(b"NWPK"):
        raise SystemExit(f"{pack.relative_to(appdir)} is not an NWPK pack")

    for name in (WEBFRAME_NAME, HELPER_NAME):
        staged = appdir / "usr" / "bin" / name
        if not staged.read_bytes().startswith(b"\x7fELF"):
            raise SystemExit(f"{staged.relative_to(appdir)} is not an ELF library")
        if staged.read_bytes() != (native / name).read_bytes():
            raise SystemExit(f"{staged.relative_to(appdir)} differs from the verified helper")

    needed_webframe = readelf_needed(appdir / "usr" / "bin" / WEBFRAME_NAME)
    if needed_webframe is None:
        data = (appdir / "usr" / "bin" / WEBFRAME_NAME).read_bytes()
        missing = [name for name in WEBFRAME_SYSTEM_NEEDED if name.encode() not in data]
    else:
        missing = [name for name in WEBFRAME_SYSTEM_NEEDED if name not in needed_webframe]
    if missing:
        raise SystemExit(
            "packaged libnifeweb.so is the unsupported stub (missing system "
            f"{', '.join(missing)})"
        )

    needed_manager = readelf_needed(executable)
    if needed_manager is None:
        data = executable.read_bytes()
        missing_libs = [name for name in (WEBFRAME_NAME, HELPER_NAME) if name.encode() not in data]
        if b"$ORIGIN" not in data:
            raise SystemExit("packaged manager lacks an $ORIGIN RUNPATH")
    else:
        missing_libs = [name for name in (WEBFRAME_NAME, HELPER_NAME) if name not in needed_manager]
        runpaths = readelf_runpaths(executable) or []
        if "$ORIGIN" not in runpaths:
            raise SystemExit(f"packaged manager RUNPATH is {runpaths!r}, expected $ORIGIN")
    if missing_libs:
        raise SystemExit(
            "packaged manager executable lacks DT_NEEDED entries: " + ", ".join(missing_libs)
        )

    check_png_icon(appdir / "nife-installation-manager.png")
    desktop = (appdir / "nife-installation-manager.desktop").read_text(encoding="utf-8")
    for line in (
        "Name=Nife Installation Manager",
        "Exec=AppRun",
        "Icon=nife-installation-manager",
        "Terminal=false",
    ):
        if line not in desktop.splitlines():
            raise SystemExit(f"manager desktop entry is missing {line!r}")
    if (appdir / "nife-installation-manager.desktop").read_bytes() != (
        appdir / "usr" / "share" / "applications" / "nife-installation-manager.desktop"
    ).read_bytes():
        raise SystemExit("root and applications desktop entries differ")

    check_no_bundled_runtime(appdir)
    log("validated AppDir: WebKitGTK/GTK helper deps present, manager links both helpers, no bundled runtime")


def resolve_appimagetool(args: argparse.Namespace, work: Path) -> Path:
    explicit = args.appimagetool or os.environ.get("APPIMAGETOOL")
    if explicit:
        tool = Path(explicit).expanduser().resolve()
        if not tool.is_file():
            raise SystemExit(f"appimagetool does not exist: {tool}")
    else:
        tool = work / "appimagetool-x86_64.AppImage"
        log(f"downloading {APPIMAGETOOL_URL}")
        run([
            "curl", "-fL", "--retry", "3", "--connect-timeout", "20",
            "--max-time", "240", "-o", str(tool), APPIMAGETOOL_URL,
        ], timeout=300)
        os.chmod(tool, 0o755)
    actual = sha256_file(tool)
    if actual != APPIMAGETOOL_SHA256:
        raise SystemExit(
            f"appimagetool sha256 mismatch: got {actual}, expected {APPIMAGETOOL_SHA256}"
        )
    if not os.access(tool, os.X_OK):
        os.chmod(tool, 0o755)
    return tool


def resolve_output(args: argparse.Namespace) -> Path:
    if args.output:
        output = Path(args.output).expanduser()
        if not output.is_absolute():
            output = REPO / output
        return output.resolve()
    return (DIST / "appimage" / f"NifeInstallationManager-{VERSION}-x86_64.AppImage").resolve()


def build_appimage(tool: Path, appdir: Path, output: Path) -> None:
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
    parser.add_argument(
        "--build-dir",
        type=Path,
        help="existing CMake build directory (default: repo/build if configured, else a temporary build)",
    )
    parser.add_argument("--output", type=Path, help="output AppImage path")
    parser.add_argument(
        "--appimagetool",
        type=Path,
        help="path to a pinned appimagetool.AppImage (overrides APPIMAGETOOL env and download)",
    )
    parser.add_argument(
        "--skip-build", "--no-build",
        dest="skip_build",
        action="store_true",
        help="skip CMake configure/build and use existing artifacts",
    )
    parser.add_argument("--keep-temp", action="store_true", help="keep the temporary staging directory")
    args = parser.parse_args()

    if TMP_BASE is not None:
        TMP_BASE.mkdir(parents=True, exist_ok=True)
    temp = Path(tempfile.mkdtemp(prefix="nife-manager-", dir=str(TMP_BASE) if TMP_BASE else None))
    try:
        build = prepare_build(args, temp)
        native = stage_native(build, temp)
        appdir = assemble_appdir(temp, build, native)
        validate_appdir(appdir, native)
        tool = resolve_appimagetool(args, temp)
        output = resolve_output(args)
        build_appimage(tool, appdir, output)
        size = output.stat().st_size
        log(f"wrote {display_path(output)} ({size} bytes)")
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
