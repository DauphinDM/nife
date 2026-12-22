"""Verify that the packaged manager loads the shared UI and requests its catalog."""

import ctypes
import os
from functools import partial
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer

from windows_manager import TITLE, fixtures, lifecycle, run_checked


def smoke(manager, root):
    site = root / "site"
    catalog = threading.Event()
    downloads = []

    class Handler(SimpleHTTPRequestHandler):
        def __init__(self, *args):
            super().__init__(*args, directory=str(site))

        def do_GET(self):
            path = self.path.partition("?")[0]
            if path.endswith(".zip"):
                downloads.append(path)
            super().do_GET()
            if path.endswith("/lib/catalog.json"):
                catalog.set()

    with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        base = f"http://127.0.0.1:{server.server_port}"
        fixtures(site, base)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        env = dict(os.environ, NIFE_MANAGER_API_BASE=base, NIFE_MANAGER_RAW_BASE=base)
        proc = subprocess.Popen([manager], cwd=site, env=env)
        try:
            if not catalog.wait(60):
                raise RuntimeError(f"No catalog request from WebView2; launcher status {proc.poll()}")
            user = ctypes.windll.user32
            user.FindWindowW.restype = ctypes.c_void_p
            window = user.FindWindowW("Nife.WebFrame.2", TITLE)
            if not window or not user.PostMessageW(ctypes.c_void_p(window), 0x0010, 0, 0):
                raise RuntimeError("Cannot close manager WebFrame window")
            if proc.wait(timeout=20) != 0 or downloads:
                raise RuntimeError(f"Launcher status {proc.returncode}, unexpected downloads {downloads}")
            cli = partial(run_checked, manager, env=env, cwd=root)
            lifecycle(cli, root, root / "Nife Test")
        finally:
            if proc.poll() is None:
                subprocess.run(["taskkill", "/T", "/F", "/PID", str(proc.pid)], check=False, timeout=20)
            server.shutdown()


if __name__ == "__main__":
    if os.name != "nt" or os.environ.get("GITHUB_ACTIONS") != "true":
        raise SystemExit("Run in an isolated Windows Actions runner")
    with tempfile.TemporaryDirectory() as root:
        smoke(Path(sys.argv[1]).resolve(strict=True), Path(root))
