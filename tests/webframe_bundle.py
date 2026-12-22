#!/usr/bin/env python3
"""Check portable layouts without launching either browser runtime."""

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


CLI = Path(__file__).resolve().parents[1] / "packaging/webframe/build_bundle.py"


def check(build, root):
    packer = shutil.which("nifeweb-pack", path=str(build))
    compiler = shutil.which("nifec", path=str(build))
    assert packer and compiler
    project = root / "demo project"
    subprocess.run([packer, "create", project, "--name", "Demo"], check=True)
    for target, host, runtime, launcher, magic in [
        ("linux-x64", "app", "libnifeweb.so", "run", b"\x7fELF"),
        ("windows-x64", "app.exe", "nifeweb.dll", "run.cmd", b"MZ"),
    ]:
        native = root / f"{target} helpers"
        native.mkdir()
        out = root / f"{target} output"
        cmd = [sys.executable, CLI, project, "--target", target, "--native-dir", native,
               "--packer", packer, "--nifec", compiler, "-o", out]
        assert subprocess.run(cmd).returncode and not out.exists()
        shutil.copy2(build / "share/nife/native" / target / runtime, native)
        assert subprocess.run([*cmd, "--helper", root / "missing"]).returncode and not out.exists()
        assert subprocess.run([*cmd, "-o", project / "web/out"]).returncode
        assert not (project / "web/out").exists()
        extra = root / ("extra.dll" if launcher == "run.cmd" else "libextra.so")
        extra.write_bytes(b"extra")
        expected = {host, runtime, launcher, "app.nwap", extra.name}
        if launcher == "run.cmd":
            assert subprocess.run(cmd).returncode and not out.exists()
            for name in ("WebView2Loader.dll", "WebView2-LICENSE.txt"):
                shutil.copy2(build / "share/nife/native" / target / name, native)
                expected.add(name)
        subprocess.run([*cmd, "--helper", extra], check=True)
        assert {p.name for p in out.iterdir()} == expected
        assert (out / host).read_bytes().startswith(magic)
        assert (out / extra.name).read_bytes() == b"extra"
        subprocess.run([packer, "inspect", out / "app.nwap"], check=True)
        assert subprocess.run(cmd).returncode and (out / extra.name).exists()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", required=True, type=Path)
    with tempfile.TemporaryDirectory() as tmp:
        check(parser.parse_args().build_dir.resolve(), Path(tmp))
