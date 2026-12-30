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


def resolve_expected_version(explicit: str | None, version_file: Path) -> str:
    if explicit is not None and explicit.strip():
        return explicit.strip()
    env_version = os.environ.get("NIFE_BUILD_VERSION", "").strip()
    if env_version:
        return env_version
    return version_file.read_text(encoding="utf-8").strip()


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
    signature = bytes.fromhex("660fefd289f825ff0f00003de00f0000")
    start = data.find(signature)
    if start < 0:
        return 0, "guard page test: emitted Str.Equal helper signature not found"
    end_marker = bytes.fromhex("b801000000c3")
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

        # Offsets 4064..4095 cover the 32-byte page-safe limit, the 16-byte
        # fallback window 4065..4080, and the final byte fallback.
        for offset in range(4064, page):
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
        base65 = bytes(65 + (i % 26) for i in range(65)) + b"\0"
        put(a, 4000, base65)
        put(b, 4000, base65)
        if equal(a + 4000, b + 4000) != 1:
            return 0, "guard page test: 65-byte equal strings failed"
        for pos in range(65):
            diff = bytearray(base65)
            diff[pos] ^= 0x20
            put(b, 4000, bytes(diff))
            if equal(a + 4000, b + 4000) != 0:
                return 0, f"guard page test: mismatch at byte {pos} was not detected"
            put(b, 4000, base65)
        for pos in range(65):
            prefix = base65[:pos] + b"\0"
            put(a, 4000, prefix + b"X" * (65 - pos))
            put(b, 4000, prefix + b"Y" * (65 - pos))
            if equal(a + 4000, b + 4000) != 1:
                return 0, f"guard page test: equal prefix length {pos} failed"
            put(b, 4000, base65)
            if equal(a + 4000, b + 4000) != 0 or equal(b + 4000, a + 4000) != 0:
                return 0, f"guard page test: prefix length {pos} vs longer string failed"
        # A short NUL-terminated prefix with differing tail bytes across the
        # final 32-byte page-safe block at offset 4064.
        put(a, 4064, b"abc\0X" + b"A" * 27)
        put(b, 4064, b"abc\0Y" + b"B" * 27)
        if equal(a + 4064, b + 4064) != 1:
            return 0, "guard page test: tail bytes after NUL affected blocking equality"
        put(a, 4064, b"abc\0" + b"A" * 28)
        put(b, 4064, b"abcX\0" + b"B" * 27)
        if equal(a + 4064, b + 4064) != 0 or equal(b + 4064, a + 4064) != 0:
            return 0, "guard page test: NUL vs non-NUL mismatch at block boundary failed"
        for off_a, off_b in ((4000, 4065), (4065, 4000), (4000, 4080), (4080, 4000),
                             (4000, 4081), (4081, 4000), (4000, 4090), (4090, 4000)):
            length = min(31, page - max(off_a, off_b) - 1)
            raw = bytes(65 + (i % 26) for i in range(length)) + b"\0"
            put(a, off_a, raw)
            put(b, off_b, raw)
            if equal(a + off_a, b + off_b) != 1 or equal(b + off_b, a + off_a) != 1:
                return 0, f"guard page test: equal strings failed at mixed offsets {off_a}/{off_b}"
            if length > 0:
                diff = bytearray(raw)
                diff[length - 1] ^= 0x20
                put(b, off_b, bytes(diff))
                if equal(a + off_a, b + off_b) != 0 or equal(b + off_b, a + off_a) != 0:
                    return 0, f"guard page test: mismatched strings failed at mixed offsets {off_a}/{off_b}"
                put(b, off_b, raw)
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


def check_find_page_guard(nifec: Path, temp_root: Path):
    if platform.system() != "Linux":
        return 0, None
    import ctypes

    source = temp_root / "guard_find.nife"
    source.write_text(
        "using std;\n"
        "public i32 Main() {\n"
        "    str a = Args.Count() > 0 ? Args.Get(0) : \"abc\";\n"
        "    str b = Args.Count() > 1 ? Args.Get(1) : \"b\";\n"
        "    mut buffer buf = Str.ToBuffer(\"abc\");\n"
        "    return Str.Find(a, b, 0) + Buffer.Find(in buf, b, 0);\n"
        "}\n",
        encoding="utf-8",
    )
    exe = temp_root / "guard_find"
    comp = compile_case(nifec, "linux-x64", source, exe)
    if comp.returncode != 0:
        return 0, f"find guard page test: compile failed: {comp.stderr[:500]}"
    data = exe.read_bytes()
    prologue = bytes.fromhex("4989fa4989f34c63ca4d85c9")
    end_marker = bytes.fromhex("4489c8c3b8ffffffffc3")
    starts = []
    idx = 0
    while True:
        i = data.find(prologue, idx)
        if i < 0:
            break
        starts.append(i)
        idx = i + 1
    str_start = buf_start = None
    for i in starts:
        branch = i + len(prologue)
        if data[branch:branch + 2] == bytes.fromhex("0f8c"):
            body = branch + 6
        elif data[branch:branch + 1] == bytes.fromhex("7c"):
            body = branch + 2
        else:
            continue
        if data[body:body + 3] == bytes.fromhex("4c89d0"):
            str_start = i
        elif data[body:body + 4] == bytes.fromhex("4d8b42f8"):
            buf_start = i
    if str_start is None or buf_start is None:
        return 0, "find guard page test: emitted Find helper signatures not found"
    str_end = data.find(end_marker, str_start)
    buf_end = -1
    pos = buf_start
    while True:
        j = data.find(end_marker, pos)
        if j < 0:
            break
        buf_end = j
        pos = j + 1
    if str_end < 0 or buf_end < 0 or str_end + len(end_marker) > buf_start or buf_end + len(end_marker) > buf_start + 400:
        return 0, "find guard page test: emitted Find helper terminators not found"
    str_code = data[str_start:str_end + len(end_marker)]
    buf_code = data[buf_start:buf_end + len(end_marker)]

    libc = ctypes.CDLL(None, use_errno=True)
    void_p = ctypes.c_void_p
    libc.mmap.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_long]
    libc.mmap.restype = void_p
    libc.mprotect.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int]
    libc.mprotect.restype = ctypes.c_int
    libc.munmap.argtypes = [void_p, ctypes.c_size_t]
    libc.munmap.restype = ctypes.c_int
    page = 4096
    mappings = []
    try:
        def allocate(size, prot):
            addr = libc.mmap(None, size, prot, 2 | 0x20, -1, 0)
            if addr is None or addr == void_p(-1).value:
                raise OSError(ctypes.get_errno(), "mmap failed")
            mappings.append((addr, size))
            return addr

        def load_fn(code, args):
            addr = allocate(page, 1 | 2 | 4)
            ctypes.memmove(addr, code, len(code))
            if libc.mprotect(addr, page, 1 | 4) != 0:
                raise OSError(ctypes.get_errno(), "mprotect code failed")
            return ctypes.CFUNCTYPE(ctypes.c_int, *args)(addr)

        str_find = load_fn(str_code, [void_p, void_p, ctypes.c_int])
        buf_find = load_fn(buf_code, [void_p, void_p, ctypes.c_int])
        pat = allocate(page, 1 | 2)

        def put_pat(offset, raw):
            ctypes.memmove(pat + offset, raw, len(raw))

        put_pat(0, b"a\0")
        put_pat(8, b"b\0")
        put_pat(16, b"aa\0")
        put_pat(32, b"a" * 95 + b"\0")
        put_pat(160, b"a" * 96 + b"\0")
        put_pat(320, b"\0")
        put_pat(328, b"z\0")
        guard = allocate(page * 2, 1 | 2)
        if libc.mprotect(guard + page, page, 0) != 0:
            raise OSError(ctypes.get_errno(), "mprotect guard failed")
        for off in range(4080, page):
            n = page - off - 1
            raw = b"a" * n + b"\0"
            ctypes.memmove(guard + off, raw, len(raw))
            base = guard + off
            if str_find(base, pat, 0) != (0 if n > 0 else -1):
                return 0, f"find guard page test: Str.Find match failed at {off}"
            if str_find(base, pat + 16, 0) != (0 if n >= 2 else -1):
                return 0, f"find guard page test: Str.Find pair failed at {off}"
            if str_find(base, pat + 8, 0) != -1 or str_find(base, pat + 320, 0) != 0:
                return 0, f"find guard page test: Str.Find missing/empty failed at {off}"
            if str_find(base, pat, -1) != -1 or str_find(base, pat, n + 1) != -1:
                return 0, f"find guard page test: Str.Find invalid offset failed at {off}"
            if n > 0 and str_find(base, pat, n - 1) != n - 1:
                return 0, f"find guard page test: Str.Find last byte failed at {off}"
            if str_find(base, pat, n) != -1:
                return 0, f"find guard page test: Str.Find NUL start failed at {off}"
        ctypes.memmove(guard + 4000, b"a" * 95 + b"\0", 96)
        if str_find(guard + 4000, pat + 32, 0) != 0 or str_find(guard + 4000, pat + 160, 0) != -1:
            return 0, "find guard page test: multi-block Str.Find failed"
        ctypes.memmove(guard + 4000, b"abc\0zzzaaa\0", 12)
        if str_find(guard + 4000, pat + 328, 0) != -1 or str_find(guard + 4000, pat + 16, 0) != -1:
            return 0, "find guard page test: bytes after NUL affected Str.Find"
        sizes = [1, 2, 15, 16, 17, 31, 32, 63, 64]
        plens = [1, 2, 3, 16, 17]
        for size in sizes:
            dp = guard + page - size
            ctypes.memmove(dp - 8, size.to_bytes(8, "little"), 8)
            data_bytes = bytearray(b"b" * size)
            for plen in plens:
                if plen <= size:
                    data_bytes[size - plen:] = b"a" * plen
                    expected = size - plen
                else:
                    expected = -1
                ctypes.memmove(dp, bytes(data_bytes), size)
                p_off = 400 + plen * 8
                put_pat(p_off, b"a" * plen + b"\0")
                pptr = pat + p_off
                if buf_find(dp, pptr, 0) != expected:
                    return 0, f"find guard page test: Buffer.Find failed size={size} pattern={plen}"
                if expected >= 0 and (buf_find(dp, pptr, expected) != expected or
                                      buf_find(dp, pptr, expected + 1) != -1):
                    return 0, f"find guard page test: Buffer.Find boundary failed size={size} pattern={plen}"
                if buf_find(dp, pptr, size) != -1 or buf_find(dp, pptr, size + 1) != -1 or buf_find(dp, pptr, -1) != -1:
                    return 0, f"find guard page test: Buffer.Find invalid offset failed size={size} pattern={plen}"
                put_pat(p_off + 40, b"z" * plen + b"\0")
                if buf_find(dp, pat + p_off + 40, 0) != -1:
                    return 0, f"find guard page test: Buffer.Find missing pattern failed size={size} pattern={plen}"
            if buf_find(dp, pat + 320, 0) != 0 or buf_find(dp, pat + 320, size) != size or buf_find(dp, pat + 320, size + 1) != -1:
                return 0, f"find guard page test: Buffer.Find empty pattern failed size={size}"
        return 1, None
    except OSError as exc:
        return 0, f"find guard page test setup failed: {exc}"
    finally:
        for addr, size in reversed(mappings):
            libc.munmap(addr, size)


def check_ascii_end_page_guard(nifec: Path, temp_root: Path):
    if platform.system() != "Linux":
        return 0, None
    source = temp_root / "guard_ascii_end.nife"
    source.write_text("""using std;
extern("libc.so.6", "msvcrt.dll") i32 mprotect(u64 address, u64 size, i32 prot);

private unsafe u64 ReservePages() {
    buffer pages = Buffer.New(8176);
    return Buffer.Pointer(in pages);
}

public i32 Main() {
    unsafe {
        u64 base = ReservePages();
        mut buffer data = Buffer.New(4080);
        if (base == 0 || Buffer.Pointer(in data) != base) { return 1; }
        if (mprotect(base + 4080, 4096, 0) != 0) { return 2; }
        if (Buffer.Adler32(in data) != 0x0ff00001) { return 3; }
        mut f64 variance = -1.0;
        if (!Buffer.Variance32(in data, ref variance) || variance != 0.0) { return 12; }
        mut i32 minimum = 123;
        mut i32 maximum = -456;
        if (!Buffer.MinMax32(in data, ref minimum, ref maximum) || minimum != 0 || maximum != 0) { return 13; }
        mut f64 mean = -1.0;
        if (!Buffer.Mean32(in data, ref mean) || mean != 0.0) { return 14; }
        if (Buffer.SkipJsonSpace(in data, 0, 4080) != 0 ||
            Buffer.SkipJsonSpace(in data, 4079, 4080) != 4079 ||
            Buffer.SkipJsonSpace(in data, 4080, 4080) != 4080 ||
            Buffer.SkipJsonSpace(in data, 0, 4081) != -1) { return 17; }
        mut i32 offset = 3951;
        while (offset <= 4080) {
            if (Buffer.AsciiEnd(in data, offset) != 4080) { return 4; }
            offset += 1;
        }
        data[4079] = 128;
        if (Buffer.Adler32(in data) != 0x10700081) { return 5; }
        if (Buffer.AsciiEnd(in data, 1) != 4079 || Buffer.AsciiEnd(in data, 4079) != 4079) { return 6; }
        if (Buffer.AsciiEnd(in data, 4081) != -1) { return 7; }
        offset = 0;
        while (offset < 4080) {
            data[offset] = 65;
            offset += 1;
        }
        if (!Buffer.IsHex(in data, 4080) || !Buffer.IsBase64(in data, 4080)) { return 8; }
        if (Buffer.IsHex(in data, 4081) || Buffer.IsBase64(in data, 4081)) { return 9; }
        data[4079] = 61;
        if (Buffer.IsHex(in data, 4080) || Buffer.IsBase64(in data, 4080)) { return 10; }
        if (!Buffer.IsHex(in data, 4079) || !Buffer.IsBase64(in data, 4079)) { return 11; }
        offset = 0;
        while (offset < 4080) {
            data[offset] = 255;
            offset += 1;
        }
        minimum = 123;
        maximum = -456;
        if (!Buffer.MinMax32(in data, ref minimum, ref maximum) || minimum != -1 || maximum != -1) { return 15; }
        if (!Buffer.Mean32(in data, ref mean) || mean != -1.0) { return 16; }
        offset = 0;
        while (offset < 4080) {
            data[offset] = 32;
            offset += 1;
        }
        if (Buffer.SkipJsonSpace(in data, 0, 4080) != 4080 ||
            Buffer.SkipJsonSpace(in data, 4064, 4080) != 4080 ||
            Buffer.SkipJsonSpace(in data, 4079, 4080) != 4080) { return 18; }
    }
    return 0;
}
""", encoding="utf-8")
    exe = temp_root / "guard_ascii_end"
    comp = compile_case(nifec, "linux-x64", source, exe)
    if comp.returncode != 0:
        return 0, f"Buffer.AsciiEnd/Adler32/Variance32/MinMax32/Mean32/SkipJsonSpace/IsHex/IsBase64 guard page test: compile failed: {comp.stderr[:500]}"
    result = run([str(exe)], 20)
    if result.returncode != 0:
        return 0, f"Buffer.AsciiEnd/Adler32/Variance32/MinMax32/Mean32/SkipJsonSpace/IsHex/IsBase64 guard page test: exit {result.returncode}: {result.stderr[:500]}"
    return 1, None


def check_json_string_end_page_guard(nifec: Path, temp_root: Path):
    if platform.system() != "Linux":
        return 0, None
    source = temp_root / "guard_json_string_end.nife"
    source.write_text("""using std;
extern("libc.so.6", "msvcrt.dll") i32 mprotect(u64 address, u64 size, i32 prot);

private unsafe u64 ReservePages() {
    buffer pages = Buffer.New(8176);
    return Buffer.Pointer(in pages);
}

public i32 Main() {
    unsafe {
        u64 base = ReservePages();
        mut buffer data = Buffer.New(4080);
        if (base == 0 || Buffer.Pointer(in data) != base) { return 1; }
        if (mprotect(base + 4080, 4096, 0) != 0) { return 2; }
        mut i32 i = 0;
        while (i < 4080) {
            data[i] = 97;
            i += 1;
        }
        data[0] = 34;
        data[4079] = 34;
        if (Buffer.JsonStringEnd(in data, 0, 4080) != 4080) { return 3; }
        if (Buffer.JsonStringEnd(in data, 0, 4079) != -1) { return 4; }
        data[4079] = 97;
        if (Buffer.JsonStringEnd(in data, 0, 4080) != -1) { return 5; }
        data[4076] = 34;
        data[4077] = 92;
        data[4078] = 110;
        data[4079] = 34;
        if (Buffer.JsonStringEnd(in data, 4076, 4080) != 4080) { return 6; }
        data[4075] = 34;
        data[4076] = 0xE9;
        data[4077] = 0x9B;
        data[4078] = 0xAA;
        data[4079] = 34;
        if (Buffer.JsonStringEnd(in data, 4075, 4080) != 4080) { return 7; }
        data[4078] = 34;
        data[4079] = 34;
        if (Buffer.JsonStringEnd(in data, 4078, 4080) != 4080) { return 8; }
        if (Buffer.JsonStringEnd(in data, 4079, 4080) != -1) { return 9; }
        if (Buffer.JsonStringEnd(in data, -1, 4080) != -1) { return 10; }
        if (Buffer.JsonStringEnd(in data, 4080, 4080) != -1) { return 11; }
        if (Buffer.JsonStringEnd(in data, 4079, 4079) != -1) { return 12; }
        if (Buffer.JsonStringEnd(in data, 0, 4081) != -1) { return 13; }
        if (Buffer.JsonStringEnd(in data, 0, -1) != -1) { return 14; }
        if (Buffer.JsonStringEnd(in data, 5, 4) != -1) { return 15; }
        if (Buffer.JsonStringEnd(in data, 0, 0) != -1) { return 16; }
    }
    return 0;
}
""", encoding="utf-8")
    exe = temp_root / "guard_json_string_end"
    comp = compile_case(nifec, "linux-x64", source, exe)
    if comp.returncode != 0:
        return 0, f"Buffer.JsonStringEnd guard page test: compile failed: {comp.stderr[:500]}"
    result = run([str(exe)], 20)
    if result.returncode != 0:
        return 0, f"Buffer.JsonStringEnd guard page test: exit {result.returncode}: {result.stderr[:500]}"
    return 1, None


def check_casefold_page_guard(nifec: Path, temp_root: Path):
    if platform.system() != "Linux":
        return 0, None
    import ctypes

    source = temp_root / "guard_casefold.nife"
    source.write_text(
        "using std;\n"
        "public i32 Main() {\n"
        "    str a = Args.Count() > 0 ? Args.Get(0) : \"abc\";\n"
        "    str b = Args.Count() > 1 ? Args.Get(1) : \"aBc\";\n"
        "    return Str.EqualIgnoreCase(a, b) ? 0 : 1;\n"
        "}\n",
        encoding="utf-8",
    )
    exe = temp_root / "guard_casefold"
    comp = compile_case(nifec, "linux-x64", source, exe)
    if comp.returncode != 0:
        return 0, f"casefold guard page test: compile failed: {comp.stderr[:500]}"
    data = exe.read_bytes()
    signature = bytes.fromhex("4989fa4989f3b840404040660f6ee0")
    end_marker = bytes.fromhex("0f94c00fb6c0c3")
    start = data.find(signature)
    end = data.find(end_marker, start) if start >= 0 else -1
    if start < 0 or end < 0 or end + len(end_marker) - start > 400:
        return 0, "casefold guard page test: emitted EqualIgnoreCase helper not found"
    code = data[start:end + len(end_marker)]

    libc = ctypes.CDLL(None, use_errno=True)
    void_p = ctypes.c_void_p
    libc.mmap.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_long]
    libc.mmap.restype = void_p
    libc.mprotect.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int]
    libc.mprotect.restype = ctypes.c_int
    libc.munmap.argtypes = [void_p, ctypes.c_size_t]
    libc.munmap.restype = ctypes.c_int
    page = 4096
    mappings = []
    try:
        def allocate(size, prot):
            addr = libc.mmap(None, size, prot, 2 | 0x20, -1, 0)
            if addr is None or addr == void_p(-1).value:
                raise OSError(ctypes.get_errno(), "mmap failed")
            mappings.append((addr, size))
            return addr

        code_addr = allocate(page, 1 | 2 | 4)
        ctypes.memmove(code_addr, code, len(code))
        if libc.mprotect(code_addr, page, 1 | 4) != 0:
            raise OSError(ctypes.get_errno(), "mprotect code failed")
        equal_fold = ctypes.CFUNCTYPE(ctypes.c_int, void_p, void_p)(code_addr)
        guard = allocate(page * 2, 1 | 2)
        if libc.mprotect(guard + page, page, 0) != 0:
            raise OSError(ctypes.get_errno(), "mprotect guard failed")
        scratch = allocate(page, 1 | 2)

        def fold(raw):
            return bytes((x + 32 if 65 <= x <= 90 else x) for x in raw)

        for off in range(4080, page):
            n = page - off - 1
            raw = (b"aBcDeFgHiJkLmNoPqRsTuVwXyZ" * 10)[:n]
            alt = fold(raw)
            ctypes.memmove(guard + off, raw + b"\0", n + 1)
            ctypes.memmove(scratch, alt + b"\0", n + 1)
            if equal_fold(guard + off, scratch) != 1:
                return 0, f"casefold guard page test: page offset {off} equal failed"
            if equal_fold(guard + off, guard + off) != 1:
                return 0, f"casefold guard page test: self compare failed at {off}"
            if n > 0:
                bad = bytearray(alt)
                bad[n - 1] ^= 1
                ctypes.memmove(scratch, bytes(bad) + b"\0", n + 1)
                if equal_fold(guard + off, scratch) != 0:
                    return 0, f"casefold guard page test: mismatch failed at {off}"
        raw = bytearray((b"AbCdEfGhIjKlMnOpQrStUvWxYz" * 4)[:96])
        raw[10] = 0xC3
        raw[11] = 0xA9
        alt = fold(raw)
        ctypes.memmove(guard + 3999, bytes(raw) + b"\0", len(raw) + 1)
        ctypes.memmove(scratch, alt + b"\0", len(raw) + 1)
        if equal_fold(guard + 3999, scratch) != 1:
            return 0, "casefold guard page test: multi-block equal failed"
        bad = bytearray(alt)
        bad[94] ^= 1
        ctypes.memmove(scratch, bytes(bad) + b"\0", len(raw) + 1)
        if equal_fold(guard + 3999, scratch) != 0:
            return 0, "casefold guard page test: multi-block mismatch failed"
        ctypes.memmove(guard + 3999, b"abc\0XYZ\0", 8)
        ctypes.memmove(scratch, b"ABC\0xyz\0", 8)
        if equal_fold(guard + 3999, scratch) != 1:
            return 0, "casefold guard page test: bytes after NUL affected compare"
        ctypes.memmove(scratch, b"ABC\0xyq\0", 8)
        if equal_fold(guard + 3999, scratch) != 1:
            return 0, "casefold guard page test: suffix after NUL affected compare"

        for value in range(1, 256):
            ctypes.memmove(scratch, bytes([value, 0]), 2)
            ctypes.memmove(scratch + 8, bytes([value ^ 0x20, 0]), 2)
            expected = 1 if (65 <= value <= 90 or 97 <= value <= 122) else 0
            if equal_fold(scratch, scratch + 8) != expected:
                return 0, f"casefold guard page test: byte pair mask failed for {value}"

        state = 0x13579BDF
        for iteration in range(1000):
            state = (state * 1664525 + 1013904223) & 0xFFFFFFFF
            n = (state >> 16) % 65
            raw = bytearray()
            for _ in range(n):
                state = (state * 1664525 + 1013904223) & 0xFFFFFFFF
                raw.append(1 + ((state >> 16) % 255))
            state = (state * 1664525 + 1013904223) & 0xFFFFFFFF
            other = bytearray(raw)
            if (state & 1) == 0:
                for j in range(len(other)):
                    state = (state * 1664525 + 1013904223) & 0xFFFFFFFF
                    if 65 <= other[j] <= 90 and (state & 1) == 0:
                        other[j] += 32
                    elif 97 <= other[j] <= 122 and (state & 1) == 0:
                        other[j] -= 32
            elif other:
                pos = (state >> 8) % len(other)
                other[pos] = other[pos] ^ 1
            if ((state >> 4) & 1) == 0:
                other.append(((state >> 20) & 63) + 1)
            tail_a = bytes([89, 65, 120, 200])
            tail_b = bytes([90, 97, 88, 100])
            off_a = (state >> 8) % 64
            off_b = (state >> 12) % 64
            ctypes.memmove(scratch + off_a, bytes(raw) + b"\0" + tail_a, len(raw) + 1 + len(tail_a))
            second = allocate(page, 1 | 2) if iteration == 0 else second
            ctypes.memmove(second + off_b, bytes(other) + b"\0" + tail_b, len(other) + 1 + len(tail_b))
            expected = 1 if fold(bytes(raw)) == fold(bytes(other)) else 0
            if equal_fold(scratch + off_a, second + off_b) != expected:
                return 0, f"casefold guard page test: oracle mismatch iteration {iteration}"
        return 1, None
    except OSError as exc:
        return 0, f"casefold guard page test setup failed: {exc}"
    finally:
        for addr, size in reversed(mappings):
            libc.munmap(addr, size)


def check_prefix_suffix_page_guard(nifec: Path, temp_root: Path):
    if platform.system() != "Linux":
        return 0, None
    import ctypes

    source = temp_root / "guard_sw.nife"
    source.write_text(
        "using std;\n"
        "public i32 Main() {\n"
        "    str a = Args.Count() > 0 ? Args.Get(0) : \"abc\";\n"
        "    str b = Args.Count() > 1 ? Args.Get(1) : \"ab\";\n"
        "    mut i32 r = 0;\n"
        "    if (Str.StartsWith(a, b)) { r += 1; }\n"
        "    if (Str.EndsWith(a, b)) { r += 2; }\n"
        "    return r;\n"
        "}\n",
        encoding="utf-8",
    )
    exe = temp_root / "guard_sw"
    comp = compile_case(nifec, "linux-x64", source, exe)
    if comp.returncode != 0:
        return 0, f"prefix/suffix guard page test: compile failed: {comp.stderr[:500]}"
    data = exe.read_bytes()
    sw_sig = bytes.fromhex("4989fa4989f3660fefdb4489d025ff0f0000")
    sw_start = data.find(sw_sig)
    sw_end_marker = bytes.fromhex("31c0c3")
    sw_end = data.find(sw_end_marker, sw_start) + len(sw_end_marker) if sw_start >= 0 else -1
    len_sig = bytes.fromhex("4989f94989fa4983e2f04989f84183e00f660fefc966410f6f02660f74c1")
    len_start = data.find(len_sig)
    len_end_marker = bytes.fromhex("4c29c8c3")
    len_end = data.find(len_end_marker, len_start) + len(len_end_marker) if len_start >= 0 else -1
    ew_sig = bytes.fromhex("554889e54883ec2048897df8488975f0")
    ew_start = data.find(ew_sig)
    ew_end_marker = bytes.fromhex("4889ec5dc3")
    ew_end = data.find(ew_end_marker, ew_start) + len(ew_end_marker) if ew_start >= 0 else -1
    if min(sw_start, len_start, ew_start) < 0 or min(sw_end, len_end, ew_end) < 0:
        return 0, "prefix/suffix guard page test: emitted helpers not found"
    sw_code = bytearray(data[sw_start:sw_end])
    ew_code = bytearray(data[ew_start:ew_end])
    len_code = bytearray(data[len_start:len_end])
    sw_off = 0
    ew_off = (len(sw_code) + 15) & ~15
    len_off = (ew_off + len(ew_code) + 15) & ~15
    patched = 0
    for i in range(len(ew_code) - 4):
        if ew_code[i] == 0xE8:
            rel = int.from_bytes(ew_code[i + 1:i + 5], "little", signed=True)
            if ew_start + i + 5 + rel == len_start:
                new_rel = len_off - (ew_off + i + 5)
                ew_code[i + 1:i + 5] = (new_rel & 0xFFFFFFFF).to_bytes(4, "little")
                patched += 1
    if patched != 2:
        return 0, f"prefix/suffix guard page test: expected 2 EndsWith length calls, patched {patched}"
    code_size = len_off + len(len_code)
    if code_size > 4096:
        return 0, "prefix/suffix guard page test: extracted helper code too large"

    libc = ctypes.CDLL(None, use_errno=True)
    void_p = ctypes.c_void_p
    libc.mmap.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_long]
    libc.mmap.restype = void_p
    libc.mprotect.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int]
    libc.mprotect.restype = ctypes.c_int
    libc.munmap.argtypes = [void_p, ctypes.c_size_t]
    libc.munmap.restype = ctypes.c_int
    page = 4096
    mappings = []
    try:
        def allocate(size, prot):
            addr = libc.mmap(None, size, prot, 2 | 0x20, -1, 0)
            if addr is None or addr == void_p(-1).value:
                raise OSError(ctypes.get_errno(), "mmap failed")
            mappings.append((addr, size))
            return addr

        code_addr = allocate(page, 1 | 2)
        code = bytearray(page)
        code[sw_off:sw_off + len(sw_code)] = sw_code
        code[ew_off:ew_off + len(ew_code)] = ew_code
        code[len_off:len_off + len(len_code)] = len_code
        ctypes.memmove(code_addr, bytes(code), page)
        if libc.mprotect(code_addr, page, 1 | 4) != 0:
            raise OSError(ctypes.get_errno(), "mprotect code failed")
        starts_with = ctypes.CFUNCTYPE(ctypes.c_int, void_p, void_p)(code_addr + sw_off)
        ends_with = ctypes.CFUNCTYPE(ctypes.c_int, void_p, void_p)(code_addr + ew_off)
        guard = allocate(page * 2, 1 | 2)
        scratch = allocate(page * 2, 1 | 2)
        if libc.mprotect(guard + page, page, 0) != 0 or libc.mprotect(scratch + page, page, 0) != 0:
            raise OSError(ctypes.get_errno(), "mprotect guard failed")

        def place(base, offset, raw):
            ctypes.memmove(base + offset, raw + b"\0", len(raw) + 1)

        def make_bytes(n, seed, salt=0):
            return bytes((((i * 37 + seed + salt) % 255) + 1) for i in range(n))

        for offset in range(4080, page):
            n = page - offset - 1
            text = make_bytes(n, offset)
            place(guard, offset, text)
            patterns = [b"", text[:n // 2], text[:1], text, text + b"x", b"x" + text]
            if n > 0:
                patterns.append(text[:-1] + bytes([((text[-1] + 1) % 255) + 1]))
            for pat in patterns:
                poff = page - len(pat) - 1
                place(scratch, poff, pat)
                if starts_with(guard + offset, scratch + poff) != (1 if text.startswith(pat) else 0):
                    return 0, f"prefix/suffix guard page test: StartsWith offset {offset} len {len(pat)}"
                if ends_with(guard + offset, scratch + poff) != (1 if text.endswith(pat) else 0):
                    return 0, f"prefix/suffix guard page test: EndsWith offset {offset} len {len(pat)}"

        base = 4000
        text = make_bytes(80, 7)
        place(guard, base, text)
        long_patterns = [
            b"", text[:1], text[:15], text[:16], text[:17], text[:31], text[:32],
            text[:33], text[:64], text, b"x" + text, text + b"x",
            text[:79] + bytes([((text[79] + 1) % 255) + 1]),
        ]
        for idx, pat in enumerate(long_patterns):
            place(scratch, 1000, pat)
            if starts_with(guard + base, scratch + 1000) != (1 if text.startswith(pat) else 0):
                return 0, f"prefix/suffix guard page test: multi-block StartsWith case {idx}"
            if ends_with(guard + base, scratch + 1000) != (1 if text.endswith(pat) else 0):
                return 0, f"prefix/suffix guard page test: multi-block EndsWith case {idx}"
        for pat in [text[:15], text[:16], text[:17], text[:31], text[:32], text[:33]]:
            poff = page - len(pat) - 1
            place(scratch, poff, pat)
            if starts_with(guard + base, scratch + poff) != (1 if text.startswith(pat) else 0):
                return 0, f"prefix/suffix guard page test: boundary StartsWith len {len(pat)}"
            if ends_with(guard + base, scratch + poff) != (1 if text.endswith(pat) else 0):
                return 0, f"prefix/suffix guard page test: boundary EndsWith len {len(pat)}"

        ctypes.memmove(scratch + 2000, b"abc\0JUNKxyz\0", 12)
        ctypes.memmove(guard + 3000, b"abcdef\0", 7)
        if starts_with(guard + 3000, scratch + 2000) != 1:
            return 0, "prefix/suffix guard page test: startsWith bytes after NUL affected result"
        ctypes.memmove(guard + 3000, b"xyzabc\0", 7)
        if ends_with(guard + 3000, scratch + 2000) != 1:
            return 0, "prefix/suffix guard page test: endsWith bytes after NUL affected result"
        ctypes.memmove(scratch + 2000, b"abd\0JUNK\0", 9)
        ctypes.memmove(guard + 3000, b"abcdef\0", 7)
        if starts_with(guard + 3000, scratch + 2000) != 0:
            return 0, "prefix/suffix guard page test: startsWith mismatch failed"
        ctypes.memmove(scratch + 2000, b"abd\0JUNK\0", 9)
        ctypes.memmove(guard + 3000, b"xyzabc\0", 7)
        if ends_with(guard + 3000, scratch + 2000) != 0:
            return 0, "prefix/suffix guard page test: endsWith mismatch failed"
        return 1, None
    except OSError as exc:
        return 0, f"prefix/suffix guard page test setup failed: {exc}"
    finally:
        for addr, size in reversed(mappings):
            libc.munmap(addr, size)


def check_reverse_scan_page_guard(nifec: Path, temp_root: Path):
    if platform.system() != "Linux":
        return 0, None
    import ctypes

    source = temp_root / "guard_reverse.nife"
    source.write_text(
        "using std;\n"
        "public i32 Main() {\n"
        "    str a = Args.Count() > 0 ? Args.Get(0) : \"abc\";\n"
        "    return Str.LastByte(a, 0, Str.Length(a), 97, 98) + "
        "Str.LastNotByte(a, 0, Str.Length(a), 97, 98);\n"
        "}\n",
        encoding="utf-8",
    )
    exe = temp_root / "guard_reverse"
    comp = compile_case(nifec, "linux-x64", source, exe)
    if comp.returncode != 0:
        return 0, f"reverse scan guard page test: compile failed: {comp.stderr[:500]}"
    data = exe.read_bytes()
    helper_sig = bytes.fromhex("4d89c2554889e54883ec30")
    helper_end = bytes.fromhex("4889ec5dc3")
    len_sig = bytes.fromhex("4989f94989fa4983e2f04989f84183e00f660fefc966410f6f02660f74c1")
    len_end_marker = bytes.fromhex("4c29c8c3")
    len_start = data.find(len_sig)
    len_end = data.find(len_end_marker, len_start) + len(len_end_marker) if len_start >= 0 else -1
    if len_start < 0 or len_end < len(len_end_marker) or len_end - len_start > 256:
        return 0, "reverse scan guard page test: emitted Str.Length helper not found"
    len_code = bytearray(data[len_start:len_end])
    helpers = []
    idx = 0
    while True:
        start = data.find(helper_sig, idx)
        if start < 0:
            break
        end = data.find(helper_end, start)
        if end < 0:
            return 0, "reverse scan guard page test: emitted helper terminator not found"
        helpers.append((start, bytearray(data[start:end + len(helper_end)])))
        idx = start + 1
    if len(helpers) != 2:
        return 0, f"reverse scan guard page test: expected 2 helpers, found {len(helpers)}"
    last_code = not_code = None
    last_start = not_start = 0
    for start, code in helpers:
        if b"\x35\xff\xff\x00\x00" in code:
            not_start, not_code = start, code
        else:
            last_start, last_code = start, code
    if last_code is None or not_code is None:
        return 0, "reverse scan guard page test: helper polarity signatures not found"
    last_off = 0
    not_off = (len(last_code) + 15) & ~15
    len_off = (not_off + len(not_code) + 15) & ~15
    code_size = len_off + len(len_code)
    if code_size > 4096:
        return 0, "reverse scan guard page test: extracted helper code too large"

    def patch_len_calls(code, old_start, new_off):
        patched = 0
        for i in range(len(code) - 4):
            if code[i] == 0xE8:
                rel = int.from_bytes(code[i + 1:i + 5], "little", signed=True)
                if old_start + i + 5 + rel == len_start:
                    new_rel = len_off - (new_off + i + 5)
                    code[i + 1:i + 5] = (new_rel & 0xFFFFFFFF).to_bytes(4, "little")
                    patched += 1
        return patched

    if patch_len_calls(last_code, last_start, last_off) != 1 or patch_len_calls(not_code, not_start, not_off) != 1:
        return 0, "reverse scan guard page test: expected one length call per helper"

    libc = ctypes.CDLL(None, use_errno=True)
    void_p = ctypes.c_void_p
    libc.mmap.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_long]
    libc.mmap.restype = void_p
    libc.mprotect.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int]
    libc.mprotect.restype = ctypes.c_int
    libc.munmap.argtypes = [void_p, ctypes.c_size_t]
    libc.munmap.restype = ctypes.c_int
    page = 4096
    mappings = []
    try:
        def allocate(size, prot):
            addr = libc.mmap(None, size, prot, 2 | 0x20, -1, 0)
            if addr is None or addr == void_p(-1).value:
                raise OSError(ctypes.get_errno(), "mmap failed")
            mappings.append((addr, size))
            return addr

        code_addr = allocate(page, 1 | 2)
        blob = bytearray(page)
        blob[last_off:last_off + len(last_code)] = last_code
        blob[not_off:not_off + len(not_code)] = not_code
        blob[len_off:len_off + len(len_code)] = len_code
        ctypes.memmove(code_addr, bytes(blob), page)
        if libc.mprotect(code_addr, page, 1 | 4) != 0:
            raise OSError(ctypes.get_errno(), "mprotect code failed")
        fn_type = ctypes.CFUNCTYPE(
            ctypes.c_int, void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int)
        last_byte = fn_type(code_addr + last_off)
        last_not_byte = fn_type(code_addr + not_off)
        guard = allocate(page * 2, 1 | 2)
        if libc.mprotect(guard + page, page, 0) != 0:
            raise OSError(ctypes.get_errno(), "mprotect guard failed")

        def ref_last(raw, start, end, a, b):
            if start < 0 or start > end or end > len(raw):
                return -1
            a &= 255
            b &= 255
            for i in range(end - 1, start - 1, -1):
                if raw[i] == a or raw[i] == b:
                    return i
            return -1

        def ref_last_not(raw, start, end, a, b):
            if start < 0 or start > end or end > len(raw):
                return -1
            a &= 255
            b &= 255
            for i in range(end - 1, start - 1, -1):
                if raw[i] != a and raw[i] != b:
                    return i
            return -1

        def check_ranges(base, raw, a, b, label):
            n = len(raw)
            ranges = [
                (0, n), (0, 0), (n, n), (n // 2, n),
                (-1, n), (-2, 0), (n + 1, n), (0, n + 1),
                (n, n + 1), (n + 2, n + 2), (1, 0), (n, n - 1),
            ]
            for start, end in ranges:
                if last_byte(base, start, end, a, b) != ref_last(raw, start, end, a, b):
                    return f"reverse scan guard page test: LastByte {label} range ({start}, {end}) bytes ({a}, {b})"
                if last_not_byte(base, start, end, a, b) != ref_last_not(raw, start, end, a, b):
                    return f"reverse scan guard page test: LastNotByte {label} range ({start}, {end}) bytes ({a}, {b})"
            return None

        for offset in range(4080, page):
            n = page - offset - 1
            raw = bytearray((((i * 37 + offset) % 255) + 1) for i in range(n))
            if n > 0:
                raw[-1] = 200
            ctypes.memmove(guard + offset, bytes(raw) + b"\0", n + 1)
            pairs = [(200, 200), (65, 66), (0, 255)]
            if n > 0:
                pairs.append((raw[0], raw[n - 1]))
            for a, b in pairs:
                failure = check_ranges(guard + offset, bytes(raw), a, b, f"offset {offset}")
                if failure is not None:
                    return 0, failure

        for n in (16, 17, 31, 32, 33, 47, 64, 95, 96):
            offset = page - n - 1
            raw = bytearray((((i * 53 + n) % 255) + 1) for i in range(n))
            raw[0] = 202
            raw[n - 2] = 201
            raw[n - 1] = 200
            ctypes.memmove(guard + offset, bytes(raw) + b"\0", n + 1)
            for a, b in ((200, 200), (65, 66), (202, 201), (0, 255)):
                failure = check_ranges(guard + offset, bytes(raw), a, b, f"multi-block {n}")
                if failure is not None:
                    return 0, failure
        return 1, None
    except OSError as exc:
        return 0, f"reverse scan guard page test setup failed: {exc}"
    finally:
        for addr, size in reversed(mappings):
            libc.munmap(addr, size)


def check_csv_page_guard(nifec: Path, temp_root: Path):
    if platform.system() != "Linux":
        return 0, None
    import ctypes

    source = temp_root / "guard_csv.nife"
    source.write_text(
        "using std;\n"
        "public i32 Main() {\n"
        "    mut buffer row = Str.ToBuffer(\"a,b\");\n"
        "    mut buffer out = Buffer.New(2);\n"
        "    mut i32 r = Buffer.CsvCount(in row);\n"
        "    r += Buffer.CsvField(in row, 1, ref out);\n"
        "    return r;\n"
        "}\n",
        encoding="utf-8",
    )
    exe = temp_root / "guard_csv"
    comp = compile_case(nifec, "linux-x64", source, exe)
    if comp.returncode != 0:
        return 0, f"csv guard page test: compile failed: {comp.stderr[:500]}"
    data = exe.read_bytes()
    count_sig = bytes.fromhex("4989fb4d8b53f84d63d24d85d2")
    field_sig = bytes.fromhex("4989fb4863c64889d2")
    end_marker = bytes.fromhex("b8ffffffffc3")
    count_start = data.find(count_sig)
    field_start = data.find(field_sig)
    if count_start < 0 or field_start < 0:
        return 0, "csv guard page test: emitted helpers not found"
    count_end = data.find(end_marker, count_start)
    field_end = data.find(end_marker, field_start)
    if count_end < 0 or field_end < 0:
        return 0, "csv guard page test: emitted helper terminators not found"
    count_code = data[count_start:count_end + len(end_marker)]
    field_code = data[field_start:field_end + len(end_marker)]
    if len(count_code) > 1024 or len(field_code) > 1024:
        return 0, "csv guard page test: extracted helper code too large"
    if not (count_start + len(count_code) <= field_start or
            field_start + len(field_code) <= count_start):
        return 0, "csv guard page test: emitted helpers overlap"

    libc = ctypes.CDLL(None, use_errno=True)
    void_p = ctypes.c_void_p
    libc.mmap.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_long]
    libc.mmap.restype = void_p
    libc.mprotect.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int]
    libc.mprotect.restype = ctypes.c_int
    libc.munmap.argtypes = [void_p, ctypes.c_size_t]
    libc.munmap.restype = ctypes.c_int
    page = 4096
    mappings = []
    try:
        def allocate(size, prot):
            addr = libc.mmap(None, size, prot, 2 | 0x20, -1, 0)
            if addr is None or addr == void_p(-1).value:
                raise OSError(ctypes.get_errno(), "mmap failed")
            mappings.append((addr, size))
            return addr

        def load_fn(code, argtypes):
            addr = allocate(page, 1 | 2)
            ctypes.memmove(addr, code, len(code))
            if libc.mprotect(addr, page, 1 | 4) != 0:
                raise OSError(ctypes.get_errno(), "mprotect code failed")
            return ctypes.CFUNCTYPE(ctypes.c_int, *argtypes)(addr)

        count_fn = load_fn(count_code, [void_p])
        field_fn = load_fn(field_code, [void_p, ctypes.c_int, void_p])
        row_mem = allocate(page * 2, 1 | 2)
        dst_mem = allocate(page * 2, 1 | 2)
        if libc.mprotect(row_mem + page, page, 0) != 0 or libc.mprotect(dst_mem + page, page, 0) != 0:
            raise OSError(ctypes.get_errno(), "mprotect guard failed")

        def ref_count(raw):
            n = len(raw)
            i = 0
            field = 0
            while True:
                if i == n:
                    if field == 2147483647:
                        return -1
                    field += 1
                    break
                c = raw[i]
                if c == 34:
                    i += 1
                    while True:
                        if i == n:
                            return -1
                        c = raw[i]
                        if c == 34:
                            i += 1
                            if i == n or raw[i] != 34:
                                break
                        i += 1
                    if i != n and raw[i] != 44:
                        return -1
                else:
                    while True:
                        if c == 44:
                            break
                        if c == 34 or c == 10 or c == 13:
                            return -1
                        i += 1
                        if i == n:
                            break
                        c = raw[i]
                if field == 2147483647:
                    return -1
                field += 1
                if i == n:
                    break
                i += 1
            return field

        def ref_field(raw, index, capacity):
            if index < 0:
                return -1, b""
            n = len(raw)
            i = 0
            field = 0
            out = bytearray()
            while True:
                if i == n:
                    if field == 2147483647:
                        return -1, bytes(out)
                    field += 1
                    break
                c = raw[i]
                if c == 34:
                    i += 1
                    while True:
                        if i == n:
                            return -1, bytes(out)
                        c = raw[i]
                        if c == 34:
                            i += 1
                            if i == n or raw[i] != 34:
                                break
                        if field == index:
                            if len(out) == capacity:
                                return -1, bytes(out)
                            out.append(c)
                        i += 1
                    if i != n and raw[i] != 44:
                        return -1, bytes(out)
                else:
                    while True:
                        if c == 44:
                            break
                        if c == 34 or c == 10 or c == 13:
                            return -1, bytes(out)
                        if field == index:
                            if len(out) == capacity:
                                return -1, bytes(out)
                            out.append(c)
                        i += 1
                        if i == n:
                            break
                        c = raw[i]
                if field == 2147483647:
                    return -1, bytes(out)
                field += 1
                if i == n:
                    break
                i += 1
            if index < field:
                return len(out), bytes(out)
            return -1, bytes(out)

        def place_row(raw):
            n = len(raw)
            ptr = row_mem + page - n
            ctypes.memmove(ptr - 8, n.to_bytes(8, "little"), 8)
            if n:
                ctypes.memmove(ptr, raw, n)
            return ptr

        def place_dest(capacity):
            ptr = dst_mem + page - capacity
            ctypes.memmove(ptr - 8, capacity.to_bytes(8, "little"), 8)
            if capacity:
                ctypes.memmove(ptr, b"\xa5" * capacity, capacity)
            return ptr

        def check_pattern(raw, label):
            n = len(raw)
            row_ptr = place_row(raw)
            expected = ref_count(raw)
            got = count_fn(row_ptr)
            if got != expected:
                return f"csv guard page test: count {label} expected {expected}, got {got}"
            if n <= 16:
                indices = list(range(-2, n + 3))
            else:
                indices = [-2, -1, 0, 1, 2, 3, n // 2, n, n + 1]
            for index in indices:
                full_result, full_out = ref_field(raw, index, n)
                caps = sorted({0, max(0, len(full_out) - 1), len(full_out), len(full_out) + 1})
                for cap in caps:
                    if cap > 4081:
                        continue
                    dst_ptr = place_dest(cap)
                    got_field = field_fn(row_ptr, index, dst_ptr)
                    want_field, want_out = ref_field(raw, index, cap)
                    if got_field != want_field:
                        return f"csv guard page test: field {label} index {index} cap {cap} expected {want_field}, got {got_field}"
                    if cap:
                        actual = ctypes.string_at(dst_ptr, cap)
                        expected_bytes = want_out + b"\xa5" * (cap - len(want_out))
                        if actual != expected_bytes:
                            return f"csv guard page test: destination {label} index {index} cap {cap} mismatch"
                if full_result >= 0 and full_result != len(full_out):
                    return f"csv guard page test: reference {label} index {index} inconsistent"
            return None

        lengths = [0, 1, 2, 3, 4, 5, 6, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129, 255, 256, 257, 4079, 4080]
        for n in lengths:
            patterns = [("plain", b"a" * n if n else b"")]
            if n:
                patterns.append(("commas", b"," * n))
                patterns.append(("pair", (b"a,b," * ((n + 3) // 4))[:n]))
                if n >= 2:
                    patterns.append(("quoted", b'"' + b"x" * (n - 2) + b'"'))
                else:
                    patterns.append(("quote", b'"'))
                if n >= 4:
                    patterns.append(("closing_tail", b'a,"' + b"x" * (n - 4) + b'"'))
                    patterns.append(("doubled_tail", b'"' + b"x" * (n - 4) + b'"""'))
                if n >= 3:
                    patterns.append(("bad_tail_quote", b"a," + b"x" * (n - 3) + b'"'))
            for name, raw in patterns:
                failure = check_pattern(raw, f"{name} len {n}")
                if failure is not None:
                    return 0, failure
        return 1, None
    except OSError as exc:
        return 0, f"csv guard page test setup failed: {exc}"
    finally:
        for addr, size in reversed(mappings):
            libc.munmap(addr, size)


def check_trim_space_page_guard(nifec: Path, temp_root: Path):
    if platform.system() != "Linux":
        return 0, None
    import ctypes

    guard_source = temp_root / "guard_trim_space.nife"
    guard_source.write_text("""using std;
using Text;
extern("libc.so.6", "msvcrt.dll") i32 mprotect(u64 address, u64 size, i32 prot);

private unsafe u64 ReservePages() {
    buffer pages = Buffer.New(8176);
    return Buffer.Pointer(in pages);
}

private void FillTrimSpace(ref buffer data, i32 start, i32 count) {
    mut i32 i = 0;
    while (i < count) {
        i32 m = i % 6;
        data[start + i] = m == 5 ? 32 : 9 + m;
        i += 1;
    }
}

private bool CheckTrim(ref buffer data, i32 lead, i32 trail) {
    i32 n = Buffer.Length(in data);
    mut i32 i = 0;
    while (i < n) {
        data[i] = 65 + i % 26;
        i += 1;
    }
    FillTrimSpace(ref data, 0, lead);
    FillTrimSpace(ref data, n - trail, trail);
    i32 core = n - lead - trail;
    if (core > 3) {
        data[lead] = 0;
        data[lead + 1] = 255;
        data[n - trail - 1] = 8;
        data[n - trail - 2] = 128;
    }
    buffer result = Text.Trim(in data);
    if (Buffer.Length(in result) != core) { return false; }
    i = 0;
    while (i < core) {
        if (result[i] != data[lead + i]) { return false; }
        i += 1;
    }
    return true;
}

private bool CheckBlank(ref buffer data) {
    i32 n = Buffer.Length(in data);
    FillTrimSpace(ref data, 0, n);
    buffer result = Text.Trim(in data);
    return Buffer.Length(in result) == 0;
}

public i32 Main() {
    unsafe {
        u64 base = ReservePages();
        mut buffer data = Buffer.New(4080);
        if (base == 0 || Buffer.Pointer(in data) != base) { return 1; }
        if (mprotect(base + 4080, 4096, 0) != 0) { return 2; }
        mut i32 lead = 0;
        while (lead <= 36) {
            mut i32 trail = 0;
            while (trail <= 36) {
                if (!CheckTrim(ref data, lead, trail)) { return 3; }
                trail += 1;
            }
            lead += 1;
        }
        if (!CheckBlank(ref data)) { return 4; }
        mut i32 k = 1;
        while (k <= 80) {
            FillTrimSpace(ref data, 4080 - k, k);
            i32 start = 4080 - k;
            if (Buffer.SkipSpace(in data, start, 4080) != 4080) { return 5; }
            if (Buffer.TrimEndSpace(in data, start, 4080) != start) { return 6; }
            if (Buffer.SkipSpace(in data, 0, 4081) != -1 ||
                Buffer.TrimEndSpace(in data, -1, 4080) != -1 ||
                Buffer.SkipSpace(in data, 1, 0) != -1 ||
                Buffer.TrimEndSpace(in data, 4080, 4079) != -1) { return 7; }
            k += 1;
        }
    }
    return 0;
}
""", encoding="utf-8")
    guard_exe = temp_root / "guard_trim_space"
    comp = compile_case(nifec, "linux-x64", guard_source, guard_exe)
    if comp.returncode != 0:
        return 0, f"trim space guard page test: guard compile failed: {comp.stderr[:500]}"
    result = run([str(guard_exe)], 20)
    if result.returncode != 0:
        return 0, f"trim space guard page test: guard program exit {result.returncode}: {result.stderr[:500]}"

    source = temp_root / "guard_trim_space_helpers.nife"
    source.write_text(
        "using std;\n"
        "using Text;\n"
        "public i32 Main() {\n"
        "    buffer sample = Str.ToBuffer(\" \\tabc  \");\n"
        "    buffer trimmed = Text.Trim(in sample);\n"
        "    return Buffer.Length(in trimmed);\n"
        "}\n",
        encoding="utf-8",
    )
    exe = temp_root / "guard_trim_space_helpers"
    comp = compile_case(nifec, "linux-x64", source, exe)
    if comp.returncode != 0:
        return 0, f"trim space guard page test: compile failed: {comp.stderr[:500]}"
    data = exe.read_bytes()
    start_sig = bytes.fromhex("4863c64c63ca4989c04989fa4d8b5af8")
    end_marker = bytes.fromhex("b8ffffffffc3")
    starts = []
    idx = 0
    while True:
        pos = data.find(start_sig, idx)
        if pos < 0:
            break
        starts.append(pos)
        idx = pos + 1
    skip_code = None
    trim_end_code = None
    for pos in starts:
        end = data.find(end_marker, pos)
        if end < 0:
            continue
        code = data[pos:end + len(end_marker)]
        if b"\x0f\xbc" in code and skip_code is None:
            skip_code = code
        elif b"\x0f\xbd" in code and trim_end_code is None:
            trim_end_code = code
    if skip_code is None or trim_end_code is None or len(skip_code) > 512 or len(trim_end_code) > 512:
        return 0, "trim space guard page test: emitted helpers not found"

    libc = ctypes.CDLL(None, use_errno=True)
    void_p = ctypes.c_void_p
    libc.mmap.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_long]
    libc.mmap.restype = void_p
    libc.mprotect.argtypes = [void_p, ctypes.c_size_t, ctypes.c_int]
    libc.mprotect.restype = ctypes.c_int
    libc.munmap.argtypes = [void_p, ctypes.c_size_t]
    libc.munmap.restype = ctypes.c_int
    page = 4096
    mappings = []
    try:
        def allocate(size, prot):
            addr = libc.mmap(None, size, prot, 2 | 0x20, -1, 0)
            if addr is None or addr == void_p(-1).value:
                raise OSError(ctypes.get_errno(), "mmap failed")
            mappings.append((addr, size))
            return addr

        def load_fn(code):
            addr = allocate(page, 1 | 2)
            ctypes.memmove(addr, code, len(code))
            if libc.mprotect(addr, page, 1 | 4) != 0:
                raise OSError(ctypes.get_errno(), "mprotect code failed")
            return ctypes.CFUNCTYPE(ctypes.c_int, void_p, ctypes.c_int, ctypes.c_int)(addr)

        skip_fn = load_fn(skip_code)
        trim_end_fn = load_fn(trim_end_code)
        buf_mem = allocate(page * 2, 1 | 2)
        if libc.mprotect(buf_mem + page, page, 0) != 0:
            raise OSError(ctypes.get_errno(), "mprotect guard failed")

        def ref_skip(raw, start, end):
            if start < 0 or start > end or end > len(raw):
                return -1
            i = start
            while i < end and (raw[i] == 32 or 9 <= raw[i] <= 13):
                i += 1
            return i

        def ref_trim_end(raw, start, end):
            if start < 0 or start > end or end > len(raw):
                return -1
            i = end
            while i > start and (raw[i - 1] == 32 or 9 <= raw[i - 1] <= 13):
                i -= 1
            return i

        def space_bytes(n):
            return bytes(32 if i % 6 == 5 else 9 + i % 6 for i in range(n))

        def place(raw):
            n = len(raw)
            ptr = buf_mem + page - n
            ctypes.memmove(ptr - 8, n.to_bytes(8, "little"), 8)
            if n:
                ctypes.memmove(ptr, raw, n)
            return ptr

        def check_pattern(raw, label):
            n = len(raw)
            ptr = place(raw)
            ranges = [
                (0, n), (0, n // 2), (n // 2, n), (n, n),
                (0, n + 1), (1, 0), (-1, n), (n + 1, n + 1),
                (-2147483648, 0), (0, 2147483647),
            ]
            if n:
                ranges.extend([(1, n), (0, n - 1)])
                for k in (1, 2, 15, 16, 17, 31, 32, 33):
                    if k <= n:
                        ranges.append((n - k, n))
            for start, end in ranges:
                want_skip = ref_skip(raw, start, end)
                want_trim = ref_trim_end(raw, start, end)
                if skip_fn(ptr, start, end) != want_skip:
                    return f"trim space guard page test: SkipSpace {label} range ({start}, {end})"
                if trim_end_fn(ptr, start, end) != want_trim:
                    return f"trim space guard page test: TrimEndSpace {label} range ({start}, {end})"
            return None

        lengths = [
            0, 1, 2, 3, 4, 5, 7, 8, 9, 14, 15, 16, 17, 30, 31, 32, 33,
            47, 48, 49, 63, 64, 65, 66, 79, 80, 81, 95, 96, 97, 127, 128,
            129, 255, 256, 257, 511, 512, 513, 4079, 4080,
        ]
        runs = (1, 2, 8, 15, 16, 17, 31, 32, 33, 47, 48, 49, 63, 64, 65)
        for n in lengths:
            ws = space_bytes(n)
            patterns = [("plain", b"A" * n), ("spaces", ws)]
            for k in runs:
                if k <= n:
                    patterns.append((f"lead{k}", space_bytes(k) + b"B" * (n - k)))
                    patterns.append((f"trail{k}", b"C" * (n - k) + space_bytes(k)))
            if n >= 4:
                stops = bytearray(ws)
                stops[n // 2] = 0
                stops[n - 1] = 8
                stops[0] = 255
                if n > 2:
                    stops[n - 2] = 128
                patterns.append(("stops", bytes(stops)))
            if n >= 64:
                for lead, trail in ((15, 17), (16, 16), (17, 15), (31, 33), (32, 32), (33, 31)):
                    patterns.append((f"both{lead}_{trail}",
                                     space_bytes(lead) + b"D" * (n - lead - trail) + space_bytes(trail)))
            for name, raw in patterns:
                failure = check_pattern(raw, f"{name} len {n}")
                if failure is not None:
                    return 0, failure
        return 1, None
    except OSError as exc:
        return 0, f"trim space guard page test setup failed: {exc}"
    finally:
        for addr, size in reversed(mappings):
            libc.munmap(addr, size)


def check_codec_page_guard(nifec: Path, temp_root: Path):
    if platform.system() != "Linux":
        return 0, None
    source = temp_root / "guard_codec.nife"
    source.write_text("""using std;
extern("libc.so.6", "msvcrt.dll") i32 mprotect(u64 address, u64 size, i32 prot);

private unsafe u64 ReservePages() {
    buffer pages = Buffer.New(16384);
    return Buffer.Pointer(in pages);
}

private void FillAll(ref buffer data, i32 value) {
    i32 n = Buffer.Length(in data);
    mut i32 i = 0;
    while (i < n) {
        data[i] = value;
        i += 1;
    }
}

private unsafe bool GuardBase64DecodeSource(i32 length) {
    u64 base = ReservePages();
    mut buffer source = Buffer.New(length);
    if (base == 0 || Buffer.Pointer(in source) != base) { return false; }
    if (mprotect(base + (length as u64), 4096, 0) != 0) { return false; }
    FillAll(ref source, 65);
    i32 full = length / 4 * 3;
    mut buffer dest = Buffer.New(full);
    mut bool ok = true;
    if (Buffer.Base64Decode(in source, ref dest) != full ||
        dest[0] != 0 || dest[full - 1] != 0) { ok = false; }
    if (ok) {
        source[length - 1] = 61;
        if (Buffer.Base64Decode(in source, ref dest) != full - 1 ||
            dest[0] != 0 || dest[full - 2] != 0) { ok = false; }
    }
    if (ok) {
        source[length - 2] = 61;
        if (Buffer.Base64Decode(in source, ref dest) != full - 2 ||
            dest[0] != 0 || dest[full - 3] != 0) { ok = false; }
    }
    if (ok) {
        FillAll(ref source, 65);
        source[length - 1] = 42;
        FillAll(ref dest, 81);
        if (Buffer.Base64Decode(in source, ref dest) != -1 ||
            dest[0] != 81 || dest[full - 1] != 81) { ok = false; }
    }
    if (ok) {
        FillAll(ref source, 65);
        source[length - 3] = 66;
        source[length - 2] = 61;
        source[length - 1] = 61;
        FillAll(ref dest, 81);
        if (Buffer.Base64Decode(in source, ref dest) != -1 ||
            dest[0] != 81 || dest[full - 1] != 81) { ok = false; }
    }
    if (mprotect(base + (length as u64), 4096, 3) != 0) { return false; }
    return ok;
}

private unsafe bool GuardHexDecodeSource(i32 length) {
    u64 base = ReservePages();
    mut buffer source = Buffer.New(length);
    if (base == 0 || Buffer.Pointer(in source) != base) { return false; }
    if (mprotect(base + (length as u64), 4096, 0) != 0) { return false; }
    mut i32 i = 0;
    while (i < length) {
        source[i] = (i % 2) == 0 ? 65 : 97;
        i += 1;
    }
    i32 half = length / 2;
    mut buffer dest = Buffer.New(half);
    mut bool ok = Buffer.HexDecode(in source, ref dest) == half &&
        dest[0] == 170 && dest[half - 1] == 170;
    if (ok) {
        source[0] = 122;
        FillAll(ref dest, 81);
        if (Buffer.HexDecode(in source, ref dest) != -1 ||
            dest[0] != 81 || dest[half - 1] != 81) { ok = false; }
    }
    if (ok) {
        source[0] = 65;
        source[half] = 122;
        FillAll(ref dest, 81);
        if (Buffer.HexDecode(in source, ref dest) != -1 ||
            dest[0] != 81 || dest[half - 1] != 81) { ok = false; }
    }
    if (ok) {
        source[half] = 97;
        source[length - 1] = 122;
        FillAll(ref dest, 81);
        if (Buffer.HexDecode(in source, ref dest) != -1 ||
            dest[0] != 81 || dest[half - 1] != 81) { ok = false; }
    }
    if (mprotect(base + (length as u64), 4096, 3) != 0) { return false; }
    return ok;
}

private unsafe bool GuardBase64DecodeDest() {
    u64 base = ReservePages();
    mut buffer dest = Buffer.New(4080);
    if (base == 0 || Buffer.Pointer(in dest) != base) { return false; }
    if (mprotect(base + 4080, 4096, 0) != 0) { return false; }
    mut buffer input = Buffer.New(5440);
    FillAll(ref input, 65);
    mut bool ok = Buffer.Base64Decode(in input, ref dest) == 4080 &&
        dest[0] == 0 && dest[4079] == 0;
    if (ok) {
        mut buffer tooLong = Buffer.New(5444);
        FillAll(ref tooLong, 65);
        dest[0] = 81;
        dest[4079] = 82;
        if (Buffer.Base64Decode(in tooLong, ref dest) != -1 ||
            dest[0] != 81 || dest[4079] != 82) { ok = false; }
    }
    if (mprotect(base + 4080, 4096, 3) != 0) { return false; }
    return ok;
}

private unsafe bool GuardHexDecodeDest() {
    u64 base = ReservePages();
    mut buffer dest = Buffer.New(4080);
    if (base == 0 || Buffer.Pointer(in dest) != base) { return false; }
    if (mprotect(base + 4080, 4096, 0) != 0) { return false; }
    mut buffer input = Buffer.New(8160);
    FillAll(ref input, 48);
    mut bool ok = Buffer.HexDecode(in input, ref dest) == 4080 &&
        dest[0] == 0 && dest[4079] == 0;
    if (ok) {
        mut buffer tooLong = Buffer.New(8164);
        FillAll(ref tooLong, 48);
        dest[0] = 81;
        dest[4079] = 82;
        if (Buffer.HexDecode(in tooLong, ref dest) != -1 ||
            dest[0] != 81 || dest[4079] != 82) { ok = false; }
    }
    if (mprotect(base + 4080, 4096, 3) != 0) { return false; }
    return ok;
}

private unsafe bool GuardBase64EncodeDest() {
    u64 base = ReservePages();
    mut buffer result = Buffer.New(4080);
    if (base == 0 || Buffer.Pointer(in result) != base) { return false; }
    if (mprotect(base + 4080, 4096, 0) != 0) { return false; }
    mut buffer source = Buffer.New(3060);
    FillAll(ref source, 0);
    mut bool ok = Buffer.Base64Encode(in source, ref result) &&
        Buffer.Length(in result) == 4080 && result[0] == 65 && result[4079] == 65;
    if (ok) {
        mut buffer tooLong = Buffer.New(3063);
        FillAll(ref tooLong, 7);
        result[0] = 17;
        result[4079] = 34;
        if (Buffer.Base64Encode(in tooLong, ref result) ||
            result[0] != 17 || result[4079] != 34) { ok = false; }
    }
    if (mprotect(base + 4080, 4096, 3) != 0) { return false; }
    return ok;
}

private unsafe bool GuardHexEncodeDest() {
    u64 base = ReservePages();
    mut buffer result = Buffer.New(4080);
    if (base == 0 || Buffer.Pointer(in result) != base) { return false; }
    if (mprotect(base + 4080, 4096, 0) != 0) { return false; }
    mut buffer source = Buffer.New(2040);
    FillAll(ref source, 165);
    mut bool ok = Buffer.HexEncode(in source, ref result) &&
        Buffer.Length(in result) == 4080 && result[0] == 97 && result[1] == 53 &&
        result[4078] == 97 && result[4079] == 53;
    if (ok) {
        mut buffer tooLong = Buffer.New(2041);
        FillAll(ref tooLong, 7);
        result[0] = 17;
        result[4079] = 34;
        if (Buffer.HexEncode(in tooLong, ref result) ||
            result[0] != 17 || result[4079] != 34) { ok = false; }
    }
    if (mprotect(base + 4080, 4096, 3) != 0) { return false; }
    return ok;
}

private unsafe bool GuardBase64EncodeSource(i32 length) {
    u64 base = ReservePages();
    mut buffer source = Buffer.New(length);
    if (base == 0 || Buffer.Pointer(in source) != base) { return false; }
    if (mprotect(base + (length as u64), 4096, 0) != 0) { return false; }
    mut i32 i = 0;
    while (i < length) {
        source[i] = (i * 13 + 7) & 255;
        i += 1;
    }
    i32 expected = (length + 2) / 3 * 4;
    mut buffer result = Buffer.New(expected);
    mut bool ok = Buffer.Base64Encode(in source, ref result) &&
        Buffer.Length(in result) == expected &&
        result[0] >= 43 && result[expected - 1] >= 43;
    if (mprotect(base + (length as u64), 4096, 3) != 0) { return false; }
    return ok;
}

private unsafe bool GuardHexEncodeSource(i32 length) {
    u64 base = ReservePages();
    mut buffer source = Buffer.New(length);
    if (base == 0 || Buffer.Pointer(in source) != base) { return false; }
    if (mprotect(base + (length as u64), 4096, 0) != 0) { return false; }
    mut i32 i = 0;
    while (i < length) {
        source[i] = (i * 17 + 5) & 255;
        i += 1;
    }
    i32 expected = length * 2;
    mut buffer result = Buffer.New(expected);
    mut bool ok = Buffer.HexEncode(in source, ref result) &&
        Buffer.Length(in result) == expected &&
        result[0] >= 48 && result[expected - 1] >= 48;
    if (mprotect(base + (length as u64), 4096, 3) != 0) { return false; }
    return ok;
}

public i32 Main() {
    unsafe {
        if (!GuardBase64DecodeSource(4080)) { return 1; }
        if (!GuardBase64DecodeSource(8176)) { return 2; }
        if (!GuardBase64DecodeSource(12272)) { return 3; }
        if (!GuardHexDecodeSource(4080)) { return 4; }
        if (!GuardHexDecodeSource(8176)) { return 5; }
        if (!GuardHexDecodeSource(12272)) { return 6; }
        if (!GuardBase64DecodeDest()) { return 7; }
        if (!GuardHexDecodeDest()) { return 8; }
        if (!GuardBase64EncodeDest()) { return 9; }
        if (!GuardHexEncodeDest()) { return 10; }
        if (!GuardBase64EncodeSource(4080)) { return 11; }
        if (!GuardBase64EncodeSource(8176)) { return 12; }
        if (!GuardBase64EncodeSource(12272)) { return 13; }
        if (!GuardHexEncodeSource(4080)) { return 14; }
        if (!GuardHexEncodeSource(8176)) { return 15; }
        if (!GuardHexEncodeSource(12272)) { return 16; }
    }
    return 0;
}
""", encoding="utf-8")
    exe = temp_root / "guard_codec"
    comp = compile_case(nifec, "linux-x64", source, exe)
    if comp.returncode != 0:
        return 0, f"codec guard page test: compile failed: {comp.stderr[:500]}"
    result = run([str(exe)], 30)
    if result.returncode != 0:
        return 0, f"codec guard page test: exit {result.returncode}: {result.stderr[:500]}"
    return 1, None


def check_vector_call_fallback(nifec: Path, temp_root: Path):
    """Unused non-leaf helper args must stay scalar (trap parity), and a call
    must clear tracked string facts so later Str.Length loops stay scalar."""
    probes = {
        "trap": (
            "private i32 IgnoreSecond(i32 x, i32 unused) => x;\n"
            "public i32 Main() {\n"
            "    mut i32 i = 0;\n"
            "    mut i32 sum = 0;\n"
            "    while (i < 8) {\n"
            "        sum += IgnoreSecond(i, i / 0);\n"
            "        i += 1;\n"
            "    }\n"
            "    return sum;\n"
            "}\n",
            False,
        ),
        "pre": (
            "using std;\n"
            "public i32 Main() {\n"
            "    str cleared = \"abcdef\";\n"
            "    mut i32 i = 0;\n"
            "    mut i32 sum = 0;\n"
            "    while (i < 17) {\n"
            "        sum += Str.Length(cleared);\n"
            "        i += 1;\n"
            "    }\n"
            "    return sum == 102 ? 0 : 1;\n"
            "}\n",
            True,
        ),
        "post": (
            "using std;\n"
            "private i32 ClearFacts(ref i32 log) { log += 1; return log; }\n"
            "public i32 Main() {\n"
            "    str cleared = \"abcdef\";\n"
            "    mut i32 calls = 0;\n"
            "    i32 x = ClearFacts(ref calls);\n"
            "    mut i32 i = 0;\n"
            "    mut i32 sum = 0;\n"
            "    while (i < 17) {\n"
            "        sum += Str.Length(cleared);\n"
            "        i += 1;\n"
            "    }\n"
            "    return sum == 102 && x == 1 && calls == 1 ? 0 : 1;\n"
            "}\n",
            False,
        ),
    }
    passed = 0
    paddd = bytes.fromhex("660ffe")
    for target in TARGETS:
        for name, (text, want_paddd) in probes.items():
            source = temp_root / f"vector_fallback_{name}.nife"
            source.write_text(text, encoding="utf-8")
            exe = temp_root / f"vector_fallback_{name}_{target}"
            comp = compile_case(nifec, target, source, exe)
            if comp.returncode != 0:
                return 0, f"vector fallback probe {name} [{target}]: compile failed: {comp.stderr[:500]}"
            has_paddd = paddd in exe.read_bytes()
            if want_paddd and not has_paddd:
                return 0, f"vector fallback probe {name} [{target}]: expected vectorized paddd loop"
            if not want_paddd and has_paddd:
                return 0, f"vector fallback probe {name} [{target}]: unexpectedly vectorized"
            passed += 1
    if platform.system() == "Linux":
        trap_exe = temp_root / "vector_fallback_trap_linux-x64"
        trap = run([str(trap_exe)], 20)
        if trap.returncode == 0:
            return 0, "vector fallback probe trap: unused trapping arg did not trap"
        for name in ("pre", "post"):
            exe = temp_root / f"vector_fallback_{name}_linux-x64"
            result = run([str(exe)], 20)
            if result.returncode != 0:
                return 0, f"vector fallback probe {name}: exit {result.returncode}"
        passed += 3
    return passed, None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--nifec", default=str(Path("build") / "nifec"))
    parser.add_argument("--expected-version",
                        help="expected nifec --version value (default: NIFE_BUILD_VERSION or VERSION)")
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
    expected_version = resolve_expected_version(args.expected_version, root.parent / "VERSION")
    version_expected = "nifec " + expected_version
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

    for guard_check in (
        check_str_equal_page_guard,
        check_str_length_page_guard,
        check_find_page_guard,
        check_ascii_end_page_guard,
        check_json_string_end_page_guard,
        check_casefold_page_guard,
        check_prefix_suffix_page_guard,
        check_reverse_scan_page_guard,
        check_csv_page_guard,
        check_trim_space_page_guard,
        check_codec_page_guard,
        check_vector_call_fallback,
    ):
        guard_passed, guard_failure = guard_check(nifec, temp_root)
        if guard_failure is not None:
            failures.append(guard_failure)
        else:
            passed += guard_passed

    shutil.rmtree(temp_root, ignore_errors=True)

    for f in failures:
        print("FAIL:", f)
    print(f"passed={passed} failures={len(failures)} windows_runtime={'yes' if windows_runtime else 'no'}"
          + (f" windows_skipped={skipped_windows}" if skipped_windows else ""))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
