#!/usr/bin/env python3
"""Build a portable WebFrame directory from a webframe.json project."""

import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path


def build(args):
    out = args.output
    web = (args.project / "web").resolve()
    if out.exists() or out.is_symlink() or out.resolve().is_relative_to(web):
        raise ValueError(f"expected a new directory outside web/: {out}")
    windows = args.target == "windows-x64"
    host = "app.exe" if windows else "app"
    runtime = "nifeweb.dll" if windows else "libnifeweb.so"
    helpers = list(args.helper)
    required = [runtime]
    if windows:
        required.extend(["WebView2Loader.dll", "WebView2-LICENSE.txt"])
    for path in [*(args.native_dir / name for name in required), *helpers]:
        if not path.is_file() or path.is_symlink():
            raise ValueError(f"expected a regular native helper: {path}")

    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
        stage = Path(tmp) / "bundle"
        stage.mkdir()
        subprocess.run([args.packer, "pack", args.project, "-o", stage / "app.nwap"], check=True)
        sources = args.source or [args.project / "app.nife"]
        libs = ["--lib-dir", args.lib_dir] if args.lib_dir else []
        subprocess.run([args.nifec, "--target", args.target, "--native-dir", args.native_dir,
                        *libs, "-o", stage / host, *sources], check=True)
        for name in required:
            if not (stage / name).is_file():
                raise ValueError(f"host did not stage {name}; check WebFrame imports and compiler version")
        launcher = stage / ("run.cmd" if windows else "run")
        with launcher.open("x", encoding="ascii", newline="\r\n" if windows else "\n") as script:
            if windows:
                script.write('@echo off\n"%~dp0app.exe" "%~dp0app.nwap" %*\n')
            else:
                script.write('#!/bin/sh\nset -eu\nCDPATH= cd -P -- "$(dirname -- "$0")"\n'
                             'exec ./app ./app.nwap "$@"\n')
                launcher.chmod(0o755)
        for path in helpers:
            if any(p.name.casefold() == path.name.casefold() for p in stage.iterdir()):
                raise ValueError(f"duplicate bundle filename: {path.name}")
            shutil.copy2(path, stage)
        stage.rename(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("project", type=Path)
    parser.add_argument("-o", "--output", type=Path, required=True)
    parser.add_argument("--target", choices=["linux-x64", "windows-x64"], required=True)
    parser.add_argument("--native-dir", type=Path, required=True)
    parser.add_argument("--source", type=Path, action="append")
    parser.add_argument("--helper", type=Path, action="append", default=[])
    parser.add_argument("--lib-dir", type=Path)
    parser.add_argument("--nifec", default="nifec")
    parser.add_argument("--packer", default="nifeweb-pack")
    try:
        build(parser.parse_args())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"build_bundle: {error}\n")


if __name__ == "__main__":
    main()
