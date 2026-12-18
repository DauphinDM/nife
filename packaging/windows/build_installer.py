#!/usr/bin/env python3
"""Build dist/windows/NifeInstaller.exe (offline Win32 component manager).

The script stages nifec for the current worktree (VERSION) and for the previous
release commit (0.4.0 / 8f69ed1), publishes the framework-dependent Windows
engine host, builds gameplay.dll with the cross-compiled compiler under Wine,
then generates the catalog header, payload blob, catalog JSON and resource
script in a temporary directory. Everything generated is removed on exit.

Run from anywhere; paths are resolved relative to the repository root.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRIPT_DIR = Path(__file__).resolve().parent
PREVIOUS_VERSION = "0.4.0"
PREVIOUS_REF = "8f69ed1"
PAYLOAD_MAGIC = b"NIFEPAY1"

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


class BuildError(RuntimeError):
    pass


def log(args: argparse.Namespace, message: str) -> None:
    if not getattr(args, "quiet", False):
        print(message, flush=True)


def run(
    cmd: list[str],
    *,
    cwd: Path | None = None,
    env: dict[str, str] | None = None,
    input_bytes: bytes | None = None,
    verbose: bool = False,
    timeout: int | None = None,
    what: str | None = None,
) -> subprocess.CompletedProcess[bytes]:
    if verbose:
        print("+ " + " ".join(cmd), flush=True)
    try:
        proc = subprocess.run(
            cmd,
            cwd=str(cwd) if cwd is not None else None,
            env=env,
            input=input_bytes,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=timeout,
        )
    except FileNotFoundError as exc:
        raise BuildError(f"required program not found: {cmd[0]}") from exc
    except subprocess.TimeoutExpired as exc:
        raise BuildError(f"{what or cmd[0]} timed out after {timeout}s") from exc
    if proc.returncode != 0:
        label = what or " ".join(cmd)
        out = proc.stdout.decode("utf-8", "replace")
        err = proc.stderr.decode("utf-8", "replace")
        tail = "\n".join((out + "\n" + err).strip().splitlines()[-40:])
        raise BuildError(f"{label} failed with exit code {proc.returncode}\n{tail}")
    return proc


def check_prerequisites() -> None:
    missing = [tool for tool in REQUIRED_TOOLS if shutil.which(tool) is None]
    if missing:
        raise BuildError("missing required tools: " + ", ".join(missing))
    for rel in ("CMakeLists.txt", "VERSION", "packaging/windows/installer.cpp",
                "packaging/windows/nife.ico", "packaging/windows/app.manifest"):
        if not (REPO / rel).is_file():
            raise BuildError(f"required repository file missing: {rel}")


def wine_env(prefix: Path) -> dict[str, str]:
    env = os.environ.copy()
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
        env.pop(key, None)
    env["WINEPREFIX"] = str(prefix)
    env["WINEDEBUG"] = "-all"
    env["WINEDLLOVERRIDES"] = "mscoree,mshtml="
    return env


def kill_wineserver(prefix: Path) -> None:
    if not prefix.exists():
        return
    wineserver = shutil.which("wineserver")
    if not wineserver:
        return
    env = os.environ.copy()
    env["WINEPREFIX"] = str(prefix)
    try:
        subprocess.run([wineserver, "-k"], env=env, stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, timeout=15)
    except (OSError, subprocess.TimeoutExpired):
        pass


def remove_tree(path: Path) -> None:
    for _ in range(5):
        if not path.exists():
            return
        shutil.rmtree(path, ignore_errors=True)
        if not path.exists():
            return
        time.sleep(0.3)
    shutil.rmtree(path, ignore_errors=True)


def build_nifec(args: argparse.Namespace, tree: Path, build_dir: Path, dest: Path) -> Path:
    log(args, f"==> cross-building nifec.exe from {tree}")
    configure = [
        "cmake", "-S", str(tree), "-B", str(build_dir),
        "-DCMAKE_SYSTEM_NAME=Windows",
        "-DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-g++",
        "-DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_EXE_LINKER_FLAGS=-static -static-libgcc -static-libstdc++",
        "-DBUILD_TESTING=OFF",
    ]
    run(configure, verbose=args.verbose, what="cmake configure (nifec)")
    run(["cmake", "--build", str(build_dir), "--target", "nifec", "-j", "2"],
        verbose=args.verbose, what="cmake build (nifec)")
    built = build_dir / "nifec.exe"
    if not built.is_file():
        raise BuildError(f"nifec.exe was not produced at {built}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(built, dest)
    run(["x86_64-w64-mingw32-strip", "--strip-all", str(dest)],
        verbose=args.verbose, what="strip nifec.exe")
    if dest.stat().st_size < 100_000:
        raise BuildError(f"stripped nifec.exe looks too small: {dest}")
    return dest


def archive_previous_tree(temp_root: Path) -> Path:
    src = temp_root / "src-0.4.0"
    src.mkdir(parents=True, exist_ok=True)
    archive = run(["git", "-C", str(REPO), "archive", PREVIOUS_REF],
                  what=f"git archive {PREVIOUS_REF}")
    run(["tar", "-x", "-C", str(src)], input_bytes=archive.stdout,
        what=f"extract {PREVIOUS_REF} archive")
    if not (src / "CMakeLists.txt").is_file():
        raise BuildError("previous release archive has no top-level CMakeLists.txt")
    return src


def component_libraries(tree: Path) -> list[tuple[str, bytes]]:
    paths = sorted(p for p in (tree / "lib").glob("*.nife") if p.is_file())
    if not paths:
        raise BuildError(f"no libraries found in {tree / 'lib'}")
    return [(f"share/nife/lib/{p.name}", p.read_bytes()) for p in paths]


def component_examples(tree: Path) -> list[tuple[str, bytes]]:
    files: list[tuple[str, bytes]] = []
    for p in sorted((tree / "examples").glob("*.nife")):
        if p.is_file():
            files.append((f"share/nife/examples/{p.name}", p.read_bytes()))
    shader_dir = tree / "shaders"
    if shader_dir.is_dir():
        for p in sorted(shader_dir.iterdir()):
            if p.is_file():
                files.append((f"share/nife/shaders/{p.name}", p.read_bytes()))
    if not files or not any("/examples/" in name for name, _ in files):
        raise BuildError(f"no examples found in {tree / 'examples'}")
    return files


def component_docs(tree: Path) -> list[tuple[str, bytes]]:
    files: list[tuple[str, bytes]] = []
    root_readme = tree / "README.md"
    if root_readme.is_file():
        files.append(("share/doc/nife/README.md", root_readme.read_bytes()))
    for sub in ("lib", "examples", "src", "tests", "engine"):
        doc = tree / sub / "README.md"
        if doc.is_file():
            files.append((f"share/doc/nife/{sub}/README.md", doc.read_bytes()))
    plans = sorted(p for p in (tree / "plans").glob("*.md") if p.is_file())
    for p in plans:
        files.append((f"share/doc/nife/plans/{p.name}", p.read_bytes()))
    if not plans:
        raise BuildError(f"no plan documents found in {tree / 'plans'}")
    return files


def build_engine(args: argparse.Namespace, temp_root: Path, nifec_exe: Path,
                 engine_compiler: Path, wineprefix: Path) -> list[tuple[str, bytes]]:
    log(args, "==> publishing Windows NifeEngine host")
    pub = temp_root / "engine-pub"
    artifacts = temp_root / "engine-artifacts"
    run([
        "dotnet", "publish", str(REPO / "engine" / "NifeEngine.csproj"),
        "-c", "Release", "-r", "win-x64", "--self-contained", "false",
        "-o", str(pub), "--artifacts-path", str(artifacts),
        "--nologo", "-v", "q",
    ], cwd=REPO, verbose=args.verbose, what="dotnet publish (NifeEngine)")

    log(args, "==> building Windows gameplay.dll with nifec under Wine")
    gameplay_dir = temp_root / "gameplay"
    gameplay_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(nifec_exe, gameplay_dir / "nifec.exe")
    shutil.copy2(REPO / "engine" / "gameplay.nife", gameplay_dir / "gameplay.nife")
    env = wine_env(wineprefix)
    proc = run(
        ["wine", "nifec.exe", "--target", "windows-x64", "--shared",
         "-o", "gameplay.dll", "gameplay.nife"],
        cwd=gameplay_dir, env=env, timeout=240, verbose=args.verbose,
        what="wine nifec --shared engine/gameplay.nife",
    )
    if args.verbose and proc.stderr:
        sys.stderr.write(proc.stderr.decode("utf-8", "replace"))
    gameplay = gameplay_dir / "gameplay.dll"
    if not gameplay.is_file() or gameplay.read_bytes()[:2] != b"MZ":
        raise BuildError("gameplay.dll was not produced as a PE image")

    # Validate the compiler itself under Wine while the prefix is warm.
    version_proc = run([ "wine", "nifec.exe", "--version" ], cwd=gameplay_dir,
                       env=env, timeout=120, verbose=args.verbose,
                       what="wine nifec.exe --version")
    version_text = version_proc.stdout.decode("utf-8", "replace")
    latest = (REPO / "VERSION").read_text(encoding="utf-8").strip()
    if f"nifec {latest}" not in version_text:
        raise BuildError(
            f"cross-built nifec.exe reported unexpected --version output: {version_text!r}")

    files: list[tuple[str, bytes]] = []
    for name in (
        "NifeEngine.exe",
        "NifeEngine.dll",
        "NifeEngine.deps.json",
        "NifeEngine.runtimeconfig.json",
    ):
        path = pub / name
        if not path.is_file():
            raise BuildError(f"dotnet publish did not produce {name}")
        files.append((f"engine/{name}", path.read_bytes()))
    files.append(("engine/gameplay.dll", gameplay.read_bytes()))
    readme = REPO / "engine" / "README.md"
    if not readme.is_file():
        raise BuildError("engine/README.md is missing")
    files.append(("engine/README.md", readme.read_bytes()))
    return files


def cpp_wide(value: str) -> str:
    escaped = value.replace("\\", "\\\\").replace('"', '\\"')
    return 'L"' + escaped + '"'


def generate_catalog(args: argparse.Namespace, gen_dir: Path, catalog: list[dict],
                     latest: str) -> tuple[Path, Path, int, int, int]:
    """Write payload.bin, catalog.json and catalog_data.h. Returns paths and counts."""
    gen_dir.mkdir(parents=True, exist_ok=True)
    payload = bytearray(PAYLOAD_MAGIC)
    file_defs: list[dict] = []
    component_defs: list[dict] = []
    version_defs: list[dict] = []

    json_versions: list[dict] = []
    for vi, version in enumerate(catalog):
        version_defs.append({"id": version["id"], "latest": version["latest"]})
        json_components: list[dict] = []
        for ci, comp in enumerate(version["components"]):
            comp_size = 0
            comp_files: list[dict] = []
            seen: set[str] = set()
            for rel, data in sorted(comp["files"], key=lambda item: item[0]):
                if rel in seen:
                    raise BuildError(f"duplicate payload path {rel} in {version['id']}/{comp['id']}")
                seen.add(rel)
                win_rel = rel.replace("/", "\\")
                offset = len(payload)
                payload.extend(data)
                comp_size += len(data)
                rec = {
                    "version": vi, "component": ci, "path": win_rel,
                    "offset": offset, "size": len(data),
                }
                file_defs.append(rec)
                comp_files.append({"path": rel, "offset": offset, "size": len(data)})
            if comp_size == 0:
                raise BuildError(f"component {version['id']}/{comp['id']} has no payload files")
            component_defs.append({
                "version": vi, "component": ci, "id": comp["id"],
                "name": comp["name"], "description": comp["description"],
                "size": comp_size,
            })
            json_components.append({
                "id": comp["id"], "name": comp["name"],
                "description": comp["description"], "size": comp_size,
                "files": comp_files,
            })
        json_versions.append({
            "id": version["id"], "latest": version["latest"],
            "components": json_components,
        })

    payload_path = gen_dir / "payload.bin"
    payload_path.write_bytes(bytes(payload))
    payload_size = len(payload)
    if payload_size > 0xFFFFFFFF:
        raise BuildError("payload exceeds 4 GiB resource limit")

    catalog_json = {
        "format": 1,
        "catalog": "nife",
        "latest": latest,
        "versions": json_versions,
    }
    json_path = gen_dir / "catalog.json"
    json_path.write_text(json.dumps(catalog_json, indent=2) + "\n", encoding="utf-8")

    header_lines: list[str] = [
        "// Generated by packaging/windows/build_installer.py. Do not edit.",
        "#pragma once",
        "#include <cstdint>",
        "",
        "namespace nife_catalog {",
        "struct VersionDef { const wchar_t* id; bool latest; };",
        "struct ComponentDef {",
        "    std::uint16_t version;",
        "    std::uint16_t component;",
        "    const wchar_t* id;",
        "    const wchar_t* name;",
        "    const wchar_t* description;",
        "    std::uint32_t size;",
        "};",
        "struct FileDef {",
        "    std::uint16_t version;",
        "    std::uint16_t component;",
        "    const wchar_t* path;",
        "    std::uint32_t offset;",
        "    std::uint32_t size;",
        "};",
        f"inline constexpr wchar_t kBuildVersion[] = {cpp_wide(latest)};",
        "inline constexpr unsigned char kPayloadMagic[8] = {"
        + ", ".join(f"0x{b:02x}" for b in PAYLOAD_MAGIC) + "};",
        "inline constexpr VersionDef kVersions[] = {",
    ]
    for v in version_defs:
        header_lines.append(
            f"    {{{cpp_wide(v['id'])}, {'true' if v['latest'] else 'false'}}},")
    header_lines += ["};", "inline constexpr ComponentDef kComponents[] = {"]
    for c in component_defs:
        header_lines.append(
            "    {" + f"{c['version']}, {c['component']}, {cpp_wide(c['id'])}, "
            f"{cpp_wide(c['name'])}, {cpp_wide(c['description'])}, {c['size']}u" + "},")
    header_lines += ["};", "inline constexpr FileDef kFiles[] = {"]
    for f in file_defs:
        header_lines.append(
            "    {" + f"{f['version']}, {f['component']}, {cpp_wide(f['path'])}, "
            f"{f['offset']}u, {f['size']}u" + "},")
    header_lines += [
        "};",
        f"inline constexpr std::uint32_t kVersionCount = {len(version_defs)}u;",
        f"inline constexpr std::uint32_t kComponentCount = {len(component_defs)}u;",
        f"inline constexpr std::uint32_t kFileCount = {len(file_defs)}u;",
        f"inline constexpr std::uint32_t kPayloadSize = {payload_size}u;",
        "} // namespace nife_catalog",
        "",
    ]
    header_path = gen_dir / "catalog_data.h"
    header_path.write_text("\n".join(header_lines), encoding="utf-8")
    return payload_path, json_path, len(version_defs), len(component_defs), len(file_defs)


def rc_path(path: Path) -> str:
    return str(path.resolve()).replace("\\", "\\\\").replace('"', '\\"')


def generate_resource_script(gen_dir: Path, latest: str) -> Path:
    parts = latest.split(".")
    if len(parts) != 3 or not all(p.isdigit() for p in parts):
        raise BuildError(f"VERSION must be semantic x.y.z for the installer resource: {latest!r}")
    ver_tuple = ",".join(parts + ["0"])
    manifest_text = (SCRIPT_DIR / "app.manifest").read_text(encoding="utf-8")
    manifest_text, manifest_updates = re.subn(
        r'(<assemblyIdentity[^>]*name="Nife\.Installer"[^>]*version=")[^"]+(")',
        lambda m: m.group(1) + latest + ".0" + m.group(2),
        manifest_text,
        count=1,
    )
    if manifest_updates != 1:
        raise BuildError("app.manifest is missing the Nife.Installer assemblyIdentity version")
    manifest_path = gen_dir / "app.manifest"
    manifest_path.write_text(manifest_text, encoding="utf-8")
    rc = f'''// Generated by packaging/windows/build_installer.py. Do not edit.
#include <windows.h>

1 ICON "{rc_path(SCRIPT_DIR / 'nife.ico')}"
1 24 "{rc_path(manifest_path)}"
100 RCDATA "{rc_path(gen_dir / 'payload.bin')}"
101 RCDATA "{rc_path(gen_dir / 'catalog.json')}"

1 VERSIONINFO
FILEVERSION {ver_tuple}
PRODUCTVERSION {ver_tuple}
FILEFLAGSMASK 0x3fL
FILEFLAGS 0x0L
FILEOS VOS_NT_WINDOWS32
FILETYPE VFT_APP
FILESUBTYPE 0x0L
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904b0"
    BEGIN
      VALUE "CompanyName", "Nife"
      VALUE "FileDescription", "Nife Installer"
      VALUE "FileVersion", "{latest}"
      VALUE "InternalName", "NifeInstaller"
      VALUE "LegalCopyright", "LicenseRef-Nife"
      VALUE "OriginalFilename", "NifeInstaller.exe"
      VALUE "ProductName", "Nife Installer"
      VALUE "ProductVersion", "{latest}"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
'''
    path = gen_dir / "installer.rc"
    path.write_text(rc, encoding="utf-8")
    return path


def build_catalog(args: argparse.Namespace, temp_root: Path, latest: str,
                  tree_latest: Path, tree_previous: Path,
                  nifec_latest: Path, nifec_previous: Path,
                  engine_files: list[tuple[str, bytes]]) -> tuple[list[dict], int]:
    log(args, "==> staging component payloads")
    compiler_latest = [("bin/nifec.exe", nifec_latest.read_bytes())]
    compiler_previous = [("bin/nifec.exe", nifec_previous.read_bytes())]
    catalog = [
        {
            "id": latest,
            "latest": True,
            "components": [
                {"id": "compiler", "name": "Nife compiler",
                 "description": "nifec.exe - compiles .nife into native Windows x64 executables and DLLs.",
                 "files": compiler_latest},
                {"id": "libraries", "name": "Standard libraries",
                 "description": "Graphics, OpenGL, Vulkan, and Window modules plus their sources.",
                 "files": component_libraries(tree_latest)},
                {"id": "examples", "name": "Examples and shaders",
                 "description": "Runnable .nife examples, shaders, and support library files.",
                 "files": component_examples(tree_latest)},
                {"id": "engine", "name": "NifeEngine host",
                 "description": "NifeEngine.exe, gameplay.dll, and docs (needs the .NET 10 Windows runtime).",
                 "files": engine_files},
                {"id": "docs", "name": "Documentation",
                 "description": "README guides, component notes, and milestone plans.",
                 "files": component_docs(tree_latest)},
            ],
        },
        {
            "id": PREVIOUS_VERSION,
            "latest": False,
            "components": [
                {"id": "compiler", "name": "Nife compiler",
                 "description": "nifec.exe - compiles .nife into native Windows x64 executables and DLLs.",
                 "files": compiler_previous},
                {"id": "libraries", "name": "Standard libraries",
                 "description": "Graphics, OpenGL, Vulkan, and Window modules plus their sources.",
                 "files": component_libraries(tree_previous)},
                {"id": "examples", "name": "Examples and shaders",
                 "description": "Runnable .nife examples, shaders, and support library files.",
                 "files": component_examples(tree_previous)},
                {"id": "docs", "name": "Documentation",
                 "description": "README guides, component notes, and milestone plans.",
                 "files": component_docs(tree_previous)},
            ],
        },
    ]
    return catalog, 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Build the offline Nife Windows installer")
    parser.add_argument("--output", default=str(REPO / "dist" / "windows" / "NifeInstaller.exe"),
                        help="output executable (default: dist/windows/NifeInstaller.exe)")
    parser.add_argument("--verbose", action="store_true", help="print commands and tool output")
    parser.add_argument("--quiet", action="store_true", help="only print errors and the final summary")
    parser.add_argument("--keep-temp", action="store_true",
                        help="keep temporary build files for debugging")
    args = parser.parse_args()

    output = Path(args.output)
    if not output.is_absolute():
        output = (Path.cwd() / output).resolve()

    try:
        check_prerequisites()
    except BuildError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    temp_base = Path("/tmp/opencode") if Path("/tmp/opencode").is_dir() else None
    temp_root = Path(tempfile.mkdtemp(prefix="nife-win-installer-",
                                      dir=str(temp_base) if temp_base else None))
    wineprefix = temp_root / "wineprefix"
    log(args, f"==> work directory: {temp_root}")
    failed = False
    try:
        latest = (REPO / "VERSION").read_text(encoding="utf-8").strip()
        if latest == PREVIOUS_VERSION:
            raise BuildError("VERSION must differ from the previous 0.4.0 release")
        # Do not leave an older executable lying around if this build fails.
        if output.exists():
            output.unlink()

        tree_previous = archive_previous_tree(temp_root)
        build_latest = temp_root / "build-latest"
        build_previous = temp_root / "build-previous"
        nifec_latest = build_nifec(args, REPO, build_latest, temp_root / "nifec-latest.exe")
        nifec_previous = build_nifec(args, tree_previous, build_previous,
                                     temp_root / "nifec-previous.exe")
        engine_files = build_engine(args, temp_root, nifec_latest, REPO, wineprefix)

        catalog, _ = build_catalog(args, temp_root, latest, REPO, tree_previous,
                                   nifec_latest, nifec_previous, engine_files)

        gen_dir = temp_root / "gen"
        payload_path, json_path, n_versions, n_components, n_files = generate_catalog(
            args, gen_dir, catalog, latest)
        payload_size = payload_path.stat().st_size
        rc_path = generate_resource_script(gen_dir, latest)

        log(args, "==> compiling NifeInstaller.exe")
        obj_dir = temp_root / "obj"
        obj_dir.mkdir(parents=True, exist_ok=True)
        app_obj = obj_dir / "installer.o"
        res_obj = obj_dir / "resource.o"
        run([
            "x86_64-w64-mingw32-g++", "-std=c++20", "-O2", "-Wall", "-Wextra",
            "-municode", "-mwindows", "-DUNICODE", "-D_UNICODE", "-DNOMINMAX",
            "-DWIN32_LEAN_AND_MEAN", f"-I{gen_dir}", f"-I{SCRIPT_DIR}",
            "-c", str(SCRIPT_DIR / "installer.cpp"), "-o", str(app_obj),
        ], verbose=args.verbose, what="compile installer.cpp")
        run([
            "x86_64-w64-mingw32-windres", "--target=pe-x86-64", "-I", str(gen_dir),
            "-i", str(rc_path), "-o", str(res_obj),
        ], verbose=args.verbose, what="windres resources")
        tmp_exe = temp_root / "NifeInstaller.exe"
        run([
            "x86_64-w64-mingw32-g++", "-municode", "-mwindows",
            "-static", "-static-libgcc", "-static-libstdc++",
            "-o", str(tmp_exe), str(app_obj), str(res_obj),
            "-lshell32", "-lole32", "-ladvapi32", "-lgdi32", "-luser32",
        ], verbose=args.verbose, what="link NifeInstaller.exe")
        if not tmp_exe.is_file() or tmp_exe.stat().st_size < payload_size:
            raise BuildError("NifeInstaller.exe was not produced correctly")
        run(["x86_64-w64-mingw32-strip", "--strip-all", str(tmp_exe)],
            verbose=args.verbose, what="strip NifeInstaller.exe")

        output.parent.mkdir(parents=True, exist_ok=True)
        staged_out = output.with_name(output.name + ".tmp")
        shutil.copy2(tmp_exe, staged_out)
        os.replace(staged_out, output)
        size = output.stat().st_size
        print(f"Built {output}")
        print(f"  installer: {size} bytes, payload: {payload_size} bytes "
              f"({n_versions} versions, {n_components} components, {n_files} files)")
        for version in catalog:
            comp_summary = ", ".join(
                f"{c['id']}={sum(len(data) for _, data in c['files'])}"
                for c in version["components"])
            label = " (Latest)" if version["latest"] else ""
            print(f"  {version['id']}{label}: {comp_summary}")
        return 0
    except (BuildError, OSError) as exc:
        failed = True
        print(f"error: {exc}", file=sys.stderr)
        return 1
    finally:
        kill_wineserver(wineprefix)
        if args.keep_temp:
            print(f"kept work directory: {temp_root}", file=sys.stderr if failed else sys.stdout)
        else:
            remove_tree(temp_root)


if __name__ == "__main__":
    sys.exit(main())
