import argparse
import contextlib
import ctypes
import graphlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import wave
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
LIB = ROOT / "lib"
TESTS = ROOT / "tests" / "libraries"
EXAMPLES = ROOT / "examples"
GROUPS = ("core", "math", "geometry", "text", "binary", "collections", "formats", "media", "arena", "containers")


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def run(cmd, cwd, env, status=0):
    result = subprocess.run(cmd, cwd=cwd, env=env, input=b"", capture_output=True, timeout=60)
    check(result.returncode == status, f"{cmd}: expected exit {status}, got {result.returncode}: "
          f"{result.stdout[:300]!r} {result.stderr[:1000]!r}")
    return result.stdout


def imports(source):
    return set(re.findall(r"^\s*using\s+(\w+)\s*;", source, re.MULTILINE)) - {"std"}


def check_catalog():
    catalog = json.loads((LIB / "catalog.json").read_text(encoding="utf-8"))
    check(isinstance(catalog, list) and catalog, "catalog must be a nonempty array")
    graph = {}
    ids = set()
    groups = {}
    for entry in catalog:
        check(isinstance(entry, dict), f"invalid catalog entry: {entry!r}")
        name = entry.get("name")
        check(isinstance(name, str) and re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name) and name != "std",
              f"invalid library name: {name!r}")
        component = "lib-" + name.lower()
        check(component not in ids, f"duplicate component: {component}")
        ids.add(component)
        for field in ("group", "description"):
            value = entry.get(field)
            check(isinstance(value, str) and value.strip(), f"{name}: missing {field}")
        groups.setdefault(entry["group"], []).append(name)
        requires = entry.get("requires")
        check(isinstance(requires, list) and all(isinstance(dep, str) for dep in requires),
              f"{name}: invalid requires: {requires!r}")
        graph[name] = set(requires)
        check(len(graph[name]) == len(requires), f"{name}: duplicate dependency")

    check(len(catalog) == 48, f"expected 48 catalog modules, got {len(catalog)}")
    check(len(groups) == 10, f"expected 10 catalog groups, got {sorted(groups)}")
    check(max(len(names) for names in groups.values()) <= 6,
          f"catalog group exceeds 6 modules: {groups}")
    check(len(groups.get("Graphics", [])) == 6,
          f"expected 6 Graphics modules, got {groups.get('Graphics', [])}")
    files = {path.stem for path in LIB.glob("*.nife")}
    check(files == graph.keys(), f"catalog/source mismatch: {sorted(files ^ graph.keys())}")
    for name, requires in graph.items():
        source = (LIB / f"{name}.nife").read_text(encoding="utf-8")
        check(re.search(rf"^\s*namespace\s+{name}\s*;", source, re.MULTILINE),
              f"{name}.nife: namespace mismatch")
        check(requires <= files, f"{name}: unknown dependencies: {sorted(requires - files)}")
        used = imports(source)
        check(requires == used, f"{name}: requires {sorted(requires)}, imports {sorted(used)}")
    graphlib.TopologicalSorter(graph).prepare()
    return sorted(files)


def check_groups(names):
    covered = set()
    for group in GROUPS:
        source = (TESTS / f"{group}.nife").read_text(encoding="utf-8")
        used = imports(source)
        check(used, f"{group}: no library imports")
        for name in used:
            check(name in names, f"{group}: unknown library {name}")
            check(re.search(rf"\b{name}\.\w+(?:::<[^()]+>)?\s*\(", source), f"{group}: no qualified call to {name}")
        covered.update(used)
    missing = set(names) - covered - {"Graphics", "Window", "OpenGL", "Vulkan", "WebFrame", "Neat"}
    check(not missing, f"libraries without group tests: {sorted(missing)}")


def check_examples(compiler, cwd, env, runner, suffix):
    for name in ("codec", "stats", "terrain", "tone", "generics"):
        run([*compiler, "-o", name + suffix, EXAMPLES / f"{name}.nife"], cwd, env)
    if runner is None:
        return

    def app(name, *args, status=0):
        return run([*runner, cwd / (name + suffix), *args], cwd, env, status)

    encoded = app("codec", "base64", "Nife")
    check(encoded == b"TmlmZQ==\n", f"codec: unexpected Base64 {encoded!r}")
    check(app("codec", "unbase64", encoded.decode().strip()) == b"Nife", "codec: roundtrip failed")
    check(app("codec", "unhex", "00ff0a") == b"\x00\xff\n", "codec: raw bytes mismatch")
    check(not app("codec", "unhex", "zz", status=2), "codec: output on invalid hex")
    stats = app("stats", "2147483647", "-2147483648")
    check(stats == b"count=2 min=-2147483648 median=-0.5 max=2147483647\n", f"stats: {stats!r}")

    generics = app("generics")
    check(generics == b"generics: ok\n", f"generics: {generics!r}")

    app("terrain", "terrain.ppm")
    image = (cwd / "terrain.ppm").read_bytes()
    header = b"P6\n320 180\n255\n"
    pixels = image[len(header):]
    check(image.startswith(header) and len(pixels) == 320 * 180 * 3, "terrain: invalid PPM")
    check(len(set(pixels[::3])) > 16, "terrain: too little color variation")

    app("tone", "tone.wav")
    with wave.open(str(cwd / "tone.wav"), "rb") as audio:
        check(audio.getparams()[:4] == (1, 2, 44100, 66150), f"tone: {audio.getparams()}")
        pcm = audio.readframes(66150)
        check(len(pcm) == 66150 * 2 and any(pcm), "tone: truncated or silent audio")


def suite(nifec, names, target, cwd, env, runner):
    compiler = [nifec, "--target", target]
    windows = target == "windows-x64"
    suffix = ".exe" if windows else ""
    for name in names:
        run([*compiler, "--lib", name, "-o", "empty" + suffix, "../empty.nife"], cwd, env)

    shared = cwd / ("smoke.dll" if windows else "smoke.so")
    run([*compiler, "--shared", "-o", shared, "../smoke.nife"], cwd, env)
    if not windows and runner is not None:
        width = ctypes.CDLL(str(shared)).CanvasWidth()
        check(width == 7, f"CanvasWidth returned {width}, expected 7")

    programs = [TESTS / f"{group}.nife" for group in GROUPS]
    programs.append(cwd.parent / "to_buffer.nife")
    for source in programs:
        output = cwd / (source.stem + suffix)
        run([*compiler, "-o", output, source], cwd, env)
        if runner is not None:
            run([*runner, output], cwd, env)
    check_examples(compiler, cwd, env, runner, suffix)
    if runner is None:
        print(f"{target}: compile checks passed, execution skipped")
    else:
        print(f"{target}: {len(names)} libraries, {len(GROUPS)} groups, Str.ToBuffer and examples passed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nifec", type=Path, default=Path("build") / "nifec")
    windows = parser.add_mutually_exclusive_group()
    windows.add_argument("--require-windows", action="store_true")
    windows.add_argument("--no-windows", action="store_true", help="only compile and test linux-x64")
    args = parser.parse_args()
    nifec = args.nifec.absolute()
    if not nifec.is_file():
        parser.error(f"nifec not found: {nifec}")
    host = platform.system()
    wine = None if host == "Windows" or args.no_windows else shutil.which("wine")
    if args.require_windows and host != "Windows" and not wine:
        parser.error("windows runtime required but neither Windows host nor wine is available")
    runners = {"linux-x64": [] if host == "Linux" else None}
    if not args.no_windows:
        runners["windows-x64"] = [wine] if wine else ([] if host == "Windows" else None)

    names = check_catalog()
    check_groups(names)
    with tempfile.TemporaryDirectory(prefix="nife-libs-") as tmp:
        root = Path(tmp).resolve()
        env = os.environ.copy()
        if wine:
            for key in ("DISPLAY", "XAUTHORITY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
                env.pop(key, None)
            env.update(WINEDEBUG="-all", WINEDLLOVERRIDES="mscoree,mshtml=", WINEPREFIX=str(root / "wineprefix"))
        listed = run([nifec, "--list-libs"], root, env).decode("utf-8").splitlines()
        check(listed == names, f"--list-libs: expected {names}, got {listed}")
        (root / "empty.nife").write_text("namespace Standalone;\npublic void Main() {}\n", encoding="utf-8")
        (root / "to_buffer.nife").write_text(
            "using std;\npublic i32 Main() {\n"
            '    str text = "' + "abcd" * 16384 + '!";\n'
            "    mut buffer data = Str.ToBuffer(text);\n"
            "    if (Buffer.Length(in data) != 65537) { return 1; }\n"
            "    if (data[0] != 97 || data[65535] != 100 || data[65536] != 33) { return 2; }\n"
            "    data[0] = 0;\n"
            "    return text[0] == 97 ? 0 : 3;\n"
            "}\n", encoding="utf-8")
        (root / "smoke.nife").write_text(
            "namespace Smoke;\nusing std;\nusing Graphics;\n"
            "export i32 CanvasWidth() {\n"
            "    buffer canvas = Graphics.Create(7, 2);\n"
            "    return Graphics.Width(in canvas);\n"
            "}\n", encoding="utf-8")
        try:
            for target, runner in runners.items():
                cwd = root / target
                cwd.mkdir()
                suite(nifec, names, target, cwd, env, runner)
        finally:
            if wine and (root / "wineprefix").exists() and (server := shutil.which("wineserver")):
                with contextlib.suppress(OSError, subprocess.TimeoutExpired):
                    subprocess.run([server, "-k"], env=env, capture_output=True, timeout=30)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (AssertionError, OSError, ValueError, wave.Error, EOFError, subprocess.TimeoutExpired) as exc:
        sys.exit(f"FAIL: {exc}")
