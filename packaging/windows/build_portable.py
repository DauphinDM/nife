#!/usr/bin/env python3
"""Build the portable Windows toolchain zip from the current worktree."""

from __future__ import annotations

import argparse
import hashlib
import shutil
import sys
import tempfile
import types
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRIPT_DIR = Path(__file__).resolve().parent

if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))
if str(SCRIPT_DIR.parent) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR.parent))
import build_installer as installer
import version_identity

IDENTITY = version_identity.identity_from_env(REPO)
BASE_VERSION = IDENTITY.base
VERSION = IDENTITY.display
DEFAULT_OUTPUT = REPO / "dist" / "windows" / IDENTITY.windows_zip

BuildError = installer.BuildError
run = installer.run

REQUIRED_TOOLS = (
    "cmake",
    "git",
    "tar",
    "x86_64-w64-mingw32-g++",
    "x86_64-w64-mingw32-windres",
    "x86_64-w64-mingw32-strip",
    "dotnet",
    "wine",
)


def check_prerequisites(wine: str) -> None:
    missing = [tool for tool in REQUIRED_TOOLS if shutil.which(tool) is None]
    if shutil.which(wine) is None and wine not in missing:
        missing.append(wine)
    if missing:
        raise BuildError("missing required tools: " + ", ".join(missing))
    for rel in (
        "CMakeLists.txt",
        "VERSION",
        "engine/NifeEngine.csproj",
        "engine/gameplay.nife",
        "tools/webframe_bridge",
        "packaging/webframe",
    ):
        if not (REPO / rel).exists():
            raise BuildError(f"required repository path missing: {rel}")


def read_output(path: Path) -> bytes:
    if not path.is_file():
        raise BuildError(f"expected build output missing: {path}")
    return path.read_bytes()


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def verify_staging(staged: Path, wine: str, env: dict[str, str],
                   work: Path) -> None:
    compiler = staged / "bin" / "nifec.exe"
    if not compiler.is_file():
        raise BuildError("portable staging did not produce bin/nifec.exe")
    expected = {p.name: p for p in (REPO / "lib").glob("*.nife") if p.is_file()}
    lib = staged / "share" / "nife" / "lib"
    actual = {p.relative_to(lib).as_posix() for p in lib.rglob("*") if p.is_file()}
    if not expected or actual != expected.keys():
        raise BuildError(f"portable library files differ: {sorted(actual ^ expected.keys())}")
    for name, source in expected.items():
        if (lib / name).read_bytes() != source.read_bytes():
            raise BuildError(f"portable library content differs: {name}")
    proc = run([wine, str(compiler), "--list-libs"], env=env)
    names = proc.stdout.decode("utf-8").splitlines()
    if names != sorted(p.stem for p in expected.values()):
        raise BuildError(f"unexpected portable nifec --list-libs output: {names!r}")
    proc = run([wine, str(compiler), "--version"], env=env)
    version = proc.stdout.decode("utf-8").strip()
    if version != f"nifec {VERSION}":
        raise BuildError(f"unexpected portable nifec --version: {version!r}")

    tool = staged / "bin" / "nifeweb-pack.exe"
    helper = staged / "share" / "nife" / "native" / "windows-x64" / "nifeweb.dll"
    if not tool.is_file():
        raise BuildError("portable staging did not produce bin/nifeweb-pack.exe")
    if not helper.is_file():
        raise BuildError(
            "portable staging did not produce "
            "share/nife/native/windows-x64/nifeweb.dll")
    if tool.read_bytes()[:2] != b"MZ" or helper.read_bytes()[:2] != b"MZ":
        raise BuildError("portable WebFrame payload is not a PE image")
    proc = run([wine, str(tool), "--version"], env=env)
    version = proc.stdout.decode("utf-8").strip()
    if version != f"nifeweb-pack {VERSION}":
        raise BuildError(f"unexpected portable nifeweb-pack --version: {version!r}")
    probe = work / "portable-webframe"
    probe.mkdir(parents=True)
    run([wine, str(tool), "create", "demo", "--name", "Portable"], cwd=probe, env=env)
    run([wine, str(tool), "pack", "demo", "-o", "demo.nwap"], cwd=probe, env=env)
    packed = probe / "demo.nwap"
    if not packed.is_file() or not packed.read_bytes().startswith(b"NWPK"):
        raise BuildError("portable nifeweb-pack did not create an NWPK pack")
    inspect = run([wine, str(tool), "inspect", str(packed), "--json"],
                  cwd=probe, env=env)
    if b'"format": "NWPK"' not in inspect.stdout or b'"version": 1' not in inspect.stdout:
        raise BuildError("portable nifeweb-pack inspect --json output is unexpected")
    mingw = shutil.which("x86_64-w64-mingw32-gcc")
    if mingw:
        loader_source = work / "nifeweb_loader.c"
        loader_source.write_text(
            "#include <windows.h>\n"
            "#include <stdio.h>\n"
            "typedef int (__cdecl *abi_fn)(void);\n"
            "typedef unsigned long long (__cdecl *create_fn)(const char *, int, int, const char *);\n"
            "int main(void) {\n"
            "    HMODULE mod = LoadLibraryA(\"nifeweb.dll\");\n"
            "    if (!mod) { fprintf(stderr, \"LoadLibrary failed: %lu\\n\", (unsigned long)GetLastError()); return 1; }\n"
            "    const char *names[] = {\"nifeweb_abi_version\", \"nifeweb_host_create\",\n"
            "        \"nifeweb_host_load\", \"nifeweb_host_wait\", \"nifeweb_poll_event\",\n"
            "        \"nifeweb_host_poll_message\", \"nifeweb_host_send_buffer\",\n"
            "        \"nifeweb_last_error\", \"nifeweb_metrics\", \"nifeweb_host_destroy\",\n"
            "        \"nifeweb_window_set_decorations\", \"nifeweb_window_set_title\",\n"
            "        \"nifeweb_window_minimize\", \"nifeweb_window_toggle_maximize\",\n"
            "        \"nifeweb_window_begin_move\", \"nifeweb_window_request_close\",\n"
            "        \"nifeweb_window_begin_resize\"};\n"
            "    for (size_t i = 0; i < sizeof(names)/sizeof(names[0]); ++i) { if (!GetProcAddress(mod, names[i])) return 2; }\n"
            "    abi_fn abi = (abi_fn)GetProcAddress(mod, \"nifeweb_abi_version\");\n"
            "    if (!abi || abi() != 3) return 3;\n"
            "    create_fn create = (create_fn)GetProcAddress(mod, \"nifeweb_host_create\");\n"
            "    if (!create || create(\"stub\", 320, 200, \"missing.nwap\") != 0) return 4;\n"
            "    return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        loader = work / "nifeweb_loader.exe"
        run([mingw, "-O2", "-static", "-o", str(loader), str(loader_source)],
            cwd=work, timeout=120)
        run([wine, str(loader)], cwd=helper.parent, env=env, timeout=120)
        print("  verified nifeweb.dll exports and missing-pack rejection under Wine")


def stage_components(staged: Path,
                     components: list[tuple[str, list[tuple[str, bytes]]]]) -> list[tuple[str, bytes]]:
    files: list[tuple[str, bytes]] = []
    seen: set[str] = set()
    for name, component_files in components:
        if not component_files:
            raise BuildError(f"component {name} has no files")
        for rel, data in component_files:
            key = rel.casefold()
            if key in seen:
                raise BuildError(f"duplicate portable path: {rel}")
            seen.add(key)
            files.append((rel, data))
    files.sort(key=lambda item: item[0])
    staged.mkdir(parents=True, exist_ok=True)
    for rel, data in files:
        dest = staged / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
    actual = {p.relative_to(staged).as_posix() for p in staged.rglob("*") if p.is_file()}
    expected = {rel for rel, _ in files}
    if actual != expected:
        raise BuildError(f"portable staged files differ: {sorted(actual ^ expected)}")
    return files


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path,
                        default=DEFAULT_OUTPUT)
    parser.add_argument("--wine", default=shutil.which("wine") or "wine")
    parser.add_argument("--verbose", action="store_true", help="print commands and tool output")
    parser.add_argument("--keep-temp", action="store_true")
    args = parser.parse_args()

    try:
        check_prerequisites(args.wine)
    except BuildError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    output = args.output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    base = Path("/tmp/opencode")
    temp_root = Path(tempfile.mkdtemp(prefix="nife-win-portable-",
                                       dir=str(base) if base.is_dir() else None))
    wineprefix = temp_root / "wineprefix"
    build_args = types.SimpleNamespace(verbose=args.verbose, quiet=False)
    failed = False
    try:
        print(f"==> work directory: {temp_root}", flush=True)
        built_nifec, webframe_tools = installer.build_nifec(
            build_args, REPO, temp_root / "build", temp_root / "nifec.exe",
            with_webview2=True, build_version=VERSION)
        if not webframe_tools:
            raise BuildError("current source did not build the WebFrame tools")

        compiler_files = [("bin/nifec.exe", read_output(built_nifec))]
        for key, rel in (
            ("nifeweb-pack", "bin/nifeweb-pack.exe"),
            ("nifeweb", "share/nife/native/windows-x64/nifeweb.dll"),
            ("neatui", "share/nife/native/windows-x64/neatui.dll"),
            ("WebView2Loader.dll", "share/nife/native/windows-x64/WebView2Loader.dll"),
            ("WebView2-LICENSE.txt", "share/nife/native/windows-x64/WebView2-LICENSE.txt"),
        ):
            if key not in webframe_tools:
                raise BuildError(f"WebFrame build did not produce {key}")
            compiler_files.append((rel, read_output(webframe_tools[key])))
        for rel, source in (
            ("share/nife/webframe/bridge/generate.py", "tools/webframe_bridge/generate.py"),
            ("share/nife/webframe/bridge/client.js", "tools/webframe_bridge/client.js"),
            ("share/nife/webframe/bridge/README.md", "tools/webframe_bridge/README.md"),
            ("share/nife/webframe/bundle/build_bundle.py", "packaging/webframe/build_bundle.py"),
            ("share/nife/webframe/bundle/README.md", "packaging/webframe/README.md"),
        ):
            compiler_files.append((rel, read_output(REPO / source)))

        components = [
            ("compiler", compiler_files),
            ("libraries", installer.component_libraries(REPO)),
            ("examples", installer.component_examples(REPO)),
            ("engine", installer.build_engine(
                build_args, temp_root / "engine-work", built_nifec, REPO, wineprefix)),
            ("docs", installer.component_docs(REPO)),
        ]
        staged = temp_root / "staging"
        files = stage_components(staged, components)
        env = installer.wine_env(wineprefix)
        verify_staging(staged, args.wine, env, temp_root / "verify")

        temp_zip = output.with_name(output.name + ".tmp")
        with zipfile.ZipFile(temp_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
            for rel, data in files:
                info = zipfile.ZipInfo(rel, date_time=(1980, 1, 1, 0, 0, 0))
                info.compress_type = zipfile.ZIP_DEFLATED
                info.external_attr = (0o755 if rel.endswith(".exe") else 0o644) << 16
                archive.writestr(info, data, compresslevel=9)
        temp_zip.replace(output)
        digest = sha256_file(output)
        output.with_name(output.name + ".sha256").write_text(digest + "\n", encoding="ascii")
        print(f"Built {output.relative_to(REPO) if output.is_relative_to(REPO) else output}")
        print(f"  files: {len(files)}  size: {output.stat().st_size}  sha256: {digest}")
        return 0
    except (BuildError, OSError) as exc:
        failed = True
        print(f"error: {exc}", file=sys.stderr)
        return 1
    finally:
        installer.kill_wineserver(wineprefix)
        if args.keep_temp:
            print(f"kept work directory: {temp_root}", file=sys.stderr if failed else sys.stdout)
        else:
            installer.remove_tree(temp_root)


if __name__ == "__main__":
    sys.exit(main())
