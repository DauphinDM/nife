import argparse
import ctypes as c
import hashlib
import io
import json
import os
from pathlib import Path
import tarfile
import tempfile
import threading
import time
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer


STABLE = "0.8.1"
LEGACY = "0.4.0"
COMMIT = "a" * 40
CATALOG = [
    {"name": "Math", "group": "Math", "description": "Math", "requires": []},
    {"name": "Vector", "group": "Geometry", "description": "Vectors", "requires": ["Math"]},
]


def archive(prefix, content, bad_path=None, kind=tarfile.REGTYPE):
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode="w:gz") as tar:
        for path in ("bin/nifec", "share/nife/lib/Math.nife", "share/nife/lib/Vector.nife",
                     "share/nife/examples/demo.nife", "share/doc/nife/manual"):
            entry = tarfile.TarInfo(f"{prefix}/{path}")
            entry.size = len(content)
            entry.mode = 0o755 if path == "bin/nifec" else 0o644
            tar.addfile(entry, io.BytesIO(content))
        if bad_path:
            entry = tarfile.TarInfo(f"{prefix}/{bad_path}")
            entry.type = kind
            if kind != tarfile.REGTYPE:
                entry.linkname = "nifec"
            tar.addfile(entry)
    return buffer.getvalue()


def fixtures(web, base):
    repo = web / "DauphinDM/nife"
    index = web / "repos/DauphinDM/nife/releases"
    index.parent.mkdir(parents=True)
    releases = []
    for version, bad_path, kind in [
        (STABLE, None, tarfile.REGTYPE),
        ("nightly", None, tarfile.REGTYPE),
        (LEGACY, None, tarfile.REGTYPE),
        ("0.8.2", "../escaped", tarfile.REGTYPE),
        ("0.8.3", "bin/link", tarfile.SYMTYPE),
        ("0.8.4", "bin/hard", tarfile.LNKTYPE),
        ("0.8.5", "bin\\invalid", tarfile.REGTYPE),
    ]:
        nightly = version == "nightly"
        tag = "nightly" if nightly else f"v{version}"
        prefix = f"nife-{STABLE if nightly else version}-linux-x64"
        path = web / tag / f"{prefix}.tar.gz"
        path.parent.mkdir()
        payload = archive(prefix, version.encode(), bad_path, kind)
        path.write_bytes(payload)
        if version != LEGACY:
            catalog = repo / (COMMIT if nightly else tag) / "lib/catalog.json"
            catalog.parent.mkdir(parents=True)
            catalog.write_text(json.dumps(CATALOG))
        asset = {"name": path.name, "browser_download_url": f"{base}/{tag}/{path.name}",
                 "size": len(payload), "digest": "sha256:" + hashlib.sha256(payload).hexdigest()}
        releases.append({"tag_name": tag, "name": tag, "draft": False, "prerelease": nightly,
                         "body": f"**Commit:** [{COMMIT}]({base}/commit/{COMMIT})" if nightly else "",
                         "target_commitish": "development", "published_at": "2026-01-01T00:00:00Z",
                         "assets": [asset]})
    index.write_text(json.dumps(releases))
    return web / f"v{STABLE}/nife-{STABLE}-linux-x64.tar.gz"


class Manager:
    def __init__(self, path):
        lib = c.CDLL(str(path.resolve()))
        handle, integer = c.c_uint64, c.c_int32
        for name, result, args in [
            ("abi_version", c.c_uint32, []),
            ("create", handle, [c.c_char_p]),
            ("send", integer, [handle, c.c_void_p, integer]),
            ("poll", integer, [handle, c.c_void_p, integer]),
            ("last_error", integer, [handle, c.c_void_p, integer]),
            ("destroy", None, [handle]),
        ]:
            fn = getattr(lib, "nifeinstall_" + name)
            fn.restype, fn.argtypes = result, args
            setattr(self, name, fn)
        assert self.abi_version() == 1
        self.handle = self.create(None)
        assert self.handle
        self.seq = 0

    def request(self, command, version=None, fail=False, **fields):
        self.seq += 1
        if version:
            fields["version"] = version
        raw = json.dumps(dict(fields, command=command, id=self.seq)).encode()
        buf = c.create_string_buffer(262144)
        if self.send(self.handle, raw, len(raw)) < 0:
            self.last_error(self.handle, buf, len(buf))
            raise AssertionError(buf.value)
        progress = False
        capacity = 1
        deadline = time.monotonic() + 15
        while time.monotonic() < deadline:
            size = self.poll(self.handle, buf, capacity)
            if size == 0:
                time.sleep(0.005)
                continue
            if capacity == 1:
                assert size == -5, size
                capacity = len(buf)
                continue
            assert size == len(buf.value) and size > 0, size
            message = json.loads(buf.value)
            assert message["id"] == self.seq, message
            if message.get("event") == "progress":
                assert message["operation"] == command and message["phase"], message
                assert message["done"] >= 0 and message["total"] >= 0, message
                progress = True
                continue
            assert message["ok"] is not fail, message
            if fail:
                assert message["error"].strip(), message
                return message["error"]
            if command in ("install", "repair"):
                assert progress, command
            return message["data"]
        raise TimeoutError((command, version))


def exercise(request, home, asset):
    root = home / "data/nife"
    stable = root / STABLE
    compiler = stable / "bin/nifec"
    markers = stable / ".installed"
    libs = stable / "share/nife/lib"
    default = root / "bin/nifec"
    user_bin = home / ".local/bin/nifec"
    snapshot = request("snapshot")
    assert Path(snapshot["root"]) == root and not snapshot["installed"]
    releases = {r["id"]: r for r in request("refresh")["releases"]}
    assert releases[STABLE]["tag"] == f"v{STABLE}"
    assert releases["nightly"]["baseVersion"] == STABLE
    assert releases["nightly"]["commit"] == COMMIT
    catalog = request("catalog", STABLE)
    components = {item["id"]: item for item in catalog["components"]}
    assert not catalog["legacy"] and "lib-math" in components["lib-vector"]["requires"]
    request("set_default", STABLE, fail=True)
    request("install", STABLE, components=["compiler", "lib-vector"])
    assert {p.name for p in markers.iterdir()} == {"compiler", "lib-vector", "lib-math"}
    assert (libs / "Math.nife").is_file() and (libs / "Vector.nife").is_file()
    assert not (stable / "share/nife/examples/demo.nife").exists()
    assert os.access(compiler, os.X_OK)
    assert request("set_default", STABLE)["defaultVersion"] == STABLE
    assert default.is_symlink() and default.samefile(compiler) and user_bin.samefile(compiler)
    if os.geteuid() != 0:
        for command, blocked in [("uninstall", stable), ("install", default.parent),
                                 ("uninstall", user_bin.parent), ("install", user_bin.parent)]:
            mode = blocked.stat().st_mode
            blocked.chmod(0o555)
            try:
                error = request(command, STABLE, fail=True, components=["lib-math"])
                assert "Permission denied" in error, error
            finally:
                blocked.chmod(mode)
            assert (root / ".default").read_text().strip() == STABLE
            assert default.samefile(compiler) and user_bin.samefile(compiler)
            assert compiler.read_bytes() == STABLE.encode() and (markers / "lib-vector").exists()
    local = libs / "local.nife"
    local.write_bytes(b"custom")
    local_id = local.stat().st_ino
    empty = stable / "local/empty"
    empty.mkdir(parents=True)
    link = stable / "bin/link"
    link.symlink_to(home)
    request("repair", STABLE, fail=True)
    assert link.is_symlink() and default.samefile(compiler)
    link.unlink()
    manual = stable / "share/doc/nife/manual"
    manual.parent.mkdir(parents=True)
    manual.write_bytes(b"notes")
    request("install", STABLE, components=["docs"], fail=True)
    assert manual.read_bytes() == b"notes" and default.samefile(compiler)
    assert (markers / "lib-vector").exists() and not (markers / "docs").exists()
    compiler.write_bytes(b"damaged")
    (libs / "Math.nife").unlink()
    request("repair", STABLE)
    assert compiler.read_bytes() == (libs / "Math.nife").read_bytes() == STABLE.encode()
    assert local.read_bytes() == b"custom" and manual.read_bytes() == b"notes" and empty.is_dir()
    assert local.stat().st_ino == local_id

    original = asset.read_bytes()
    asset.write_bytes(original[:4] + bytes([original[4] ^ 1]) + original[5:])
    error = request("install", STABLE, components=["compiler", "docs"], fail=True)
    assert any(word in error.lower() for word in ("digest", "sha", "checksum")), error
    asset.write_bytes(original)
    assert compiler.read_bytes() == STABLE.encode() and default.samefile(compiler)
    assert (libs / "Vector.nife").exists() and (markers / "lib-vector").exists()
    assert not (markers / "docs").exists()
    for version in ("0.8.2", "0.8.3", "0.8.4", "0.8.5"):
        request("install", version, components=["compiler"], fail=True)
        assert not (root / version).exists() and not list(home.rglob("escaped"))
    request("install", STABLE, components=["compiler"])
    assert not (libs / "Vector.nife").exists() and not (markers / "lib-vector").exists()
    assert not (libs / "Math.nife").exists() and not (markers / "lib-math").exists()
    assert local.read_bytes() == b"custom" and manual.read_bytes() == b"notes" and empty.is_dir()

    assert not request("catalog", "nightly")["legacy"]
    snapshot = request("install", "nightly", components=["compiler", "lib-math"])
    assert {item["id"] for item in snapshot["installed"]} == {STABLE, "nightly"}
    assert compiler.read_bytes() == STABLE.encode()
    request("set_default", "nightly")
    assert (root / ".default").read_text().strip() == "nightly"
    assert default.read_bytes() == user_bin.read_bytes() == b"nightly"
    request("uninstall", STABLE)
    assert not stable.exists() and default.read_bytes() == b"nightly"
    snapshot = request("uninstall", "nightly")
    assert not snapshot["defaultVersion"] and not snapshot["installed"]
    assert not (root / "nightly").exists() and not default.is_symlink()
    legacy = request("catalog", LEGACY)
    assert legacy["legacy"] and "libraries" in {item["id"] for item in legacy["components"]}
    request("install", LEGACY, components=["compiler", "libraries"])
    assert (root / LEGACY / "share/nife/lib/Math.nife").is_file()
    request("uninstall", LEGACY)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--lib", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        home, web = Path(tmp) / "home", Path(tmp) / "web"
        home.mkdir()
        handler = partial(SimpleHTTPRequestHandler, directory=str(web))
        with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
            base = f"http://127.0.0.1:{server.server_port}"
            asset = fixtures(web, base)
            os.environ.pop("NIFE_INSTALL_ROOT", None)
            os.environ.update(HOME=str(home), XDG_DATA_HOME=str(home / "data"),
                              NIFE_MANAGER_API_BASE=base, NIFE_MANAGER_RAW_BASE=base,
                              NIFE_MANAGER_NO_DESKTOP="1", no_proxy="127.0.0.1")
            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            try:
                manager = Manager(args.lib)
                try:
                    exercise(manager.request, home, asset)
                finally:
                    manager.destroy(manager.handle)
            finally:
                server.shutdown()
                thread.join()
    print("Linux installation manager tests passed")


if __name__ == "__main__":
    main()
