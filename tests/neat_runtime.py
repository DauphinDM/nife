#!/usr/bin/env python3
"""Real native Neat runtime smoke test (GTK 3 + optional WebKitGTK embeds)."""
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
    helper = build_dir / "share" / "nife" / "native" / "linux-x64" / "libneatui.so"
    if not helper.is_file():
        raise SkipCheck(f"staged Linux Neat helper is missing: {helper}")
    try:
        needed = subprocess.run(["readelf", "-d", str(helper)], capture_output=True, text=True).stdout
    except OSError:
        needed = ""
    if "libgtk-3.so.0" not in needed:
        raise SkipCheck("staged libneatui.so is not a GTK 3 backend")
    if "libwebkit2gtk-4.1.so.0" not in needed:
        raise SkipCheck("staged libneatui.so was built without optional WebKitGTK embeds")
    try:
        ctypes.CDLL(str(helper))
    except OSError as exc:
        raise SkipCheck(f"GTK 3 runtime unavailable: {exc}") from exc
    return helper


def app_source(port: int) -> str:
    ready = '"neat":"ready"'
    loaded_one = '"event":"loaded","id":"one"'
    loaded_two = '"event":"loaded","id":"two"'
    three = "/three"
    commands = [
        json.dumps({"neat": "update", "id": "title", "text": "Updated"}),
        json.dumps({"neat": "value", "id": "name", "value": "Ada"}),
        json.dumps({"neat": "value", "id": "enabled", "checked": False}),
        json.dumps({"neat": "class", "id": "card", "add": ["highlight"]}),
        json.dumps({"neat": "visible", "id": "name", "visible": False}),
        json.dumps({"neat": "navigate", "id": "two", "src": f"http://127.0.0.1:{port}/three"}, separators=(",", ":")),
    ]

    def nife(value: str) -> str:
        return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'

    command_sends = "\n".join(
        f"            if (Neat.Send(host, {nife(command)}) != 0) {{ Neat.Close(host); return 6; }}"
        for command in commands
    )
    return f'''using std;
using Neat;

public i32 Main() {{
    str markup = Args.Get(0);
    str css = Args.Get(1);
    u64 host = Neat.Open("Neat Runtime Probe", 900, 680, markup, css);
    if (host == 0) {{ return 4; }}
    if (Neat.Load(host, "index.html") != 0) {{ Neat.Close(host); return 2; }}
    mut buffer message = Buffer.New(Neat.MessageMaxSize() + 1);
    mut buffer event = Buffer.New(Neat.EventMaxSize());
    mut i32 ready = 0;
    mut i32 loadedOne = 0;
    mut i32 loadedTwo = 0;
    mut i32 loadedThree = 0;
    mut i32 sentCommands = 0;
    mut i32 loops = 0;
    while (loops < 160) {{
        i32 waited = Neat.Wait(host, 100);
        if (waited < 0) {{ Neat.Close(host); return 5; }}
        while (Neat.Poll(host, ref event, Neat.EventMaxSize()) > 0) {{
            if (Neat.EventKind(in event) == Neat.EventHostError()) {{ Neat.Close(host); return 7; }}
        }}
        while (Neat.PollMessage(host, ref message, Neat.MessageMaxSize() + 1) > 0) {{
            if (Buffer.Find(in message, {nife(ready)}, 0) >= 0) {{ ready = 1; }}
            if (Buffer.Find(in message, {nife(loaded_one)}, 0) >= 0) {{ loadedOne = 1; }}
            if (Buffer.Find(in message, {nife(loaded_two)}, 0) >= 0) {{
                if (Buffer.Find(in message, {nife(three)}, 0) >= 0) {{ loadedThree = 1; }}
                else {{ loadedTwo = 1; }}
            }}
        }}
        if (ready == 1 && loadedOne == 1 && loadedTwo == 1 && sentCommands == 0) {{
{command_sends}
            sentCommands = 1;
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
        Console.Write(" sent="); Console.WriteLine(sentCommands);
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
        if env.get("DISPLAY"):
            for name in ("WAYLAND_DISPLAY", "WAYLAND_SOCKET", "MOZ_ENABLE_WAYLAND"):
                env.pop(name, None)
            env["GDK_BACKEND"] = "x11"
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
                f'''<ui title="Neat Runtime Probe" width="900" height="680" theme="dark">
  <row class="shell">
    <panel id="card" class="sidebar">
      <badge>Native runtime</badge>
      <heading id="title" level="2">Neat Runtime</heading>
      <text muted="true">GTK 3 controls with optional embedded views.</text>
      <input id="name" name="name" placeholder="Name" value="Nife" />
      <input id="secret" name="secret" type="password" value="hidden" />
      <checkbox id="enabled" name="enabled" checked="true">Enabled</checkbox>
      <slider name="level" min="0" max="10" value="4" />
      <progress value="3" max="10" />
      <button id="go" action="run" kind="primary">Run</button>
    </panel>
    <col class="content">
      <row class="frames">
        <webframe id="one" src="http://127.0.0.1:{port}/one" title="One" toolbar="true" />
        <webview id="two" src="http://127.0.0.1:{port}/two" title="Two" />
      </row>
    </col>
  </row>
</ui>
''',
                encoding="utf-8",
            )
            css = work / "app.ui.css"
            css.write_text(
                ":root { --panel-accent: #2f6feb; --panel-pad: 16px; }\n"
                ".shell { flex: 1; min-height: 0; gap: var(--panel-pad); }\n"
                ".sidebar { border-color: var(--panel-accent); }\n"
                ".sidebar { flex: 0 0 280px; }\n"
                ".content { flex: 1; min-height: 0; }\n"
                ".frames { flex: 1; min-height: 0; }\n"
                ".frames .neat-webview { flex: 1; min-height: 300px; }\n"
                "button { min-width: 120px; }\n",
                encoding="utf-8",
            )
            source = work / "main.nife"
            source.write_text(app_source(port), encoding="utf-8")
            executable = work / "probe"
            run([str(args.nifec), "--target", "linux-x64", "--lib-dir", str(ROOT / "lib"),
                 "--native-dir", str(helper.parent), "-o", str(executable), str(source)], timeout=120)
            proc = subprocess.run(display_prefix + [str(executable), str(xml), str(css)], cwd=str(work), env=env,
                                  capture_output=True, text=True, timeout=60)
            if proc.returncode != 0 or "neat-runtime: ok" not in proc.stdout:
                raise AssertionError(
                    f"Neat runtime probe failed: rc={proc.returncode}\nstdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
                )
            time.sleep(0.2)
            hits = Handler.hits
            for path in ("/one", "/two", "/three"):
                if path not in hits:
                    raise AssertionError(f"embedded view did not request {path}: hits={hits}")
            print(f"neat_runtime: PASS (native GTK UI, host commands, embedded WebKit views; hits={hits})")
    finally:
        server.shutdown()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (AssertionError, OSError, subprocess.TimeoutExpired) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
