#!/usr/bin/env python3
import argparse
import hashlib
import json
import os
import shutil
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


def run_checked(*cmd, env, cwd, expected=0):
    result = subprocess.run(cmd, env=env, cwd=cwd, capture_output=True,
                            text=True, errors="replace", timeout=90)
    if result.returncode != expected:
        raise AssertionError(f"{cmd}: {result.returncode}\n{result.stdout}\n{result.stderr}")
    return result.stdout


def lifecycle(cli, drive, cli_root=ROOT):
    root = drive / "Nife Test"
    stable = root / "1.0.0"
    markers = stable / ".installed"
    libs = stable / "share/nife/lib"
    assert cli("--version").strip()
    listing = cli("--list")
    assert "1.0.0" in listing and "nightly" in listing, listing
    cli("--install", cli_root, "1.0.0", "compiler,lib-vector")
    assert "1.0.0" in cli("--status", cli_root)
    for name in ("Math", "Vector"):
        assert (markers / ("lib-" + name.lower())).is_file()
        assert (libs / (name + ".nife")).read_text() == name * 500
    assert (markers / "compiler").is_file()
    local = libs / "local.nife"
    local.write_bytes(b"local")
    local_id = local.stat().st_ino
    empty = stable / "custom/empty"
    empty.mkdir(parents=True)
    (libs / "Math.nife").unlink()
    cli("--repair", cli_root, "1.0.0")
    assert (libs / "Math.nife").read_text() == "Math" * 500
    assert local.read_bytes() == b"local" and empty.is_dir()
    assert local.stat().st_ino == local_id
    cli("--install", cli_root, "1.0.0", "compiler")
    assert local.read_bytes() == b"local" and empty.is_dir()
    for name in ("Math", "Vector"):
        assert not (markers / ("lib-" + name.lower())).exists()
        assert not (libs / (name + ".nife")).exists()
    conflict = libs / "MATH.nife"
    conflict.write_bytes(b"mine")
    cli("--install", cli_root, "1.0.0", "compiler,lib-vector", expected=1)
    assert conflict.read_bytes() == b"mine" and local.read_bytes() == b"local"
    assert not (markers / "lib-math").exists() and not (libs / "Vector.nife").exists()
    cli("--install", cli_root, "nightly", "compiler")
    for version, case in (("1.0.0", "stable"), ("nightly", "nightly")):
        cli("--default", cli_root, version)
        assert (root / ".default").read_text().strip() == version
        assert (root / "bin/nifec.exe").read_bytes() == ("compiler-" + case).encode()
    for version in ("1.0.2", "1.0.3", "1.0.4"):
        cli("--install", cli_root, version, "compiler", expected=1)
        assert not (root / version / ".installed/compiler").exists()
        assert not (root / version / "bin/nifec.exe").exists()
    assert not list(drive.rglob("escaped.txt"))
    cli("--uninstall", cli_root, "nightly")
    assert not (root / "nightly").exists()
    assert not (root / ".default").exists()
    assert not (root / "bin/nifec.exe").exists()


def worker_checks(run, manager, drive):
    tmp = drive / "probe"
    tmp.mkdir()
    dll = shutil.copy(manager.with_name("nifeinstall.dll"), tmp)
    probe = tmp / "probe.exe"
    subprocess.run(["x86_64-w64-mingw32-g++", "-static", REPO / "tests/windows_manager_probe.cpp",
                    dll, "-o", probe], check=True)
    version = "1.0.0"
    root = r"C:\Worker Test"
    commands = ["snapshot", "refresh", "catalog", "install", "set_default", "snapshot", "uninstall"]
    requests = []
    for i, command in enumerate(commands, 1):
        request = {"id": i, "command": command}
        if command not in ("snapshot", "refresh"):
            request["version"] = version
        if command == "install":
            request["components"] = ["compiler", "lib-vector"]
        requests.append(json.dumps(request))
    replies = []
    progress = set()
    for line in run(probe, root, *requests).splitlines():
        message = json.loads(line)
        assert message["id"] == len(replies) + 1, message
        if message.get("event") == "progress":
            assert message["operation"] == commands[len(replies)], message
            assert message["phase"] and message["message"] and 0 <= message["done"] <= message["total"]
            progress.add(message["operation"])
        else:
            assert message["ok"] is True, message
            replies.append(message["data"])
    assert "install" in progress
    empty, refresh, catalog, installed, active, snapshot, removed = replies
    for state in (empty, removed):
        assert state["root"] == root and state["installed"] == [] and state["defaultVersion"] == ""
    releases = {item["id"]: item for item in refresh["releases"]}
    assert releases[version]["channel"] == "stable" and releases["nightly"]["channel"] == "nightly"
    assert catalog["version"] == version
    components = {item["id"]: item for item in catalog["components"]}
    assert "lib-math" in components["lib-vector"]["requires"]
    assert components["compiler"]["installed"] is False
    for state in (installed, active, snapshot):
        item, = state["installed"]
        assert item["id"] == version and item["channel"] == "stable"
        assert {"compiler", "lib-vector", "lib-math"} <= set(item["components"])
    for state in (active, snapshot):
        assert state["defaultVersion"] == version and state["installed"][0]["isDefault"] is True
    for path in (version, ".default", "bin/nifec.exe"):
        assert not (drive / "Worker Test" / path).exists()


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
    siblings = [folder / name for name in ("NifeManagerHost.exe", "manager.nwap", "nifeinstall.dll",
                                           "nifeweb.dll", "WebView2Loader.dll", "WebView2-LICENSE.txt")]
    for path in siblings:
        assert path.read_bytes() == manager.with_name(path.name).read_bytes(), path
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
    assert not any(path.exists() for path in (installed, uninstall, link, *siblings))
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

            run = partial(run_checked, "wine", env=env, cwd=tmp)
            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            try:
                run("wineboot", "-i")
                cli = partial(run, manager)
                lifecycle(cli, drive)
                worker_checks(run, manager, drive)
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
