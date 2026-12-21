#!/usr/bin/env python3
import argparse
import hashlib
import json
import os
import subprocess
import tempfile
import threading
import time
import zipfile
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


REPO = Path(__file__).resolve().parents[1]
DIST = REPO / "dist/windows"
ROOT = r"C:\Nife Test"
TITLE = "Nife Installation Manager"


def fixtures(site, base):
    catalog = json.loads((REPO / "lib/catalog.json").read_text())
    catalog = [item for item in catalog if item["name"] in ("Math", "Vector")]
    releases = []
    commit = "0123456789abcdef" * 2 + "01234567"
    for version, case in (("1.0.0", "stable"), ("1.0.1", "nightly"),
                          ("1.0.2", "checksum"), ("1.0.3", "traversal"), ("1.0.4", "crc")):
        nightly = case == "nightly"
        tag = "nightly" if nightly else "v" + version
        lib = site / "DauphinDM/nife" / (commit if nightly else tag) / "lib"
        lib.mkdir(parents=True)
        (lib / "catalog.json").write_text(json.dumps(catalog))
        archive = site / f"nife-{version}-windows-x64.zip"
        with zipfile.ZipFile(archive, "w") as z:
            z.writestr("bin/nifec.exe", "compiler-" + case)
            for item in catalog:
                z.writestr(f"share/nife/lib/{item['name']}.nife", item["name"] * 500,
                           compress_type=zipfile.ZIP_DEFLATED)
            if case == "traversal":
                z.writestr("../escaped.txt", "unsafe")
        if case == "crc":
            archive.write_bytes(archive.read_bytes().replace(b"compiler-crc", b"compiler-bad"))
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        releases.append({
            "tag_name": tag, "name": tag, "prerelease": nightly, "draft": False,
            "target_commitish": "development", "published_at": "2026-01-01T00:00:00Z",
            "body": f"**Commit:** [{commit}]({base}/DauphinDM/nife/commit/{commit})" if nightly else "",
            "assets": [{"name": archive.name, "browser_download_url": base + "/" + archive.name,
                        "size": archive.stat().st_size,
                        "digest": "sha256:" + ("0" * 64 if case == "checksum" else digest)}],
        })
    api = site / "repos/DauphinDM/nife/releases"
    api.parent.mkdir(parents=True)
    api.write_text(json.dumps(releases))


def lifecycle(cli, drive):
    root = drive / "Nife Test"
    stable = root / "1.0.0"
    markers = stable / ".installed"
    libs = stable / "share/nife/lib"
    assert cli("--version").strip()
    listing = cli("--list")
    assert "1.0.0" in listing and "nightly" in listing, listing
    cli("--install", ROOT, "1.0.0", "compiler,lib-vector")
    assert "1.0.0" in cli("--status", ROOT)
    for name in ("Math", "Vector"):
        assert (markers / ("lib-" + name.lower())).is_file()
        assert (libs / (name + ".nife")).read_text() == name * 500
    assert (markers / "compiler").is_file()
    (libs / "Math.nife").unlink()
    cli("--repair", ROOT, "1.0.0")
    assert (libs / "Math.nife").read_text() == "Math" * 500
    cli("--install", ROOT, "1.0.0", "compiler")
    for name in ("Math", "Vector"):
        assert not (markers / ("lib-" + name.lower())).exists()
        assert not (libs / (name + ".nife")).exists()
    cli("--install", ROOT, "nightly", "compiler")
    for version, case in (("1.0.0", "stable"), ("nightly", "nightly")):
        cli("--default", ROOT, version)
        assert (root / ".default").read_text().strip() == version
        assert (root / "bin/nifec.exe").read_bytes() == ("compiler-" + case).encode()
    for version in ("1.0.2", "1.0.3", "1.0.4"):
        cli("--install", ROOT, version, "compiler", expected=1)
        assert not (root / version / ".installed/compiler").exists()
        assert not (root / version / "bin/nifec.exe").exists()
    assert not list(drive.rglob("escaped.txt"))
    cli("--uninstall", ROOT, "nightly")
    assert not (root / "nightly").exists()
    assert not (root / ".default").exists()
    assert not (root / "bin/nifec.exe").exists()


def setup_checks(run, setup, manager, drive, machine):
    hive = "HKLM" if machine else "HKCU"
    key = hive + r"\Software\Microsoft\Windows\CurrentVersion\Uninstall\NifeInstallationManager"
    run(setup, "--silent", "--no-launch", *(["--all-users"] if machine else []))
    if machine:
        folder = drive / "Program Files" / TITLE
        menu = drive / "ProgramData"
    else:
        folder, = drive.glob(f"users/*/AppData/Local/Programs/{TITLE}")
        menu = folder.parents[2] / "Roaming"
    link = menu / "Microsoft/Windows/Start Menu/Programs" / (TITLE + ".lnk")
    installed = folder / "NifeInstallationManager.exe"
    uninstall = folder / "Uninstall.exe"
    assert installed.read_bytes() == manager.read_bytes()
    assert uninstall.is_file() and link.is_file()
    values = run("reg", "query", key, "/reg:64")
    for value in (TITLE, "DisplayVersion", "Publisher", "InstallLocation", "DisplayIcon",
                  "UninstallString", "EstimatedSize", "Uninstall.exe"):
        assert value in values, values
    run(uninstall, "--uninstall", "--silent")
    run("reg", "query", key, "/reg:64", expected=1)
    deadline = time.monotonic() + 10
    while uninstall.exists() and time.monotonic() < deadline:
        time.sleep(0.1)
    assert not any(path.exists() for path in (installed, uninstall, link))
    assert (drive / "Nife Test/1.0.0/bin/nifec.exe").read_bytes() == b"compiler-stable"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--manager", type=Path, default=DIST / "NifeInstallationManager.exe")
    parser.add_argument("--setup", type=Path, default=DIST / "NifeInstallationManagerSetup.exe")
    args = parser.parse_args()
    manager = args.manager.resolve(strict=True)
    setup = args.setup.resolve(strict=True)
    with tempfile.TemporaryDirectory() as tmp:
        prefix = Path(tmp) / "wine"
        drive = prefix / "drive_c"
        site = Path(tmp) / "site"
        handler = partial(SimpleHTTPRequestHandler, directory=site)
        with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
            base = f"http://127.0.0.1:{server.server_port}"
            fixtures(site, base)
            env = dict(os.environ, WINEPREFIX=str(prefix), WINEDEBUG="-all", WINEARCH="win64",
                       WINEDLLOVERRIDES="mscoree,mshtml,winemenubuilder.exe=", NIFE_MANAGER_API_BASE=base,
                       NIFE_MANAGER_RAW_BASE=base)
            for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
                env.pop(key, None)

            def run(*cmd, expected=0):
                result = subprocess.run(["wine", *cmd], env=env, cwd=tmp, capture_output=True,
                                        text=True, errors="replace", timeout=90)
                if result.returncode != expected:
                    raise AssertionError(f"{cmd}: {result.returncode}\n{result.stdout}\n{result.stderr}")
                return result.stdout

            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            try:
                run("wineboot", "-i")
                cli = partial(run, manager)
                lifecycle(cli, drive)
                for machine in (False, True):
                    setup_checks(run, setup, manager, drive, machine)
                cli("--uninstall", ROOT, "1.0.0")
                assert not (drive / "Nife Test/1.0.0").exists()
            finally:
                server.shutdown()
                thread.join()
                subprocess.run(["wineserver", "-k"], env=env, timeout=30)
                subprocess.run(["wineserver", "-w"], env=env, timeout=30, check=True)
    print("Windows manager and setup checks passed")


if __name__ == "__main__":
    main()
