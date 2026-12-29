"""Exercise the actual WebView2 runtime on a native Windows desktop."""

import ctypes as c
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time


def smoke(build, root):
    web = root / "web"
    web.mkdir()
    (root / "webframe.json").write_text(json.dumps({
        "name": "WebFrame smoke", "entry": "index.html", "width": 640, "height": 480
    }), encoding="utf-8")
    (web / "index.html").write_text(
        '<!doctype html><meta charset="utf-8"><script>window.inlineRan=true</script>'
        '<script src="test.js"></script>', encoding="utf-8")
    (web / "test.js").write_text("""
        window.nife.onmessage = text => window.nife.send("echo:" + text);
        window.addEventListener("load", async () => {
            if (window.inlineRan) return window.nife.send("inline script ran");
            const win = window.nife.window;
            if (!win || typeof win.minimize !== "function" ||
                typeof win.maximize !== "function" ||
                typeof win.toggleMaximize !== "function" ||
                typeof win.restore !== "function" ||
                typeof win.close !== "function" ||
                typeof win.drag !== "function" ||
                typeof win.resize !== "function")
                return window.nife.send("window-api-missing");
            win.resize(-1);
            win.resize(9);
            window.nife.send("__nife_window:unknown");
            window.nife.send("__nife_window:resize:9");
            try {
                await fetch("https://example.invalid/");
                window.nife.send("remote fetch succeeded");
            } catch {
                window.nife.send("ready");
            }
        });
    """, encoding="utf-8")
    pack = root / "test.nwap"
    subprocess.run([build / "nifeweb-pack.exe", "pack", root, "-o", pack], check=True)
    dll = c.CDLL(str(build / "nifeweb.dll"))
    handle, integer, string = c.c_uint64, c.c_int32, c.c_char_p

    def bind(name, result, *args):
        fn = getattr(dll, "nifeweb_" + name)
        fn.argtypes, fn.restype = args, result
        return fn

    create = bind("host_create", handle, string, integer, integer, string)
    load = bind("host_load", integer, handle, string)
    wait = bind("host_wait", integer, handle, integer)
    event = bind("poll_event", integer, handle, c.c_void_p, integer)
    poll = bind("host_poll_message", integer, handle, c.c_void_p, integer)
    send = bind("host_send_buffer", integer, handle, string, integer)
    error = bind("last_error", integer, handle, c.c_void_p, integer)
    destroy = bind("host_destroy", None, handle)
    set_decorations = bind("window_set_decorations", integer, handle, integer)
    set_title = bind("window_set_title", integer, handle, string)
    minimize = bind("window_minimize", integer, handle)
    toggle_maximize = bind("window_toggle_maximize", integer, handle)
    begin_move = bind("window_begin_move", integer, handle)
    request_close = bind("window_request_close", integer, handle)
    begin_resize = bind("window_begin_resize", integer, handle, integer)
    assert bind("abi_version", integer)() == 3
    for result in (
        set_decorations(0, 0), set_decorations(12345, 1), set_decorations(0, 2),
        set_title(0, b"x"), set_title(12345, None), set_title(12345, b"x"),
        minimize(0), minimize(12345), toggle_maximize(0), toggle_maximize(12345),
        begin_move(0), begin_move(12345), request_close(0), request_close(12345),
        begin_resize(0, 0), begin_resize(12345, -1), begin_resize(12345, 8),
    ):
        assert result == -1, result
    buf = c.create_string_buffer(65537)
    host = create(b"WebFrame smoke", 640, 480, str(pack).encode())
    if not host:
        error(0, buf, len(buf))
        raise RuntimeError(buf.value)
    try:
        assert set_title(host, b"WebFrame smoke") == 0
        for path in (b"../index.html", b"https://example.invalid/", b"missing.html"):
            assert load(host, path) < 0, path
        assert load(host, b"index.html") == 0
        loaded = ready = sent = False
        message = 'Nife "✓"\\\n'.encode()
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            assert wait(host, 50) >= 0
            n = event(host, buf, len(buf))
            assert n >= 0
            if n:
                kind = int.from_bytes(buf.raw[4:6], "little")
                assert kind in (1, 2), buf.raw[:n]
                loaded |= kind == 2
            n = poll(host, buf, 1)
            assert n in (0, -5), n
            if n:
                n = poll(host, buf, len(buf))
                assert n > 0
                if sent:
                    assert buf.value == b"echo:" + message, buf.value
                    return
                assert buf.value == b"ready", buf.value
                ready = True
            if ready and loaded and not sent:
                assert send(host, message, len(message)) == 0
                sent = True
        raise TimeoutError((loaded, ready, sent))
    finally:
        destroy(host)
        destroy(host)


if __name__ == "__main__":
    if os.name != "nt" or not __debug__:
        raise SystemExit("Run with native Windows Python and assertions enabled")
    with tempfile.TemporaryDirectory() as tmp:
        smoke(Path(sys.argv[1]).resolve(), Path(tmp))
