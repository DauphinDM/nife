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


def build(output: Path, work: Path, version: str, build_dir: Path | None = None) -> None:
    compiler = shutil.which("x86_64-w64-mingw32-g++")
    windres = shutil.which("x86_64-w64-mingw32-windres")
    strip = shutil.which("x86_64-w64-mingw32-strip")
    if not compiler or not windres or not strip:
        raise SystemExit("MinGW-w64 compiler, windres and strip are required")
    sys.path.insert(0, str(SCRIPT))
    from fetch_miniz import fetch_miniz

    miniz = fetch_miniz(work)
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
    common = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-static",
              "-static-libgcc", "-static-libstdc++", "-DUNICODE", "-D_UNICODE",
              "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX", "-D_WIN32_WINNT=0x0601",
              f'-DNIFE_MANAGER_VERSION="{version}"', f"-I{miniz}", f"-I{SCRIPT}"]
    run([windres, "--target=pe-x86-64", "-i", str(rc), "-o", str(res)], "compile manager resources")
    helper = work / "nifeinstall.dll"
    core = [str(SCRIPT / "manager_core.cpp"), str(miniz / "miniz.c"), str(miniz / "miniz_tinfl.c"),
            str(miniz / "miniz_zip.c"), "-lwinhttp", "-lbcrypt", "-ladvapi32", "-lshell32",
            "-luser32", "-lole32"]
    run([compiler, *common, "-municode", "-mwindows", "-o", str(exe),
         str(SCRIPT / "manager_main.cpp"), str(res), *core], "build manager")
    run([compiler, *common, "-shared", "-DNIFE_MANAGER_DLL", "-o", str(helper), *core], "build manager helper")
    run([strip, "--strip-all", str(exe), str(helper)], "strip manager")
    if not exe.is_file() or exe.read_bytes()[:2] != b"MZ":
        raise SystemExit("manager output is not a PE executable")
    output.parent.mkdir(parents=True, exist_ok=True)
    if build_dir is None:
        build_dir = work / "tools"
        run(["cmake", "-S", str(REPO), "-B", str(build_dir), "-DCMAKE_BUILD_TYPE=Release",
             "-DBUILD_TESTING=OFF", "-DNIFE_WEBFRAME_WINDOWS=required"], "configure manager tools")
        run(["cmake", "--build", str(build_dir), "--parallel", "2", "--target",
             "nifec", "nifeweb-pack", "nifeweb_windows"], "build manager tools")
    project = REPO / "manager"
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        bundle = Path(tmp) / "bundle"
        run([sys.executable, str(REPO / "packaging/webframe/build_bundle.py"), str(project),
             "-o", str(bundle), "--target", "windows-x64", "--source", str(project / "manager.nife"),
             "--helper", str(helper), "--lib-dir", str(REPO / "lib"),
             "--native-dir", str(build_dir / "share/nife/native/windows-x64"),
             "--nifec", str(build_dir / "nifec"), "--packer", str(build_dir / "nifeweb-pack")],
            "bundle manager")
        (bundle / "app.exe").rename(bundle / "NifeManagerHost.exe")
        (bundle / "app.nwap").rename(bundle / "manager.nwap")
        for name in ("NifeManagerHost.exe", "manager.nwap", "nifeinstall.dll", "nifeweb.dll",
                     "WebView2Loader.dll", "WebView2-LICENSE.txt"):
            shutil.copy2(bundle / name, output.parent / name)
        staged = output.with_name(output.name + ".tmp")
        shutil.copy2(exe, staged)
        os.replace(staged, output)


def main() -> int:
    parser = argparse.ArgumentParser(description="Build Nife Installation Manager and Windows setup")
    parser.add_argument("--output", type=Path, default=REPO / "dist/windows/NifeInstallationManager.exe")
    parser.add_argument("--setup-output", type=Path, default=REPO / "dist/windows/NifeInstallationManagerSetup.exe")
    parser.add_argument("--version", default=VERSION)
    parser.add_argument("--work-dir", type=Path)
    parser.add_argument("--build-dir", type=Path, help="Prebuilt nifec, nifeweb-pack and Windows WebFrame stage")
    parser.add_argument("--keep-temp", action="store_true")
    args = parser.parse_args()
    base = Path("/tmp/opencode")
    base.mkdir(parents=True, exist_ok=True)
    work = args.work_dir.resolve() if args.work_dir else Path(tempfile.mkdtemp(prefix="nife-manager-build-", dir=base))
    work.mkdir(parents=True, exist_ok=True)
    try:
        build(args.output.resolve(), work, args.version, args.build_dir.resolve() if args.build_dir else None)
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
