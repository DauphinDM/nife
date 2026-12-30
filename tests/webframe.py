#!/usr/bin/env python3
"""Nife.WebFrame oracles: pack tool, ABI/staging, Linux runtime bridge, bench."""

from __future__ import annotations

import argparse
import base64
import contextlib
import ctypes
import hashlib
import http.server
import json
import os
from pathlib import Path
import platform
import re
import secrets
import shutil
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib


ROOT = Path(__file__).resolve().parents[1]
LIB_DIR = ROOT / "lib"
BASE_VERSION = (ROOT / "VERSION").read_text(encoding="utf-8").strip()


def resolve_expected_version(explicit: str | None) -> str:
    if explicit is not None and explicit.strip():
        return explicit.strip()
    return os.environ.get("NIFE_BUILD_VERSION", "").strip() or BASE_VERSION


VERSION = resolve_expected_version(None)
EXPORTS = (
    "nifeweb_abi_version",
    "nifeweb_host_create",
    "nifeweb_host_load",
    "nifeweb_host_wait",
    "nifeweb_poll_event",
    "nifeweb_host_poll_message",
    "nifeweb_host_send_buffer",
    "nifeweb_last_error",
    "nifeweb_metrics",
    "nifeweb_host_destroy",
    "nifeweb_window_set_decorations",
    "nifeweb_window_set_title",
    "nifeweb_window_minimize",
    "nifeweb_window_toggle_maximize",
    "nifeweb_window_begin_move",
    "nifeweb_window_request_close",
    "nifeweb_window_begin_resize",
)
EXTRACTED_TOOLS = Path("/tmp/opencode/tgr-verify/x/usr/bin")
EXTRACTED_LIBS = Path("/tmp/opencode/tgr-verify/x/usr/lib")
MIME_IDS = {
    "app.css": 2,
    "app.js": 3,
    "index.html": 1,
}
MIME_TYPES = {
    1: "text/html; charset=utf-8",
    2: "text/css; charset=utf-8",
    3: "text/javascript; charset=utf-8",
}
_LOG_TO_STDERR = False


class SkipCheck(Exception):
    """Environment prerequisite is missing; runtime CTest exits 77."""


def log(message: str) -> None:
    print(message, file=sys.stderr if _LOG_TO_STDERR else sys.stdout, flush=True)


def check(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def sanitized_env() -> dict[str, str]:
    env = os.environ.copy()
    for key in ("DISPLAY", "XAUTHORITY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
        env.pop(key, None)
    return env


def run_cmd(cmd, cwd, env=None, timeout=120, check_status=True, input_data=None):
    argv = [str(item) for item in cmd]
    result = subprocess.run(
        argv, cwd=str(cwd), env=env, input=input_data, capture_output=True, timeout=timeout
    )
    if check_status and result.returncode != 0:
        raise AssertionError(
            f"command failed ({result.returncode}): {' '.join(argv)}\n"
            f"stdout:\n{result.stdout.decode(errors='replace')}\n"
            f"stderr:\n{result.stderr.decode(errors='replace')}"
        )
    return result


def make_wine_env(work: Path) -> dict[str, str]:
    env = sanitized_env()
    env.update(
        WINEPREFIX=str(work / "wineprefix"),
        WINEDEBUG="-all",
        WINEDLLOVERRIDES="mscoree,mshtml=",
    )
    return env


def cleanup_wine(env: dict[str, str] | None) -> None:
    if not env:
        return
    server = shutil.which("wineserver")
    if server:
        with contextlib.suppress(OSError, subprocess.TimeoutExpired):
            subprocess.run([server, "-k"], env=env, capture_output=True, timeout=30)


def find_pack_tool(args, build_dir: Path) -> Path:
    suffix = ".exe" if os.name == "nt" else ""
    candidates = []
    if args.nifeweb_pack:
        candidates.append(Path(args.nifeweb_pack))
    else:
        candidates.extend(
            [
                build_dir / f"nifeweb-pack{suffix}",
                args.nifec.resolve().parent / f"nifeweb-pack{suffix}",
            ]
        )
        found = shutil.which("nifeweb-pack")
        if found:
            candidates.append(Path(found))
    for candidate in candidates:
        if candidate.is_file():
            return candidate.resolve()
    raise AssertionError(f"nifeweb-pack not found (tried {', '.join(str(c) for c in candidates)})")


def contains_bytes(data: bytes, needle: bytes) -> bool:
    return needle in data


def elf_dynamic(path: Path) -> str:
    readelf = shutil.which("readelf")
    check(readelf is not None, "readelf is required for ELF checks")
    proc = run_cmd([readelf, "-d", str(path)], path.parent, timeout=30, check_status=False)
    return proc.stdout.decode(errors="replace")


def elf_needed(path: Path) -> set[str]:
    return set(re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", elf_dynamic(path)))


def elf_runpaths(path: Path) -> list[str]:
    return re.findall(r"\(RUNPATH\)\s+Library runpath: \[([^\]]+)\]", elf_dynamic(path))


def elf_defined_exports(path: Path) -> set[str]:
    nm = shutil.which("nm")
    if nm:
        proc = run_cmd([nm, "-D", "--defined-only", str(path)], path.parent, timeout=30, check_status=False)
        names = set()
        for line in proc.stdout.decode(errors="replace").splitlines():
            parts = line.split()
            if len(parts) >= 2:
                name = parts[-1].split("@")[0]
                if name.startswith("nifeweb_"):
                    names.add(name)
        if names:
            return names
    readelf = shutil.which("readelf")
    if readelf:
        proc = run_cmd([readelf, "--dyn-syms", "--wide", str(path)], path.parent, timeout=30, check_status=False)
        names = set()
        for line in proc.stdout.decode(errors="replace").splitlines():
            parts = line.split()
            if len(parts) >= 8 and "GLOBAL" in parts and "DEFAULT" in parts:
                name = parts[-1].split("@")[0]
                if name.startswith("nifeweb_"):
                    names.add(name)
        return names
    return set()


def pe_dump(path: Path) -> str | None:
    for name in ("x86_64-w64-mingw32-objdump", "objdump"):
        tool = shutil.which(name)
        if not tool:
            continue
        proc = subprocess.run([tool, "-p", str(path)], capture_output=True, timeout=30)
        if proc.returncode == 0 and proc.stdout:
            return proc.stdout.decode(errors="replace")
    return None


def pe_import_dlls(dump: str) -> set[str]:
    return set(re.findall(r"DLL Name:\s*(\S+)", dump))


def bundled_runtime_names() -> tuple[str, ...]:
    return ("chromium", "chrome", "electron", "node_modules", "msedgewebview2", "libnode")


def assert_no_bundled_runtime(path: Path) -> None:
    paths = [path] if path.is_file() else list(path.rglob("*"))
    for entry in paths:
        name = entry.name.lower()
        check(not any(pat in name for pat in bundled_runtime_names()),
              f"bundled Chromium/Node/WebView2 artifact found: {entry}")
        check(name not in ("node", "node.exe", "nodejs"), f"bundled Node artifact found: {entry}")


def make_demo(pack_tool: Path, parent: Path) -> tuple[Path, Path]:
    parent.mkdir(parents=True, exist_ok=True)
    project = parent / "demo"
    check(not project.exists(), f"demo project already exists: {project}")
    run_cmd([pack_tool, "create", "demo", "--name", "Demo"], parent, timeout=30)
    pack = parent / "demo.nwap"
    run_cmd([pack_tool, "pack", "demo", "-o", str(pack)], parent, timeout=60)
    return project, pack


def compile_scaffold(nifec: Path, target: str, output: Path, project: Path, native_dir: Path,
                     extra=()):
    output.parent.mkdir(parents=True, exist_ok=True)
    return run_cmd(
        [
            nifec, "--target", target, "--lib-dir", str(LIB_DIR),
            "--native-dir", str(native_dir), *extra, "-o", str(output),
            str(project / "app.nife"),
        ],
        output.parent, timeout=60,
    )


EVENT_PROBE_SOURCE = r"""namespace EventProbe;
using std;
using WebFrame;

private void PutHeader(ref buffer frame, i32 total, i32 kind, i32 flags, u32 low, u32 high) {
    Buffer.Write32(ref frame, 0, total);
    Buffer.Write32(ref frame, 4, (flags << 16) | kind);
    Buffer.Write32(ref frame, 8, low as i32);
    Buffer.Write32(ref frame, 12, high as i32);
}

public i32 Main() {
    if (WebFrame.EventHeaderSize() != 16) { return 1; }
    if (WebFrame.EventMaxSize() != 1024) { return 2; }
    if (WebFrame.EventLoadFinished() != 2 || WebFrame.EventLoadFailed() != 3 ||
        WebFrame.EventCloseRequested() != 4 || WebFrame.EventHostError() != 5 ||
        WebFrame.EventLoadStarted() != 1) { return 3; }

    mut buffer frame = Buffer.New(1024);
    PutHeader(ref frame, 26, WebFrame.EventLoadFinished(), 0, 0x55667788, 0x11223344);
    Buffer.WriteByte(ref frame, 16, 105);
    Buffer.WriteByte(ref frame, 17, 110);
    Buffer.WriteByte(ref frame, 18, 100);
    Buffer.WriteByte(ref frame, 19, 101);
    Buffer.WriteByte(ref frame, 20, 120);
    Buffer.WriteByte(ref frame, 21, 46);
    Buffer.WriteByte(ref frame, 22, 104);
    Buffer.WriteByte(ref frame, 23, 116);
    Buffer.WriteByte(ref frame, 24, 109);
    Buffer.WriteByte(ref frame, 25, 108);
    if (!WebFrame.EventValid(in frame)) { return 4; }
    if (WebFrame.EventSize(in frame) != 26) { return 5; }
    if (WebFrame.EventKind(in frame) != 2) { return 6; }
    if (WebFrame.EventFlags(in frame) != 0) { return 7; }
    u64 expected = (0x55667788 as u64) | ((0x11223344 as u64) << 32);
    if (WebFrame.EventRequestId(in frame) != expected) { return 8; }
    if (WebFrame.EventPayloadSize(in frame) != 10) { return 9; }
    if (WebFrame.EventPayloadByte(in frame, 0) != 105 || WebFrame.EventPayloadByte(in frame, 8) != 109) { return 10; }
    if (WebFrame.EventPayloadByte(in frame, -1) != -1 || WebFrame.EventPayloadByte(in frame, 10) != -1) { return 11; }

    // Short buffer (< 16 bytes).
    mut buffer shortBuf = Buffer.New(15);
    Buffer.Write32(ref shortBuf, 0, 16);
    Buffer.Write32(ref shortBuf, 4, 2);
    Buffer.Write32(ref shortBuf, 8, 0);
    if (WebFrame.EventValid(in shortBuf)) { return 12; }
    if (WebFrame.EventSize(in shortBuf) != -1 || WebFrame.EventKind(in shortBuf) != -1) { return 13; }
    if (WebFrame.EventFlags(in shortBuf) != -1 || WebFrame.EventPayloadSize(in shortBuf) != -1) { return 14; }
    if (WebFrame.EventRequestId(in shortBuf) != 0 || WebFrame.EventPayloadByte(in shortBuf, 0) != -1) { return 15; }

    // total_size too small (< 16).
    PutHeader(ref frame, 15, 2, 0, 0, 0);
    if (WebFrame.EventValid(in frame)) { return 16; }

    // total_size too large (> 1024).
    PutHeader(ref frame, 1025, 2, 0, 0, 0);
    if (WebFrame.EventValid(in frame)) { return 17; }

    // total_size larger than supplied buffer length.
    PutHeader(ref frame, 1024, 2, 0, 0, 0);
    mut buffer small = Buffer.New(32);
    PutHeader(ref small, 33, 2, 0, 0, 0);
    if (WebFrame.EventValid(in small)) { return 18; }

    // flags must be zero.
    PutHeader(ref frame, 26, 2, 1, 0, 0);
    if (WebFrame.EventValid(in frame)) { return 19; }
    if (WebFrame.EventFlags(in frame) != -1) { return 20; }

    // Exact max frame (1024 bytes) is valid.
    PutHeader(ref frame, 1024, WebFrame.EventCloseRequested(), 0, 0, 0);
    if (!WebFrame.EventValid(in frame)) { return 21; }
    if (WebFrame.EventSize(in frame) != 1024 || WebFrame.EventPayloadSize(in frame) != 1008) { return 22; }
    if (WebFrame.EventPayloadByte(in frame, 1007) != 0 || WebFrame.EventPayloadByte(in frame, 1008) != -1) { return 23; }

    // Negative and truncated sizes are invalid.
    PutHeader(ref frame, -1, 2, 0, 0, 0);
    if (WebFrame.EventValid(in frame)) { return 24; }
    PutHeader(ref frame, 16, 2, 0, 0, 0);
    if (!WebFrame.EventValid(in frame)) { return 25; }
    if (WebFrame.EventPayloadSize(in frame) != 0) { return 26; }
    return 0;
}
"""


WINDOW_API_PROBE_SOURCE = r"""namespace WindowProbe;
using std;
using WebFrame;

public i32 Main() {
    if (WebFrame.SetDecorations(0, false) != -1) { return 1; }
    if (WebFrame.SetDecorations(0, true) != -1) { return 2; }
    if (WebFrame.SetTitle(0, "Window Probe") != -1) { return 3; }
    if (WebFrame.Minimize(0) != -1) { return 4; }
    if (WebFrame.ToggleMaximize(0) != -1) { return 5; }
    if (WebFrame.BeginMove(0) != -1) { return 6; }
    if (WebFrame.RequestClose(0) != -1) { return 7; }
    if (WebFrame.BeginResize(0, -1) != -1) { return 8; }
    if (WebFrame.BeginResize(0, 8) != -1) { return 9; }
    if (WebFrame.BeginResize(0, 0) != -1) { return 10; }
    return 0;
}
"""


def pack_oracle(args, pack_tool: Path, nifec: Path, build_dir: Path, work: Path,
                wine: str | None, wine_env: dict[str, str] | None) -> None:
    log("== webframe pack/tool oracle ==")
    oracle = work / "pack-oracle"
    oracle.mkdir(parents=True)
    version = run_cmd([pack_tool, "--version"], oracle, timeout=15).stdout.decode().strip()
    check(version == f"nifeweb-pack {VERSION}", f"unexpected nifeweb-pack version: {version!r}")
    log(f"nifeweb-pack version: {version}")

    project = oracle / "demo"
    run_cmd([pack_tool, "create", "demo", "--name", "Demo"], oracle, timeout=30)
    for rel in ("webframe.json", "web/index.html", "web/app.css", "web/app.js", "app.nife", "README.md"):
        check((project / rel).is_file(), f"create missing scaffold file: {rel}")
    for rel in ("webframe.json", "web/index.html", "app.nife"):
        check(b"{{" not in (project / rel).read_bytes(), f"unresolved scaffold placeholder in {rel}")
    assert_no_bundled_runtime(project)
    before_manifest = (project / "webframe.json").read_bytes()
    proc = run_cmd([pack_tool, "create", "demo", "--name", "Demo"], oracle,
                   check_status=False, timeout=30)
    check(proc.returncode != 0 and (project / "webframe.json").read_bytes() == before_manifest,
          "create overwrote an existing scaffold directory")

    pack1 = oracle / "demo1.nwap"
    pack2 = oracle / "oracle" / "demo2.nwap"
    pack2.parent.mkdir()
    run_cmd([pack_tool, "pack", "demo", "-o", str(pack1)], oracle, timeout=60)
    run_cmd([pack_tool, "pack", "demo", "-o", str(pack2)], oracle, timeout=60)
    bytes1 = pack1.read_bytes()
    bytes2 = pack2.read_bytes()
    check(bytes1 == bytes2, "nifeweb-pack output is not byte-deterministic")
    sha1 = hashlib.sha256(bytes1).hexdigest()
    check(not list(oracle.glob(".nifeweb-pack-tmp-*")), "pack left temporary files behind")
    log(f"deterministic pack: {len(bytes1)} bytes sha256={sha1}")

    inspect_proc = run_cmd([pack_tool, "inspect", str(pack1), "--json"], oracle, timeout=30)
    inspect2 = run_cmd([pack_tool, "inspect", str(pack1), "--json"], oracle, timeout=30)
    check(inspect_proc.stdout == inspect2.stdout, "inspect --json is not deterministic")
    info = json.loads(inspect_proc.stdout)
    check(info["format"] == "NWPK" and info["version"] == 1 and info["flags"] == 0,
          "unexpected pack header metadata")
    check(info["file_size"] == len(bytes1), "inspect file_size mismatch")
    check(info["payload_offset"] % 16 == 0, "payload_offset is not 16-byte aligned")
    check(info["entry_count"] == 3 and info["entry"] == "index.html",
          f"unexpected pack entries/entry: {info['entry_count']} {info['entry']}")
    paths = [entry["path"] for entry in info["entries"]]
    check(paths == ["app.css", "app.js", "index.html"], f"entries not sorted: {paths}")
    check("webframe.json" not in paths and b"webframe.json" not in bytes1,
          "manifest was packed as an asset")
    expected_offsets = []
    for entry in info["entries"]:
        path = entry["path"]
        source = (project / "web" / path).read_bytes()
        check(entry["data_offset"] % 16 == 0, f"{path}: unaligned data_offset")
        check(entry["data_size"] == len(source), f"{path}: data_size mismatch")
        check(entry["crc32"] == (zlib.crc32(source) & 0xFFFFFFFF), f"{path}: CRC mismatch")
        check(entry["mime_id"] == MIME_IDS[path], f"{path}: unexpected MIME id")
        check(entry["mime_type"] == MIME_TYPES[entry["mime_id"]], f"{path}: unexpected MIME type")
        check(bytes1[entry["data_offset"]:entry["data_offset"] + entry["data_size"]] == source,
              f"{path}: payload bytes differ from source")
        expected_offsets.append(entry["data_offset"])
    last = info["entries"][-1]
    check(info["entries"][0]["data_offset"] == info["payload_offset"],
          "first payload does not start at payload_offset")
    check(last["data_offset"] + last["data_size"] == len(bytes1),
          "pack has trailing bytes or truncated payload")
    check(expected_offsets == sorted(expected_offsets), "payload order differs from directory order")
    human1 = run_cmd([pack_tool, "inspect", str(pack1)], oracle, timeout=30)
    human2 = run_cmd([pack_tool, "inspect", str(pack1)], oracle, timeout=30)
    check(human1.stdout == human2.stdout and b"format: NWPK" in human1.stdout,
          "human inspect output is unstable")

    reject_root = oracle / "rejects"
    reject_root.mkdir()

    def variant(name, mutate):
        dest = reject_root / name
        shutil.copytree(project, dest)
        mutate(dest)
        return dest

    def expect_reject(label, dest):
        out = dest.parent / f"{dest.name}.nwap"
        proc = run_cmd([pack_tool, "pack", str(dest), "-o", str(out)], reject_root,
                       check_status=False, timeout=60)
        check(proc.returncode != 0, f"{label}: malformed project was accepted")
        check(not out.exists(), f"{label}: failed pack left an output file")
        check(not list(reject_root.glob(".nifeweb-pack-tmp-*")), f"{label}: failed pack left temp file")
        return proc.stderr.decode(errors="replace")

    def mutate_manifest(dest, fn):
        path = dest / "webframe.json"
        fn(path)

    def write_json(path, value):
        path.write_text(json.dumps(value), encoding="utf-8")

    def replace_manifest_raw(raw):
        def apply(path):
            path.write_bytes(raw)
        return apply

    base_manifest = json.loads((project / "webframe.json").read_text(encoding="utf-8"))
    cases = [
        ("unknown_key", lambda d: mutate_manifest(d, lambda p: write_json(p, {**base_manifest, "extra": 1}))),
        ("duplicate_key", lambda d: mutate_manifest(d, replace_manifest_raw(
            b'{"name":"Demo","name":"Dup","entry":"index.html","width":1280,"height":720}'))),
        ("missing_entry", lambda d: mutate_manifest(d, lambda p: write_json(p, {**base_manifest, "entry": "missing.html"}))),
        ("non_html_entry", lambda d: mutate_manifest(d, lambda p: write_json(p, {**base_manifest, "entry": "app.js"}))),
        ("zero_width", lambda d: mutate_manifest(d, lambda p: write_json(p, {**base_manifest, "width": 0}))),
        ("large_height", lambda d: mutate_manifest(d, lambda p: write_json(p, {**base_manifest, "height": 16385}))),
        ("wrong_type", lambda d: mutate_manifest(d, lambda p: write_json(p, {**base_manifest, "width": "1280"}))),
        ("bom_manifest", lambda d: mutate_manifest(d, lambda p: p.write_bytes(b"\xef\xbb\xbf" + p.read_bytes()))),
        ("non_utf8_name", lambda d: mutate_manifest(d, replace_manifest_raw(
            b'{"name":"\xff","entry":"index.html","width":1280,"height":720}'))),
        ("oversized_manifest", lambda d: mutate_manifest(d, lambda p: p.write_bytes(p.read_bytes() + b" " * 5000))),
        ("unknown_extension", lambda d: (d / "web" / "notes.txt").write_text("x", encoding="utf-8")),
        ("bad_png_magic", lambda d: (d / "web" / "bad.png").write_bytes(b"not a png")),
        ("bad_jpeg_magic", lambda d: (d / "web" / "bad.jpg").write_bytes(b"\xff\xd8\x00")),
        ("invalid_utf8_text", lambda d: (d / "web" / "bad.html").write_bytes(b"\xff\xfe")),
        ("nul_text", lambda d: (d / "web" / "nul.js").write_bytes(b"var\x00x")),
        ("manifest_as_asset", lambda d: (d / "web" / "webframe.json").write_text("{}", encoding="utf-8")),
        ("bad_path_char", lambda d: (d / "web" / "colon:name.html").write_text("<p>x</p>", encoding="utf-8")),
        ("file_too_large", lambda d: (lambda f: (f.truncate(64 * 1024 * 1024 + 1), f.close()))(
            open(d / "web" / "huge.html", "wb"))),
    ]

    def long_path(dest):
        nested = dest / "web"
        for part in ("a" * 180, "b" * 180, "c" * 180):
            nested = nested / part
            nested.mkdir()
        (nested / "page.html").write_text("<p>x</p>", encoding="utf-8")

    cases.append(("path_too_long", long_path))

    def entry_symlink(dest):
        outside = dest.parent / f"{dest.name}-outside.html"
        outside.write_text("<p>outside</p>", encoding="utf-8")
        target = dest / "web" / "index.html"
        target.unlink()
        target.symlink_to(outside)

    cases.append(("entry_symlink", entry_symlink))

    def symlink_in_web(dest):
        (dest / "web" / "evil.html").symlink_to(project / "web" / "index.html")

    cases.append(("symlink_in_web", symlink_in_web))

    def many_entries(dest):
        folder = dest / "web" / "many"
        folder.mkdir()
        for index in range(4094):
            (folder / f"f{index:04d}.css").write_text("a", encoding="utf-8")

    cases.append(("entry_count_cap", many_entries))

    for label, mutate in cases:
        dest = variant(label, mutate)
        expect_reject(label, dest)

    proc = run_cmd([pack_tool, "pack", "demo", "-o", str(project / "web" / "out.nwap")], oracle,
                   check_status=False, timeout=30)
    check(proc.returncode != 0 and not (project / "web" / "out.nwap").exists(),
          "pack accepted output inside web root")
    manifest_before = (project / "webframe.json").read_bytes()
    proc = run_cmd([pack_tool, "pack", "demo", "-o", str(project / "webframe.json")], oracle,
                   check_status=False, timeout=30)
    check(proc.returncode != 0 and (project / "webframe.json").read_bytes() == manifest_before,
          "pack overwrote the input manifest")

    inspect_rejects = oracle / "inspect-rejects"
    inspect_rejects.mkdir()

    def expect_inspect_reject(label, data):
        path = inspect_rejects / f"{label}.nwap"
        path.write_bytes(data)
        proc = run_cmd([pack_tool, "inspect", str(path), "--json"], inspect_rejects,
                       check_status=False, timeout=30)
        check(proc.returncode != 0, f"inspect accepted malformed pack: {label}")

    expect_inspect_reject("magic", b"X" + bytes1[1:])
    expect_inspect_reject("truncated", bytes1[:-1])
    expect_inspect_reject("trailing", bytes1 + b"\x00")
    corrupt = bytearray(bytes1)
    corrupt[info["payload_offset"]] ^= 0xFF
    expect_inspect_reject("crc", bytes(corrupt))
    proc = run_cmd([pack_tool, "inspect", str(inspect_rejects / "does-not-exist.nwap")],
                   inspect_rejects, check_status=False, timeout=30)
    check(proc.returncode != 0, "inspect accepted a missing pack")
    log(f"pack rejection oracle: {len(cases)} project cases + 5 inspect cases passed")

    # Pure-Nife event framing probe: compiles without helper import and runs on Linux/Wine.
    probe_dir = oracle / "event-probe"
    probe_dir.mkdir()
    probe_source = probe_dir / "event_probe.nife"
    probe_source.write_text(EVENT_PROBE_SOURCE, encoding="utf-8")
    empty_native = oracle / "empty-native"
    empty_native.mkdir()
    linux_native = build_dir / "share" / "nife" / "native" / "linux-x64"
    windows_native = build_dir / "share" / "nife" / "native" / "windows-x64"
    linux_native_arg = linux_native if linux_native.is_dir() else empty_native
    windows_native_arg = windows_native if windows_native.is_dir() else empty_native
    probe_linux = probe_dir / "event_probe_linux"
    probe_windows = probe_dir / "event_probe.exe"
    run_cmd(
        [nifec, "--target", "linux-x64", "--lib-dir", str(LIB_DIR),
         "--native-dir", str(linux_native_arg), "-o", str(probe_linux), str(probe_source)],
        probe_dir, timeout=60,
    )
    run_cmd(
        [nifec, "--target", "windows-x64", "--lib-dir", str(LIB_DIR),
         "--native-dir", str(windows_native_arg), "-o", str(probe_windows), str(probe_source)],
        probe_dir, timeout=60,
    )
    check(not (probe_dir / "libnifeweb.so").exists() and not (probe_dir / "nifeweb.dll").exists(),
          "pure event probe staged a helper despite not importing it")
    linux_bytes = probe_linux.read_bytes()
    check(not contains_bytes(linux_bytes, b"libnifeweb.so") and "nifeweb" not in elf_dynamic(probe_linux),
          "pure event Linux probe imports libnifeweb.so")
    windows_bytes = probe_windows.read_bytes()
    check(not contains_bytes(windows_bytes, b"nifeweb.dll") and
          not contains_bytes(windows_bytes, b"nifeweb_host_create"),
          "pure event Windows probe imports nifeweb.dll")
    run_cmd([probe_linux], probe_dir, timeout=30)
    log("linux-x64: pure event framing probe passed (no helper import)")
    if wine:
        proc = run_cmd([wine, probe_windows], probe_dir, env=wine_env, timeout=60)
        check(proc.returncode == 0, "Wine event framing probe failed")
        log("windows-x64: pure event framing probe passed under Wine (no helper import)")
    elif args.require_windows:
        raise AssertionError("--require-windows requested but wine is unavailable")
    else:
        log("windows-x64: event framing probe run skipped (wine unavailable)")


WINDOWS_LOADER_SOURCE = r"""#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int32_t (*abi_fn)(void);
typedef uint64_t (*create_fn)(const char *, int32_t, int32_t, const char *);
typedef int32_t (*load_fn)(uint64_t, const char *);
typedef int32_t (*wait_fn)(uint64_t, int32_t);
typedef int32_t (*poll_fn)(uint64_t, void *, int32_t);
typedef int32_t (*poll_message_fn)(uint64_t, char *, int32_t);
typedef int32_t (*send_buffer_fn)(uint64_t, const void *, int32_t);
typedef int32_t (*last_fn)(uint64_t, char *, int32_t);
typedef int32_t (*metrics_fn)(uint64_t, char *, int32_t);
typedef void (*destroy_fn)(uint64_t);
typedef int32_t (*set_decorations_fn)(uint64_t, int32_t);
typedef int32_t (*set_title_fn)(uint64_t, const char *);
typedef int32_t (*minimize_fn)(uint64_t);
typedef int32_t (*toggle_maximize_fn)(uint64_t);
typedef int32_t (*begin_move_fn)(uint64_t);
typedef int32_t (*request_close_fn)(uint64_t);
typedef int32_t (*begin_resize_fn)(uint64_t, int32_t);

int main(void) {
    HMODULE module = LoadLibraryA("nifeweb.dll");
    if (!module) {
        fprintf(stderr, "LoadLibraryA(nifeweb.dll) failed: %lu\n", (unsigned long)GetLastError());
        return 1;
    }
    abi_fn abi = (abi_fn)GetProcAddress(module, "nifeweb_abi_version");
    create_fn create = (create_fn)GetProcAddress(module, "nifeweb_host_create");
    load_fn load = (load_fn)GetProcAddress(module, "nifeweb_host_load");
    wait_fn wait = (wait_fn)GetProcAddress(module, "nifeweb_host_wait");
    poll_fn poll = (poll_fn)GetProcAddress(module, "nifeweb_poll_event");
    poll_message_fn poll_message =
        (poll_message_fn)GetProcAddress(module, "nifeweb_host_poll_message");
    send_buffer_fn send_buffer =
        (send_buffer_fn)GetProcAddress(module, "nifeweb_host_send_buffer");
    last_fn last = (last_fn)GetProcAddress(module, "nifeweb_last_error");
    metrics_fn metrics = (metrics_fn)GetProcAddress(module, "nifeweb_metrics");
    destroy_fn destroy = (destroy_fn)GetProcAddress(module, "nifeweb_host_destroy");
    set_decorations_fn set_decorations =
        (set_decorations_fn)GetProcAddress(module, "nifeweb_window_set_decorations");
    set_title_fn set_title =
        (set_title_fn)GetProcAddress(module, "nifeweb_window_set_title");
    minimize_fn minimize = (minimize_fn)GetProcAddress(module, "nifeweb_window_minimize");
    toggle_maximize_fn toggle_maximize =
        (toggle_maximize_fn)GetProcAddress(module, "nifeweb_window_toggle_maximize");
    begin_move_fn begin_move =
        (begin_move_fn)GetProcAddress(module, "nifeweb_window_begin_move");
    request_close_fn request_close =
        (request_close_fn)GetProcAddress(module, "nifeweb_window_request_close");
    begin_resize_fn begin_resize =
        (begin_resize_fn)GetProcAddress(module, "nifeweb_window_begin_resize");
    if (!abi || !create || !load || !wait || !poll || !poll_message ||
        !send_buffer || !last || !metrics || !destroy || !set_decorations ||
        !set_title || !minimize || !toggle_maximize || !begin_move ||
        !request_close || !begin_resize) {
        fprintf(stderr, "missing nifeweb export\n");
        return 2;
    }
    if (abi() != 3) return 3;
    char err[512];
    if (create("WebFrame", 320, 200, "missing.nwap") != 0) return 5;
    int n = last(0, err, (int32_t)sizeof err);
    if (n <= 0 || !err[0]) {
        fprintf(stderr, "unexpected startup error: %d %s\n", n, err);
        return 4;
    }
    if (load(0, "index.html") != -1) return 7;
    if (load(12345, "index.html") != -1) return 8;
    if (wait(0, 0) != -1 || wait(12345, 0) != -1) return 9;
    char buf[1024];
    if (poll(0, buf, (int32_t)sizeof buf) != -1 ||
        poll(12345, buf, (int32_t)sizeof buf) != -1) return 10;
    if (poll_message(0, buf, (int32_t)sizeof buf) != -1 ||
        poll_message(12345, buf, (int32_t)sizeof buf) != -1) return 22;
    if (poll_message(12345, NULL, 64) != -1 ||
        poll_message(12345, buf, -1) != -1) return 23;
    if (send_buffer(0, "x", 1) != -1 ||
        send_buffer(12345, "x", 1) != -1) return 24;
    if (send_buffer(12345, NULL, 0) != -1 ||
        send_buffer(12345, "x", -1) != -1 ||
        send_buffer(12345, "x", 65537) != -1) return 25;
    if (set_decorations(0, 0) != -1 || set_decorations(12345, 0) != -1 ||
        set_decorations(12345, 2) != -1 || set_decorations(0, 2) != -1) return 26;
    if (set_title(0, "x") != -1 || set_title(12345, NULL) != -1 ||
        set_title(12345, "x") != -1) return 27;
    if (minimize(0) != -1 || minimize(12345) != -1) return 28;
    if (toggle_maximize(0) != -1 || toggle_maximize(12345) != -1) return 29;
    if (begin_move(0) != -1 || begin_move(12345) != -1) return 30;
    if (request_close(0) != -1 || request_close(12345) != -1) return 31;
    if (begin_resize(0, 0) != -1 || begin_resize(12345, 0) != -1 ||
        begin_resize(12345, -1) != -1 || begin_resize(12345, 8) != -1) return 32;
    if (last(12345, err, (int32_t)sizeof err) != -1) return 11;
    if (last(0, err, 0) != -5) return 12;
    if (metrics(0, buf, (int32_t)sizeof buf) != -1 ||
        metrics(12345, buf, (int32_t)sizeof buf) != -1) return 13;
    destroy(0);
    destroy(12345);
    if (metrics(0, buf, (int32_t)sizeof buf) != -1) return 14;
    printf("webframe-loader: ok\n");
    return 0;
}
"""


def abi_oracle(args, pack_tool: Path, nifec: Path, build_dir: Path, work: Path,
               wine: str | None, wine_env: dict[str, str] | None) -> None:
    log("== webframe ABI/staging oracle ==")
    abi_root = work / "abi"
    abi_root.mkdir()
    linux_stage = build_dir / "share" / "nife" / "native" / "linux-x64"
    windows_stage = build_dir / "share" / "nife" / "native" / "windows-x64"
    linux_helper = linux_stage / "libnifeweb.so"
    windows_helper = windows_stage / "nifeweb.dll"
    check(linux_helper.is_file(), f"missing staged Linux helper: {linux_helper}")
    assert_no_bundled_runtime(linux_stage)
    built_helper = build_dir / "libnifeweb.so"
    if built_helper.is_file():
        check(linux_helper.read_bytes() == built_helper.read_bytes(),
              "staged Linux helper differs from build output")

    exports = elf_defined_exports(linux_helper)
    check(exports == set(EXPORTS), f"Linux helper exports mismatch: {sorted(exports)}")
    log(f"linux-x64: 17 nifeweb exports verified via nm/readelf: {', '.join(EXPORTS)}")

    lib = ctypes.CDLL(str(linux_helper))
    lib.nifeweb_abi_version.restype = ctypes.c_int32
    lib.nifeweb_host_create.argtypes = [ctypes.c_char_p, ctypes.c_int32, ctypes.c_int32, ctypes.c_char_p]
    lib.nifeweb_host_create.restype = ctypes.c_uint64
    lib.nifeweb_host_load.argtypes = [ctypes.c_uint64, ctypes.c_char_p]
    lib.nifeweb_host_load.restype = ctypes.c_int32
    lib.nifeweb_host_wait.argtypes = [ctypes.c_uint64, ctypes.c_int32]
    lib.nifeweb_host_wait.restype = ctypes.c_int32
    lib.nifeweb_poll_event.argtypes = [ctypes.c_uint64, ctypes.c_void_p, ctypes.c_int32]
    lib.nifeweb_poll_event.restype = ctypes.c_int32
    lib.nifeweb_host_poll_message.argtypes = [ctypes.c_uint64, ctypes.c_void_p, ctypes.c_int32]
    lib.nifeweb_host_poll_message.restype = ctypes.c_int32
    lib.nifeweb_host_send_buffer.argtypes = [ctypes.c_uint64, ctypes.c_void_p, ctypes.c_int32]
    lib.nifeweb_host_send_buffer.restype = ctypes.c_int32
    lib.nifeweb_last_error.argtypes = [ctypes.c_uint64, ctypes.c_char_p, ctypes.c_int32]
    lib.nifeweb_last_error.restype = ctypes.c_int32
    lib.nifeweb_metrics.argtypes = [ctypes.c_uint64, ctypes.c_char_p, ctypes.c_int32]
    lib.nifeweb_metrics.restype = ctypes.c_int32
    lib.nifeweb_host_destroy.argtypes = [ctypes.c_uint64]
    lib.nifeweb_host_destroy.restype = None
    lib.nifeweb_window_set_decorations.argtypes = [ctypes.c_uint64, ctypes.c_int32]
    lib.nifeweb_window_set_decorations.restype = ctypes.c_int32
    lib.nifeweb_window_set_title.argtypes = [ctypes.c_uint64, ctypes.c_char_p]
    lib.nifeweb_window_set_title.restype = ctypes.c_int32
    lib.nifeweb_window_minimize.argtypes = [ctypes.c_uint64]
    lib.nifeweb_window_minimize.restype = ctypes.c_int32
    lib.nifeweb_window_toggle_maximize.argtypes = [ctypes.c_uint64]
    lib.nifeweb_window_toggle_maximize.restype = ctypes.c_int32
    lib.nifeweb_window_begin_move.argtypes = [ctypes.c_uint64]
    lib.nifeweb_window_begin_move.restype = ctypes.c_int32
    lib.nifeweb_window_request_close.argtypes = [ctypes.c_uint64]
    lib.nifeweb_window_request_close.restype = ctypes.c_int32
    lib.nifeweb_window_begin_resize.argtypes = [ctypes.c_uint64, ctypes.c_int32]
    lib.nifeweb_window_begin_resize.restype = ctypes.c_int32
    check(lib.nifeweb_abi_version() == 3, "Linux helper ABI version is not 3")
    error_buf = ctypes.create_string_buffer(512)
    check(lib.nifeweb_host_create(b"X", 0, 100, b"none.nwap") == 0,
          "invalid width unexpectedly created a host")
    err_len = lib.nifeweb_last_error(0, error_buf, 512)
    check(err_len > 0 and error_buf.value, "invalid create did not set last_error")
    missing_pack = abi_root / "does-not-exist.nwap"
    check(lib.nifeweb_host_create(b"X", 320, 200, str(missing_pack).encode()) == 0,
          "missing pack unexpectedly created a host")
    err_len = lib.nifeweb_last_error(0, error_buf, 512)
    check(err_len > 0 and error_buf.value, "missing pack did not set last_error")
    small_buf = ctypes.create_string_buffer(64)
    check(lib.nifeweb_host_load(0, b"index.html") == -1, "host_load(0) must return -1")
    check(lib.nifeweb_host_wait(0, 10) == -1, "host_wait(0) must return -1")
    check(lib.nifeweb_poll_event(0, ctypes.cast(small_buf, ctypes.c_void_p), 64) == -1,
          "poll_event(0) must return -1")
    check(lib.nifeweb_metrics(0, small_buf, 64) == -1, "metrics(0) must return -1")
    check(lib.nifeweb_host_poll_message(0, small_buf, 64) == -1,
          "host_poll_message(0) must return -1")
    check(lib.nifeweb_host_poll_message(123456789, small_buf, 64) == -1,
          "host_poll_message(invalid handle) must return -1")
    check(lib.nifeweb_host_poll_message(0, None, 64) == -1 and
          lib.nifeweb_host_poll_message(0, small_buf, -1) == -1,
          "host_poll_message invalid args must return -1")
    check(lib.nifeweb_host_send_buffer(0, small_buf, 1) == -1,
          "host_send_buffer(0) must return -1")
    check(lib.nifeweb_host_send_buffer(123456789, small_buf, 1) == -1,
          "host_send_buffer(invalid handle) must return -1")
    check(lib.nifeweb_host_send_buffer(123456789, None, 0) == -1 and
          lib.nifeweb_host_send_buffer(123456789, small_buf, -1) == -1 and
          lib.nifeweb_host_send_buffer(123456789, small_buf, 65537) == -1,
          "host_send_buffer invalid args must return -1")
    check(lib.nifeweb_window_set_decorations(0, 0) == -1 and
          lib.nifeweb_window_set_decorations(123456789, 1) == -1 and
          lib.nifeweb_window_set_decorations(0, 2) == -1 and
          lib.nifeweb_window_set_decorations(123456789, -1) == -1,
          "window_set_decorations invalid handle/arg must return -1")
    check(lib.nifeweb_window_set_title(0, b"x") == -1 and
          lib.nifeweb_window_set_title(123456789, b"x") == -1 and
          lib.nifeweb_window_set_title(123456789, None) == -1 and
          lib.nifeweb_window_set_title(0, None) == -1,
          "window_set_title invalid handle/arg must return -1")
    check(lib.nifeweb_window_minimize(0) == -1 and
          lib.nifeweb_window_minimize(123456789) == -1,
          "window_minimize invalid handle must return -1")
    check(lib.nifeweb_window_toggle_maximize(0) == -1 and
          lib.nifeweb_window_toggle_maximize(123456789) == -1,
          "window_toggle_maximize invalid handle must return -1")
    check(lib.nifeweb_window_begin_move(0) == -1 and
          lib.nifeweb_window_begin_move(123456789) == -1,
          "window_begin_move invalid handle must return -1")
    check(lib.nifeweb_window_request_close(0) == -1 and
          lib.nifeweb_window_request_close(123456789) == -1,
          "window_request_close invalid handle must return -1")
    check(lib.nifeweb_window_begin_resize(0, 0) == -1 and
          lib.nifeweb_window_begin_resize(123456789, 0) == -1 and
          lib.nifeweb_window_begin_resize(123456789, -1) == -1 and
          lib.nifeweb_window_begin_resize(123456789, 8) == -1,
          "window_begin_resize invalid handle/edge must return -1")
    lib.nifeweb_host_destroy(0)
    lib.nifeweb_host_destroy(123456789)
    log("linux-x64: ctypes ABI version/error/invalid-handle checks passed (including window controls)")

    project, pack = make_demo(pack_tool, abi_root / "demo-work")
    linux_app_dir = abi_root / "linux-app"
    linux_app = linux_app_dir / "app"
    compile_scaffold(nifec, "linux-x64", linux_app, project, linux_stage)
    check(linux_app.is_file(), "Linux scaffold was not compiled")
    staged = linux_app_dir / "libnifeweb.so"
    check(staged.is_file() and staged.read_bytes() == linux_helper.read_bytes(),
          "Linux scaffold did not stage libnifeweb.so from --native-dir")
    check(sorted(p.name for p in linux_app_dir.iterdir()) == ["app", "libnifeweb.so"],
          f"unexpected files in Linux app output: {sorted(p.name for p in linux_app_dir.iterdir())}")
    assert_no_bundled_runtime(linux_app_dir)
    check(elf_runpaths(linux_app) == ["$ORIGIN"], f"unexpected RUNPATH: {elf_runpaths(linux_app)}")
    check("libnifeweb.so" in elf_needed(linux_app), "Linux app lacks DT_NEEDED libnifeweb.so")
    log("linux-x64: scaffold staged libnifeweb.so and ELF RUNPATH is [$ORIGIN]")

    # Missing and conflicting native helper staging behavior.
    empty_native = abi_root / "empty-native"
    empty_native.mkdir()
    no_helper_dir = abi_root / "no-helper"
    compile_scaffold(nifec, "linux-x64", no_helper_dir / "app", project, empty_native)
    check((no_helper_dir / "app").is_file() and not (no_helper_dir / "libnifeweb.so").exists(),
          "missing toolchain helper should not stage anything")
    proc = run_cmd(
        [nifec, "--target", "linux-x64", "--lib-dir", str(LIB_DIR), "--native-dir",
         str(abi_root / "missing-native"), "-o", str(abi_root / "bad" / "app"), str(project / "app.nife")],
        abi_root, check_status=False, timeout=30,
    )
    check(proc.returncode == 1 and b"not a native directory" in proc.stderr,
          f"--native-dir missing directory error mismatch: {proc.stderr!r}")

    identical_dir = abi_root / "identical-existing"
    identical_dir.mkdir()
    shutil.copyfile(linux_helper, identical_dir / "libnifeweb.so")
    compile_scaffold(nifec, "linux-x64", identical_dir / "app", project, linux_stage)
    check((identical_dir / "libnifeweb.so").read_bytes() == linux_helper.read_bytes(),
          "identical existing helper was changed")

    conflict_dir = abi_root / "conflict"
    conflict_dir.mkdir()
    (conflict_dir / "libnifeweb.so").write_bytes(b"different helper bytes")
    proc = run_cmd(
        [nifec, "--target", "linux-x64", "--lib-dir", str(LIB_DIR), "--native-dir",
         str(linux_stage), "-o", str(conflict_dir / "app"), str(project / "app.nife")],
        abi_root, check_status=False, timeout=30,
    )
    check(proc.returncode == 1 and b"differs from toolchain copy" in proc.stderr,
          f"conflicting helper error mismatch: {proc.stderr!r}")
    check((conflict_dir / "libnifeweb.so").read_bytes() == b"different helper bytes" and
          not (conflict_dir / "app").exists(),
          "conflicting helper destination was modified or output written")

    outside_helper = abi_root / "outside-helper"
    outside_helper.write_bytes(b"outside")
    symlink_dir = abi_root / "symlink-dest"
    symlink_dir.mkdir()
    (symlink_dir / "libnifeweb.so").symlink_to(outside_helper)
    proc = run_cmd(
        [nifec, "--target", "linux-x64", "--lib-dir", str(LIB_DIR), "--native-dir",
         str(linux_stage), "-o", str(symlink_dir / "app"), str(project / "app.nife")],
        abi_root, check_status=False, timeout=30,
    )
    check(proc.returncode == 1 and b"not a regular file" in proc.stderr,
          f"symlink helper destination error mismatch: {proc.stderr!r}")
    check((symlink_dir / "libnifeweb.so").is_symlink() and outside_helper.read_bytes() == b"outside",
          "symlink helper destination was altered")

    symlink_source = abi_root / "symlink-source"
    symlink_source.mkdir()
    (symlink_source / "libnifeweb.so").symlink_to(linux_helper)
    symlink_source_out = abi_root / "symlink-source-out"
    compile_scaffold(nifec, "linux-x64", symlink_source_out / "app", project, symlink_source)
    check(not (symlink_source_out / "libnifeweb.so").exists(),
          "symlink toolchain helper source was followed and staged")

    shared_source = abi_root / "shared_probe.nife"
    shared_source.write_text(
        'namespace SharedProbe;\nusing std;\nusing WebFrame;\n'
        'public export i32 Probe() {\n'
        '    u64 host = WebFrame.Open("Shared", 320, 200, "missing.nwap");\n'
        '    if (host != 0) {\n'
        '        i32 capacity = WebFrame.MessageMaxSize() + 1;\n'
        '        mut buffer message = Buffer.New(capacity);\n'
        '        i32 size = WebFrame.PollMessage(host, ref message, capacity);\n'
        '        if (size > 0) { WebFrame.SendBuffer(host, in message, size); }\n'
        '        WebFrame.Close(host);\n'
        '    }\n'
        '    return 1;\n'
        '}\n', encoding="utf-8")
    shared_dir = abi_root / "shared-out"
    shared_dir.mkdir()
    run_cmd(
        [nifec, "--shared", "--target", "linux-x64", "--lib-dir", str(LIB_DIR),
         "--native-dir", str(linux_stage), "-o", str(shared_dir / "probe.so"), str(shared_source)],
        abi_root, timeout=30,
    )
    check((shared_dir / "probe.so").is_file() and not (shared_dir / "libnifeweb.so").exists(),
          "--shared unexpectedly staged a native helper")
    log("linux-x64: staging missing/identical/conflict/symlink/shared cases passed")

    window_source = abi_root / "window_probe.nife"
    window_source.write_text(WINDOW_API_PROBE_SOURCE, encoding="utf-8")
    window_probe_dir = abi_root / "window-probe"
    window_probe_dir.mkdir()
    window_linux = window_probe_dir / "app"
    run_cmd(
        [nifec, "--target", "linux-x64", "--lib-dir", str(LIB_DIR),
         "--native-dir", str(linux_stage), "-o", str(window_linux), str(window_source)],
        abi_root, timeout=60)
    run_cmd([str(window_linux)], window_probe_dir, timeout=30)
    check((window_probe_dir / "libnifeweb.so").is_file(),
          "Nife window API probe did not stage libnifeweb.so")
    log("linux-x64: Nife WebFrame window API wrapper probe passed (invalid hosts/edges)")

    if not windows_helper.is_file():
        if args.require_windows:
            raise AssertionError("--require-windows requested but staged nifeweb.dll was not built")
        log("webframe: skip Windows ABI/staging checks (no staged windows-x64/nifeweb.dll)")
        return
    helper_bytes = windows_helper.read_bytes()
    check(helper_bytes[:2] == b"MZ" and len(helper_bytes) > 1024,
          "Windows helper is not a PE executable")
    assert_no_bundled_runtime(windows_stage)
    dump = pe_dump(windows_helper)
    if dump is not None:
        pe_exports = set(re.findall(r"\b(nifeweb_[A-Za-z0-9_]+)\b", dump))
        check(pe_exports == set(EXPORTS),
              f"Windows helper PE exports mismatch: {sorted(pe_exports)}")
        check(not any("webview2" in dll.lower() for dll in pe_import_dlls(dump)),
              "Windows helper requires WebView2Loader at DLL load time")
        log(f"windows-x64: PE exports verified via objdump: {', '.join(EXPORTS)}")
    else:
        log("windows-x64: objdump unavailable; PE export check deferred to Wine loader")

    windows_app_dir = abi_root / "windows-app"
    windows_app = windows_app_dir / "app.exe"
    compile_scaffold(nifec, "windows-x64", windows_app, project, windows_stage)
    check(windows_app.is_file(), "Windows scaffold was not compiled")
    staged_windows = windows_app_dir / "nifeweb.dll"
    check(staged_windows.is_file() and staged_windows.read_bytes() == helper_bytes,
          "Windows scaffold did not stage nifeweb.dll from --native-dir")
    check(sorted(p.name for p in windows_app_dir.iterdir()) ==
          ["WebView2-LICENSE.txt", "WebView2Loader.dll", "app.exe", "nifeweb.dll"],
          f"unexpected files in Windows app output: {sorted(p.name for p in windows_app_dir.iterdir())}")
    assert_no_bundled_runtime(windows_app_dir)
    app_dump = pe_dump(windows_app)
    if app_dump is not None:
        check("nifeweb.dll" in pe_import_dlls(app_dump), "Windows scaffold does not import nifeweb.dll")
        for symbol in ("nifeweb_abi_version", "nifeweb_host_create", "nifeweb_host_load",
                       "nifeweb_host_wait", "nifeweb_poll_event", "nifeweb_host_destroy"):
            check(symbol in app_dump, f"Windows scaffold missing import symbol {symbol}")
    else:
        app_bytes = windows_app.read_bytes()
        check(contains_bytes(app_bytes, b"nifeweb.dll") and
              contains_bytes(app_bytes, b"nifeweb_host_create"),
              "Windows scaffold PE import table missing nifeweb.dll")
    log("windows-x64: scaffold staged nifeweb.dll and imports nifeweb_* symbols")

    mingw_gcc = shutil.which("x86_64-w64-mingw32-gcc")
    if not mingw_gcc:
        if args.require_windows:
            raise AssertionError("--require-windows requested but x86_64-w64-mingw32-gcc is unavailable")
        log("webframe: skip Windows Wine loader check (x86_64-w64-mingw32-gcc unavailable)")
        return
    if not wine:
        if args.require_windows:
            raise AssertionError("--require-windows requested but wine is unavailable")
        log("webframe: skip Windows Wine loader check (wine unavailable)")
        return
    loader_source = abi_root / "webframe_loader.c"
    loader_source.write_text(WINDOWS_LOADER_SOURCE, encoding="utf-8")
    loader = windows_app_dir / "loader.exe"
    run_cmd([mingw_gcc, "-O2", "-Wall", "-Wextra", "-o", str(loader), str(loader_source)],
            abi_root, timeout=60)
    proc = run_cmd([wine, "loader.exe"], windows_app_dir, env=wine_env, timeout=120)
    check(b"webframe-loader: ok" in proc.stdout, "Wine loader did not report success")
    log("windows-x64: Win32 loader verified all 17 exports and invalid handles under Wine")

    window_probe_dir = abi_root / "window-probe-win"
    window_probe_dir.mkdir()
    window_windows = window_probe_dir / "window_probe.exe"
    run_cmd(
        [nifec, "--target", "windows-x64", "--lib-dir", str(LIB_DIR),
         "--native-dir", str(windows_stage), "-o", str(window_windows), str(window_source)],
        abi_root, timeout=60)
    run_cmd([wine, "window_probe.exe"], window_probe_dir, env=wine_env, timeout=60)
    log("windows-x64: Nife WebFrame window API wrapper probe passed under Wine")

    proc = run_cmd([wine, "app.exe", str(pack), "--test"], windows_app_dir, env=wine_env,
                   check_status=False, timeout=120)
    check(proc.returncode == 4 and b"app: failed to open window or pack" in proc.stderr,
          f"Windows scaffold expected clean exit 4 without WebView2: rc={proc.returncode} "
          f"stdout={proc.stdout!r} stderr={proc.stderr!r}")
    log("windows-x64: scaffold exits 4 cleanly without WebView2 under Wine")


RUNTIME_PROBE_SOURCE = r"""import ctypes
import json
import os
import struct
import sys
import time

helper_path, pack_path = sys.argv[1], sys.argv[2]
initial_path = sys.argv[3] if len(sys.argv) > 3 else "index.html"
expected_path = sys.argv[4] if len(sys.argv) > 4 else initial_path
fail_prefix = sys.argv[5] if len(sys.argv) > 5 else "fail.html"
allow_scripted_popups = len(sys.argv) > 6 and sys.argv[6] == "popups"


def fail(message):
    print(message, file=sys.stderr)
    sys.exit(1)


try:
    lib = ctypes.CDLL(helper_path)
except OSError as exc:
    fail(f"cannot load helper: {exc}")

lib.nifeweb_abi_version.restype = ctypes.c_int32
lib.nifeweb_host_create.argtypes = [ctypes.c_char_p, ctypes.c_int32, ctypes.c_int32, ctypes.c_char_p]
lib.nifeweb_host_create.restype = ctypes.c_uint64
lib.nifeweb_host_load.argtypes = [ctypes.c_uint64, ctypes.c_char_p]
lib.nifeweb_host_load.restype = ctypes.c_int32
lib.nifeweb_host_wait.argtypes = [ctypes.c_uint64, ctypes.c_int32]
lib.nifeweb_host_wait.restype = ctypes.c_int32
lib.nifeweb_poll_event.argtypes = [ctypes.c_uint64, ctypes.c_void_p, ctypes.c_int32]
lib.nifeweb_poll_event.restype = ctypes.c_int32
lib.nifeweb_last_error.argtypes = [ctypes.c_uint64, ctypes.c_char_p, ctypes.c_int32]
lib.nifeweb_last_error.restype = ctypes.c_int32
lib.nifeweb_metrics.argtypes = [ctypes.c_uint64, ctypes.c_char_p, ctypes.c_int32]
lib.nifeweb_metrics.restype = ctypes.c_int32
lib.nifeweb_host_destroy.argtypes = [ctypes.c_uint64]
lib.nifeweb_host_destroy.restype = None

abi = lib.nifeweb_abi_version()
if abi != 3:
    fail(f"ABI version mismatch: {abi}")


def last_error(handle):
    buf = ctypes.create_string_buffer(1024)
    length = lib.nifeweb_last_error(handle, buf, 1024)
    if length < 0:
        return f"<error {length}>"
    return buf.value.decode("utf-8", errors="replace")


host = lib.nifeweb_host_create(b"WebFrame Probe", 320, 200, pack_path.encode())
if host == 0:
    fail("host_create failed: " + last_error(0))

popup_probe = None
popup_hooks = []
if allow_scripted_popups:
    class GList(ctypes.Structure):
        pass

    GList._fields_ = [
        ("data", ctypes.c_void_p),
        ("next", ctypes.POINTER(GList)),
        ("prev", ctypes.POINTER(GList)),
    ]

    class GValue(ctypes.Structure):
        _fields_ = [("g_type", ctypes.c_size_t), ("data", ctypes.c_uint64 * 2)]

    gobject = ctypes.CDLL("libgobject-2.0.so.0")
    gtk = ctypes.CDLL("libgtk-3.so.0")
    webkit = ctypes.CDLL("libwebkit2gtk-4.1.so.0")
    gtk.gtk_window_list_toplevels.restype = ctypes.POINTER(GList)
    gtk.gtk_window_get_title.argtypes = [ctypes.c_void_p]
    gtk.gtk_window_get_title.restype = ctypes.c_char_p
    gtk.gtk_bin_get_child.argtypes = [ctypes.c_void_p]
    gtk.gtk_bin_get_child.restype = ctypes.c_void_p
    webkit.webkit_web_view_get_settings.argtypes = [ctypes.c_void_p]
    webkit.webkit_web_view_get_settings.restype = ctypes.c_void_p
    webkit.webkit_settings_get_javascript_can_open_windows_automatically.argtypes = [ctypes.c_void_p]
    webkit.webkit_settings_get_javascript_can_open_windows_automatically.restype = ctypes.c_int
    webkit.webkit_settings_set_javascript_can_open_windows_automatically.argtypes = [
        ctypes.c_void_p, ctypes.c_int
    ]
    webkit.webkit_settings_set_javascript_can_open_windows_automatically.restype = None
    webkit.webkit_web_view_get_type.restype = ctypes.c_size_t
    webkit.webkit_navigation_action_get_request.argtypes = [ctypes.c_void_p]
    webkit.webkit_navigation_action_get_request.restype = ctypes.c_void_p
    webkit.webkit_navigation_action_is_user_gesture.argtypes = [ctypes.c_void_p]
    webkit.webkit_navigation_action_is_user_gesture.restype = ctypes.c_int
    webkit.webkit_uri_request_get_uri.argtypes = [ctypes.c_void_p]
    webkit.webkit_uri_request_get_uri.restype = ctypes.c_char_p
    gobject.g_signal_lookup.argtypes = [ctypes.c_char_p, ctypes.c_size_t]
    gobject.g_signal_lookup.restype = ctypes.c_uint
    gobject.g_value_get_boxed.argtypes = [ctypes.POINTER(GValue)]
    gobject.g_value_get_boxed.restype = ctypes.c_void_p
    HookFunc = ctypes.CFUNCTYPE(
        ctypes.c_int, ctypes.c_void_p, ctypes.c_uint, ctypes.POINTER(GValue), ctypes.c_void_p
    )
    gobject.g_signal_add_emission_hook.argtypes = [
        ctypes.c_uint, ctypes.c_uint, HookFunc, ctypes.c_void_p, ctypes.c_void_p
    ]
    gobject.g_signal_add_emission_hook.restype = ctypes.c_ulong
    create_calls = []

    def on_popup_create(ihint, n_values, values, data):
        try:
            action = (
                gobject.g_value_get_boxed(ctypes.byref(values[1]))
                if n_values >= 2 else None
            )
            request = (
                webkit.webkit_navigation_action_get_request(action) if action else None
            )
            uri = webkit.webkit_uri_request_get_uri(request) if request else None
            create_calls.append({
                "uri": uri.decode("utf-8", errors="replace") if uri else None,
                "user_gesture": bool(
                    webkit.webkit_navigation_action_is_user_gesture(action)
                ) if action else False,
            })
        except Exception as exc:
            create_calls.append({"error": str(exc)})
        return 1

    view = None
    node = gtk.gtk_window_list_toplevels()
    while node:
        window = node.contents.data
        title = gtk.gtk_window_get_title(window)
        if title == b"WebFrame Probe":
            child = gtk.gtk_bin_get_child(window)
            if child:
                view = child
                break
        node = node.contents.next
    if view is None:
        fail("popup probe could not find helper WebKitWebView")
    settings = webkit.webkit_web_view_get_settings(view)
    if not settings:
        fail("popup probe could not get WebKitSettings")
    settings_before = bool(
        webkit.webkit_settings_get_javascript_can_open_windows_automatically(settings)
    )
    webkit.webkit_settings_set_javascript_can_open_windows_automatically(settings, 1)
    settings_after = bool(
        webkit.webkit_settings_get_javascript_can_open_windows_automatically(settings)
    )
    create_signal = gobject.g_signal_lookup(
        b"create", webkit.webkit_web_view_get_type()
    )
    if create_signal == 0:
        fail("popup probe could not find WebKitWebView create signal")
    create_callback = HookFunc(on_popup_create)
    popup_hooks.append(create_callback)
    create_hook = gobject.g_signal_add_emission_hook(
        create_signal, 0, create_callback, None, None
    )
    if create_hook == 0:
        fail("popup probe could not install create emission hook")
    popup_probe = {
        "settings_before": settings_before,
        "settings_after": settings_after,
        "create_signal": int(create_signal),
        "create_hook": int(create_hook),
        "create_calls": create_calls,
    }

rejects = {}
for asset, expected in (
    ("../webframe.json", -4),
    ("webframe.json", -4),
    ("/index.html", -4),
    ("", -4),
    ("missing.html", -3),
):
    result = lib.nifeweb_host_load(host, asset.encode())
    rejects[asset] = int(result)
    if result != expected:
        fail(f"host_load rejected {asset!r} with {result}, expected {expected}: {last_error(host)}")

if lib.nifeweb_host_load(host, initial_path.encode()) != 0:
    fail("host_load(" + initial_path + ") failed: " + last_error(host))

events = []
loaded_paths = []
finished = None
deadline = time.monotonic() + 20.0
while time.monotonic() < deadline and finished is None:
    waited = lib.nifeweb_host_wait(host, 200)
    if waited < 0:
        fail(f"host_wait failed: {waited}")
    if waited == 0:
        continue
    while True:
        event_buf = ctypes.create_string_buffer(1024)
        written = lib.nifeweb_poll_event(
            host, ctypes.cast(event_buf, ctypes.c_void_p), 1024
        )
        if written == 0:
            break
        if written < 0:
            fail(f"poll_event failed: {written}")
        raw = event_buf.raw[:written]
        if len(raw) < 16:
            fail("short event frame")
        total, kind, flags, request_id = struct.unpack_from("<IHHQ", raw, 0)
        if total != written or flags != 0:
            fail(f"invalid event frame total={total} written={written} flags={flags}")
        payload = raw[16:total]
        events.append({
            "kind": int(kind),
            "total": int(total),
            "flags": int(flags),
            "request_id": int(request_id),
            "payload": payload.decode("utf-8", errors="replace"),
        })
        if kind == 2:
            path_text = payload.decode("utf-8", errors="replace")
            loaded_paths.append(path_text)
            if path_text == expected_path:
                finished = path_text
                break
            if path_text.startswith(fail_prefix):
                fail(f"runtime probe navigated to failure page: {path_text}")
            continue
        if kind == 3:
            fail("LOAD_FAILED event: " + payload.decode("utf-8", errors="replace"))
        if kind == 5:
            fail("HOST_ERROR event: " + payload.decode("utf-8", errors="replace"))

if finished != expected_path:
    fail(f"timeout waiting for LOAD_FINISHED {expected_path} (last={events!r})")

metrics_buf = ctypes.create_string_buffer(8192)
metrics_len = lib.nifeweb_metrics(host, metrics_buf, 8192)
if metrics_len < 0:
    fail(f"metrics failed: {metrics_len}")
metrics = json.loads(metrics_buf.value.decode("utf-8"))


def process_tree(root_pid):
    pids = {root_pid}
    changed = True
    while changed:
        changed = False
        try:
            entries = os.listdir("/proc")
        except OSError:
            break
        for entry in entries:
            if not entry.isdigit():
                continue
            pid = int(entry)
            if pid in pids:
                continue
            try:
                stat = open(f"/proc/{pid}/stat").read()
            except OSError:
                continue
            close = stat.rfind(")")
            if close < 0:
                continue
            fields = stat[close + 2:].split()
            if len(fields) > 1 and int(fields[1]) in pids:
                pids.add(pid)
                changed = True
    return pids


pids = process_tree(os.getpid())
inodes = set()
for pid in pids:
    try:
        fds = os.listdir(f"/proc/{pid}/fd")
    except OSError:
        continue
    for fd in fds:
        try:
            target = os.readlink(f"/proc/{pid}/fd/{fd}")
        except OSError:
            continue
        if target.startswith("socket:[") and target.endswith("]"):
            inodes.add(target[8:-1])

listening_tcp = []
for path, proto in (("/proc/net/tcp", "tcp"), ("/proc/net/tcp6", "tcp6")):
    try:
        lines = open(path).read().splitlines()[1:]
    except OSError:
        continue
    for line in lines:
        fields = line.split()
        if len(fields) > 9 and fields[3] == "0A" and fields[9] in inodes:
            listening_tcp.append({"proto": proto, "local": fields[1], "inode": fields[9]})

lib.nifeweb_host_destroy(host)
lib.nifeweb_host_destroy(host)
result = {
    "ok": True,
    "abi_version": int(abi),
    "load_finished": True,
    "initial_path": initial_path,
    "expected_path": expected_path,
    "finished_path": finished,
    "loaded_paths": loaded_paths,
    "events": events,
    "rejects": rejects,
    "metrics": metrics,
    "listening_tcp": listening_tcp,
    "process_count": len(pids),
    "popup_probe": popup_probe,
}
print("WEBFRAME_PROBE_JSON:" + json.dumps(result, sort_keys=True))
"""


def runtime_probe(helper: Path, pack: Path, cwd: Path, env: dict[str, str], work: Path,
                  initial_path: str = "index.html",
                  expected_path: str = "index.html",
                  fail_prefix: str = "fail.html",
                  allow_scripted_popups: bool = False) -> dict:
    script = work / "runtime_probe.py"
    if not script.exists():
        script.write_text(RUNTIME_PROBE_SOURCE, encoding="utf-8")
    args = [sys.executable, str(script), str(helper), str(pack), initial_path, expected_path,
            fail_prefix]
    if allow_scripted_popups:
        args.append("popups")
    proc = run_cmd(args, cwd, env=env, check_status=False, timeout=90)
    if proc.returncode != 0:
        raise AssertionError(
            f"runtime helper probe failed ({proc.returncode})\n"
            f"stdout:\n{proc.stdout.decode(errors='replace')}\n"
            f"stderr:\n{proc.stderr.decode(errors='replace')}"
        )
    for line in proc.stdout.decode(errors="replace").splitlines():
        if line.startswith("WEBFRAME_PROBE_JSON:"):
            return json.loads(line[len("WEBFRAME_PROBE_JSON:"):])
    raise AssertionError(f"runtime helper probe printed no JSON: {proc.stdout!r}")


def find_executable(env_name: str, names: tuple[str, ...], fallback: Path) -> Path | None:
    override = os.environ.get(env_name)
    if override and Path(override).is_file():
        return Path(override)
    for name in names:
        found = shutil.which(name)
        if found:
            return Path(found)
    if fallback.is_file() and os.access(fallback, os.X_OK):
        return fallback
    return None


def find_display_tools() -> tuple[Path | None, Path | None]:
    xvfb = find_executable("NIFE_XVFB", ("Xvfb",), EXTRACTED_TOOLS / "Xvfb")
    xauth = find_executable("NIFE_XAUTH", ("xauth",), EXTRACTED_TOOLS / "xauth")
    return xvfb, xauth


def runtime_prerequisites(build_dir: Path) -> tuple[Path, Path, Path]:
    if platform.system() != "Linux":
        raise SkipCheck(f"Linux WebFrame runtime requires Linux (host is {platform.system()})")
    helper = build_dir / "share" / "nife" / "native" / "linux-x64" / "libnifeweb.so"
    if not helper.is_file():
        raise SkipCheck(f"staged Linux helper is missing: {helper}")
    needed = elf_needed(helper)
    if "libwebkit2gtk-4.1.so.0" not in needed or "libgtk-3.so.0" not in needed:
        raise SkipCheck("staged libnifeweb.so is the unsupported stub (no WebKitGTK 4.1/GTK 3 backend)")
    try:
        ctypes.CDLL(str(helper))
    except OSError as exc:
        raise SkipCheck(f"WebKitGTK/GTK runtime unavailable: {exc}") from exc
    xvfb, xauth = find_display_tools()
    if not xvfb or not xauth:
        raise SkipCheck(f"isolated display tools unavailable (Xvfb={xvfb}, xauth={xauth})")
    return helper, xvfb, xauth


class PrivateXvfb:
    def __init__(self, xvfb: Path, xauth: Path, root: Path):
        self.xvfb = xvfb
        self.xauth = xauth
        self.root = root
        self.proc: subprocess.Popen | None = None
        self.display: int | None = None
        self.env: dict[str, str] | None = None
        self.log_path = root / "xvfb.log"
        self.auth_path = root / "xauth"

    def __enter__(self) -> dict[str, str]:
        self.root.mkdir(parents=True, exist_ok=True)
        for _ in range(100):
            candidate = secrets.randbelow(800) + 100
            if (not Path(f"/tmp/.X11-unix/X{candidate}").exists() and
                    not Path(f"/tmp/.X{candidate}-lock").exists()):
                self.display = candidate
                break
        if self.display is None:
            raise SkipCheck("could not reserve a private X display number")
        cookie = secrets.token_hex(16)
        xauth_env = sanitized_env()
        created = subprocess.run(
            [str(self.xauth), "-f", str(self.auth_path), "add", f":{self.display}", ".", cookie],
            env=xauth_env, capture_output=True, timeout=15,
        )
        if created.returncode != 0 or not self.auth_path.exists():
            raise SkipCheck(f"xauth failed: {created.stderr.decode(errors='replace').strip()}")
        runtime_dir = self.root / "run"
        runtime_dir.mkdir(mode=0o700, exist_ok=True)
        xvfb_env = sanitized_env()
        lib_paths = [str(EXTRACTED_LIBS)] if EXTRACTED_LIBS.is_dir() else []
        if xvfb_env.get("LD_LIBRARY_PATH"):
            lib_paths.append(xvfb_env["LD_LIBRARY_PATH"])
        if lib_paths:
            xvfb_env["LD_LIBRARY_PATH"] = os.pathsep.join(lib_paths)
        xvfb_env["XDG_RUNTIME_DIR"] = str(runtime_dir)
        log_file = open(self.log_path, "wb")
        try:
            self.proc = subprocess.Popen(
                [str(self.xvfb), f":{self.display}", "-screen", "0", "1280x800x24",
                 "-nolisten", "tcp", "-auth", str(self.auth_path)],
                cwd=str(self.root), env=xvfb_env, stdout=log_file, stderr=subprocess.STDOUT,
            )
        finally:
            log_file.close()
        socket_path = Path(f"/tmp/.X11-unix/X{self.display}")
        deadline = time.monotonic() + 10.0
        ready = False
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                break
            if socket_path.exists():
                ready = True
                break
            time.sleep(0.05)
        if not ready:
            self._stop()
            detail = self.log_path.read_text(encoding="utf-8", errors="replace")[-500:]
            raise SkipCheck(f"Xvfb failed to start on :{self.display}: {detail.strip()}")
        self.env = sanitized_env()
        self.env.update({
            "DISPLAY": f":{self.display}",
            "XAUTHORITY": str(self.auth_path),
            "XDG_RUNTIME_DIR": str(runtime_dir),
        })
        return self.env

    def _stop(self) -> None:
        if self.proc is not None and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                with contextlib.suppress(subprocess.TimeoutExpired):
                    self.proc.wait(timeout=5)

    def __exit__(self, exc_type, exc, tb) -> None:
        self._stop()


def validate_runtime_probe(info: dict, pack: Path, expected_path: str = "index.html",
                           expected_entries: int = 3, min_asset_requests: int = 1) -> None:
    check(info.get("ok") is True, f"runtime probe failed: {info}")
    check(info.get("abi_version") == 3, "runtime helper ABI version mismatch")
    check(info.get("load_finished") is True and info.get("finished_path") == expected_path,
          f"runtime probe missing LOAD_FINISHED {expected_path}: {info}")
    kinds = [event["kind"] for event in info["events"]]
    check(1 in kinds and 2 in kinds, f"expected LOAD_STARTED and LOAD_FINISHED events: {kinds}")
    finished_paths = [e["payload"] for e in info["events"] if e["kind"] == 2]
    check(expected_path in finished_paths, f"missing expected LOAD_FINISHED payload: {finished_paths}")
    for event in info["events"]:
        check(event["flags"] == 0 and event["request_id"] == 0,
              f"unexpected event flags/request_id: {event}")
        check(event["total"] == 16 + len(event["payload"]),
              f"event total_size mismatch: {event}")
    expected_rejects = {
        "../webframe.json": -4,
        "webframe.json": -4,
        "/index.html": -4,
        "": -4,
        "missing.html": -3,
    }
    check(info["rejects"] == expected_rejects, f"unexpected reject results: {info['rejects']}")
    metrics = info["metrics"]
    check(metrics.get("abi_version") == 3, "helper metrics ABI version mismatch")
    check(metrics.get("pack_entries") == expected_entries and
          metrics.get("pack_bytes") == pack.stat().st_size,
          f"helper metrics pack counts mismatch: {metrics}")
    check(metrics.get("asset_copies") == 0, f"helper copied asset bytes: {metrics}")
    check(metrics.get("events_dropped") == 0, f"helper dropped events: {metrics}")
    check(metrics.get("asset_requests", 0) >= min_asset_requests and
          metrics.get("asset_bytes", 0) > 0,
          f"helper did not serve expected assets: {metrics}")
    check(info["listening_tcp"] == [], f"helper process tree opened a listening TCP socket: {info['listening_tcp']}")


TINY_PNG = base64.b64decode(
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII="
)
SECURITY_FAILURE_PAGES = (
    "inline-script",
    "remote-script",
    "inline-style",
    "connect-src",
    "popup-remote",
    "popup-local",
    "asset-reject",
    "unexpected",
)


@contextlib.contextmanager
def loopback_deny_server():
    """Loopback-only probe server; any hit proved denied traffic escaped policy."""
    hits: list[str] = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            hits.append(self.path)
            if self.path.endswith(".js"):
                body = b'document.documentElement.setAttribute("data-remote-script","ran");'
                content_type = "text/javascript; charset=utf-8"
            else:
                body = b'<!DOCTYPE html><html lang="en"><body><h1>remote</h1></body></html>\n'
                content_type = "text/html; charset=utf-8"
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, _format, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    thread = threading.Thread(
        target=server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True
    )
    thread.start()
    try:
        yield server.server_address[1], hits
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)


def write_security_fixture(project: Path, remote_page: str, remote_script: str) -> None:
    web = project / "web"
    (web / "index.html").write_text(
        '<!DOCTYPE html>\n<html lang="en"><head><meta charset="utf-8">\n'
        '<link rel="stylesheet" href="app.css">\n'
        '<style>#csp-inline-style { color: rgb(9, 9, 9); }</style>\n'
        f'<script src="{remote_script}"></script>\n'
        '</head><body>\n'
        '<div id="csp-inline-style">x</div>\n'
        '<script>document.documentElement.setAttribute("data-inline-script", "ran");</script>\n'
        '<img id="invalid-query" data-invalid-asset src="nife://app/tiny.png?bad=1">\n'
        '<img id="invalid-encoded" data-invalid-asset src="nife://app/%2e%2e%2ftiny.png">\n'
        '<img id="invalid-manifest" data-invalid-asset src="nife://app/webframe.json">\n'
        '<img id="invalid-missing" data-invalid-asset src="nife://app/missing.png">\n'
        '<script src="app.js"></script>\n'
        '</body></html>\n',
        encoding="utf-8")
    (web / "app.css").write_text("#csp-inline-style { color: rgb(1, 2, 3); }\n", encoding="utf-8")
    js = r'''"use strict";
(async () => {
  const timer = setTimeout(() => {
    window.location.replace("security-fail-unexpected.html");
  }, 8000);
  const failures = [];
  if (document.documentElement.hasAttribute("data-inline-script")) failures.push("inline-script");
  if (document.documentElement.hasAttribute("data-remote-script")) failures.push("remote-script");
  const styleProbe = document.getElementById("csp-inline-style");
  if (!styleProbe || window.getComputedStyle(styleProbe).color !== "rgb(1, 2, 3)") {
    failures.push("inline-style");
  }
  const probes = Array.from(document.querySelectorAll("img[data-invalid-asset]"));
  if (probes.length !== 4) failures.push("asset-reject");
  const probeResults = await Promise.all(probes.map(async (img) => {
    let decoded = true;
    try {
      await img.decode();
    } catch (error) {
      decoded = false;
    }
    return { id: img.id, decoded: decoded, naturalWidth: img.naturalWidth };
  }));
  if (!probeResults.every((result) => !result.decoded && result.naturalWidth === 0)) {
    failures.push("asset-reject");
  }
  let connectBlocked = false;
  try {
    await fetch("__REMOTE_PAGE__", { mode: "no-cors", cache: "no-store" });
  } catch (error) {
    connectBlocked = true;
  }
  if (!connectBlocked) failures.push("connect-src");
  let remotePopup = null;
  let localPopup = null;
  try { remotePopup = window.open("__REMOTE_PAGE__", "_blank"); } catch (error) {}
  try { localPopup = window.open("nife://app/ok.html", "_blank"); } catch (error) {}
  if (remotePopup != null) {
    try { remotePopup.close(); } catch (error) {}
    failures.push("popup-remote");
  }
  if (localPopup != null) {
    try { localPopup.close(); } catch (error) {}
    failures.push("popup-local");
  }
  if (failures.length > 0) {
    clearTimeout(timer);
    window.location.replace("security-fail-" + failures[0] + ".html");
    return;
  }
  // Remote top-level navigation must be denied by policy. If allowed, this document
  // unloads and the loopback server records the request instead of loading ok.html.
  window.location.href = "__REMOTE_PAGE__";
  setTimeout(() => {
    clearTimeout(timer);
    window.location.replace("ok.html");
  }, 1000);
})().catch(() => {
  window.location.replace("security-fail-unexpected.html");
});
'''.replace("__REMOTE_PAGE__", remote_page)
    (web / "app.js").write_text(js, encoding="utf-8")
    (web / "tiny.png").write_bytes(TINY_PNG)
    (web / "ok.html").write_text(
        '<!DOCTYPE html><html lang="en"><body><h1 id="ok">ok</h1></body></html>\n',
        encoding="utf-8")
    for reason in SECURITY_FAILURE_PAGES:
        (web / f"security-fail-{reason}.html").write_text(
            '<!DOCTYPE html><html lang="en"><body><h1 id="security-fail">security failure</h1>'
            '</body></html>\n',
            encoding="utf-8")


BRIDGE_PROBE_SOURCE = r"""import ctypes
import json
import struct
import sys
import time

helper_path, pack_path = sys.argv[1], sys.argv[2]


def fail(message):
    print(message, file=sys.stderr)
    sys.exit(1)


try:
    lib = ctypes.CDLL(helper_path)
except OSError as exc:
    fail(f"cannot load helper: {exc}")

lib.nifeweb_abi_version.restype = ctypes.c_int32
lib.nifeweb_host_create.argtypes = [ctypes.c_char_p, ctypes.c_int32, ctypes.c_int32, ctypes.c_char_p]
lib.nifeweb_host_create.restype = ctypes.c_uint64
lib.nifeweb_host_load.argtypes = [ctypes.c_uint64, ctypes.c_char_p]
lib.nifeweb_host_load.restype = ctypes.c_int32
lib.nifeweb_host_wait.argtypes = [ctypes.c_uint64, ctypes.c_int32]
lib.nifeweb_host_wait.restype = ctypes.c_int32
lib.nifeweb_poll_event.argtypes = [ctypes.c_uint64, ctypes.c_void_p, ctypes.c_int32]
lib.nifeweb_poll_event.restype = ctypes.c_int32
lib.nifeweb_host_poll_message.argtypes = [ctypes.c_uint64, ctypes.c_void_p, ctypes.c_int32]
lib.nifeweb_host_poll_message.restype = ctypes.c_int32
lib.nifeweb_host_send_buffer.argtypes = [ctypes.c_uint64, ctypes.c_void_p, ctypes.c_int32]
lib.nifeweb_host_send_buffer.restype = ctypes.c_int32
lib.nifeweb_last_error.argtypes = [ctypes.c_uint64, ctypes.c_char_p, ctypes.c_int32]
lib.nifeweb_last_error.restype = ctypes.c_int32
lib.nifeweb_host_destroy.argtypes = [ctypes.c_uint64]
lib.nifeweb_host_destroy.restype = None

if lib.nifeweb_abi_version() != 3:
    fail("ABI version mismatch")


def last_error(handle):
    buf = ctypes.create_string_buffer(1024)
    length = lib.nifeweb_last_error(handle, buf, 1024)
    if length < 0:
        return f"<error {length}>"
    return buf.value.decode("utf-8", errors="replace")


def send_bytes(handle, data, length=None):
    if length is None:
        length = len(data) if data is not None else 0
    if data is None:
        return int(lib.nifeweb_host_send_buffer(handle, None, length))
    holder = ctypes.create_string_buffer(data)
    return int(lib.nifeweb_host_send_buffer(
        handle, ctypes.cast(holder, ctypes.c_void_p), length))


def poll_event(handle):
    buf = ctypes.create_string_buffer(1024)
    written = lib.nifeweb_poll_event(handle, ctypes.cast(buf, ctypes.c_void_p), 1024)
    if written <= 0:
        return int(written), None
    raw = buf.raw[:written]
    total, kind, flags, request_id = struct.unpack_from("<IHHQ", raw, 0)
    if total != written or flags != 0:
        fail(f"malformed event frame total={total} written={written} flags={flags}")
    return int(written), {
        "kind": int(kind),
        "total": int(total),
        "flags": int(flags),
        "request_id": int(request_id),
        "payload": raw[16:total].decode("utf-8", errors="replace"),
    }


host = lib.nifeweb_host_create(b"WebFrame Bridge Probe", 480, 320, pack_path.encode())
if host == 0:
    fail("host_create failed: " + last_error(0))

checks = []

# Bridge send before any page load must fail cleanly; poll has no message.
early = send_bytes(host, b"early")
if early >= 0:
    fail(f"send before load returned {early}")
checks.append("send-before-load")
big_buf = ctypes.create_string_buffer(65537)
if lib.nifeweb_host_poll_message(host, ctypes.cast(big_buf, ctypes.c_void_p), 65537) != 0:
    fail("poll_message before load did not return 0")
if lib.nifeweb_host_poll_message(host, None, 64) != -1:
    fail("poll_message(null out) must return -1")
if lib.nifeweb_host_poll_message(host, ctypes.cast(big_buf, ctypes.c_void_p), -1) != -1:
    fail("poll_message(negative capacity) must return -1")
if lib.nifeweb_host_poll_message(0, ctypes.cast(big_buf, ctypes.c_void_p), 64) != -1:
    fail("poll_message(0) must return -1")
for label, result, expected in (
    ("null-data", send_bytes(host, None, 1), -1),
    ("negative-length", send_bytes(host, b"x", -1), -1),
    ("too-long", send_bytes(host, b"x" * 65537), -1),
    ("invalid-utf8", send_bytes(host, b"\xff", 1), -1),
    ("embedded-nul", send_bytes(host, b"a\x00b", 3), -1),
    ("invalid-host", int(lib.nifeweb_host_send_buffer(0, ctypes.cast(big_buf, ctypes.c_void_p), 1)), -1),
):
    if result != expected:
        fail(f"send_buffer {label} returned {result}, expected {expected}")
checks.append("invalid-args")

if lib.nifeweb_host_load(host, b"index.html") != 0:
    fail("initial host_load failed: " + last_error(host))
during = send_bytes(host, b"during-load")
if during >= 0:
    fail(f"send during load returned {during}")
checks.append("send-during-load")

events = []
messages = []


def pump():
    while True:
        written, event = poll_event(host)
        if written == 0:
            break
        if written < 0:
            fail(f"poll_event failed: {written}")
        events.append(event)
    while True:
        written = lib.nifeweb_host_poll_message(
            host, ctypes.cast(big_buf, ctypes.c_void_p), 65537)
        if written == 0:
            break
        if written < 0:
            fail(f"poll_message failed: {written}")
        messages.append(big_buf.raw[:written].decode("utf-8"))
        if big_buf.raw[written] != 0:
            fail("poll_message missing NUL terminator")


def wait_for(predicate, timeout, label):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return
        waited = lib.nifeweb_host_wait(host, 100)
        if waited < 0:
            fail(f"host_wait failed while waiting for {label}: {waited}")
        if waited == 0:
            continue
        pump()
    if not predicate():
        fail(f"timeout waiting for {label}: messages={messages[-4:]!r} events={events[-4:]!r}")


wait_for(lambda: any(e["kind"] == 2 and e["payload"] == "index.html" for e in events),
         15, "LOAD_FINISHED")
wait_for(lambda: "hello from page" in messages and
         "window-api-ready" in messages, 10, "page hello and window api")
if any(message.startswith("__nife_window:") for message in messages):
    fail(f"reserved window message leaked into host queue: {messages!r}")
checks.append("js-to-host")
checks.append("window-bridge-api")


def send_and_expect(data, expected):
    messages.clear()
    result = send_bytes(host, data)
    if result != 0:
        fail(f"send_buffer returned {result}: {last_error(host)}")
    wait_for(lambda: len(messages) >= 1, 10, "host-to-js ack")
    if messages != [expected]:
        fail(f"unexpected ack: {messages!r} expected {[expected]!r}")


payload_text = 'pong ✓ "quoted" \\line\nnext\ttab\u2028\u2029'
send_and_expect(payload_text.encode("utf-8"),
                "ack:reply:" + payload_text + "|status:handled")
checks.append("escaped-utf8-roundtrip")

# Tiny poll buffer returns -5 and leaves the message queued for a retry.
messages.clear()
if send_bytes(host, b"small-buffer-check") != 0:
    fail("send small-buffer-check failed")
tiny = ctypes.create_string_buffer(8)
expected_small = b"ack:reply:small-buffer-check|status:handled"
got_too_small = False
deadline = time.monotonic() + 10
while time.monotonic() < deadline:
    waited = lib.nifeweb_host_wait(host, 100)
    if waited < 0:
        fail(f"host_wait failed: {waited}")
    if waited == 0:
        continue
    result = lib.nifeweb_host_poll_message(host, ctypes.cast(tiny, ctypes.c_void_p), 4)
    if result == 0:
        continue
    if result != -5:
        fail(f"poll_message with tiny buffer returned {result}, expected -5")
    if tiny.raw[0] != 0:
        fail("poll_message too-small did not NUL-terminate buffer")
    got_too_small = True
    break
if not got_too_small:
    fail("never observed -5 for too-small poll_message")
retry = ctypes.create_string_buffer(65537)
written = lib.nifeweb_host_poll_message(host, ctypes.cast(retry, ctypes.c_void_p), 65537)
if written != len(expected_small) or retry.raw[:written] != expected_small:
    fail(f"queued message lost after -5: written={written} bytes={retry.raw[:max(written, 0)]!r}")
if lib.nifeweb_host_poll_message(host, ctypes.cast(retry, ctypes.c_void_p), 65537) != 0:
    fail("message remained queued after successful poll")
checks.append("poll-too-small-keeps-queued")

send_and_expect(b"", "ack:reply:|status:handled")
checks.append("empty-host-message")

send_and_expect(b"z" * 65536, "big-len:65536|same:true")
checks.append("max-host-message")

messages.clear()
if send_bytes(host, b"__cap__") != 0:
    fail("send __cap__ failed")
wait_for(lambda: "cap-sentinel" in messages, 20, "JS cap sentinel")
expected_cap = ["x" * 65536, "cap-sentinel"]
if messages != expected_cap:
    fail(f"unexpected JS message cap behavior: lengths={[len(m) for m in messages]!r}")
checks.append("js-message-cap")

messages.clear()
accepted = 0
for _ in range(33):
    result = send_bytes(host, b"z" * 65536)
    if result == -6 and "send queue full" in last_error(host):
        break
    if result != 0:
        fail(f"unexpected burst send result: {result}")
    accepted += 1
if not 0 < accepted <= 32:
    fail(f"unbounded or stalled send queue: {accepted}")
wait_for(lambda: len(messages) == accepted, 15, "burst acknowledgments")
send_and_expect(b"resumed", "ack:reply:resumed|status:handled")
checks.append("bounded-host-queue")

# Reload re-injects the bridge script and keeps the native handler working.
events.clear()
messages.clear()
if lib.nifeweb_host_load(host, b"index.html") != 0:
    fail("reload host_load failed: " + last_error(host))
wait_for(lambda: any(e["kind"] == 2 and e["payload"] == "index.html" for e in events),
         15, "reload LOAD_FINISHED")
wait_for(lambda: "hello from page" in messages, 10, "reload hello")
send_and_expect(b"after-reload", "ack:reply:after-reload|status:handled")
checks.append("reload")

# Close lifecycle: GTK window close queues CLOSE_REQUESTED and wakes waits.
class GList(ctypes.Structure):
    pass

GList._fields_ = [
    ("data", ctypes.c_void_p),
    ("next", ctypes.POINTER(GList)),
    ("prev", ctypes.POINTER(GList)),
]

gtk = ctypes.CDLL("libgtk-3.so.0")
gtk.gtk_window_list_toplevels.restype = ctypes.POINTER(GList)
gtk.gtk_window_get_title.argtypes = [ctypes.c_void_p]
gtk.gtk_window_get_title.restype = ctypes.c_char_p
gtk.gtk_window_close.argtypes = [ctypes.c_void_p]
gtk.gtk_window_close.restype = None

window = None
node = gtk.gtk_window_list_toplevels()
while node:
    candidate = node.contents.data
    if gtk.gtk_window_get_title(candidate) == b"WebFrame Bridge Probe":
        window = candidate
        break
    node = node.contents.next
if not window:
    fail("could not find bridge probe GtkWindow")

events.clear()
started = time.monotonic()
gtk.gtk_window_close(window)
waited = lib.nifeweb_host_wait(host, 3000)
elapsed = time.monotonic() - started
if waited != 1:
    fail(f"host_wait after close returned {waited}")
if elapsed > 2.0:
    fail(f"host_wait after close blocked too long: {elapsed}")
found_close = False
deadline = time.monotonic() + 3.0
while time.monotonic() < deadline and not found_close:
    written, event = poll_event(host)
    if written > 0:
        events.append(event)
        if event["kind"] == 4:
            found_close = True
        continue
    if written < 0:
        fail(f"poll_event failed after close: {written}")
    again = lib.nifeweb_host_wait(host, 100)
    if again < 0:
        fail(f"host_wait failed after close: {again}")
if not found_close:
    fail(f"CLOSE_REQUESTED event missing: {events!r}")
if send_bytes(host, b"after-close") >= 0:
    fail("send after close unexpectedly succeeded")
checks.append("close-lifecycle")

# Destroy lifecycle: handle invalidated, repeated destroy ignored.
lib.nifeweb_host_destroy(host)
if lib.nifeweb_host_poll_message(host, ctypes.cast(big_buf, ctypes.c_void_p), 65537) != -1:
    fail("poll_message after destroy must return -1")
if send_bytes(host, b"after-destroy") != -1:
    fail("send_buffer after destroy must return -1")
if lib.nifeweb_host_wait(host, 0) != -1:
    fail("host_wait after destroy must return -1")
lib.nifeweb_host_destroy(host)
if lib.nifeweb_host_wait(host, 0) != -1:
    fail("host_wait after double destroy must return -1")
checks.append("destroy-lifecycle")

print("WEBFRAME_BRIDGE_PROBE_JSON:" + json.dumps({"ok": True, "checks": checks}, sort_keys=True))
"""


WINDOW_PROBE_SOURCE = r"""import ctypes
import json
import struct
import sys
import time

helper_path, pack_path = sys.argv[1], sys.argv[2]


def fail(message):
    print(message, file=sys.stderr)
    sys.exit(1)


try:
    lib = ctypes.CDLL(helper_path)
except OSError as exc:
    fail(f"cannot load helper: {exc}")

lib.nifeweb_abi_version.restype = ctypes.c_int32
lib.nifeweb_host_create.argtypes = [ctypes.c_char_p, ctypes.c_int32, ctypes.c_int32, ctypes.c_char_p]
lib.nifeweb_host_create.restype = ctypes.c_uint64
lib.nifeweb_host_load.argtypes = [ctypes.c_uint64, ctypes.c_char_p]
lib.nifeweb_host_load.restype = ctypes.c_int32
lib.nifeweb_host_wait.argtypes = [ctypes.c_uint64, ctypes.c_int32]
lib.nifeweb_host_wait.restype = ctypes.c_int32
lib.nifeweb_poll_event.argtypes = [ctypes.c_uint64, ctypes.c_void_p, ctypes.c_int32]
lib.nifeweb_poll_event.restype = ctypes.c_int32
lib.nifeweb_last_error.argtypes = [ctypes.c_uint64, ctypes.c_char_p, ctypes.c_int32]
lib.nifeweb_last_error.restype = ctypes.c_int32
lib.nifeweb_metrics.argtypes = [ctypes.c_uint64, ctypes.c_char_p, ctypes.c_int32]
lib.nifeweb_metrics.restype = ctypes.c_int32
lib.nifeweb_host_destroy.argtypes = [ctypes.c_uint64]
lib.nifeweb_host_destroy.restype = None
lib.nifeweb_window_set_decorations.argtypes = [ctypes.c_uint64, ctypes.c_int32]
lib.nifeweb_window_set_decorations.restype = ctypes.c_int32
lib.nifeweb_window_set_title.argtypes = [ctypes.c_uint64, ctypes.c_char_p]
lib.nifeweb_window_set_title.restype = ctypes.c_int32
lib.nifeweb_window_minimize.argtypes = [ctypes.c_uint64]
lib.nifeweb_window_minimize.restype = ctypes.c_int32
lib.nifeweb_window_toggle_maximize.argtypes = [ctypes.c_uint64]
lib.nifeweb_window_toggle_maximize.restype = ctypes.c_int32
lib.nifeweb_window_begin_move.argtypes = [ctypes.c_uint64]
lib.nifeweb_window_begin_move.restype = ctypes.c_int32
lib.nifeweb_window_request_close.argtypes = [ctypes.c_uint64]
lib.nifeweb_window_request_close.restype = ctypes.c_int32
lib.nifeweb_window_begin_resize.argtypes = [ctypes.c_uint64, ctypes.c_int32]
lib.nifeweb_window_begin_resize.restype = ctypes.c_int32

if lib.nifeweb_abi_version() != 3:
    fail("ABI version mismatch")


def last_error(handle):
    buf = ctypes.create_string_buffer(1024)
    length = lib.nifeweb_last_error(handle, buf, 1024)
    if length < 0:
        return f"<error {length}>"
    return buf.value.decode("utf-8", errors="replace")


def metrics(handle):
    buf = ctypes.create_string_buffer(8192)
    length = lib.nifeweb_metrics(handle, buf, 8192)
    if length < 0:
        return None
    return json.loads(buf.value.decode("utf-8"))


def poll_events(handle):
    events = []
    while True:
        buf = ctypes.create_string_buffer(1024)
        written = lib.nifeweb_poll_event(handle, ctypes.cast(buf, ctypes.c_void_p), 1024)
        if written == 0:
            return events
        if written < 0:
            fail(f"poll_event failed: {written}")
        raw = buf.raw[:written]
        total, kind, flags, request_id = struct.unpack_from("<IHHQ", raw, 0)
        if total != written or flags != 0:
            fail(f"invalid event frame total={total} written={written} flags={flags}")
        events.append({"kind": int(kind), "total": int(total),
                       "request_id": int(request_id)})


class GList(ctypes.Structure):
    pass


GList._fields_ = [
    ("data", ctypes.c_void_p),
    ("next", ctypes.POINTER(GList)),
    ("prev", ctypes.POINTER(GList)),
]

gtk = ctypes.CDLL("libgtk-3.so.0")
gtk.gtk_window_list_toplevels.restype = ctypes.POINTER(GList)
gtk.gtk_window_get_title.argtypes = [ctypes.c_void_p]
gtk.gtk_window_get_title.restype = ctypes.c_char_p
gtk.gtk_window_get_decorated.argtypes = [ctypes.c_void_p]
gtk.gtk_window_get_decorated.restype = ctypes.c_int
gtk.gtk_widget_get_visible.argtypes = [ctypes.c_void_p]
gtk.gtk_widget_get_visible.restype = ctypes.c_int


def find_window(title):
    node = gtk.gtk_window_list_toplevels()
    while node:
        window = node.contents.data
        if gtk.gtk_window_get_title(window) == title:
            return window
        node = node.contents.next
    return None


checks = []
host = lib.nifeweb_host_create(b"Window Probe", 400, 300, pack_path.encode())
if host == 0:
    fail("host_create failed: " + last_error(0))
try:
    window = find_window(b"Window Probe")
    if not window:
        fail("could not find Window Probe GtkWindow")
    if lib.nifeweb_window_set_decorations(host, 0) != 0:
        fail("set_decorations(0) failed")
    if gtk.gtk_window_get_decorated(window):
        fail("window still decorated after set_decorations(0)")
    if lib.nifeweb_window_set_decorations(host, 1) != 0:
        fail("set_decorations(1) failed")
    if not gtk.gtk_window_get_decorated(window):
        fail("window not decorated after set_decorations(1)")
    for bad in (2, -1):
        if lib.nifeweb_window_set_decorations(host, bad) != -1:
            fail(f"set_decorations({bad}) must return -1")
    checks.append("decorations")

    title = "Window Probe ✓ Renamed".encode("utf-8")
    if lib.nifeweb_window_set_title(host, title) != 0:
        fail("set_title failed")
    if gtk.gtk_window_get_title(window) != title:
        fail(f"window title mismatch: {gtk.gtk_window_get_title(window)!r}")
    for bad in (None, b"\xff", b"a" * 4097):
        if lib.nifeweb_window_set_title(host, bad) != -1:
            fail("invalid set_title must return -1")
    if gtk.gtk_window_get_title(window) != title:
        fail("invalid set_title changed the title")
    checks.append("title")

    for bad in (-1, 8):
        if lib.nifeweb_window_begin_resize(host, bad) != -1:
            fail(f"begin_resize({bad}) must return -1")
    if lib.nifeweb_window_begin_move(host) != 0:
        fail("begin_move failed")
    for edge in range(8):
        if lib.nifeweb_window_begin_resize(host, edge) != 0:
            fail(f"begin_resize({edge}) failed")
    if lib.nifeweb_window_toggle_maximize(host) != 0:
        fail("toggle_maximize failed")
    if lib.nifeweb_window_toggle_maximize(host) != 0:
        fail("second toggle_maximize failed")
    if lib.nifeweb_window_minimize(host) != 0:
        fail("minimize failed")
    checks.append("controls")

    info = metrics(host)
    if info is None or info.get("abi_version") != 3:
        fail(f"metrics ABI mismatch: {info}")
    checks.append("metrics")

    close_host = lib.nifeweb_host_create(b"Window Close Probe", 320, 240, pack_path.encode())
    if close_host == 0:
        fail("host_create for close probe failed: " + last_error(0))
    try:
        close_window = find_window(b"Window Close Probe")
        if not close_window:
            fail("could not find Window Close Probe GtkWindow")
        if lib.nifeweb_window_request_close(close_host) != 0:
            fail("window_request_close failed")
        if lib.nifeweb_host_wait(close_host, 3000) != 1:
            fail("window_request_close did not wake host_wait")
        events = poll_events(close_host)
        if sum(event["kind"] == 4 for event in events) != 1:
            fail(f"window_request_close CLOSE_REQUESTED count mismatch: {events}")
        if gtk.gtk_widget_get_visible(close_window):
            fail("window still visible after window_request_close")
        if metrics(close_host) is None:
            fail("host handle invalidated by window_request_close")
        if lib.nifeweb_window_request_close(close_host) != 0:
            fail("repeated window_request_close failed")
        if any(event["kind"] == 4 for event in poll_events(close_host)):
            fail("window_request_close queued duplicate CLOSE_REQUESTED")
        if lib.nifeweb_window_minimize(close_host) != -1:
            fail("closed window control must return -1")
    finally:
        lib.nifeweb_host_destroy(close_host)
    if metrics(close_host) is not None:
        fail("close probe handle survived destroy")
    checks.append("request-close")

    if lib.nifeweb_host_load(host, b"index.html") != 0:
        fail("host_load failed: " + last_error(host))
    close_seen = False
    deadline = time.monotonic() + 15.0
    while time.monotonic() < deadline and not close_seen:
        waited = lib.nifeweb_host_wait(host, 100)
        if waited < 0:
            fail(f"host_wait failed: {waited}")
        if waited == 0:
            continue
        for event in poll_events(host):
            if event["kind"] == 4:
                close_seen = True
            elif event["kind"] in (3, 5):
                fail(f"unexpected failure event: {event}")
    if not close_seen:
        fail("JS window.nife.window.close() did not queue CLOSE_REQUESTED")
    if gtk.gtk_widget_get_visible(window):
        fail("window still visible after JS window close")
    if metrics(host) is None:
        fail("host handle invalidated by JS window close")
    checks.append("js-window-close")
finally:
    lib.nifeweb_host_destroy(host)
if metrics(host) is not None:
    fail("window probe handle survived destroy")
checks.append("destroy")
print("WEBFRAME_WINDOW_PROBE_JSON:" + json.dumps({"ok": True, "checks": checks}, sort_keys=True))
"""


def runtime_oracle(args, pack_tool: Path, nifec: Path, build_dir: Path, work: Path) -> None:
    log("== webframe Linux runtime smoke ==")
    helper, xvfb, xauth = runtime_prerequisites(build_dir)
    runtime_root = work / "runtime"
    runtime_root.mkdir()
    project, pack = make_demo(pack_tool, runtime_root / "demo-work")
    linux_stage = build_dir / "share" / "nife" / "native" / "linux-x64"
    app_dir = runtime_root / "app"
    app = app_dir / "app"
    compile_scaffold(nifec, "linux-x64", app, project, linux_stage)
    check(app.is_file() and (app_dir / "libnifeweb.so").is_file(),
          "runtime scaffold or staged helper missing")
    with PrivateXvfb(xvfb, xauth, runtime_root / "x11") as env:
        proc = run_cmd([str(app), str(pack), "--test"], app_dir, env=env,
                       check_status=False, timeout=60)
        if proc.returncode != 0:
            raise AssertionError(
                f"Linux scaffold --test exited {proc.returncode}\n"
                f"stdout:\n{proc.stdout.decode(errors='replace')}\n"
                f"stderr:\n{proc.stderr.decode(errors='replace')}"
            )
        log("linux-x64: scaffold --test exit 0 (LOAD_FINISHED)")
        from webframe_bridge import browser
        browser(nifec, pack_tool, linux_stage, runtime_root / "typed", env)
        log("linux-x64: WebKit typed and binary round trips passed")
        missing_pack = runtime_root / "missing.nwap"
        proc = run_cmd([str(app), str(missing_pack), "--test"], app_dir, env=env,
                       check_status=False, timeout=60)
        check(proc.returncode == 4 and b"failed to open window or pack" in proc.stderr,
              f"scaffold missing pack expected exit 4: rc={proc.returncode} stderr={proc.stderr!r}")
        log("linux-x64: scaffold missing pack exits 4 (open failed)")
        info = runtime_probe(helper, pack, app_dir, env, runtime_root)
        validate_runtime_probe(info, pack)
        metrics = info["metrics"]
        log(
            "linux-x64: helper LOAD_FINISHED event verified; "
            f"rejects clean; asset_requests={metrics.get('asset_requests')} "
            f"asset_bytes={metrics.get('asset_bytes')} asset_copies={metrics.get('asset_copies')}; "
            "no listening TCP socket in process tree"
        )

        # Content-Type regression: with X-Content-Type-Options: nosniff, CSS and JS
        # must actually be applied. JS checks computed style and navigates to a
        # local pack entry only when the stylesheet and script both took effect.
        style_root = runtime_root / "style-probe"
        style_root.mkdir()
        style_project = style_root / "style-demo"
        run_cmd([pack_tool, "create", "style-demo", "--name", "Style Probe"], style_root, timeout=30)
        (style_project / "web" / "index.html").write_text(
            '<!DOCTYPE html>\n<html lang="en"><head><meta charset="utf-8">'
            '<link rel="stylesheet" href="app.css"></head>'
            '<body><div id="style-probe">x</div><script src="app.js"></script></body></html>\n',
            encoding="utf-8")
        (style_project / "web" / "app.css").write_text(
            "#style-probe { color: rgb(1, 2, 3); text-transform: uppercase; }\n",
            encoding="utf-8")
        (style_project / "web" / "app.js").write_text(
            '"use strict";\n'
            'const probe = document.getElementById("style-probe");\n'
            'const style = probe ? window.getComputedStyle(probe) : null;\n'
            'const cssApplied = style !== null && style.color === "rgb(1, 2, 3)" && '
            'style.textTransform === "uppercase";\n'
            'window.location.replace(cssApplied ? "ok.html" : "fail.html");\n',
            encoding="utf-8")
        (style_project / "web" / "ok.html").write_text(
            '<!DOCTYPE html><html lang="en"><body><h1 id="ok">ok</h1></body></html>\n',
            encoding="utf-8")
        (style_project / "web" / "fail.html").write_text(
            '<!DOCTYPE html><html lang="en"><body><h1 id="fail">fail</h1></body></html>\n',
            encoding="utf-8")
        style_pack = style_root / "style.nwap"
        run_cmd([pack_tool, "pack", "style-demo", "-o", str(style_pack)], style_root, timeout=30)
        style_info = runtime_probe(helper, style_pack, app_dir, env, runtime_root,
                                   "index.html", "ok.html")
        validate_runtime_probe(style_info, style_pack, expected_path="ok.html",
                               expected_entries=5, min_asset_requests=4)
        log("linux-x64: CSS/JS applied regression passed (computed style checked, navigated to ok.html)")

        # Security regression: invalid scheme requests must be rejected with
        # metrics.asset_rejects, CSP must block inline and remote execution plus
        # network fetches, and remote navigation/new-window requests must be denied.
        # Observable oracles: every invalid asset fails to decode, the remote URL
        # is loopback-only and receives zero requests, and the page still completes
        # a successful local navigation to ok.html.
        security_root = runtime_root / "security-probe"
        security_root.mkdir()
        with loopback_deny_server() as (port, hits):
            remote_base = f"http://127.0.0.1:{port}"
            remote_page = remote_base + "/remote.html"
            remote_script = remote_base + "/remote-script.js"
            run_cmd([pack_tool, "create", "security-demo", "--name", "Security Probe"],
                    security_root, timeout=30)
            security_project = security_root / "security-demo"
            write_security_fixture(security_project, remote_page, remote_script)
            security_pack = security_root / "security.nwap"
            run_cmd([pack_tool, "pack", "security-demo", "-o", str(security_pack)],
                    security_root, timeout=30)
            security_info = runtime_probe(
                helper, security_pack, app_dir, env, runtime_root,
                "index.html", "ok.html", fail_prefix="security-fail-",
                allow_scripted_popups=True)
            time.sleep(0.2)
            check(hits == [], f"denied policy traffic reached loopback server: {hits}")
        validate_runtime_probe(security_info, security_pack, expected_path="ok.html",
                               expected_entries=13, min_asset_requests=4)
        security_metrics = security_info["metrics"]
        invalid_assets = 4
        check(security_metrics.get("asset_rejects", 0) >= invalid_assets,
              f"invalid scheme asset requests were not rejected: {security_metrics}")
        check(security_info["loaded_paths"] == ["index.html", "ok.html"],
              f"unexpected navigation in security probe: {security_info['loaded_paths']}")
        popup_probe = security_info.get("popup_probe") or {}
        check(popup_probe.get("settings_after") is True,
              f"test-only popup setting was not enabled: {popup_probe}")
        popup_calls = popup_probe.get("create_calls", [])
        popup_uris = [call.get("uri") for call in popup_calls]
        popup_gestures = [call.get("user_gesture") for call in popup_calls]
        check(popup_uris == [remote_page, "nife://app/ok.html"],
              f"scripted popups were not delivered to WebKit create signal: {popup_calls}")
        log(
            "linux-x64: security regressions passed "
            f"(asset_rejects={security_metrics.get('asset_rejects')}; "
            "CSP inline/remote-script/connect-src enforced; remote navigation denied; "
            f"test popup setting {popup_probe.get('settings_before')}->"
            f"{popup_probe.get('settings_after')}; scripted popups delivered to create "
            f"signal and denied: {popup_uris} user_gesture={popup_gestures}; "
            "loopback hits=0; local control ok.html loaded)"
        )

        # ABI v3 bridge: JS -> host messages, host -> JS send, bounded caps,
        # poll-too-small requeue, reload, close lifecycle, destroy.
        bridge_root = runtime_root / "bridge-probe"
        bridge_root.mkdir()
        run_cmd([pack_tool, "create", "bridge-demo", "--name", "Bridge Probe"],
                bridge_root, timeout=30)
        bridge_project = bridge_root / "bridge-demo"
        (bridge_project / "web" / "index.html").write_text(
            '<!DOCTYPE html>\n<html lang="en"><head><meta charset="utf-8">'
            '<title>Bridge Probe</title></head><body>'
            '<div id="status">booting</div><div id="reply">none</div>'
            '<script src="app.js"></script></body></html>\n',
            encoding="utf-8")
        (bridge_project / "web" / "app.js").write_text(
            '"use strict";\n'
            '(function () {\n'
            '  var status = document.getElementById("status");\n'
            '  var reply = document.getElementById("reply");\n'
            '  if (!window.nife || typeof window.nife.send !== "function" ||\n'
            '      typeof window.__nifeReceive !== "function") {\n'
            '    status.textContent = "bridge-missing";\n'
            '    return;\n'
            '  }\n'
            '  var win = window.nife.window;\n'
            '  if (!win || typeof win.minimize !== "function" ||\n'
            '      typeof win.maximize !== "function" ||\n'
            '      typeof win.toggleMaximize !== "function" ||\n'
            '      typeof win.restore !== "function" ||\n'
            '      typeof win.close !== "function" ||\n'
            '      typeof win.drag !== "function" ||\n'
            '      typeof win.resize !== "function") {\n'
            '    status.textContent = "window-api-missing";\n'
            '    window.nife.send("window-api-missing");\n'
            '    return;\n'
            '  }\n'
            '  window.nife.onmessage = function (message) {\n'
            '    if (message === "__cap__") {\n'
            '      window.nife.send("x".repeat(65536));\n'
            '      window.nife.send("y".repeat(65537));\n'
            '      window.nife.send("✓".repeat(30000));\n'
            '      window.nife.send("a\\0b");\n'
            '      window.nife.send("");\n'
            '      window.nife.send("cap-sentinel");\n'
            '      return;\n'
            '    }\n'
            '    if (typeof message === "string" && message.length === 65536) {\n'
            '      status.textContent = "handled";\n'
            '      reply.textContent = "big";\n'
            '      window.nife.send("big-len:" + message.length + "|same:" + '
            '(message === "z".repeat(65536)));\n'
            '      return;\n'
            '    }\n'
            '    reply.textContent = "reply:" + message;\n'
            '    status.textContent = "handled";\n'
            '    window.nife.send("ack:" + reply.textContent + "|status:" + '
            'status.textContent);\n'
            '  };\n'
            '  status.textContent = "ready";\n'
            '  window.nife.send("hello from page");\n'
            '  window.nife.send("__nife_window:unknown");\n'
            '  window.nife.send("__nife_window:resize:9");\n'
            '  win.resize(-1);\n'
            '  win.resize(9);\n'
            '  window.nife.send("window-api-ready");\n'
            '})();\n',
            encoding="utf-8")
        bridge_pack = bridge_root / "bridge.nwap"
        run_cmd([pack_tool, "pack", "bridge-demo", "-o", str(bridge_pack)],
                bridge_root, timeout=30)
        bridge_script = runtime_root / "bridge_probe.py"
        bridge_script.write_text(BRIDGE_PROBE_SOURCE, encoding="utf-8")
        proc = run_cmd([sys.executable, str(bridge_script), str(helper),
                        str(bridge_pack)], app_dir, env=env, timeout=120)
        bridge_info = None
        for line in proc.stdout.decode(errors="replace").splitlines():
            if line.startswith("WEBFRAME_BRIDGE_PROBE_JSON:"):
                bridge_info = json.loads(line[len("WEBFRAME_BRIDGE_PROBE_JSON:"):])
        check(bridge_info is not None and bridge_info.get("ok") is True,
              f"bridge probe produced no success JSON: {proc.stdout!r} {proc.stderr!r}")
        check(bridge_info.get("checks") == [
            "send-before-load", "invalid-args", "send-during-load",
            "js-to-host", "window-bridge-api", "escaped-utf8-roundtrip",
            "poll-too-small-keeps-queued", "empty-host-message", "max-host-message",
            "js-message-cap", "bounded-host-queue", "reload", "close-lifecycle",
            "destroy-lifecycle",
        ], f"unexpected bridge probe checks: {bridge_info}")
        log("linux-x64: ABI v3 bridge probe passed "
            f"({len(bridge_info['checks'])} checks: {', '.join(bridge_info['checks'])})")

        # Window controls: native ABI calls plus JS window.nife.window.close().
        window_root = runtime_root / "window-probe"
        window_root.mkdir()
        run_cmd([pack_tool, "create", "window-demo", "--name", "Window Probe"],
                window_root, timeout=30)
        window_project = window_root / "window-demo"
        (window_project / "web" / "index.html").write_text(
            '<!DOCTYPE html>\n<html lang="en"><head><meta charset="utf-8">'
            '<title>Window Probe</title></head><body>'
            '<script src="app.js"></script></body></html>\n',
            encoding="utf-8")
        (window_project / "web" / "app.js").write_text(
            '"use strict";\n'
            'window.addEventListener("load", function () {\n'
            '  if (!window.nife || !window.nife.window) { return; }\n'
            '  window.nife.window.resize(-1);\n'
            '  window.nife.window.resize(9);\n'
            '  window.nife.window.close();\n'
            '});\n',
            encoding="utf-8")
        window_pack = window_root / "window.nwap"
        run_cmd([pack_tool, "pack", "window-demo", "-o", str(window_pack)],
                window_root, timeout=30)
        window_script = runtime_root / "window_probe.py"
        window_script.write_text(WINDOW_PROBE_SOURCE, encoding="utf-8")
        proc = run_cmd([sys.executable, str(window_script), str(helper),
                        str(window_pack)], app_dir, env=env, timeout=120)
        window_info = None
        for line in proc.stdout.decode(errors="replace").splitlines():
            if line.startswith("WEBFRAME_WINDOW_PROBE_JSON:"):
                window_info = json.loads(line[len("WEBFRAME_WINDOW_PROBE_JSON:"):])
        check(window_info is not None and window_info.get("ok") is True,
              f"window probe produced no success JSON: {proc.stdout!r} {proc.stderr!r}")
        check(window_info.get("checks") == [
            "decorations", "title", "controls", "metrics",
            "request-close", "js-window-close", "destroy",
        ], f"unexpected window probe checks: {window_info}")
        log("linux-x64: window controls probe passed "
            f"({len(window_info['checks'])} checks: {', '.join(window_info['checks'])})")


def tool_version(args) -> str:
    try:
        proc = subprocess.run([str(a) for a in args], capture_output=True, timeout=15)
    except (OSError, subprocess.TimeoutExpired):
        return "unavailable"
    text = (proc.stdout or proc.stderr).decode(errors="replace").strip()
    return text.splitlines()[0] if text else "unavailable"


def bench_oracle(args, pack_tool: Path, nifec: Path, build_dir: Path, work: Path,
                 wine: str | None, wine_env: dict[str, str] | None) -> dict:
    log("== webframe benchmark ==")
    bench_root = work / "bench"
    bench_root.mkdir()
    project, pack = make_demo(pack_tool, bench_root / "demo-work")
    pack_bytes = pack.read_bytes()
    hello_source = bench_root / "hello.nife"
    hello_source.write_text("namespace BenchHello;\npublic i32 Main() { return 0; }\n", encoding="utf-8")
    hello = bench_root / "hello"
    run_cmd([nifec, "--target", "linux-x64", "-o", str(hello), str(hello_source)],
            bench_root, timeout=60)
    linux_stage = build_dir / "share" / "nife" / "native" / "linux-x64"
    windows_stage = build_dir / "share" / "nife" / "native" / "windows-x64"
    linux_helper = linux_stage / "libnifeweb.so"
    windows_helper = windows_stage / "nifeweb.dll"
    empty_native = bench_root / "empty-native"
    empty_native.mkdir()
    native_arg = linux_stage if linux_stage.is_dir() else empty_native
    app_dir = bench_root / "app"
    app = app_dir / "app"
    compile_scaffold(nifec, "linux-x64", app, project, native_arg)

    result = {
        "schema": "nife-webframe-bench-v1",
        "generated_by": "tests/webframe.py --bench",
        "environment": {
            "platform": platform.platform(),
            "kernel": platform.release(),
            "machine": platform.machine(),
            "nifec": tool_version([nifec, "--version"]),
            "nifeweb_pack": tool_version([pack_tool, "--version"]),
            "webkit2gtk": tool_version(["pkg-config", "--modversion", "webkit2gtk-4.1"]),
            "gtk3": tool_version(["pkg-config", "--modversion", "gtk+-3.0"]),
            "wine": tool_version([wine, "--version"]) if wine else "unavailable",
            "xvfb": str(find_display_tools()[0]) if find_display_tools()[0] else "unavailable",
        },
        "status": {"pack": "pass", "tauri_baseline": "not measured here"},
        "sizes": {
            "host_exe_bytes": app.stat().st_size if app.is_file() else None,
            "hello_exe_bytes": hello.stat().st_size if hello.is_file() else None,
            "helper_linux_bytes": linux_helper.stat().st_size if linux_helper.is_file() else None,
            "helper_windows_bytes": windows_helper.stat().st_size if windows_helper.is_file() else None,
            "pack_bytes": len(pack_bytes),
            "pack_sha256": hashlib.sha256(pack_bytes).hexdigest(),
        },
        "startup": {
            "status": "unverified",
            "reason": "",
            "runs": 0,
            "median_ms": None,
            "min_ms": None,
            "max_ms": None,
            "values_ms": [],
        },
        "helper_metrics": None,
        "helper_metrics_status": "unverified",
        "helper_metrics_reason": "",
        "comparisons": {
            "tauri": "not measured here",
            "electron": "not measured here",
            "rust": "not measured here",
            "csharp": "not measured here",
        },
        "notes": [
            "No Tauri/Rust/C# baseline was built or measured on this host; no comparison claim is made.",
            "Startup measured as spawn-to-exit of scaffold --test under an isolated private Xvfb display.",
        ],
    }
    try:
        helper, xvfb, xauth = runtime_prerequisites(build_dir)
        with PrivateXvfb(xvfb, xauth, bench_root / "x11") as env:
            values = []
            for _ in range(11):
                started = time.perf_counter()
                proc = run_cmd([str(app), str(pack), "--test"], app_dir, env=env,
                               check_status=False, timeout=60)
                elapsed_ms = (time.perf_counter() - started) * 1000.0
                if proc.returncode != 0:
                    raise AssertionError(
                        f"benchmark scaffold --test exited {proc.returncode}: {proc.stderr!r}"
                    )
                values.append(elapsed_ms)
            result["startup"] = {
                "status": "verified",
                "reason": "",
                "runs": len(values),
                "median_ms": round(statistics.median(values), 3),
                "min_ms": round(min(values), 3),
                "max_ms": round(max(values), 3),
                "values_ms": [round(value, 3) for value in values],
            }
            info = runtime_probe(helper, pack, app_dir, env, bench_root)
            validate_runtime_probe(info, pack)
            result["helper_metrics"] = info["metrics"]
            result["helper_metrics_status"] = "verified"
            result["helper_metrics_reason"] = ""
            result["status"]["linux_runtime"] = "pass"
    except SkipCheck as exc:
        reason = str(exc)
        result["startup"]["reason"] = reason
        result["helper_metrics_reason"] = reason
        result["status"]["linux_runtime"] = "unverified"
        log(f"webframe: bench runtime unverified ({reason})")
    result["status"]["windows_helper"] = (
        "present" if windows_helper.is_file() else "unverified"
    )
    result["status"]["windows_runtime"] = "requires native WebView2 verification"
    return result


def parse_modes(parser, args) -> list[str]:
    if args.mode:
        modes = []
        for token in re.split(r"[,+]", args.mode):
            token = token.strip().lower()
            if not token:
                continue
            if token == "all":
                modes.extend(["pack", "abi", "runtime"])
            elif token in ("pack", "abi", "runtime", "bench"):
                modes.append(token)
            else:
                parser.error(f"unknown mode: {token}")
        if not modes:
            parser.error("--mode must name pack, abi, runtime, all, or bench")
    elif args.bench:
        modes = ["bench"]
    elif args.require_pack:
        modes = ["pack", "abi"]
    else:
        modes = ["pack", "abi", "runtime"]
    if args.bench and "bench" not in modes:
        modes.append("bench")
    deduped = []
    for mode in modes:
        if mode not in deduped:
            deduped.append(mode)
    return deduped


def main() -> int:
    global _LOG_TO_STDERR, VERSION
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nifec", type=Path, default=Path("build") / "nifec")
    parser.add_argument("--nifeweb-pack", type=Path)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--expected-version",
                        help="expected nifeweb-pack --version value "
                             "(default: NIFE_BUILD_VERSION or VERSION)")
    parser.add_argument("--mode", help="pack, abi, runtime, bench, all (comma-separated allowed)")
    parser.add_argument("--require-pack", action="store_true",
                        help="run deterministic pack+ABI checks when --mode is omitted")
    parser.add_argument("--require-windows", action="store_true",
                        help="fail instead of skipping Windows checks when prerequisites are missing")
    parser.add_argument("--no-wine", action="store_true",
                        help="skip Wine runtime checks even when installed")
    parser.add_argument("--require-runtime", action="store_true",
                        help="fail instead of exiting 77 when runtime prerequisites are missing")
    parser.add_argument("--bench", action="store_true",
                        help="emit benchmark metrics JSON to stdout")
    args = parser.parse_args()
    VERSION = resolve_expected_version(args.expected_version)
    _LOG_TO_STDERR = args.bench
    nifec = args.nifec.resolve()
    if not nifec.is_file():
        parser.error(f"nifec not found: {nifec}")
    build_dir = (args.build_dir or nifec.parent).resolve()
    pack_tool = find_pack_tool(args, build_dir)
    modes = parse_modes(parser, args)
    wine = None if args.no_wine else shutil.which("wine")
    bench_result = None
    with tempfile.TemporaryDirectory(prefix="nife-webframe-") as directory:
        work = Path(directory).resolve()
        wine_env = make_wine_env(work) if wine else None
        try:
            for mode in modes:
                if mode == "pack":
                    pack_oracle(args, pack_tool, nifec, build_dir, work, wine, wine_env)
                elif mode == "abi":
                    abi_oracle(args, pack_tool, nifec, build_dir, work, wine, wine_env)
                elif mode == "runtime":
                    runtime_oracle(args, pack_tool, nifec, build_dir, work)
                elif mode == "bench":
                    bench_result = bench_oracle(args, pack_tool, nifec, build_dir, work, wine, wine_env)
        except SkipCheck as exc:
            log(f"webframe: SKIP: {exc}")
            if args.require_runtime:
                return 1
            return 77
        finally:
            cleanup_wine(wine_env)
    if bench_result is not None:
        print(json.dumps(bench_result, indent=2, sort_keys=True))
    else:
        log("webframe: PASS (" + ", ".join(modes) + ")")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, OSError, ValueError, subprocess.TimeoutExpired) as exc:
        print(f"webframe: FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
