#!/usr/bin/env python3
import argparse
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


TARGETS = ("linux-x64", "windows-x64")


def parse_directive(path: Path, name: str):
    prefix = "// " + name + ":"
    for line in path.read_text(encoding="utf-8").splitlines():
        stripped = line.strip()
        if stripped.startswith(prefix):
            return stripped[len(prefix):].strip()
    return None


def run(cmd, timeout, env=None, cwd=None):
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, env=env, cwd=cwd)
    except subprocess.TimeoutExpired as exc:
        stdout = (exc.stdout or b"").decode(errors="replace")
        stderr = (exc.stderr or b"").decode(errors="replace")
        return subprocess.CompletedProcess(cmd, 124, stdout, stderr + "\n[timeout]")


def compile_case(nifec: Path, target: str, source: Path, output: Path):
    return run([str(nifec), "--target", target, "-o", str(output), str(source)], 60)


def check_str_equal_page_guard(nifec: Path, temp_root: Path):
    if platform.system() != "Linux":
        return 0, None
    import ctypes

    source = temp_root / "guard_str.nife"
    source.write_text(
        "using std;\n"
        "public i32 Main() {\n"
        "    str a = Args.Count() > 0 ? Args.Get(0) : \"x\";\n"
        "    return a == \"x\" ? 0 : 1;\n"
        "}\n",
        encoding="utf-8",
    )
    exe = temp_root / "guard_str"
    comp = compile_case(nifec, "linux-x64", source, exe)
    if comp.returncode != 0:
        return 0, f"guard page test: compile failed: {comp.stderr[:500]}"
    data = exe.read_bytes()
    signature = bytes.fromhex("660fefd289f825ff0f00003df00f0000")
    start = data.find(signature)
    if start < 0:
        return 0, "guard page test: emitted Str.Equal helper signature not found"
    end_marker = bytes.fromhex("0f94c00fb6c0c3")
    end = data.find(end_marker, start)
    if end < 0:
        return 0, "guard page test: emitted Str.Equal helper terminator not found"
    code = data[start:end + len(end_marker)]

    libc = ctypes.CDLL(None, use_errno=True)
    void_p = ctypes.c_void_p
    libc.mmap.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_long]
    libc.mmap.restype = void_p
    libc.mprotect.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int]
    libc.mprotect.restype = ctypes.c_int
    libc.munmap.argtypes = [void_p, ctypes.c_size_t]
    libc.munmap.restype = ctypes.c_int
    prot_read, prot_write, prot_exec = 1, 2, 4
    map_private, map_anon = 2, 0x20
    page = 4096
    mappings = []
    try:
        def allocate(size, prot):
            addr = libc.mmap(None, size, prot, map_private | map_anon, -1, 0)
            if addr is None or addr == void_p(-1).value:
                raise OSError(ctypes.get_errno(), "mmap failed")
            mappings.append((addr, size))
            return addr

        code_addr = allocate(page, prot_read | prot_write)
        ctypes.memmove(code_addr, code, len(code))
        if libc.mprotect(code_addr, page, prot_read | prot_exec) != 0:
            raise OSError(ctypes.get_errno(), "mprotect code failed")
        fn_type = ctypes.CFUNCTYPE(ctypes.c_int, void_p, void_p)
        equal = fn_type(code_addr)
        a = allocate(page * 2, prot_read | prot_write)
        b = allocate(page * 2, prot_read | prot_write)
        if libc.mprotect(a + page, page, 0) != 0 or libc.mprotect(b + page, page, 0) != 0:
            raise OSError(ctypes.get_errno(), "mprotect guard failed")

        def put(base, offset, raw):
            ctypes.memmove(base + offset, raw, len(raw))

        for offset in range(4080, page):
            length = page - offset - 1
            raw = bytes(65 + (i % 26) for i in range(length)) + b"\0"
            put(a, offset, raw)
            put(b, offset, raw)
            if equal(a + offset, b + offset) != 1:
                return 0, f"guard page test: equal strings failed at page offset {offset}"
            if length > 0:
                diff = bytearray(raw)
                diff[length - 1] ^= 0x20
                put(b, offset, bytes(diff))
                if equal(a + offset, b + offset) != 0:
                    return 0, f"guard page test: mismatched strings failed at page offset {offset}"
                put(b, offset, raw)
        put(a, 4088, b"abc\0X\0")
        put(b, 4088, b"abc\0Y\0")
        if equal(a + 4088, b + 4088) != 1:
            return 0, "guard page test: bytes after NUL affected equality"
        raw = bytes(65 + (i % 26) for i in range(95)) + b"\0"
        put(a, 4000, raw)
        put(b, 4000, raw)
        if equal(a + 4000, b + 4000) != 1:
            return 0, "guard page test: multi-block equal strings failed"
        diff = bytearray(raw)
        diff[94] ^= 0x20
        put(b, 4000, bytes(diff))
        if equal(a + 4000, b + 4000) != 0:
            return 0, "guard page test: multi-block mismatch failed"
        put(b, 4000, raw)
        raw = bytes(65 + (i % 26) for i in range(15)) + b"\0"
        put(a, 4065, raw)
        put(b, 4065, raw)
        if equal(a + 4065, b + 4065) != 1:
            return 0, "guard page test: unaligned block-ending NUL failed"
        put(a, 4000, b"abc\0X")
        put(b, 4000, b"abc\0Y")
        if equal(a + 4000, b + 4000) != 1:
            return 0, "guard page test: SSE block bytes after NUL affected equality"
        put(a, page - 1, b"\0")
        put(b, 4080, b"x\0")
        if equal(a + page - 1, b + 4080) != 0:
            return 0, "guard page test: empty vs nonempty failed near page boundary"
        return 1, None
    except OSError as exc:
        return 0, f"guard page test setup failed: {exc}"
    finally:
        for addr, size in reversed(mappings):
            libc.munmap(addr, size)


def check_str_length_page_guard(nifec: Path, temp_root: Path):
    if platform.system() != "Linux":
        return 0, None
    import ctypes

    source = temp_root / "guard_len.nife"
    source.write_text(
        "using std;\n"
        "public i32 Main() {\n"
        "    str s = Args.Count() > 0 ? Args.Get(0) : \"x\";\n"
        "    return Str.Length(s) & 63;\n"
        "}\n",
        encoding="utf-8",
    )
    exe = temp_root / "guard_len"
    comp = compile_case(nifec, "linux-x64", source, exe)
    if comp.returncode != 0:
        return 0, f"length guard page test: compile failed: {comp.stderr[:500]}"
    data = exe.read_bytes()
    signature = bytes.fromhex("4989f94989fa4983e2f04989f84183e00f660fefc966410f6f02660f74c1")
    start = data.find(signature)
    if start < 0:
        return 0, "length guard page test: emitted Str.Length helper signature not found"
    end_marker = bytes.fromhex("4c29c8c3")
    end = data.find(end_marker, start)
    if end < 0:
        return 0, "length guard page test: emitted Str.Length helper terminator not found"
    code = data[start:end + len(end_marker)]

    libc = ctypes.CDLL(None, use_errno=True)
    void_p = ctypes.c_void_p
    libc.mmap.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_long]
    libc.mmap.restype = void_p
    libc.mprotect.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int]
    libc.mprotect.restype = ctypes.c_int
    libc.munmap.argtypes = [void_p, ctypes.c_size_t]
    libc.munmap.restype = ctypes.c_int
    prot_read, prot_write, prot_exec = 1, 2, 4
    map_private, map_anon = 2, 0x20
    page = 4096
    mappings = []
    try:
        def allocate(size, prot):
            addr = libc.mmap(None, size, prot, map_private | map_anon, -1, 0)
            if addr is None or addr == void_p(-1).value:
                raise OSError(ctypes.get_errno(), "mmap failed")
            mappings.append((addr, size))
            return addr

        code_addr = allocate(page, prot_read | prot_write)
        ctypes.memmove(code_addr, code, len(code))
        if libc.mprotect(code_addr, page, prot_read | prot_exec) != 0:
            raise OSError(ctypes.get_errno(), "mprotect code failed")
        fn_type = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p)
        length = fn_type(code_addr)
        buf = allocate(page * 2, prot_read | prot_write)
        if libc.mprotect(buf + page, page, 0) != 0:
            raise OSError(ctypes.get_errno(), "mprotect guard failed")
        for offset in range(4080, page):
            n = page - offset - 1
            raw = bytes(65 + (i % 26) for i in range(n)) + b"\0"
            ctypes.memmove(buf + offset, raw, len(raw))
            if length(buf + offset) != n:
                return 0, f"length guard page test: mismatch at page offset {offset}"
        for start, n in ((4065, 15), (4000, 95)):
            ctypes.memmove(buf + start, bytes(65 + (i % 26) for i in range(n)) + b"\0", n + 1)
            if length(buf + start) != n:
                return 0, f"length guard page test: multi-block mismatch at offset {start}"
        ctypes.memmove(buf + 4088, b"\0", 1)
        ctypes.memmove(buf + 4090, b"xyz\0", 4)
        if length(buf + 4090) != 3:
            return 0, "length guard page test: NUL before start offset was counted"
        return 1, None
    except OSError as exc:
        return 0, f"length guard page test setup failed: {exc}"
    finally:
        for addr, size in reversed(mappings):
            libc.munmap(addr, size)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--nifec", default=str(Path("build") / "nifec"))
    parser.add_argument("--no-windows", action="store_true")
    parser.add_argument("--require-windows", action="store_true")
    parser.add_argument("--filter", default="")
    args = parser.parse_args()

    root = Path(__file__).resolve().parent
    nifec = Path(args.nifec).resolve()
    if not nifec.exists():
        print(f"nifec not found: {nifec}", file=sys.stderr)
        return 2

    host_windows = platform.system() == "Windows"
    wine = None if args.no_windows else shutil.which("wine")
    windows_runtime = host_windows or (wine is not None)
    if args.require_windows and not windows_runtime and not args.no_windows:
        print("windows runtime required but neither Windows host nor wine is available", file=sys.stderr)
        return 2

    temp_root = Path(tempfile.mkdtemp(prefix="nife-tests-"))
    env = os.environ.copy()
    env["WINEDEBUG"] = "-all"
    if wine:
        env["LIBGL_ALWAYS_SOFTWARE"] = "1"
    env.setdefault("WINEDLLOVERRIDES", "mscoree,mshtml=")
    if wine is not None and "WINEPREFIX" not in env:
        env["WINEPREFIX"] = str(temp_root / "wineprefix")

    failures = []
    passed = 0
    skipped_windows = 0

    cases = sorted((root / "cases").glob("*.nife"))
    for source in cases:
        if args.filter and args.filter not in source.name:
            continue
        expected_text = parse_directive(source, "expect-exit")
        if expected_text is None:
            failures.append(f"{source.name}: missing expect-exit directive")
            continue
        expected = int(expected_text, 0)
        case_dir = temp_root / source.stem
        case_dir.mkdir(parents=True, exist_ok=True)
        for target in TARGETS:
            is_windows = target == "windows-x64"
            suffix = ".exe" if is_windows else ""
            output = case_dir / (target + suffix)
            comp = compile_case(nifec, target, source, output)
            if comp.returncode != 0:
                failures.append(f"{source.name} [{target} compile]: exit {comp.returncode}\n{comp.stderr.strip()}")
                continue
            if is_windows:
                if host_windows:
                    res = run([str(output)], 20, env=env)
                elif wine is not None:
                    res = run([wine, str(output)], 60, env=env)
                else:
                    skipped_windows += 1
                    continue
            else:
                if host_windows:
                    skipped_windows += 1
                    continue
                res = run([str(output)], 20, env=env)
            if res.returncode != expected:
                failures.append(
                    f"{source.name} [{target} run]: expected exit {expected}, got {res.returncode}\n"
                    f"stdout: {res.stdout!r}\nstderr: {res.stderr!r}"
                )
            else:
                passed += 1

    compile_fail_cases = sorted((root / "compile_fail").glob("*.nife"))
    for source in compile_fail_cases:
        if args.filter and args.filter not in source.name:
            continue
        code = parse_directive(source, "expect-error")
        if code is None:
            failures.append(f"{source.name}: missing expect-error directive")
            continue
        case_dir = temp_root / ("fail_" + source.stem)
        case_dir.mkdir(parents=True, exist_ok=True)
        for target in TARGETS:
            output = case_dir / (target + (".exe" if target == "windows-x64" else ""))
            comp = compile_case(nifec, target, source, output)
            if comp.returncode == 0:
                failures.append(f"{source.name} [{target}]: compile unexpectedly succeeded")
            elif code not in comp.stderr:
                failures.append(f"{source.name} [{target}]: expected diagnostic {code}, got:\n{comp.stderr.strip()}")
            else:
                passed += 1

    help_res = run([str(nifec), "--help"], 10)
    if help_res.returncode != 0 or "usage:" not in help_res.stdout:
        failures.append("--help check failed")
    else:
        passed += 1
    version_expected = "nifec " + (root.parent / "VERSION").read_text(encoding="utf-8").strip()
    version_res = run([str(nifec), "--version"], 10)
    if version_res.returncode != 0 or version_res.stdout.strip() != version_expected:
        failures.append(f"--version check failed: expected {version_expected!r}, got "
                        f"exit {version_res.returncode} stdout {version_res.stdout!r}")
    else:
        passed += 1
    bad_res = run([str(nifec), "--target", "bogus", "-o", "x", "y.nife"], 10)
    if bad_res.returncode != 2:
        failures.append(f"bogus target should exit 2, got {bad_res.returncode}")
    else:
        passed += 1

    guard_passed, guard_failure = check_str_equal_page_guard(nifec, temp_root)
    if guard_failure is not None:
        failures.append(guard_failure)
    else:
        passed += guard_passed

    len_guard_passed, len_guard_failure = check_str_length_page_guard(nifec, temp_root)
    if len_guard_failure is not None:
        failures.append(len_guard_failure)
    else:
        passed += len_guard_passed

    shutil.rmtree(temp_root, ignore_errors=True)

    for f in failures:
        print("FAIL:", f)
    print(f"passed={passed} failures={len(failures)} windows_runtime={'yes' if windows_runtime else 'no'}"
          + (f" windows_skipped={skipped_windows}" if skipped_windows else ""))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
