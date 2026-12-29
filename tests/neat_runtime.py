#!/usr/bin/env python3
"""Real WebKitGTK/WebFrame smoke test for Neat embedded webpage frames."""
import argparse
import ctypes
import http.server
import json
import os
import shutil
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NEAT = ROOT / "tools" / "neat" / "neat.py"
sys.path.insert(0, str(Path(__file__).resolve().parent))


class SkipCheck(Exception):
    pass


class Handler(http.server.BaseHTTPRequestHandler):
    hits: list[str] = []

    def do_GET(self):
        self.__class__.hits.append(self.path)
        body = (
            "<!doctype html><html><head><title>Remote</title></head>"
            f"<body><h1>Remote {self.path}</h1></body></html>\n"
        ).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, _format, *args):
        pass


def run(cmd, cwd=None, env=None, timeout=60):
    proc = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, text=True, timeout=timeout)
    if proc.returncode != 0:
        raise AssertionError(f"{cmd} failed with {proc.returncode}\nstdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
    return proc


def helper_for(build_dir: Path) -> Path:
    helper = build_dir / "share" / "nife" / "native" / "linux-x64" / "libnifeweb.so"
    if not helper.is_file():
        raise SkipCheck(f"staged Linux helper is missing: {helper}")
    try:
        needed = subprocess.run(["readelf", "-d", str(helper)], capture_output=True, text=True).stdout
    except OSError:
        needed = ""
    if "libwebkit2gtk-4.1.so.0" not in needed or "libgtk-3.so.0" not in needed:
        raise SkipCheck("staged libnifeweb.so is not a WebKitGTK/GTK backend")
    try:
        ctypes.CDLL(str(helper))
    except OSError as exc:
        raise SkipCheck(f"WebKitGTK/GTK runtime unavailable: {exc}") from exc
    return helper


def app_source(port: int) -> str:
    ready = '"neat":"ready"'
    loaded = '"event":"loaded"'
    id_one = '"id":"one"'
    id_two = '"id":"two"'
    three = "/three"
    navigate = json.dumps({"neat": "navigate", "id": "two", "src": f"http://127.0.0.1:{port}/three"}, separators=(",", ":"))
    def nife(value: str) -> str:
        return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'
    return f'''using std;
using Neat;

public i32 Main() {{
    u64 host = Neat.Open("Neat Runtime Probe", 800, 600, "app.ui.xml", "app.ui.css");
    if (host == 0) {{ return 4; }}
    if (Neat.Load(host, "index.html") != 0) {{ Neat.Close(host); return 2; }}
    mut buffer message = Buffer.New(Neat.MessageMaxSize() + 1);
    mut buffer event = Buffer.New(Neat.EventMaxSize());
    mut i32 ready = 0;
    mut i32 loadedOne = 0;
    mut i32 loadedTwo = 0;
    mut i32 loadedThree = 0;
    mut i32 sentNavigate = 0;
    mut i32 loops = 0;
    while (loops < 80) {{
        i32 waited = Neat.Wait(host, 100);
        if (waited < 0) {{ Neat.Close(host); return 5; }}
        while (Neat.Poll(host, ref event, Neat.EventMaxSize()) > 0) {{}}
        while (Neat.PollMessage(host, ref message, Neat.MessageMaxSize() + 1) > 0) {{
            if (Buffer.Find(in message, {nife(ready)}, 0) >= 0) {{ ready = 1; }}
            if (Buffer.Find(in message, {nife(loaded)}, 0) >= 0) {{
                if (Buffer.Find(in message, {nife(id_one)}, 0) >= 0) {{ loadedOne = 1; }}
                if (Buffer.Find(in message, {nife(id_two)}, 0) >= 0) {{
                    if (Buffer.Find(in message, {nife(three)}, 0) >= 0) {{ loadedThree = 1; }}
                    else {{ loadedTwo = 1; }}
                }}
            }}
        }}
        if (ready == 1 && loadedOne == 1 && loadedTwo == 1 && sentNavigate == 0) {{
            if (Neat.Send(host, {nife(navigate)}) == 0) {{ sentNavigate = 1; }}
        }}
        if (ready == 1 && loadedOne == 1 && loadedTwo == 1 && loadedThree == 1) {{ break; }}
        loops += 1;
    }}
    Neat.Close(host);
    if (ready != 1 || loadedOne != 1 || loadedTwo != 1 || loadedThree != 1) {{
        Console.Write("neat-runtime: timeout ready="); Console.Write(ready);
        Console.Write(" one="); Console.Write(loadedOne);
        Console.Write(" two="); Console.Write(loadedTwo);
        Console.Write(" three="); Console.Write(loadedThree);
        Console.Write(" sent="); Console.WriteLine(sentNavigate);
        return 1;
    }}
    Console.WriteLine("neat-runtime: ok");
    return 0;
}}
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nifec", type=Path, default=ROOT / "build" / "nifec")
    parser.add_argument("--nifeweb-pack", type=Path, default=ROOT / "build" / "nifeweb-pack")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--allow-display", action="store_true", help="use the current DISPLAY instead of xvfb-run")
    args = parser.parse_args()
    if sys.platform != "linux":
        print("neat_runtime: skip (Linux runtime check)")
        return 77
    try:
        helper = helper_for(args.build_dir)
    except SkipCheck as exc:
        print(f"neat_runtime: skip ({exc})")
        return 77
    display_prefix: list[str]
    env = os.environ.copy()
    if args.allow_display:
        if not (env.get("DISPLAY") or env.get("WAYLAND_DISPLAY")):
            print("neat_runtime: skip (no DISPLAY)")
            return 77
        display_prefix = []
    else:
        xvfb_run = shutil.which("xvfb-run")
        if not xvfb_run:
            print("neat_runtime: skip (xvfb-run unavailable; pass --allow-display for a local smoke run)")
            return 77
        display_prefix = [xvfb_run, "-a"]
        for name in ("WAYLAND_DISPLAY", "WAYLAND_SOCKET", "MOZ_ENABLE_WAYLAND"):
            env.pop(name, None)
        env["GDK_BACKEND"] = "x11"
    Handler.hits = []
    server = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True)
    thread.start()
    try:
        with tempfile.TemporaryDirectory(prefix="nife-neat-runtime-") as tmp:
            work = Path(tmp)
            xml = work / "app.ui.xml"
            xml.write_text(
                f'''<ui title="Neat Runtime Probe" width="800" height="600">
  <col>
    <heading level="1">Neat Runtime</heading>
    <row>
      <webframe id="one" src="http://127.0.0.1:{port}/one" title="One" toolbar="true" />
      <webview id="two" src="http://127.0.0.1:{port}/two" title="Two" />
    </row>
  </col>
</ui>
''',
                encoding="utf-8",
            )
            css = work / "app.ui.css"
            css.write_text(".app { gap: 12px; }\n", encoding="utf-8")
            project = work / "ui"
            pack = work / "app.ui.nwap"
            run([sys.executable, str(NEAT), "build", str(xml), "--css", str(css), "-o", str(project),
                 "--pack", str(pack), "--packer", str(args.nifeweb_pack)])
            source = work / "main.nife"
            source.write_text(app_source(port), encoding="utf-8")
            executable = work / "probe"
            run([str(args.nifec), "--target", "linux-x64", "--lib-dir", str(ROOT / "lib"),
                 "--native-dir", str(helper.parent), "-o", str(executable), str(source)], timeout=120)
            proc = subprocess.run(display_prefix + [str(executable)], cwd=str(work), env=env,
                                  capture_output=True, text=True, timeout=60)
            if proc.returncode != 0 or "neat-runtime: ok" not in proc.stdout:
                raise AssertionError(
                    f"Neat runtime probe failed: rc={proc.returncode}\nstdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
                )
            time.sleep(0.2)
            hits = Handler.hits
            for path in ("/one", "/two", "/three"):
                if path not in hits:
                    raise AssertionError(f"embedded frame did not request {path}: hits={hits}")
            print(f"neat_runtime: PASS (embedded WebFrame iframes loaded and navigated; hits={hits})")
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (AssertionError, OSError, subprocess.TimeoutExpired) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
