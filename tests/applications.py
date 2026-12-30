import argparse
import os
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
TESTS = ROOT / "tests"
APPS = TESTS / "apps"
GENERICS_LIB = APPS / "generics_lib.nife"
IMPORTS_LIB = APPS / "imports_lib.nife"
EXAMPLES = ROOT / "examples"
GRAPHICS = ROOT / "lib" / "Graphics.nife"
BYTES = ROOT / "lib" / "Bytes.nife"
WINDOW = ROOT / "lib" / "Window.nife"
OPENGL = ROOT / "lib" / "OpenGL.nife"


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def run(cmd, cwd, env, stdin=b"", status=0, preexec_fn=None):
    result = subprocess.run(cmd, cwd=cwd, env=env, input=stdin, capture_output=True, timeout=60,
                            preexec_fn=preexec_fn)
    if status is None:
        check(result.returncode != 0 and result.stderr, f"{cmd}: expected failure with stderr")
    else:
        check(result.returncode == status,
              f"{cmd}: expected exit {status}, got {result.returncode}: "
              f"{result.stdout[:300]!r} {result.stderr[:1000]!r}")
    return result


def _le16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def _le32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def _le64(data, offset):
    return struct.unpack_from("<Q", data, offset)[0]


def _cstring(data, offset):
    end = data.find(b"\0", offset)
    check(end >= 0, f"unterminated string at {offset}")
    return data[offset:end].decode("utf-8", errors="replace")


def shared_export_names(data, target):
    """Read the actual ELF .dynsym or PE export directory symbol names."""
    if target == "linux-x64":
        check(data[:4] == b"\x7fELF" and data[4] == 2 and data[5] == 1,
              "shared library is not ELF64 little-endian")
        shoff = _le64(data, 40)
        shentsize = _le16(data, 58)
        shnum = _le16(data, 60)
        shstrndx = _le16(data, 62)
        check(shentsize == 64 and shstrndx < shnum, "invalid ELF section geometry")
        names_off = _le64(data, shoff + shstrndx * shentsize + 24)
        sections = {}
        for i in range(shnum):
            header = shoff + i * shentsize
            sections[_cstring(data, names_off + _le32(data, header))] = {
                "offset": _le64(data, header + 24),
                "size": _le64(data, header + 32),
                "entry_size": _le64(data, header + 56),
            }
        check(".dynsym" in sections and ".dynstr" in sections,
              "shared ELF library missing dynamic symbol sections")
        dynsym = sections[".dynsym"]
        dynstr = sections[".dynstr"]
        check(dynsym["entry_size"] == 24, "unexpected ELF .dynsym entry size")
        exported = set()
        for pos in range(dynsym["offset"], dynsym["offset"] + dynsym["size"], 24):
            name = _cstring(data, dynstr["offset"] + _le32(data, pos))
            bind_type = data[pos + 4]
            shndx = _le16(data, pos + 6)
            if name and shndx != 0 and bind_type in (0x12, 0x22):
                exported.add(name)
        return exported

    check(data[:2] == b"MZ", "shared library is not a PE image")
    pe = _le32(data, 0x3C)
    check(data[pe:pe + 4] == b"PE\0\0", "shared Dll missing PE signature")
    check(_le16(data, pe + 4) == 0x8664, "shared Dll machine must be x86-64")
    optional_size = _le16(data, pe + 20)
    optional = pe + 24
    check(_le16(data, optional) == 0x20B, "shared Dll must be PE32+")
    directories = optional + 112
    export_rva = _le32(data, directories)
    export_size = _le32(data, directories + 4)
    check(export_rva != 0 and export_size >= 40, "shared Dll has no export directory")
    sections = []
    section_table = optional + optional_size
    for i in range(_le16(data, pe + 6)):
        base = section_table + i * 40
        sections.append((_le32(data, base + 12), _le32(data, base + 16), _le32(data, base + 20)))

    def rva_offset(rva):
        for address, raw_size, raw_offset in sections:
            if address <= rva < address + raw_size:
                return raw_offset + (rva - address)
        raise AssertionError(f"PE RVA {rva:#x} not mapped")

    raw = rva_offset(export_rva)
    name_count = _le32(data, raw + 24)
    names_rva = _le32(data, raw + 32)
    names_raw = rva_offset(names_rva)
    return {_cstring(data, rva_offset(_le32(data, names_raw + i * 4))) for i in range(name_count)}


def check_rejections(compiler, cwd, env):
    cases = {
        "E0362": "public void Main() { buffer b = Buffer.New(1); Console.Read(ref b); }",
        "E0360": "public i32 Main() { mut buffer b = Buffer.New(1); return Buffer.Length(ref b); }",
        "E0361": "public void Main() { Console.Read(ref Buffer.New(1)); }",
        "E0363": "private void F(ref buffer a, in buffer b) {} "
                 "public void Main() { mut buffer b = Buffer.New(1); F(ref b, in b); }",
        "E0371": "private buffer F(in buffer b) { return b; } public void Main() {}",
        "E0373": "public i32 Main() { buffer a = Buffer.New(1); buffer b = a; return a[0]; }",
        "E0380": 'extern("libc.so.6", "kernel32.dll") i32 Foreign(); '
                 "public i32 Main() { return Foreign(); }",
        "E0333": "public i32 Main() { return Helpers.Secret(); }",
        "E0329": "public i32 Main() { Helpers.Pair p = Helpers.MakePair(1, 2); return p.Y; }",
        "E0318": "public i32 Main() { Helpers.Hidden h = Helpers.Hidden(1); return 0; }",
    }
    header = "namespace Invalid;\nusing std;\n"
    helpers = APPS / "helpers.nife"
    for code, body in cases.items():
        source = cwd / (code + ".nife")
        source.write_text(header + body, encoding="utf-8")
        result = run([*compiler, "-o", "invalid", helpers, source], cwd, env, status=1)
        check(source.name.encode() in result.stderr and f"error[{code}]".encode() in result.stderr,
              f"{code}: expected diagnostic in second input: {result.stderr!r}")

    ctor_source = cwd / "E0329_constructor.nife"
    ctor_source.write_text(
        header + "public i32 Main() { Helpers.Pair p = Helpers.Pair(1, 2); return p.X; }\n",
        encoding="utf-8")
    result = run([*compiler, "-o", "invalid", helpers, ctor_source], cwd, env, status=1)
    check(ctor_source.name.encode() in result.stderr
          and result.stderr.count(b"error[E0329]") == 1
          and b"cannot initialize private field 'Y'" in result.stderr,
          f"E0329: foreign constructor was not rejected once with private field message: {result.stderr!r}")

    source = cwd / "library.nife"
    original = helpers.read_bytes()
    source.write_bytes(original)
    alias = cwd / "alias"
    os.link(source, alias)
    for output in (source, alias):
        result = run([*compiler, "-o", output, APPS / "ownership.nife", source, BYTES], cwd, env, status=1)
        check(b"overwrite" in result.stderr and source.read_bytes() == alias.read_bytes() == original,
              f"source alias not protected: {output}: {result.stderr!r}")

    unsafe_source = cwd / "unsafe_handle.nife"
    unsafe_source.write_text(
        header +
        "public void Main() {\n"
        "    mut u64 window = 1;\n    mut u64 renderer = 0;\n    mut u64 texture = 0;\n"
        "    Window.Close(ref window, ref renderer, ref texture);\n}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", unsafe_source, GRAPHICS, WINDOW], cwd, env, status=1)
    check(b"error[E0380]" in result.stderr and unsafe_source.name.encode() in result.stderr,
          f"E0380: unsafe handle wrapper call was accepted: {result.stderr!r}")

    uninit_source = cwd / "unsafe_uninit.nife"
    uninit_source.write_text(
        header +
        "public i32 Main() {\n"
        "    buffer b = Buffer.NewUninitialized(1);\n"
        "    return Buffer.Length(in b);\n}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", uninit_source], cwd, env, status=1)
    check(b"error[E0380]" in result.stderr and uninit_source.name.encode() in result.stderr,
          f"E0380: Buffer.NewUninitialized outside unsafe was accepted: {result.stderr!r}")

    method_lib = cwd / "private_method_lib.nife"
    method_lib.write_text(
        "namespace PrivateMethods;\n"
        "using std;\n"
        "public struct Point {\n"
        "    public i32 X;\n"
        "    private i32 Secret() => X + 1;\n"
        "}\n"
        "public i32 Make() => 1;\n", encoding="utf-8")
    private_source = cwd / "method_private.nife"
    private_source.write_text(
        "namespace PrivateClient;\n"
        "using PrivateMethods;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    Point p = Point(1);\n"
        "    return p.Secret();\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", method_lib, private_source], cwd, env, status=1)
    check(private_source.name.encode() in result.stderr and b"error[E0404]" in result.stderr,
          f"E0404: private method call was accepted: {result.stderr!r}")

    enum_lib = cwd / "private_enum_lib.nife"
    enum_lib.write_text(
        "namespace PrivateEnums;\n"
        "private enum Hidden { Alpha = -2, Beta }\n"
        "public i32 Visible() => 1;\n", encoding="utf-8")
    private_enum = cwd / "private_enum_client.nife"
    private_enum.write_text(
        "namespace PrivateEnumClient;\n"
        "using PrivateEnums;\n"
        "public i32 Main() {\n"
        "    Hidden h = Hidden.Alpha;\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", enum_lib, private_enum], cwd, env, status=1)
    check(private_enum.name.encode() in result.stderr and b"error[E0413]" in result.stderr,
          f"E0413: private enum use was accepted: {result.stderr!r}")

    generic_private_fn = cwd / "generic_private_fn.nife"
    generic_private_fn.write_text(
        "namespace GenericPrivateClient;\n"
        "using GenericsLib;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    return GenericsLib.Secret(1);\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", GENERICS_LIB, generic_private_fn], cwd, env, status=1)
    check(generic_private_fn.name.encode() in result.stderr and b"error[E0333]" in result.stderr,
          f"E0333: private generic function call was accepted: {result.stderr!r}")

    generic_private_struct = cwd / "generic_private_struct.nife"
    generic_private_struct.write_text(
        "namespace GenericPrivateClient;\n"
        "using GenericsLib;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    GenericsLib.Hidden<i32> h = GenericsLib.Hidden::<i32>(1);\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", GENERICS_LIB, generic_private_struct], cwd, env, status=1)
    check(generic_private_struct.name.encode() in result.stderr and b"error[E0318]" in result.stderr,
          f"E0318: private generic struct use was accepted: {result.stderr!r}")

    generic_enum = cwd / "generic_enum_name.nife"
    generic_enum.write_text(
        "namespace GenericAmbigA;\n"
        "public enum Color { Red, Blue }\n", encoding="utf-8")
    generic_fn = cwd / "generic_name_fn.nife"
    generic_fn.write_text(
        "namespace GenericAmbigB;\n"
        "public T Color<T>(T x) => x;\n", encoding="utf-8")
    generic_client = cwd / "generic_ambig_client.nife"
    generic_client.write_text(
        "namespace GenericAmbigClient;\n"
        "using GenericAmbigA;\n"
        "using GenericAmbigB;\n"
        "public i32 Main() {\n"
        "    Color c = Color.Red;\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", generic_enum, generic_fn, generic_client],
                 cwd, env, status=1)
    check(generic_client.name.encode() in result.stderr and b"error[E0332]" in result.stderr,
          f"E0332: enum/generic function ambiguity was accepted: {result.stderr!r}")

    generic_struct = cwd / "generic_name_struct.nife"
    generic_struct.write_text(
        "namespace GenericAmbigB;\n"
        "public struct Color<T> { public T V; }\n", encoding="utf-8")
    generic_client2 = cwd / "generic_ambig_struct_client.nife"
    generic_client2.write_text(
        "namespace GenericAmbigClient;\n"
        "using GenericAmbigA;\n"
        "using GenericAmbigB;\n"
        "public i32 Main() {\n"
        "    Color c = Color.Red;\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", generic_enum, generic_struct, generic_client2],
                 cwd, env, status=1)
    check(generic_client2.name.encode() in result.stderr and b"error[E0332]" in result.stderr,
          f"E0332: enum/generic struct ambiguity was accepted: {result.stderr!r}")


def check_io_failures(target, cwd, env):
    def closed_stdout(exe, prefix=()):
        read_fd, write_fd = os.pipe()
        os.close(read_fd)
        try:
            return subprocess.run([*prefix, str(exe)], stdout=write_fd, stderr=subprocess.DEVNULL,
                                  timeout=60, env=env)
        finally:
            os.close(write_fd)

    pipe_program = cwd / ("pipe_fail" + (".exe" if target == "windows-x64" else ""))
    prefix = ("wine",) if target == "windows-x64" else ()
    result = closed_stdout(pipe_program, prefix)
    check(result.returncode == 10, f"{target} broken stdout: expected exit 10, got {result.returncode}")
    if target == "linux-x64" and sys.platform == "linux":
        with open("/dev/full", "wb") as full:
            result = subprocess.run([str(cwd / "wc")], input=b"hello\n", stdout=full,
                                    stderr=subprocess.PIPE, timeout=60, env=env)
        check(result.returncode == 1 and result.stderr == b"wc: write failed\n",
              f"wc to /dev/full: expected exit 1 and write diagnostic, got {result.returncode}: {result.stderr!r}")
        with open("/dev/full", "wb") as full:
            result = subprocess.run([str(cwd / "console"), "empty"], stdout=full,
                                    stderr=subprocess.PIPE, timeout=60, env=env)
        check(result.returncode == 0 and result.stderr == b"",
              f"console empty to /dev/full: expected exit 0, got {result.returncode}: {result.stderr!r}")


def check_bmp(path):
    data = path.read_bytes()
    check(len(data) == 54 + 800 * 450 * 4 and data[:2] == b"BM", f"{path}: bad BMP size/signature")
    check(struct.unpack_from("<I", data, 2)[0] == len(data), f"{path}: wrong file size")
    header = struct.unpack_from("<IIiiHHI", data, 10)
    check(header == (54, 40, 800, -450, 1, 32, 0), f"{path}: unexpected BMP header {header}")
    for x, y, expected in ((0, 0, 0x28275C), (0, 449, 0x14182F), (799, 449, 0x1C1B3A)):
        pixel = struct.unpack_from("<I", data, 54 + (y * 800 + x) * 4)[0]
        check(pixel == expected, f"{path}: pixel ({x}, {y}) expected {expected:#x}, got {pixel:#x}")
    return data


def bmp(rows, bits=32, top_down=True, offset=54):
    width, height = len(rows[0]), len(rows)
    stride = (width * (bits // 8) + 3) & ~3
    data = bytearray(offset + height * stride)
    struct.pack_into("<2sI4xIIiiHHII", data, 0, b"BM", len(data), offset, 40,
                     width, -height if top_down else height, 1, bits, 0, height * stride)
    for y, row in enumerate(rows if top_down else reversed(rows)):
        pixels = b"".join(struct.pack("<I", color)[:bits // 8] for color in row)
        start = offset + y * stride
        data[start:start + stride] = pixels.ljust(stride, b"\xcd")
    return data


def check_transforms(command, cwd, env):
    rows = [[0xff0000, 0x00ff00, 0x0000ff], [0xffffff, 0x123456, 0x010203]]

    def gray(color):
        r, g, b = color >> 16, (color >> 8) & 255, color & 255
        return ((299 * r + 587 * g + 114 * b + 500) // 1000) * 0x010101

    transforms = {
        "grayscale": [[gray(c) for c in row] for row in rows],
        "invert": [[c ^ 0xffffff for c in row] for row in rows],
        "rotate": list(zip(*reversed(rows))),
    }
    src, dst = cwd / "input.bmp", cwd / "output.bmp"
    for bits, top_down in ((24, False), (24, True), (32, False), (32, True)):
        colors = rows if bits == 24 else [[c | 0xa5000000 for c in row] for row in rows]
        src.write_bytes(bmp(colors, bits, top_down, offset=71))
        for op, expected in transforms.items():
            dst.write_bytes(b"old")
            run([*command, op, src.name, dst.name], cwd, env)
            check(dst.read_bytes() == bmp(expected), f"{bits}-bit top_down={top_down} {op}: unexpected BMP output")

    valid = bmp(rows)
    huge = valid.copy()
    struct.pack_into("<ii", huge, 18, 2147483647, 2147483647)
    for op, data in (("rotate", huge), ("invert", valid[:-1]), ("grayscale", valid[:26]),
                     ("unknown", valid)):
        src.write_bytes(data)
        dst.write_bytes(b"keep")
        run([*command, op, src.name, dst.name], cwd, env, status=None)
        check(dst.read_bytes() == b"keep", f"{op}: modified output after invalid input")


def check_cleanup(cwd, env):
    import resource

    def limit_memory():
        limit = 16 * 1024 * 1024
        resource.setrlimit(resource.RLIMIT_AS, (limit, limit))

    run([cwd / "cleanup"], cwd, env, preexec_fn=limit_memory)


def suite(nifec, target, cwd, env, runner):
    compiler = [nifec, "--target", target]
    programs = {
        "graphics": [TESTS / "graphics.nife", GRAPHICS],
        "wc": [EXAMPLES / "wc.nife"],
        "console": [APPS / "console.nife"],
        "str_compare": [APPS / "str_compare.nife"],
        "files": [APPS / "files.nife"],
        "ownership": [APPS / "ownership.nife", APPS / "helpers.nife", BYTES],
        "memory_views": [APPS / "memory_views.nife"],
        "structs_multi": [APPS / "structs_multi.nife", APPS / "helpers.nife"],
        "generics_app": [GENERICS_LIB, APPS / "generics_app.nife"],
        "arrays_app": [APPS / "arrays_app.nife"],
        "imports_app": [IMPORTS_LIB, APPS / "imports_app.nife"],
        "owned_fields_app": [APPS / "owned_fields_app.nife"],
        "containers_app": [APPS / "containers_app.nife"],
        "struct_values_app": [APPS / "struct_values_app.nife"],
        "structs_methods_app": [APPS / "structs_methods_app.nife"],
        "enums_app": [APPS / "enums_app.nife"],
        "payload_enums_app": [APPS / "payload_enums_app.nife"],
        "match_guards_app": [APPS / "match_guards_app.nife"],
        "enum_methods_app": [APPS / "enum_methods_app.nife"],
        "interfaces_app": [APPS / "interfaces_app.nife"],
        "bounds": [APPS / "bounds.nife"],
        "args_r15": [APPS / "args_r15.nife"],
        "landscape": [EXAMPLES / "landscape.nife", GRAPHICS],
        "bmp": [EXAMPLES / "bmp.nife", GRAPHICS],
        "cleanup": [APPS / "cleanup.nife"],
        "pipe_fail": [APPS / "pipe_fail.nife"],
    }
    if target == "linux-x64":
        programs["native_flush"] = [APPS / "native_flush.nife"]
    suffix = ".exe" if target == "windows-x64" else ""
    for name, sources in programs.items():
        run([*compiler, "-o", name + suffix, *sources], cwd, env)
    methods_lib = cwd / "methods_lib.nife"
    methods_lib.write_text(
        "namespace MethodsLib;\n"
        "using std;\n"
        "public struct Point {\n"
        "    public i32 X;\n"
        "    public i32 Y;\n"
        "    public i32 Sum() => X + Y;\n"
        "    private i32 Secret() => X * 100 + Y;\n"
        "    public mut void Shift(i32 d) { X = X + d; Y = Y + d; }\n"
        "    public i32 ViaSecret() => this.Secret();\n"
        "    private i32 Hidden() => X + 1;\n"
        "}\n"
        "private i32 SameNsPrivate(Point p) => p.Hidden() + p.Sum();\n"
        "public i32 Exposed(Point p) => SameNsPrivate(p) + p.ViaSecret();\n", encoding="utf-8")
    methods_client = cwd / "methods_client.nife"
    methods_client.write_text(
        "namespace MethodsClient;\n"
        "using MethodsLib;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    mut Point p = Point(3, 4);\n"
        "    if (p.Sum() != 7) { return 1; }\n"
        "    if (p.ViaSecret() != 304) { return 2; }\n"
        "    if (Exposed(p) != 4 + 7 + 304) { return 3; }\n"
        "    p.Shift(5);\n"
        "    if (p.Sum() != 17) { return 4; }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    run([*compiler, "-o", "methods_multi" + suffix, methods_lib, methods_client], cwd, env)
    shared_lib = cwd / ("libmethods.so" if target == "linux-x64" else "methods.dll")
    shared_client = cwd / ("methods_shared" + suffix)
    shared_lib_source = cwd / "methods_shared_lib.nife"
    shared_client_source = cwd / "methods_shared_client.nife"
    shared_lib_source.write_text(
        "namespace MethodsShared;\n"
        "using std;\n"
        "public struct Counter {\n"
        "    public i32 N;\n"
        "    public i32 Get() => N;\n"
        "    private mut void AddRaw(i32 d) { N = N + d; }\n"
        "    public mut void Add(i32 d) { this.AddRaw(d); }\n"
        "    public mut i32 Bump(i32 d) { this.Add(d); return N; }\n"
        "}\n"
        "public struct Pair {\n"
        "    public i32 A;\n"
        "    public i32 B;\n"
        "    public i32 Sum() => A + B;\n"
        "}\n"
        "export i32 MethodApi(i32 start, i32 delta) {\n"
        "    mut Counter c = Counter(start);\n"
        "    c.Add(delta);\n"
        "    Counter copy = c;\n"
        "    Pair pair = Pair(copy.Get(), c.Bump(delta));\n"
        "    return pair.Sum();\n"
        "}\n", encoding="utf-8")
    shared_client_source.write_text(
        "namespace MethodsSharedClient;\n"
        "using std;\n"
        'extern("libmethods.so", "methods.dll") i32 MethodApi(i32 start, i32 delta);\n'
        "public i32 Main() {\n"
        "    unsafe {\n"
        "        if (MethodApi(10, 3) != 29) { return 1; }\n"
        "        if (MethodApi(0, 4) != 12) { return 2; }\n"
        "    }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    run([*compiler, "--shared", "-o", shared_lib, shared_lib_source], cwd, env)
    run([*compiler, "-o", shared_client, shared_client_source], cwd, env)
    shared_data = shared_lib.read_bytes()
    exported = shared_export_names(shared_data, target)
    check(exported == {"MethodApi"},
          f"{target}: expected only MethodApi export, got {sorted(exported)}")

    generic_shared_lib = cwd / ("libgenerics.so" if target == "linux-x64" else "generics.dll")
    generic_shared_client = cwd / ("generics_shared" + suffix)
    generic_shared_lib_source = cwd / "generics_shared_lib.nife"
    generic_shared_client_source = cwd / "generics_shared_client.nife"
    generic_shared_lib_source.write_text(
        "namespace GenericsShared;\n"
        "using std;\n"
        "public enum Option<T> { None, Some(T) }\n"
        "public enum Result<T, E> { Ok(T), Err(E) }\n"
        "public struct Box<T> {\n"
        "    public T Value;\n"
        "    public T Get() => Value;\n"
        "    public mut void Set(T v) { Value = v; }\n"
        "}\n"
        "public struct Pair<A, B> { public A First; public B Second; }\n"
        "private T Id<T>(T x) => x;\n"
        "export i32 GenericApi(i32 x) {\n"
        "    Option<i32> seed = Option.Some(Id(x));\n"
        "    i32 start = match (seed) {\n"
        "        Option.None => -1,\n"
        "        Option.Some(v) => v,\n"
        "    };\n"
        "    mut Box<Box<i32>> b = Box(Box(start));\n"
        "    b.Value.Set(Id(b.Value.Get()) + 1);\n"
        "    Pair<i32, i32> p = Pair::<i32, i32>(b.Value.Get(), Id(2));\n"
        "    Result<i32, str> r = Result::<i32, str>.Ok(p.First + p.Second);\n"
        "    return match (r) {\n"
        "        Result.Ok(v) => v,\n"
        "        Result.Err(t) => 0 - Str.Length(t),\n"
        "    };\n"
        "}\n", encoding="utf-8")
    generic_shared_client_source.write_text(
        "namespace GenericsSharedClient;\n"
        "using std;\n"
        'extern("libgenerics.so", "generics.dll") i32 GenericApi(i32 x);\n'
        "public i32 Main() {\n"
        "    unsafe {\n"
        "        if (GenericApi(10) != 13) { return 1; }\n"
        "        if (GenericApi(0) != 3) { return 2; }\n"
        "    }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    run([*compiler, "--shared", "-o", generic_shared_lib, generic_shared_lib_source], cwd, env)
    run([*compiler, "-o", generic_shared_client, generic_shared_client_source], cwd, env)
    generic_exported = shared_export_names(generic_shared_lib.read_bytes(), target)
    check(generic_exported == {"GenericApi"},
          f"{target}: expected only GenericApi export, got {sorted(generic_exported)}")

    enum_methods_prelude = cwd / "enum_methods_prelude.nife"
    enum_methods_lib = cwd / "enum_methods_lib.nife"
    enum_methods_peer = cwd / "enum_methods_peer.nife"
    enum_methods_client = cwd / "enum_methods_client.nife"
    enum_methods_prelude.write_text(
        "namespace EnumMethodsPrelude;\n"
        "using std;\n"
        "public enum Boxed<T> {\n"
        "    Empty, Full(T),\n"
        "    public T Or(T fallback) => match (this) {\n"
        "        Boxed.Empty => fallback,\n"
        "        Boxed.Full(v) => v,\n"
        "    };\n"
        "    public mut void Fill(T v) { this = Boxed.Full(v); }\n"
        "}\n", encoding="utf-8")
    enum_methods_lib.write_text(
        "namespace EnumMethodsLib;\n"
        "using std;\n"
        "public enum Color {\n"
        "    Red, Green, Blue,\n"
        "    public i32 Code() => match (this) { Color.Red => 0, Color.Green => 1, else => 2, };\n"
        "    public mut void Set(Color c) { this = c; }\n"
        "    public Color Next() => match (this) {\n"
        "        Color.Red => Color.Green,\n"
        "        Color.Green => Color.Blue,\n"
        "        Color.Blue => Color.Red,\n"
        "    };\n"
        "    private i32 Secret() => this.Code() + 40;\n"
        "    public i32 Expose() => this.Secret();\n"
        "}\n"
        "public enum Result {\n"
        "    Ok(i32, str), Err(i32), None,\n"
        "    public i32 Score() => match (this) {\n"
        "        Result.Ok(n, s) => n + Str.Length(s),\n"
        "        Result.Err(e) => e,\n"
        "        Result.None => -1,\n"
        "    };\n"
        "    public mut void Clear() { this = Result.None; }\n"
        "}\n"
        "public enum Option<T> {\n"
        "    None, Some(T),\n"
        "    public T UnwrapOr(T fallback) => match (this) {\n"
        "        Option.None => fallback,\n"
        "        Option.Some(v) => v,\n"
        "    };\n"
        "    public Option<T> Pass() => this;\n"
        "    public mut void Reset(T v) { this = Option::<T>.Some(v); }\n"
        "    private T Hidden(T fallback) => this.UnwrapOr(fallback);\n"
        "    public T Expose(T fallback) => this.Hidden(fallback);\n"
        "}\n"
        "public struct Holder {\n"
        "    public Color Mode;\n"
        "    public Result R;\n"
        "    public i32 Total() => Mode.Code() + R.Score();\n"
        "    public mut void Paint(Color c) { Mode.Set(c); }\n"
        "}\n", encoding="utf-8")
    enum_methods_peer.write_text(
        "namespace EnumMethodsLib;\n"
        "using std;\n"
        "public i32 PeerSecret(Color c) => c.Secret() + c.Code();\n"
        "public i32 PeerGeneric(Option<i32> o) => o.Hidden(0);\n", encoding="utf-8")
    enum_methods_client.write_text(
        "namespace EnumMethodsClient;\n"
        "using EnumMethodsLib;\n"
        "using EnumMethodsPrelude;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    mut Color c = Color.Red;\n"
        "    if (c.Code() != 0 || c.Expose() != 40 || PeerSecret(c) != 40) { return 1; }\n"
        "    Color n = c.Next();\n"
        "    if (n != Color.Green) { return 2; }\n"
        "    c.Set(Color.Blue);\n"
        "    if (c.Code() != 2 || c.Expose() != 42) { return 3; }\n"
        "    mut Result r = Result.Ok(7, \"ab\");\n"
        "    if (r.Score() != 9) { return 4; }\n"
        "    r.Clear();\n"
        "    if (r.Score() != -1) { return 5; }\n"
        "    mut Option<i32> o = Option::<i32>.Some(5);\n"
        "    if (o.UnwrapOr(0) != 5 || o.Expose(1) != 5 || PeerGeneric(o) != 5) { return 6; }\n"
        "    Option<i32> p = o.Pass();\n"
        "    if (p.UnwrapOr(0) != 5) { return 7; }\n"
        "    o.Reset(8);\n"
        "    if (o.UnwrapOr(0) != 8) { return 8; }\n"
        "    Option<str> os = Option::<str>.Some(\"hi\");\n"
        "    if (os.UnwrapOr(\"x\") != \"hi\" || os.Expose(\"z\") != \"hi\") { return 9; }\n"
        "    mut Holder h = Holder(Color.Red, Result.Ok(3, \"xy\"));\n"
        "    if (h.Total() != 5) { return 10; }\n"
        "    h.Paint(Color.Blue);\n"
        "    if (h.Total() != 7) { return 11; }\n"
        "    mut Boxed<i32> b = Boxed::<i32>.Empty;\n"
        "    if (b.Or(4) != 4) { return 12; }\n"
        "    b.Fill(9);\n"
        "    if (b.Or(0) != 9) { return 13; }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    run([*compiler, "-o", "enum_methods_multi" + suffix, enum_methods_prelude,
         enum_methods_lib, enum_methods_peer, enum_methods_client], cwd, env)
    enum_private_client = cwd / "enum_methods_private_client.nife"
    enum_private_client.write_text(
        "namespace EnumMethodsPrivateClient;\n"
        "using EnumMethodsLib;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    Color c = Color.Red;\n"
        "    return c.Secret();\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", enum_methods_prelude, enum_methods_lib,
                  enum_private_client], cwd, env, status=1)
    check(enum_private_client.name.encode() in result.stderr and b"error[E0404]" in result.stderr,
          f"E0404: private enum method call was accepted: {result.stderr!r}")
    enum_generic_private_client = cwd / "enum_methods_generic_private_client.nife"
    enum_generic_private_client.write_text(
        "namespace EnumMethodsGenericPrivateClient;\n"
        "using EnumMethodsLib;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    Option<i32> o = Option::<i32>.None;\n"
        "    return o.Hidden(0);\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", enum_methods_prelude, enum_methods_lib,
                  enum_generic_private_client], cwd, env, status=1)
    check(enum_generic_private_client.name.encode() in result.stderr and
          b"error[E0404]" in result.stderr,
          f"E0404: private generic enum method call was accepted: {result.stderr!r}")

    enum_methods_shared_lib = cwd / ("libenummethods.so" if target == "linux-x64"
                                     else "enummethods.dll")
    enum_methods_shared_client = cwd / ("enum_methods_shared" + suffix)
    enum_methods_shared_lib_source = cwd / "enum_methods_shared_lib.nife"
    enum_methods_shared_client_source = cwd / "enum_methods_shared_client.nife"
    enum_methods_shared_lib_source.write_text(
        "namespace EnumMethodsShared;\n"
        "using std;\n"
        "public enum Color {\n"
        "    Red, Green, Blue,\n"
        "    public i32 Code() => match (this) { Color.Red => 0, Color.Green => 1, else => 2, };\n"
        "    public mut void Set(Color c) { this = c; }\n"
        "    private i32 Secret() => this.Code() + 10;\n"
        "    public i32 Via() => this.Secret();\n"
        "}\n"
        "public enum Option<T> {\n"
        "    None, Some(T),\n"
        "    public T UnwrapOr(T fallback) => match (this) {\n"
        "        Option.None => fallback,\n"
        "        Option.Some(v) => v,\n"
        "    };\n"
        "}\n"
        "public enum Result<T, E> {\n"
        "    Ok(T), Err(E),\n"
        "    public T OrElse(T fallback) => match (this) {\n"
        "        Result.Ok(v) => v,\n"
        "        Result.Err(e) => fallback,\n"
        "    };\n"
        "}\n"
        "export i32 EnumMethodApi(i32 start, i32 delta) {\n"
        "    mut Color c = Color.Red;\n"
        "    c.Set(Color.Green);\n"
        "    Option<i32> o = Option::<i32>.Some(start);\n"
        "    Result<i32, str> r = Result::<i32, str>.Ok(o.UnwrapOr(0));\n"
        "    i32 value = match (r) {\n"
        "        Result.Ok(v) => v,\n"
        "        Result.Err(s) => 0 - Str.Length(s),\n"
        "    };\n"
        "    return c.Via() + value + delta;\n"
        "}\n", encoding="utf-8")
    enum_methods_shared_client_source.write_text(
        "namespace EnumMethodsSharedClient;\n"
        "using std;\n"
        'extern("libenummethods.so", "enummethods.dll") i32 EnumMethodApi(i32 start, i32 delta);\n'
        "public i32 Main() {\n"
        "    unsafe {\n"
        "        if (EnumMethodApi(10, 3) != 24) { return 1; }\n"
        "        if (EnumMethodApi(0, 4) != 15) { return 2; }\n"
        "    }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    run([*compiler, "--shared", "-o", enum_methods_shared_lib,
         enum_methods_shared_lib_source], cwd, env)
    run([*compiler, "-o", enum_methods_shared_client,
         enum_methods_shared_client_source], cwd, env)
    enum_exported = shared_export_names(enum_methods_shared_lib.read_bytes(), target)
    check(enum_exported == {"EnumMethodApi"},
          f"{target}: expected only EnumMethodApi enum export, got {sorted(enum_exported)}")

    generic_methods_lib = cwd / "generic_methods_lib.nife"
    generic_methods_peer = cwd / "generic_methods_peer.nife"
    generic_methods_client = cwd / "generic_methods_client.nife"
    generic_methods_lib.write_text(
        "namespace GenericMethodsLib;\n"
        "using std;\n"
        "public struct Box<T> {\n"
        "    public T Value;\n"
        "    public T Get() => Value;\n"
        "    public U Convert<U>(U seed, T next) => seed;\n"
        "    public mut void Replace<U>(T next, U tag) { Value = next; }\n"
        "    private U Hidden<U>(U seed) => seed;\n"
        "    public U Expose<U>(U seed) => this.Hidden(seed);\n"
        "}\n"
        "public enum Option<T> {\n"
        "    None, Some(T),\n"
        "    public T UnwrapOr(T fallback) => match (this) {\n"
        "        Option.None => fallback,\n"
        "        Option.Some(v) => v,\n"
        "    };\n"
        "    public Option<U> Map<U>(U value) => match (this) {\n"
        "        Option.None => Option::<U>.None,\n"
        "        Option.Some(v) => Option::<U>.Some(value),\n"
        "    };\n"
        "    private U Secret<U>(U fallback) => fallback;\n"
        "    public U ViaSecret<U>(U fallback) => this.Secret(fallback);\n"
        "}\n"
        "private U HiddenFree<U>(U value) => value;\n"
        "public U PublicFree<U>(U value) => HiddenFree(value);\n", encoding="utf-8")
    generic_methods_peer.write_text(
        "namespace GenericMethodsLib;\n"
        "using std;\n"
        "public str PeerHidden(Box<i32> b) => b.Hidden(\"peer\");\n"
        "public str PeerSecret(Option<i32> o) => o.Secret(\"secret\");\n", encoding="utf-8")
    generic_methods_client.write_text(
        "namespace GenericMethodsClient;\n"
        "using GenericMethodsLib;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    mut Box<i32> b = Box::<i32>(10);\n"
        "    if (b.Expose::<i64>(7 as i64) != 7) { return 1; }\n"
        "    str converted = b.Convert(\"seed\", 20);\n"
        "    if (converted != \"seed\") { return 2; }\n"
        "    b.Replace(11, \"tag\");\n"
        "    if (b.Get() != 11) { return 3; }\n"
        "    Option<i32> o = Option::<i32>.Some(2);\n"
        "    Option<str> mapped = o.Map(\"mapped\");\n"
        "    if (mapped.UnwrapOr(\"x\") != \"mapped\") { return 4; }\n"
        "    if (o.ViaSecret(\"via\") != \"via\") { return 5; }\n"
        "    if (PeerHidden(b) != \"peer\") { return 6; }\n"
        "    if (PeerSecret(o) != \"secret\") { return 7; }\n"
        "    if (PublicFree::<i64>(9 as i64) != 9) { return 8; }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    run([*compiler, "-o", "generic_methods_multi" + suffix, generic_methods_lib,
         generic_methods_peer, generic_methods_client], cwd, env)
    generic_methods_private_client = cwd / "generic_methods_private_client.nife"
    generic_methods_private_client.write_text(
        "namespace GenericMethodsPrivateClient;\n"
        "using GenericMethodsLib;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    Box<i32> b = Box::<i32>(1);\n"
        "    str hidden = b.Hidden(\"no\");\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", generic_methods_lib,
                  generic_methods_private_client], cwd, env, status=1)
    check(generic_methods_private_client.name.encode() in result.stderr and
          b"error[E0404]" in result.stderr,
          f"E0404: private generic method call was accepted: {result.stderr!r}")
    generic_enum_private_client = cwd / "generic_methods_private_enum_client.nife"
    generic_enum_private_client.write_text(
        "namespace GenericMethodsPrivateClient;\n"
        "using GenericMethodsLib;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    Option<i32> o = Option::<i32>.None;\n"
        "    str hidden = o.Secret(\"no\");\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", generic_methods_lib,
                  generic_enum_private_client], cwd, env, status=1)
    check(generic_enum_private_client.name.encode() in result.stderr and
          b"error[E0404]" in result.stderr,
          f"E0404: private generic enum method call was accepted: {result.stderr!r}")

    generic_methods_shared_lib = cwd / ("libgenericmethods.so" if target == "linux-x64"
                                        else "genericmethods.dll")
    generic_methods_shared_client = cwd / ("generic_methods_shared" + suffix)
    generic_methods_shared_lib_source = cwd / "generic_methods_shared_lib.nife"
    generic_methods_shared_client_source = cwd / "generic_methods_shared_client.nife"
    generic_methods_shared_lib_source.write_text(
        "namespace GenericMethodsShared;\n"
        "using std;\n"
        "public struct Pair<A, B> { public A First; public B Second; }\n"
        "public struct Box<T> {\n"
        "    public T Value;\n"
        "    public T Get() => Value;\n"
        "    public U Convert<U>(U seed, T next) => seed;\n"
        "    public Pair<T, U> PairWith<U>(U other) => Pair::<T, U>(Value, other);\n"
        "}\n"
        "public enum Option<T> {\n"
        "    None, Some(T),\n"
        "    public T UnwrapOr(T fallback) => match (this) {\n"
        "        Option.None => fallback,\n"
        "        Option.Some(v) => v,\n"
        "    };\n"
        "    public Option<U> Map<U>(U value) => match (this) {\n"
        "        Option.None => Option::<U>.None,\n"
        "        Option.Some(v) => Option::<U>.Some(value),\n"
        "    };\n"
        "}\n"
        "export i32 GenericMethodApi(i32 start, i32 delta) {\n"
        "    Box<i32> b = Box::<i32>(start);\n"
        "    i32 seed = b.Convert::<i32>(delta, start);\n"
        "    Option<i32> o = Option::<i32>.Some(seed);\n"
        "    Option<i64> mappedWide = o.Map::<i64>(seed as i64);\n"
        "    i64 wide = mappedWide.UnwrapOr(0);\n"
        "    Option<str> mappedText = o.Map(\"tag\");\n"
        "    str text = mappedText.UnwrapOr(\"\");\n"
        "    Pair<i32, str> pair = b.PairWith(\"api\");\n"
        "    if (pair.Second != \"api\") { return 0; }\n"
        "    return (wide as i32) + Str.Length(text) + pair.First;\n"
        "}\n", encoding="utf-8")
    generic_methods_shared_client_source.write_text(
        "namespace GenericMethodsSharedClient;\n"
        "using std;\n"
        "extern(\"libgenericmethods.so\", \"genericmethods.dll\") "
        "i32 GenericMethodApi(i32 start, i32 delta);\n"
        "public i32 Main() {\n"
        "    unsafe {\n"
        "        if (GenericMethodApi(10, 3) != 16) { return 1; }\n"
        "        if (GenericMethodApi(0, 4) != 7) { return 2; }\n"
        "    }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    run([*compiler, "--shared", "-o", generic_methods_shared_lib,
         generic_methods_shared_lib_source], cwd, env)
    run([*compiler, "-o", generic_methods_shared_client,
         generic_methods_shared_client_source], cwd, env)
    generic_methods_exported = shared_export_names(generic_methods_shared_lib.read_bytes(), target)
    check(generic_methods_exported == {"GenericMethodApi"},
          f"{target}: expected only GenericMethodApi generic-method export, got "
          f"{sorted(generic_methods_exported)}")

    interfaces_lib = cwd / "interfaces_lib.nife"
    interfaces_types = cwd / "interfaces_types.nife"
    interfaces_trait_impl = cwd / "interfaces_trait_impl.nife"
    interfaces_main = cwd / "interfaces_main.nife"
    interfaces_lib.write_text(
        "namespace InterfacesLib;\n"
        "public interface Named { i32 Score(); i32 Weighted() => this.Score() * 2; }\n"
        "public interface Ranked : Named { i32 Rank(); }\n"
        "public interface Scored { i32 Score(); }\n"
        "private interface Hidden { i32 Secret(); }\n"
        "public struct Opaque { public i32 V; }\n"
        "impl Hidden for Opaque { i32 Secret() => this.V; }\n"
        "public i32 Inside() { Opaque o = Opaque(4); return o.Secret(); }\n", encoding="utf-8")
    interfaces_types.write_text(
        "namespace InterfacesTypes;\n"
        "using InterfacesLib;\n"
        "public struct A { public i32 X; }\n"
        "public struct R { public i32 X; }\n"
        "public struct B { public i32 Y; }\n"
        "public struct C { public i32 Z; }\n"
        "impl InterfacesLib.Scored for B { i32 Score() => this.Y + 10; }\n"
        "impl InterfacesLib.Ranked for R { i32 Rank() => this.X / 2; }\n", encoding="utf-8")
    interfaces_trait_impl.write_text(
        "namespace InterfacesLib;\n"
        "using InterfacesTypes;\n"
        "impl Named for InterfacesTypes.A { i32 Score() => this.X + 1; }\n"
        "impl Named for InterfacesTypes.R { i32 Score() => this.X + 2; }\n", encoding="utf-8")
    interfaces_main.write_text(
        "namespace InterfacesApp;\n"
        "using InterfacesLib;\n"
        "using InterfacesTypes;\n"
        "public i32 Main() {\n"
        "    A a = A(3);\n"
        "    R r = R(8);\n"
        "    B b = B(5);\n"
        "    if (a.Score() != 4 || a.Weighted() != 8) { return 1; }\n"
        "    if (r.Score() != 10 || r.Rank() != 4 || r.Weighted() != 20) { return 2; }\n"
        "    if (b.Score() != 15) { return 3; }\n"
        "    if (Inside() != 4) { return 4; }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    run([*compiler, "-o", "interfaces_multi" + suffix, interfaces_lib, interfaces_types,
         interfaces_trait_impl, interfaces_main], cwd, env)
    interfaces_private_client = cwd / "interfaces_private_client.nife"
    interfaces_private_client.write_text(
        "namespace InterfacesApp;\n"
        "using InterfacesLib;\n"
        "public i32 Main() { Opaque o = Opaque(1); return o.Secret(); }\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", interfaces_lib, interfaces_private_client],
                 cwd, env, status=1)
    check(interfaces_private_client.name.encode() in result.stderr and
          b"error[E0404]" in result.stderr,
          f"E0404: private interface call was accepted: {result.stderr!r}")

    interfaces_oos_iface = cwd / "interfaces_oos_iface.nife"
    interfaces_oos_types = cwd / "interfaces_oos_types.nife"
    interfaces_oos_client = cwd / "interfaces_oos_client.nife"
    interfaces_oos_ufcs = cwd / "interfaces_oos_ufcs.nife"
    interfaces_oos_iface.write_text(
        "namespace OosIface;\n"
        "public interface OosNamed { i32 Score(); }\n", encoding="utf-8")
    interfaces_oos_types.write_text(
        "namespace OosTypes;\n"
        "using OosIface;\n"
        "public struct OosS { public i32 X; }\n"
        "impl OosIface.OosNamed for OosS { i32 Score() => this.X; }\n", encoding="utf-8")
    interfaces_oos_client.write_text(
        "namespace OosApp;\n"
        "using OosTypes;\n"
        "public i32 Main() { OosS s = OosS(3); return s.Score(); }\n", encoding="utf-8")
    interfaces_oos_ufcs.write_text(
        "namespace OosApp;\n"
        "using OosTypes;\n"
        "public i32 Main() {\n"
        "    OosS s = OosS(3);\n"
        "    if (OosIface.OosNamed.Score(s) != 3) { return 1; }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", interfaces_oos_iface, interfaces_oos_types,
                  interfaces_oos_client], cwd, env, status=1)
    check(interfaces_oos_client.name.encode() in result.stderr and
          b"error[E0232]" in result.stderr,
          f"E0232: out-of-scope interface call was accepted: {result.stderr!r}")
    run([*compiler, "-o", "interfaces_oos_ufcs" + suffix, interfaces_oos_iface,
         interfaces_oos_types, interfaces_oos_ufcs], cwd, env)

    interfaces_orphan = cwd / "interfaces_orphan.nife"
    interfaces_orphan.write_text(
        "namespace InterfacesOrphan;\n"
        "using InterfacesLib;\n"
        "using InterfacesTypes;\n"
        "impl InterfacesLib.Named for InterfacesTypes.C { i32 Score() => this.Z; }\n"
        "public i32 Main() => 0;\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", interfaces_lib, interfaces_types,
                  interfaces_orphan], cwd, env, status=1)
    check(interfaces_orphan.name.encode() in result.stderr and b"error[E0227]" in result.stderr,
          f"E0227: orphan impl in unrelated namespace was accepted: {result.stderr!r}")

    interfaces_block_lib = cwd / "interfaces_block_lib.nife"
    interfaces_block_client = cwd / "interfaces_block_client.nife"
    interfaces_block_lib.write_text(
        "namespace InterfacesBlock;\n"
        "public interface BlockNamed { i32 Score(); }\n"
        "public struct BlockS { public i32 X; private i32 Score() => this.X; }\n"
        "impl BlockNamed for BlockS { i32 Score() => this.X; }\n", encoding="utf-8")
    interfaces_block_client.write_text(
        "namespace InterfacesBlockApp;\n"
        "using InterfacesBlock;\n"
        "public i32 Main() { BlockS s = BlockS(1); return s.Score(); }\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", interfaces_block_lib, interfaces_block_client],
                 cwd, env, status=1)
    check(interfaces_block_client.name.encode() in result.stderr and
          b"error[E0404]" in result.stderr,
          f"E0404: private inherent method fallback was accepted: {result.stderr!r}")

    interfaces_path_lib = cwd / "interfaces_path_lib.nife"
    interfaces_path_fn = cwd / "interfaces_path_fn.nife"
    interfaces_path_client = cwd / "interfaces_path_client.nife"
    interfaces_path_lib.write_text(
        "namespace PathLib;\n"
        "public interface PathNamed { i32 F(); }\n"
        "public struct PathS { public i32 X; }\n"
        "impl PathNamed for PathS { i32 F() => this.X; }\n", encoding="utf-8")
    interfaces_path_fn.write_text(
        "namespace PathLib.PathNamed;\n"
        "using PathLib;\n"
        "public i32 F(PathS s) => 99;\n", encoding="utf-8")
    interfaces_path_client.write_text(
        "namespace PathApp;\n"
        "using PathLib;\n"
        "public i32 Main() {\n"
        "    PathS s = PathS(3);\n"
        "    if (PathNamed.F(s) != 3) { return 1; }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    run([*compiler, "-o", "interfaces_path_check" + suffix, interfaces_path_lib,
         interfaces_path_fn, interfaces_path_client], cwd, env)

    interfaces_shared_lib = cwd / ("libinterfaces.so" if target == "linux-x64"
                                   else "interfaces.dll")
    interfaces_shared_client = cwd / ("interfaces_shared" + suffix)
    interfaces_shared_lib_source = cwd / "interfaces_shared_lib.nife"
    interfaces_shared_client_source = cwd / "interfaces_shared_client.nife"
    interfaces_shared_lib_source.write_text(
        "namespace InterfacesShared;\n"
        "public interface SharedScore { i32 Score(); }\n"
        "public struct SharedS { public i32 X; }\n"
        "impl SharedScore for SharedS { i32 Score() => this.X * 3; }\n"
        "public i32 UseShared<T: SharedScore>(in T x) => x.Score();\n"
        "export i32 InterfaceApi(i32 x) {\n"
        "    SharedS s = SharedS(x);\n"
        "    return UseShared(s);\n"
        "}\n", encoding="utf-8")
    interfaces_shared_client_source.write_text(
        "namespace InterfacesSharedClient;\n"
        "using std;\n"
        'extern("libinterfaces.so", "interfaces.dll") i32 InterfaceApi(i32 x);\n'
        "public i32 Main() {\n"
        "    unsafe {\n"
        "        if (InterfaceApi(10) != 30) { return 1; }\n"
        "        if (InterfaceApi(0) != 0) { return 2; }\n"
        "    }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    run([*compiler, "--shared", "-o", interfaces_shared_lib,
         interfaces_shared_lib_source], cwd, env)
    run([*compiler, "-o", interfaces_shared_client,
         interfaces_shared_client_source], cwd, env)
    interface_exported = shared_export_names(interfaces_shared_lib.read_bytes(), target)
    check(interface_exported == {"InterfaceApi"},
          f"{target}: expected only InterfaceApi interface export, got {sorted(interface_exported)}")

    enums_lib = cwd / "enums_lib.nife"
    enums_peer = cwd / "enums_peer.nife"
    enums_client = cwd / "enums_client.nife"
    enums_lib.write_text(
        "namespace EnumsLib;\n"
        "using std;\n"
        "public enum Color { Red, Green = 5, Blue }\n"
        "public enum Result { Ok, Failed = -1 }\n"
        "private enum Secret { Alpha = -2, Beta }\n"
        "public Color Next(Color c) {\n"
        "    match (c) {\n"
        "        Color.Red => return Color.Green;\n"
        "        Color.Green => return Color.Blue;\n"
        "        else => return Color.Red;\n"
        "    }\n"
        "}\n"
        "public i32 ScoreSecret() {\n"
        "    Secret s = Secret.Beta;\n"
        "    match (s) {\n"
        "        Secret.Alpha => return 1;\n"
        "        Secret.Beta => return 2;\n"
        "    }\n"
        "}\n"
        "public i32 SecretRoundTrip() {\n"
        "    Secret a = Secret.Alpha;\n"
        "    Secret b = Secret.Beta;\n"
        "    return a == b ? 0 : 3;\n"
        "}\n"
        "private i32 SameNs(Color c) => c == Color.Green ? 4 : 5;\n"
        "public i32 Adjust(Color c) {\n"
        "    if (Next(c) == Color.Blue) { return SameNs(c) + 10; }\n"
        "    return SameNs(c);\n"
        "}\n", encoding="utf-8")
    enums_peer.write_text(
        "namespace EnumsLib;\n"
        "public i32 PeerSecret() {\n"
        "    Secret s = Secret.Beta;\n"
        "    return s == Secret.Alpha ? 0 : 7;\n"
        "}\n", encoding="utf-8")
    enums_client.write_text(
        "namespace EnumsClient;\n"
        "using EnumsLib;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    Color c = EnumsLib.Color.Red;\n"
        "    if (c != Color.Red) { return 1; }\n"
        "    if (EnumsLib.Color.Green == EnumsLib.Color.Red) { return 2; }\n"
        "    Color n = EnumsLib.Next(c);\n"
        "    if (n != Color.Green) { return 3; }\n"
        "    if (EnumsLib.Next(n) != Color.Blue) { return 4; }\n"
        "    if (EnumsLib.Next(Color.Blue) != Color.Red) { return 5; }\n"
        "    if (EnumsLib.ScoreSecret() != 2 || EnumsLib.SecretRoundTrip() != 3) { return 6; }\n"
        "    if (EnumsLib.PeerSecret() != 7) { return 7; }\n"
        "    if (EnumsLib.Adjust(Color.Green) != 14 || EnumsLib.Adjust(Color.Red) != 5) { return 8; }\n"
        "    Result r = Result.Failed;\n"
        "    match (r) {\n"
        "        Result.Ok => return 9;\n"
        "        Result.Failed => return 0;\n"
        "    }\n"
        "}\n", encoding="utf-8")
    run([*compiler, "-o", "enums_multi" + suffix, enums_lib, enums_peer, enums_client], cwd, env)
    payload_lib = cwd / "payload_lib.nife"
    payload_peer = cwd / "payload_peer.nife"
    payload_client = cwd / "payload_client.nife"
    payload_lib.write_text(
        "namespace PayloadLib;\n"
        "using std;\n"
        "public enum Shape { Dot(i32), Pair(i32, str), Empty }\n"
        "public enum Flag { On, Off = -2, Maybe = 3 }\n"
        "private enum Secret { Hidden(i32), Gone }\n"
        "public i32 ScoreSecret() {\n"
        "    Secret s = Secret.Hidden(9);\n"
        "    return match (s) { Secret.Hidden(n) => n, Secret.Gone => 0 };\n"
        "}\n"
        "public Shape Next(Shape s) {\n"
        "    return match (s) {\n"
        "        Shape.Dot(n) => Shape.Pair(n + 1, \"x\"),\n"
        "        Shape.Pair(n, t) => Shape.Empty,\n"
        "        Shape.Empty => Shape.Dot(1),\n"
        "    };\n"
        "}\n"
        "public i32 Score(Shape s) {\n"
        "    match (s) {\n"
        "        Shape.Dot(n) => return n;\n"
        "        Shape.Pair(n, t) => return n + Str.Length(t);\n"
        "        Shape.Empty => return -1;\n"
        "    }\n"
        "}\n"
        "public struct Holder {\n"
        "    public Shape S;\n"
        "    public i32 N;\n"
        "    public i32 Total() => Score(S) + N;\n"
        "    public mut void Set(Shape s, i32 n) { S = s; N = n; }\n"
        "}\n", encoding="utf-8")
    payload_peer.write_text(
        "namespace PayloadLib;\n"
        "public i32 PeerSecret() {\n"
        "    Secret s = Secret.Gone;\n"
        "    return match (s) { Secret.Hidden(n) => n, Secret.Gone => 7 };\n"
        "}\n", encoding="utf-8")
    payload_client.write_text(
        "namespace PayloadClient;\n"
        "using PayloadLib;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    Shape s = Shape.Dot(4);\n"
        "    if (PayloadLib.Score(s) != 4) { return 1; }\n"
        "    Shape p = PayloadLib.Next(s);\n"
        "    if (PayloadLib.Score(p) != 6) { return 2; }\n"
        "    Shape empty = PayloadLib.Next(p);\n"
        "    if (PayloadLib.Score(empty) != -1) { return 3; }\n"
        "    if (PayloadLib.Score(Shape.Pair(3, \"ab\")) != 5) { return 4; }\n"
        "    if (PayloadLib.Score(PayloadLib.Shape.Empty) != -1) { return 5; }\n"
        "    if (PayloadLib.ScoreSecret() != 9 || PayloadLib.PeerSecret() != 7) { return 6; }\n"
        "    mut PayloadLib.Holder h = PayloadLib.Holder(Shape.Dot(2), 10);\n"
        "    if (h.Total() != 12) { return 7; }\n"
        "    h.Set(Shape.Pair(4, \"xy\"), 5);\n"
        "    if (h.Total() != 11) { return 8; }\n"
        "    Flag f = Flag.Maybe;\n"
        "    if (f != Flag.Maybe || f == Flag.Off) { return 9; }\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    run([*compiler, "-o", "payload_multi" + suffix, payload_lib, payload_peer, payload_client], cwd, env)
    payload_private_client = cwd / "payload_private_client.nife"
    payload_private_client.write_text(
        "namespace PayloadClient;\n"
        "using PayloadLib;\n"
        "using std;\n"
        "public i32 Main() {\n"
        "    Secret s = Secret.Gone;\n"
        "    return 0;\n"
        "}\n", encoding="utf-8")
    result = run([*compiler, "-o", "invalid", payload_lib, payload_private_client], cwd, env, status=1)
    check(payload_private_client.name.encode() in result.stderr and b"error[E0413]" in result.stderr,
          f"E0413: private payload enum use was accepted: {result.stderr!r}")
    check_rejections(compiler, cwd, env)
    if runner is None:
        print(f"{target}: compile checks passed, execution skipped")
        return None

    def app(name, *args, stdin=b"", stdout=b"", stderr=b"", status=0):
        result = run([*runner, cwd / (name + suffix), *args], cwd, env, stdin, status)
        check(result.stdout == stdout, f"{name}: expected stdout {stdout[:100]!r}, got {result.stdout[:100]!r}")
        if stderr is not None:
            check(result.stderr == stderr, f"{name}: expected stderr {stderr!r}, got {result.stderr[:300]!r}")

    app("graphics", stderr=None if runner else b"")
    app("ownership")
    for op in ("bounds-reassign", "bounds-drop", "bounds-alias", "bounds-loop"):
        app("ownership", op, stderr=b"buffer index out of bounds\n", status=101)
    app("memory_views")
    for op in ("bounds-view-read", "bounds-view-write"):
        app("memory_views", op, stderr=b"buffer index out of bounds\n", status=101)
    app("structs_multi")
    app("struct_values_app")
    for op in ("bounds-param", "bounds-return", "bounds-loop"):
        app("struct_values_app", op, stderr=b"buffer index out of bounds\n", status=101)
    app("structs_methods_app")
    for op in ("bounds-method", "bounds-method-param", "bounds-loop-method"):
        app("structs_methods_app", op, stderr=b"buffer index out of bounds\n", status=101)
    app("enums_app")
    for op in ("bounds-read", "bounds-write", "bounds-match", "bounds-loop"):
        app("enums_app", op, stderr=b"buffer index out of bounds\n", status=101)
    app("payload_enums_app")
    for op in ("bounds-bind", "bounds-expr", "bounds-loop", "bounds-method",
               "bounds-loop-method"):
        app("payload_enums_app", op, stderr=b"buffer index out of bounds\n", status=101)
    app("match_guards_app")
    app("match_guards_app", "bounds-guard", stderr=b"buffer index out of bounds\n", status=101)
    app("enum_methods_app")
    app("enum_methods_app", "bounds-method", stderr=b"buffer index out of bounds\n", status=101)
    app("enum_methods_app", "bounds-loop-method", stderr=b"buffer index out of bounds\n",
        status=101)
    app("enum_methods_app", "bounds-write-method", stderr=b"buffer index out of bounds\n",
        status=101)
    app("interfaces_app")
    app("interfaces_multi")
    app("interfaces_oos_ufcs")
    app("interfaces_path_check")
    app("methods_multi")
    app("enums_multi")
    app("generics_app")
    app("arrays_app")
    app("imports_app")
    app("owned_fields_app")
    app("containers_app")
    for op in ("load-negative", "load-high", "store-negative", "store-high", "short"):
        app("containers_app", op, stderr=b"buffer index out of bounds\n", status=101)
    for op in ("borrow-negative", "borrow-high", "replace-negative", "replace-high"):
        app("owned_fields_app", op, stderr=b"array index out of bounds\n", status=101)
    for op in ("read-negative", "read-high", "write-negative", "write-high"):
        app("arrays_app", op, stderr=b"array index out of bounds\n", status=101)
    app("payload_multi")
    app("enum_methods_multi")
    app("generic_methods_multi")
    shared_env = env.copy()
    if target == "linux-x64":
        shared_env["LD_LIBRARY_PATH"] = str(cwd) + (
            ":" + shared_env["LD_LIBRARY_PATH"] if shared_env.get("LD_LIBRARY_PATH") else "")
    run([*runner, shared_client], cwd, shared_env)
    run([*runner, generic_shared_client], cwd, shared_env)
    run([*runner, enum_methods_shared_client], cwd, shared_env)
    run([*runner, generic_methods_shared_client], cwd, shared_env)
    run([*runner, interfaces_shared_client], cwd, shared_env)
    if target == "linux-x64" and sys.platform == "linux":
        check_cleanup(cwd, env)
    app("console", stdout=b"-2147483648\n-9223372036854775808\n4294967295\n18446744073709551615\n"
                          b"0truefalse\n\xe9\x9b\xaa\n2147483647\n9223372036854775807\n0\n0\n"
                          b"0\n1\n9\n10\n99\n100\n999\n1000\n-1\n-9\n-10\n-99\n-100\n-999\n-1000\n"
                          b"01910991009991000-1-9-10-99-100-999-1000\n", stderr="é!".encode())
    app("console", "bulk", stdout=bytes(range(256)) * 8192)
    app("args_r15", "alpha", "beta")
    app("args_r15", status=10)
    long_arg = "0123456789abcdef" * 16
    app("str_compare", "", "", "a", "b", stdout=b"str compare ok\n")
    app("str_compare", "a", "a", "b", "a ", stdout=b"str compare ok\n")
    app("str_compare", long_arg, long_arg, long_arg[:-1] + "Z", long_arg + "x",
        stdout=b"str compare ok\n")
    for data in (b"", b"\n \r\t\v\f", b"a\x00b\xff\nc", b"x" * 100000 + bytes(range(256)) * 1024):
        lines = data.count(b"\n")
        expected = f"{lines} {len(data.split())} {len(data)}\n"
        app("wc", stdin=data, stdout=expected.encode())
    src, dst = "entrée 雪.bin", "出力 🙂.bin"
    payload = bytes(range(256)) * 7
    (cwd / src).write_bytes(payload)
    (cwd / dst).write_bytes(payload * 2)
    app("files", "a 雪🙂", src, dst, stdout="a 雪🙂\n".encode() + payload)
    check((cwd / dst).read_bytes() == payload, f"{dst}: binary copy mismatch")
    for op in ("read", "write", "wide", "write-wide", "read-negative", "write-negative",
               "read-max", "write-max", "read-negative-var", "read-high-var", "mutated",
               "mutated-add", "ref-mutated", "byte-then-word", "cross-buffer",
               "word-off-by-one", "small-width", "write-small-width", "loop-leak",
               "if-leak", "ref-mutated-word", "loop-ref-mutated", "loop-call",
               "loop-header", "index-call", "loop-mutable-limit", "loop-offset",
               "loop-word", "loop-negative-start", "loop-mid-update",
               "loop-alias-other", "loop-alias-weak", "loop-alias-mutated",
               "loop-alias-negative-start", "loop-overflow-plus", "reg-plus",
               "reg-word", "reg-minus", "reg-negative", "new-alias-reassigned",
               "loop-new-alias-mutated", "loop-new-alias-call", "short-circuit-false",
               "vector-fill-negative-start", "vector-fill-limit-over-length",
               "vector-fill-mutated-alias", "vector-fill-tail-crossing",
               "vector-sum-limit-over-length", "vector-sum-negative-start", "string"):
        kind = b"string" if op == "string" else b"buffer"
        app("bounds", op, stderr=kind + b" index out of bounds\n", status=101)
    app("bounds", "ref-no-effect")
    app("landscape")
    image = check_bmp(cwd / "landscape.bmp")
    check_transforms([*runner, cwd / ("bmp" + suffix)], cwd, env)
    check_io_failures(target, cwd, env)
    if target == "linux-x64":
        app("native_flush", "first", "雪 second", stdout=b"native flush\n")
    print(f"{target}: application checks passed")
    return image


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nifec", type=Path, default=Path("build") / "nifec")
    windows = parser.add_mutually_exclusive_group()
    windows.add_argument("--require-windows", action="store_true")
    windows.add_argument("--no-windows", action="store_true")
    args = parser.parse_args()
    nifec = args.nifec.resolve()
    if not nifec.is_file():
        parser.error(f"nifec not found: {nifec}")
    host_windows = platform.system() == "Windows"
    wine = None if host_windows or args.no_windows else shutil.which("wine")
    if args.require_windows and not (host_windows or wine):
        parser.error("windows runtime required but neither Windows host nor wine is available")
    runners = {"linux-x64": None if host_windows else [],
               "windows-x64": [wine] if wine else ([] if host_windows and not args.no_windows else None)}
    with tempfile.TemporaryDirectory(prefix="nife-apps-") as tmp:
        root = Path(tmp).resolve()
        env = os.environ.copy()
        if wine:
            for key in ("DISPLAY", "XAUTHORITY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
                env.pop(key, None)
            env["WINEDEBUG"] = "-all"
            env["LIBGL_ALWAYS_SOFTWARE"] = "1"
            env.setdefault("WINEDLLOVERRIDES", "mscoree,mshtml=")
            env.setdefault("WINEPREFIX", str(root / "wineprefix"))
        images = []
        for target, runner in runners.items():
            cwd = root / target
            cwd.mkdir()
            image = suite(nifec, target, cwd, env, runner)
            if image is not None:
                images.append(image)
        if len(images) == 2:
            check(images[0] == images[1], "landscape BMP differs between targets")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (AssertionError, OSError, subprocess.TimeoutExpired) as exc:
        sys.exit(f"FAIL: {exc}")
