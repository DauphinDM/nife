import argparse
import json
import os
from pathlib import Path
import select
import signal
import statistics
import subprocess
import tempfile
import time


ROOT = Path(__file__).resolve().parent


def memory(pid):
    rows = subprocess.check_output(["ps", "-eo", "pid=,ppid=,rss="], text=True)
    entries = [tuple(map(int, row.split())) for row in rows.splitlines()]
    tree = {pid}
    while children := {p for p, parent, _ in entries if parent in tree} - tree:
        tree.update(children)
    return sum(rss for p, _, rss in entries if p in tree), len(tree)


def marker(proc):
    if not select.select([proc.stdout], [], [], 20)[0]:
        raise TimeoutError(proc.args)
    line = proc.stdout.readline().decode().strip()
    if not line.startswith("bench:"):
        raise RuntimeError((proc.args, line, proc.poll()))
    return line[6:]


def sample(command, work, env):
    start = time.perf_counter()
    proc = subprocess.Popen(command, cwd=work, env=env, stdout=subprocess.PIPE,
                            start_new_session=True, bufsize=0)
    try:
        if marker(proc) != "ready":
            raise RuntimeError("Missing ready marker")
        ready = (time.perf_counter() - start) * 1000
        time.sleep(1)
        rss, processes = memory(proc.pid)
        return dict(startup_ms=round(ready, 2), rss_kib=rss, processes=processes,
                    echo_us=float(marker(proc)))
    finally:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        proc.wait()


def run(args, work):
    b = args.build.resolve()
    subprocess.run([b / "nifeweb-pack", "pack", ROOT, "-o", work / "app.nwap"], check=True,
                   stdout=subprocess.DEVNULL)
    subprocess.run([b / "nifec", "--target", "linux-x64", "--lib-dir", ROOT.parents[1] / "lib",
                    "--native-dir", b / "share/nife/native/linux-x64", "-o", work / "echo",
                    ROOT / "app.nife"], check=True)
    apps = {"WebFrame": [work / "echo"]}
    if args.electron:
        apps["Electron"] = [args.electron.resolve(), "--ozone-platform=x11", ROOT / "main.js"]
    if args.tauri:
        apps["Tauri"] = [args.tauri.resolve()]
    results = {}
    for name, command in apps.items():
        home = work / name
        home.mkdir(mode=0o700)
        env = dict(os.environ, HOME=str(home), XDG_RUNTIME_DIR=str(home),
                   XDG_CONFIG_HOME=str(home / "config"), XDG_CACHE_HOME=str(home / "cache"),
                   XDG_DATA_HOME=str(home / "data"), GDK_BACKEND="x11", LIBGL_ALWAYS_SOFTWARE="1")
        env.pop("WAYLAND_DISPLAY", None)
        rows = [sample(command, work, env) for _ in range(6)]
        results[name] = dict(executable_bytes=command[0].stat().st_size, warmup=rows[0],
                             runs=rows[1:], median={k: statistics.median(r[k] for r in rows[1:])
                                                    for k in rows[0]})
    results["webframe_extra_bytes"] = {p: (work / p).stat().st_size
                                       for p in ("app.nwap", "libnifeweb.so")}
    print(json.dumps(results, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("build", type=Path)
    parser.add_argument("--electron", type=Path)
    parser.add_argument("--tauri", type=Path)
    with tempfile.TemporaryDirectory() as directory:
        run(parser.parse_args(), Path(directory))
