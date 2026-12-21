#!/usr/bin/env python3
from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

REPO = Path(__file__).resolve().parents[2]
SCRIPT = Path(__file__).resolve().parent
VERSION = (REPO / "VERSION").read_text(encoding="utf-8").strip()


def run(command: list[str], what: str) -> None:
    process = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if process.returncode:
        raise SystemExit(f"{what} failed ({process.returncode})\n{process.stdout[-4000:]}\n{process.stderr[-4000:]}")


def build(output: Path, work: Path, version: str) -> None:
    compiler = shutil.which("x86_64-w64-mingw32-g++")
    windres = shutil.which("x86_64-w64-mingw32-windres")
    strip = shutil.which("x86_64-w64-mingw32-strip")
    if not compiler or not windres or not strip:
        raise SystemExit("MinGW-w64 compiler, windres and strip are required")
    sys.path.insert(0, str(SCRIPT))
    from fetch_miniz import fetch_miniz

    miniz = fetch_miniz(work)
    obj = work / "manager.o"
    rc = work / "manager.rc"
    res = work / "manager-res.o"
    exe = work / "NifeInstallationManager.exe"
    manifest = work / "manager.manifest"
    manifest.write_text(
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">'
        '<assemblyIdentity version="1.0.0.0" processorArchitecture="*" name="Nife.InstallationManager" type="win32"/>'
        '<description>Nife Installation Manager</description>'
        '<dependency><dependentAssembly><assemblyIdentity type="win32" name="Microsoft.Windows.Common-Controls" '
        'version="6.0.0.0" processorArchitecture="*" publicKeyToken="6595b64144ccf1df" language="*"/>'
        '</dependentAssembly></dependency><trustInfo xmlns="urn:schemas-microsoft-com:asm.v3"><security>'
        '<requestedPrivileges><requestedExecutionLevel level="asInvoker" uiAccess="false"/></requestedPrivileges>'
        '</security></trustInfo><application xmlns="urn:schemas-microsoft-com:asm.v3"><windowsSettings>'
        '<dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>'
        '</windowsSettings></application></assembly>', encoding="utf-8")
    parts = version.split(".")
    if len(parts) != 3 or not all(item.isdigit() for item in parts):
        raise SystemExit(f"invalid manager version: {version}")
    version_tuple = ",".join((*parts, "0"))
    manifest_path = str(manifest.resolve()).replace("\\", "\\\\")
    icon_path = str((SCRIPT / "nife.ico").resolve()).replace("\\", "\\\\")
    rc.write_text(
        f'#include <windows.h>\n1 ICON "{icon_path}"\n1 24 "{manifest_path}"\n'
        f'1 VERSIONINFO\nFILEVERSION {version_tuple}\nPRODUCTVERSION {version_tuple}\n'
        'FILEFLAGSMASK 0x3fL\nFILEFLAGS 0x0L\nFILEOS VOS_NT_WINDOWS32\nFILETYPE VFT_APP\nBEGIN\n'
        ' BLOCK "StringFileInfo" BEGIN BLOCK "040904b0" BEGIN\n'
        '  VALUE "CompanyName", "Nife"\n'
        '  VALUE "FileDescription", "Nife Installation Manager"\n'
        '  VALUE "InternalName", "NifeInstallationManager"\n'
        '  VALUE "OriginalFilename", "NifeInstallationManager.exe"\n'
        '  VALUE "ProductName", "Nife Installation Manager"\n'
        f'  VALUE "ProductVersion", "{version}"\n'
        f'  VALUE "FileVersion", "{version}"\n'
        ' END END\n BLOCK "VarFileInfo" BEGIN VALUE "Translation", 0x409, 1200 END\nEND\n',
        encoding="utf-8")
    common = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-municode", "-mwindows", "-static",
              "-static-libgcc", "-static-libstdc++", "-DUNICODE", "-D_UNICODE",
              "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX", "-D_WIN32_WINNT=0x0601",
              f'-DNIFE_MANAGER_VERSION="{version}"', f"-I{miniz}", f"-I{SCRIPT}"]
    run([compiler, *common, "-c", str(SCRIPT / "manager_main.cpp"), "-o", str(obj)], "compile manager entry")
    app_obj = work / "manager-ui.o"
    run([compiler, *common, "-c", str(SCRIPT / "manager_ui.cpp"), "-o", str(app_obj)], "compile manager UI")
    core_obj = work / "manager-core.o"
    run([compiler, *common, "-c", str(SCRIPT / "manager_core.cpp"), "-o", str(core_obj)], "compile manager core")
    run([windres, "--target=pe-x86-64", "-i", str(rc), "-o", str(res)], "compile manager resources")
    run([compiler, "-municode", "-mwindows", "-static", "-static-libgcc", "-static-libstdc++",
         "-o", str(exe), str(obj), str(app_obj), str(core_obj), str(res),
         str(miniz / "miniz.c"), str(miniz / "miniz_tinfl.c"), str(miniz / "miniz_zip.c"),
         "-lwinhttp", "-lbcrypt", "-ladvapi32", "-lshell32", "-luser32", "-lgdi32",
         "-lcomctl32", "-lole32"], "link manager")
    run([strip, "--strip-all", str(exe)], "strip manager")
    if not exe.is_file() or exe.read_bytes()[:2] != b"MZ":
        raise SystemExit("manager output is not a PE executable")
    output.parent.mkdir(parents=True, exist_ok=True)
    staged = output.with_name(output.name + ".tmp")
    shutil.copy2(exe, staged)
    os.replace(staged, output)


def main() -> int:
    parser = argparse.ArgumentParser(description="Build Nife Installation Manager and Windows setup")
    parser.add_argument("--output", type=Path, default=REPO / "dist/windows/NifeInstallationManager.exe")
    parser.add_argument("--setup-output", type=Path, default=REPO / "dist/windows/NifeInstallationManagerSetup.exe")
    parser.add_argument("--version", default=VERSION)
    parser.add_argument("--work-dir", type=Path)
    parser.add_argument("--keep-temp", action="store_true")
    args = parser.parse_args()
    base = Path("/tmp/opencode")
    base.mkdir(parents=True, exist_ok=True)
    work = args.work_dir.resolve() if args.work_dir else Path(tempfile.mkdtemp(prefix="nife-manager-build-", dir=base))
    work.mkdir(parents=True, exist_ok=True)
    try:
        build(args.output.resolve(), work, args.version)
        run([sys.executable, str(SCRIPT / "build_setup.py"), "--manager", str(args.output.resolve()),
             "--output", str(args.setup_output.resolve()), "--version", args.version], "build setup")
        print(f"Built {args.output.resolve()}")
        print(f"Built {args.setup_output.resolve()}")
        return 0
    finally:
        if args.work_dir is None and not args.keep_temp:
            shutil.rmtree(work, ignore_errors=True)
        elif args.work_dir is None:
            print(f"kept work directory: {work}")


if __name__ == "__main__":
    raise SystemExit(main())
