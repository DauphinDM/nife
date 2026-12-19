#!/usr/bin/env python3
import argparse
import ctypes
import math
import os
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import threading


ROOT = Path(__file__).resolve().parents[1]
PLUGIN_SOURCE = ROOT / "engine" / "gameplay.nife"
HOST_PROJECT = ROOT / "engine" / "NifeEngine.csproj"
EXPORTS = (
    "EntityCount",
    "EntityKind",
    "EntityX",
    "EntityY",
    "EntityZ",
    "EntityScale",
    "EntitySpin",
    "EntityColor",
)
EXPECTED_COUNT = 12
EXPECTED_HOST_OUTPUT = "NifeEngine: loaded plugin with 12 entities; verified 120 simulated frames"


class TestFailure(RuntimeError):
    pass


def check(condition, message):
    if not condition:
        raise TestFailure(message)


def run(cmd, cwd, env=None, timeout=180):
    try:
        return subprocess.run(cmd, cwd=cwd, env=env, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired as exc:
        raise TestFailure(f"{cmd[0]} timed out after {timeout}s") from exc


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def u64(data, offset):
    return struct.unpack_from("<Q", data, offset)[0]


def cstring(data, offset):
    end = data.find(b"\0", offset)
    check(end >= 0, f"unterminated string at {offset}")
    return data[offset:end].decode("utf-8", errors="replace")


def elf_sections(data):
    check(data[:4] == b"\x7fELF" and data[4] == 2 and data[5] == 1, "expected ELF64 little-endian")
    shoff = u64(data, 40)
    shentsize = u16(data, 58)
    shnum = u16(data, 60)
    shstrndx = u16(data, 62)
    check(shentsize == 64 and shstrndx < shnum, "invalid ELF section header geometry")
    names_header = shoff + shstrndx * shentsize
    names_offset = u64(data, names_header + 24)
    sections = {}
    for i in range(shnum):
        header = shoff + i * shentsize
        name = cstring(data, names_offset + u32(data, header))
        sections[name] = {
            "type": u32(data, header + 4),
            "flags": u64(data, header + 8),
            "address": u64(data, header + 16),
            "offset": u64(data, header + 24),
            "size": u64(data, header + 32),
            "link": u32(data, header + 40),
            "info": u32(data, header + 44),
            "entry_size": u64(data, header + 56),
        }
    return sections


def check_elf_plugin(data):
    check(data[:4] == b"\x7fELF" and data[4] == 2 and data[5] == 1, "plugin is not ELF64 little-endian")
    check(u16(data, 16) == 3, "shared ELF plugin e_type must be ET_DYN")
    check(u16(data, 18) == 62, "shared ELF plugin machine must be x86-64")
    sections = elf_sections(data)
    for required in (".text", ".dynstr", ".dynsym", ".hash", ".dynamic"):
        check(required in sections, f"shared ELF plugin missing {required}")
    check(".interp" not in sections, "shared ELF plugin must not have an interpreter")
    text = sections[".text"]
    dynsym = sections[".dynsym"]
    dynstr = sections[".dynstr"]
    check(text["flags"] & 4 and dynsym["entry_size"] == 24 and dynsym["type"] == 11,
          "unexpected ELF plugin section metadata")
    defined = {}
    for pos in range(dynsym["offset"], dynsym["offset"] + dynsym["size"], 24):
        name = cstring(data, dynstr["offset"] + u32(data, pos))
        bind_type = data[pos + 4]
        shndx = u16(data, pos + 6)
        value = u64(data, pos + 8)
        if shndx != 0 and bind_type == 0x12:
            defined[name] = value
    for name in EXPORTS:
        check(name in defined, f"ELF plugin missing dynamic export {name}")
        check(text["address"] <= defined[name] < text["address"] + text["size"],
              f"ELF export {name} points outside .text")
    extra = sorted(set(defined) - set(EXPORTS))
    check(not extra, f"ELF plugin exported unexpected symbols: {extra}")
    print(f"linux-x64: ELF shared plugin exports {len(defined)} functions ({len(data)} bytes)")


def pe_sections(data):
    pe = u32(data, 0x3C)
    check(data[pe:pe + 4] == b"PE\0\0", "missing PE signature")
    machine = u16(data, pe + 4)
    sections_count = u16(data, pe + 6)
    optional_size = u16(data, pe + 20)
    characteristics = u16(data, pe + 22)
    optional = pe + 24
    check(u16(data, optional) == 0x20B, "plugin is not PE32+")
    directories = optional + 112
    section_table = optional + optional_size
    sections = []
    for i in range(sections_count):
        base = section_table + i * 40
        name = data[base:base + 8].rstrip(b"\0").decode()
        sections.append({
            "name": name,
            "virtual_size": u32(data, base + 8),
            "address": u32(data, base + 12),
            "raw_size": u32(data, base + 16),
            "raw_offset": u32(data, base + 20),
            "characteristics": u32(data, base + 36),
        })
    return {
        "pe": pe,
        "machine": machine,
        "characteristics": characteristics,
        "optional": optional,
        "directories": directories,
        "sections": sections,
    }


def pe_rva_to_offset(info, rva):
    for section in info["sections"]:
        span = max(section["virtual_size"], section["raw_size"])
        if section["address"] <= rva < section["address"] + span:
            return section["raw_offset"] + (rva - section["address"])
    raise TestFailure(f"PE RVA {rva:#x} not found in any section")


def check_pe_plugin(data):
    check(data[:2] == b"MZ", "plugin is not a PE image")
    info = pe_sections(data)
    check(info["machine"] == 0x8664, "PE plugin machine must be x86-64")
    check(info["characteristics"] & 0x2000, "PE plugin must have IMAGE_FILE_DLL")
    check(u16(data, info["optional"] + 70) == 0x0140, "PE plugin DllCharacteristics")
    export_rva = u32(data, info["directories"])
    export_size = u32(data, info["directories"] + 4)
    check(export_rva != 0 and export_size >= 40, "PE plugin has no export directory")
    raw = pe_rva_to_offset(info, export_rva)
    name_rva = u32(data, raw + 12)
    check(cstring(data, pe_rva_to_offset(info, name_rva)) == "gameplay.dll", "PE export library name")
    ordinal_base = u32(data, raw + 16)
    function_count = u32(data, raw + 20)
    name_count = u32(data, raw + 24)
    eat_rva = u32(data, raw + 28)
    names_rva = u32(data, raw + 32)
    ordinals_rva = u32(data, raw + 36)
    check(function_count == len(EXPORTS) and name_count == len(EXPORTS),
          f"PE plugin export counts {function_count}/{name_count}")
    check(ordinal_base == 1, "PE plugin ordinal base")
    text = next((s for s in info["sections"] if s["name"] == ".text"), None)
    check(text is not None, "PE plugin missing .text")
    entry = u32(data, info["optional"] + 16)
    check(entry == text["address"], "PE plugin entry point")
    entry_raw = pe_rva_to_offset(info, entry)
    check(data[entry_raw:entry_raw + 6] == b"\xb8\x01\x00\x00\x00\xc3", "PE DllMain stub bytes")
    found = set()
    names_raw = pe_rva_to_offset(info, names_rva)
    ordinals_raw = pe_rva_to_offset(info, ordinals_rva)
    eat_raw = pe_rva_to_offset(info, eat_rva)
    for i in range(name_count):
        name = cstring(data, pe_rva_to_offset(info, u32(data, names_raw + i * 4)))
        ordinal = u16(data, ordinals_raw + i * 2)
        check(ordinal < function_count, f"PE export ordinal out of range for {name}")
        function_rva = u32(data, eat_raw + ordinal * 4)
        check(text["address"] <= function_rva < text["address"] + text["raw_size"],
              f"PE export {name} RVA outside .text")
        found.add(name)
    check(found == set(EXPORTS), f"PE plugin export names mismatch: {sorted(found)}")
    print(f"windows-x64: PE32+ DLL exports {len(found)} functions, DllMain stub verified")


def exercise_plugin(plugin):
    count_fn = plugin.EntityCount
    count_fn.argtypes = []
    count_fn.restype = ctypes.c_int32
    count = count_fn()
    check(count == EXPECTED_COUNT, f"EntityCount returned {count}, expected {EXPECTED_COUNT}")

    kind = plugin.EntityKind
    kind.argtypes = [ctypes.c_int32]
    kind.restype = ctypes.c_int32
    floats = {}
    for name in ("EntityX", "EntityY", "EntityZ", "EntityScale", "EntitySpin"):
        fn = getattr(plugin, name)
        fn.argtypes = [ctypes.c_int32, ctypes.c_float]
        fn.restype = ctypes.c_float
        floats[name] = fn
    color = plugin.EntityColor
    color.argtypes = [ctypes.c_int32, ctypes.c_float]
    color.restype = ctypes.c_int32

    for entity_id in range(count):
        k = kind(entity_id)
        check(0 <= k <= 2, f"EntityKind({entity_id}) returned {k}")
        for time in (0.0, 0.75, 2.5):
            position = [floats[name](entity_id, time) for name in ("EntityX", "EntityY", "EntityZ")]
            scale = floats["EntityScale"](entity_id, time)
            spin = floats["EntitySpin"](entity_id, time)
            rgb = color(entity_id, time)
            check(all(math.isfinite(v) for v in position + [scale, spin]),
                  f"non-finite value for entity {entity_id} at time {time}")
            check(scale > 0.0, f"non-positive scale for entity {entity_id}: {scale}")
            check(0 <= rgb <= 0xFFFFFF, f"invalid color for entity {entity_id}: {rgb:#x}")
        start = [floats[name](entity_id, 0.0) for name in ("EntityX", "EntityY", "EntityZ")]
        later = [floats[name](entity_id, 1.0) for name in ("EntityX", "EntityY", "EntityZ")]
        moved = sum((a - b) ** 2 for a, b in zip(start, later))
        check(moved > 1.0e-8, f"entity {entity_id} did not move between t=0 and t=1")
    print(f"linux-x64: ctypes loaded plugin and validated {count} entities")


def check_windows_loader(work, dll, import_dll, require_windows):
    host_windows = platform.system() == "Windows"
    if host_windows:
        print("windows-x64: native Windows runtime loader check skipped in test script")
        return False
    compiler = shutil.which("x86_64-w64-mingw32-gcc")
    wine = shutil.which("wine")
    if compiler is None or wine is None:
        message = "windows-x64: DLL runtime check skipped (needs x86_64-w64-mingw32-gcc and wine)"
        if require_windows:
            raise TestFailure(message)
        print(message)
        return False

    source = work / "engine_dll_probe.c"
    source.write_text(
        r'''
#include <windows.h>
#include <stdio.h>
typedef int (*CountFn)(void);
typedef int (*KindFn)(int);
typedef float (*FloatFn)(int, float);
typedef int (*ColorFn)(int, float);
typedef int (*AbsFn)(int);
static int finite(float v) { return v == v && v > -1000000.0f && v < 1000000.0f; }
int main(int argc, char **argv) {
    int id;
    HMODULE mod;
    HMODULE imp;
    CountFn count;
    KindFn kind;
    FloatFn x, y, z, scale, spin;
    ColorFn color;
    AbsFn absFn;
    if (argc < 3) return 2;
    mod = LoadLibraryA(argv[1]);
    if (!mod) { printf("LoadLibrary failed: %lu\n", (unsigned long)GetLastError()); return 3; }
    imp = LoadLibraryA(argv[2]);
    if (!imp) { printf("import LoadLibrary failed: %lu\n", (unsigned long)GetLastError()); return 9; }
    absFn = (AbsFn)GetProcAddress(imp, "Abs");
    if (!absFn) { printf("missing imported Abs export\n"); return 10; }
    if (absFn(-123) != 123) { printf("bad imported Abs result\n"); return 11; }
    count = (CountFn)GetProcAddress(mod, "EntityCount");
    kind = (KindFn)GetProcAddress(mod, "EntityKind");
    x = (FloatFn)GetProcAddress(mod, "EntityX");
    y = (FloatFn)GetProcAddress(mod, "EntityY");
    z = (FloatFn)GetProcAddress(mod, "EntityZ");
    scale = (FloatFn)GetProcAddress(mod, "EntityScale");
    spin = (FloatFn)GetProcAddress(mod, "EntitySpin");
    color = (ColorFn)GetProcAddress(mod, "EntityColor");
    if (!count || !kind || !x || !y || !z || !scale || !spin || !color) {
        printf("missing export\n");
        return 4;
    }
    if (count() != 12) { printf("bad count\n"); return 5; }
    for (id = 0; id < 12; id++) {
        int k = kind(id);
        int rgb = color(id, 1.25f);
        if (k < 0 || k > 2) { printf("bad kind\n"); return 6; }
        if (rgb < 0 || rgb > 0xFFFFFF) { printf("bad color\n"); return 7; }
        if (!finite(x(id, 1.25f)) || !finite(y(id, 1.25f)) || !finite(z(id, 1.25f)) ||
            !finite(scale(id, 1.25f)) || !finite(spin(id, 1.25f)) || scale(id, 1.25f) <= 0.0f) {
            printf("bad floats\n");
            return 8;
        }
    }
    printf("dll exports ok: 12 entities; imports ok\n");
    FreeLibrary(imp);
    FreeLibrary(mod);
    return 0;
}
''',
        encoding="utf-8",
    )
    loader = work / "engine_dll_probe.exe"
    compiled = run([compiler, "-O2", "-o", str(loader), str(source)], work, timeout=120)
    if compiled.returncode != 0:
        raise TestFailure(f"Windows DLL probe compile failed: {compiled.stderr.decode(errors='replace')}")
    env = os.environ.copy()
    for key in ("WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
        env.pop(key, None)
    env.update(WINEDEBUG="-all", WINEDLLOVERRIDES="mscoree,mshtml=")
    env["WINEPREFIX"] = str(work / "wineprefix")
    try:
        loaded = run([wine, str(loader), str(dll), str(import_dll)], work, env=env, timeout=120)
    finally:
        wineserver = shutil.which("wineserver")
        if wineserver is not None:
            try:
                subprocess.run([wineserver, "-k"], env=env, capture_output=True, timeout=30)
            except (OSError, subprocess.TimeoutExpired):
                pass
    if loaded.returncode != 0 or b"dll exports ok: 12 entities; imports ok" not in loaded.stdout:
        raise TestFailure(
            f"Windows DLL probe failed (exit {loaded.returncode}): "
            f"stdout={loaded.stdout!r} stderr={loaded.stderr[:1000]!r}"
        )
    print("windows-x64: Wine native loader called all 8 DLL exports and an msvcrt import")
    return True


def compile_shared(work, compiler, name, source_text, target):
    source = work / f"{name}.nife"
    source.write_text(source_text, encoding="utf-8")
    suffix = ".dll" if target == "windows-x64" else ".so"
    output = work / (("lib" if suffix == ".so" else "") + name + suffix)
    result = run(
        [str(compiler), "--target", target, "--shared", "-o", str(output), str(source)],
        work,
        timeout=60,
    )
    check(result.returncode == 0,
          f"{name} [{target}]: nifec --shared failed (exit {result.returncode}): "
          f"{result.stderr.decode(errors='replace')[:1000]}")
    return output


def check_shared_imports(work, compiler):
    source = (
        "namespace Imported;\n"
        "using std;\n"
        'extern("libc.so.6", "msvcrt.dll") i32 abs(i32 x);\n'
        "export unsafe i32 Abs(i32 x) => abs(x);\n"
    )
    linux_so = compile_shared(work, compiler, "import_plugin", source, "linux-x64")
    windows_dll = compile_shared(work, compiler, "import_plugin", source, "windows-x64")
    sections = elf_sections(linux_so.read_bytes())
    check(".rela.dyn" in sections and ".got" in sections,
          "shared ELF import plugin missing .rela.dyn or .got")
    windows_bytes = windows_dll.read_bytes()
    pe = pe_sections(windows_bytes)
    check(u32(windows_bytes, pe["directories"] + 8) != 0,
          "shared PE import plugin has no import directory")
    if platform.system() != "Windows":
        imported = ctypes.CDLL(str(linux_so))
        abs_fn = imported.Abs
        abs_fn.argtypes = [ctypes.c_int32]
        abs_fn.restype = ctypes.c_int32
        check(abs_fn(-123) == 123, "shared ELF import plugin returned wrong value")
    print("shared import plugins: ELF GLOB_DAT and PE DLL IAT paths built" +
          (" and ELF loaded via ctypes" if platform.system() != "Windows" else ""))
    return windows_dll


def check_shared_main_helpers(work, compiler):
    left = work / "shared_main_a.nife"
    right = work / "shared_main_b.nife"
    left.write_text(
        "namespace A;\nusing std;\nprivate i32 Main() => 1;\n"
        "export i32 AValue() => Main();\n", encoding="utf-8")
    right.write_text(
        "namespace B;\nusing std;\nprivate i32 Main() => 2;\n"
        "export i32 BValue() => Main();\n", encoding="utf-8")
    output = work / "libshared_main.so"
    result = run(
        [str(compiler), "--target", "linux-x64", "--shared", "-o", str(output), str(left), str(right)],
        work,
        timeout=60,
    )
    check(result.returncode == 0,
          f"shared libraries with Main helpers failed to compile: {result.stderr.decode(errors='replace')[:1000]}")
    if platform.system() != "Windows":
        lib = ctypes.CDLL(str(output))
        for name, expected in (("AValue", 1), ("BValue", 2)):
            fn = getattr(lib, name)
            fn.argtypes = []
            fn.restype = ctypes.c_int32
            value = fn()
            check(value == expected, f"shared Main-helper export {name} returned {value}, expected {expected}")
    print("shared libraries: non-entry Main helpers in multiple namespaces accepted")


def check_shared_allocator(work, compiler, require_windows):
    source = work / "shared_alloc.nife"
    source.write_text(
        "namespace SharedAlloc;\n"
        "using std;\n"
        "export i32 NonHead(i32 seed) {\n"
        "    mut u64 smallPtr = 0;\n"
        "    mut u64 largePtr = 0;\n"
        "    {\n"
        "        mut buffer small = Buffer.New(100);\n"
        "        mut buffer large = Buffer.New(5000);\n"
        "        smallPtr = Buffer.Pointer(in small);\n"
        "        largePtr = Buffer.Pointer(in large);\n"
        "    }\n"
        "    mut buffer matched = Buffer.New(6000);\n"
        "    if (Buffer.Pointer(in matched) != largePtr) { return -1; }\n"
        "    mut buffer preceding = Buffer.New(2000);\n"
        "    if (Buffer.Pointer(in preceding) != smallPtr) { return -2; }\n"
        "    if (matched[0] != 0 || preceding[0] != 0) { return -3; }\n"
        "    matched[0] = 11;\n"
        "    preceding[0] = 22;\n"
        "    if (matched[0] != 11 || preceding[0] != 22) { return -4; }\n"
        "    mut buffer drainM0 = Buffer.New(65521);\n"
        "    mut buffer drainM1 = Buffer.New(65521);\n"
        "    mut buffer drainL0 = Buffer.New(528369);\n"
        "    mut buffer drainL1 = Buffer.New(528369);\n"
        "    mut u64 mp0 = 0;\n"
        "    mut u64 mp1 = 0;\n"
        "    mut u64 lp0 = 0;\n"
        "    mut u64 lp1 = 0;\n"
        "    {\n"
        "        mut buffer ma = Buffer.New(65521);\n"
        "        mp0 = Buffer.Pointer(in ma);\n"
        "        ma[0] = 61;\n"
        "        ma[65520] = 62;\n"
        "    }\n"
        "    {\n"
        "        mut buffer mb = Buffer.New(100000);\n"
        "        mp1 = Buffer.Pointer(in mb);\n"
        "        if (mp1 == mp0) { return -6; }\n"
        "        mb[0] = 63;\n"
        "        mb[99999] = 64;\n"
        "    }\n"
        "    {\n"
        "        mut buffer la = Buffer.New(528369);\n"
        "        lp0 = Buffer.Pointer(in la);\n"
        "        if (lp0 == mp0 || lp0 == mp1) { return -7; }\n"
        "        la[0] = 65;\n"
        "        la[528368] = 66;\n"
        "    }\n"
        "    {\n"
        "        mut buffer lb = Buffer.New(1000000);\n"
        "        lp1 = Buffer.Pointer(in lb);\n"
        "        if (lp1 == lp0 || lp1 == mp0 || lp1 == mp1) { return -8; }\n"
        "        lb[0] = 67;\n"
        "        lb[999999] = 68;\n"
        "    }\n"
        "    mut buffer mpick0 = Buffer.New(65521);\n"
        "    if (Buffer.Pointer(in mpick0) != mp0 || mpick0[0] != 0 || mpick0[65520] != 0) { return -9; }\n"
        "    mut buffer mpick1 = Buffer.New(70000);\n"
        "    if (Buffer.Pointer(in mpick1) != mp1 || mpick1[0] != 0 || mpick1[69999] != 0) { return -10; }\n"
        "    mut buffer lpick0 = Buffer.New(528369);\n"
        "    if (Buffer.Pointer(in lpick0) != lp0 || lpick0[0] != 0 || lpick0[528368] != 0) { return -11; }\n"
        "    mut buffer lpick1 = Buffer.New(600000);\n"
        "    if (Buffer.Pointer(in lpick1) != lp1 || lpick1[0] != 0 || lpick1[599999] != 0) { return -12; }\n"
        "    if (drainM0[0] != 0 || drainM1[0] != 0 || drainL0[0] != 0 || drainL1[0] != 0) { return -13; }\n"
        "    return 33 + seed;\n"
        "}\n"
        "export i32 Concurrent(i32 seed) {\n"
        "    mut i32 total = 0;\n"
        "    mut i32 i = 0;\n"
        "    while (i < 1000) {\n"
        "        mut buffer a = Buffer.New(64);\n"
        "        mut buffer b = Buffer.New(128);\n"
        "        if (a[0] != 0 || b[0] != 0) { return -1; }\n"
        "        a[0] = 11;\n"
        "        b[0] = 22;\n"
        "        if (i < 3) {\n"
        "            mut buffer m1 = Buffer.New(65521);\n"
        "            mut buffer m2 = Buffer.New(100000);\n"
        "            mut buffer l1 = Buffer.New(528369);\n"
        "            mut buffer l2 = Buffer.New(700000);\n"
        "            u64 pm1 = Buffer.Pointer(in m1);\n"
        "            u64 pm2 = Buffer.Pointer(in m2);\n"
        "            u64 pl1 = Buffer.Pointer(in l1);\n"
        "            u64 pl2 = Buffer.Pointer(in l2);\n"
        "            if (pm1 == pm2 || pl1 == pl2 || pm1 == pl1 || pm2 == pl2) { return -9; }\n"
        "            if (m1[0] != 0 || m1[65520] != 0 || m2[0] != 0 || m2[99999] != 0 ||\n"
        "                l1[0] != 0 || l1[528368] != 0 || l2[0] != 0 || l2[699999] != 0) { return -3; }\n"
        "            m1[0] = 31; m1[65520] = 32;\n"
        "            m2[0] = 33; m2[99999] = 34;\n"
        "            l1[0] = 35; l1[528368] = 36;\n"
        "            l2[0] = 37; l2[699999] = 38;\n"
        "            mut buffer extraM = Buffer.New(65521);\n"
        "            mut buffer extraL = Buffer.New(528369);\n"
        "            u64 pexM = Buffer.Pointer(in extraM);\n"
        "            u64 pexL = Buffer.Pointer(in extraL);\n"
        "            if (pexM == pm1 || pexM == pm2 || pexL == pl1 || pexL == pl2 ||\n"
        "                pexM == pexL) { return -10; }\n"
        "            if (extraM[0] != 0 || extraM[65520] != 0 ||\n"
        "                extraL[0] != 0 || extraL[528368] != 0) { return -4; }\n"
        "            extraM[0] = 55; extraM[65520] = 56;\n"
        "            extraL[0] = 57; extraL[528368] = 58;\n"
        "            if (m1[0] != 31 || m1[65520] != 32 || m2[0] != 33 || m2[99999] != 34 ||\n"
        "                l1[0] != 35 || l1[528368] != 36 || l2[0] != 37 || l2[699999] != 38) { return -5; }\n"
        "        }\n"
        "        if (a[0] != 11 || b[0] != 22) { return -2; }\n"
        "        total += 1 + (seed & 0);\n"
        "        i += 1;\n"
        "    }\n"
        "    return total;\n"
        "}\n",
        encoding="utf-8",
    )
    source_text = source.read_text(encoding="utf-8")
    linux_so = compile_shared(work, compiler, "shared_alloc", source_text, "linux-x64")
    windows_dll = compile_shared(work, compiler, "shared_alloc", source_text, "windows-x64")
    host_windows = platform.system() == "Windows"
    if not host_windows:
        lib = ctypes.CDLL(str(linux_so))
        for name in ("NonHead", "Concurrent"):
            fn = getattr(lib, name)
            fn.argtypes = [ctypes.c_int32]
            fn.restype = ctypes.c_int32

        def call_with_timeout(fn, arg, timeout):
            box = []
            def target():
                try:
                    box.append(fn(arg))
                except Exception as exc:
                    box.append(exc)
            thread = threading.Thread(target=target, daemon=True)
            thread.start()
            thread.join(timeout)
            check(not thread.is_alive(),
                  f"linux-x64: shared allocator call hung (possible free-list lock deadlock)")
            check(box and not isinstance(box[0], Exception),
                  f"linux-x64: shared allocator call raised {box[:1]!r}")
            return box[0]

        check(call_with_timeout(lib.NonHead, 7, 20) == 40,
              "linux-x64: shared allocator non-head reuse returned wrong result")
        check(call_with_timeout(lib.Concurrent, 3, 20) == 1000,
              "linux-x64: shared allocator concurrency probe returned wrong result")
        errors = []
        def worker(seed):
            value = call_with_timeout(lib.Concurrent, seed, 20)
            if value != 1000:
                errors.append((seed, value))
        threads = [threading.Thread(target=worker, args=(i,)) for i in range(4)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join(20)
        check(not errors and not any(t.is_alive() for t in threads),
              f"linux-x64: shared allocator concurrent calls failed: {errors!r}")
        print("linux-x64: shared-library allocator non-head reuse and concurrent calls passed")

    if host_windows:
        dll = ctypes.WinDLL(str(windows_dll))
        for name in ("NonHead", "Concurrent"):
            fn = getattr(dll, name)
            fn.argtypes = [ctypes.c_int32]
            fn.restype = ctypes.c_int32
        check(dll.NonHead(7) == 40, "windows-x64: shared allocator non-head reuse failed")
        check(dll.Concurrent(3) == 1000, "windows-x64: shared allocator concurrency probe failed")
        print("windows-x64: shared-library allocator non-head reuse and concurrent calls passed")
        return
    gcc = shutil.which("x86_64-w64-mingw32-gcc")
    wine = shutil.which("wine")
    if gcc is None or wine is None:
        message = "windows-x64: shared allocator runtime check skipped (needs x86_64-w64-mingw32-gcc and wine)"
        if require_windows:
            raise TestFailure(message)
        print(message)
        return
    loader_src = work / "shared_alloc_loader.c"
    loader_src.write_text(
        r"""#include <windows.h>
#include <stdio.h>
typedef int (__cdecl *Fn)(int);
static Fn concurrent_fn;
static volatile LONG failures;
static DWORD WINAPI worker(LPVOID arg) {
    int seed = (int)(INT_PTR)arg;
    for (int i = 0; i < 10; ++i) {
        if (concurrent_fn(seed + i) != 1000) {
            InterlockedIncrement(&failures);
            return 1;
        }
    }
    return 0;
}
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    HMODULE mod = LoadLibraryA(argv[1]);
    if (!mod) { printf("LoadLibrary failed %lu\n", (unsigned long)GetLastError()); return 3; }
    Fn non_head = (Fn)GetProcAddress(mod, "NonHead");
    concurrent_fn = (Fn)GetProcAddress(mod, "Concurrent");
    if (!non_head || !concurrent_fn) { printf("missing export\n"); return 4; }
    int value = non_head(7);
    if (value != 40) { printf("NonHead returned %d\n", value); return 5; }
    HANDLE threads[4];
    for (int i = 0; i < 4; ++i) threads[i] = CreateThread(0, 0, worker, (LPVOID)(INT_PTR)(i * 100), 0, 0);
    WaitForMultipleObjects(4, threads, TRUE, INFINITE);
    for (int i = 0; i < 4; ++i) CloseHandle(threads[i]);
    FreeLibrary(mod);
    if (failures) { printf("Concurrent failed\n"); return 6; }
    printf("shared allocator ok\n");
    return 0;
}
""",
        encoding="utf-8",
    )
    loader = work / "shared_alloc_loader.exe"
    compiled = run([gcc, "-O2", "-o", str(loader), str(loader_src)], work, timeout=120)
    check(compiled.returncode == 0,
          f"windows-x64: shared allocator loader compile failed: {compiled.stderr.decode(errors='replace')[:1000]}")
    env = os.environ.copy()
    for key in ("WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
        env.pop(key, None)
    env.update(WINEDEBUG="-all", WINEDLLOVERRIDES="mscoree,mshtml=")
    env["WINEPREFIX"] = str(work / "wineprefix-alloc")
    try:
        loaded = run([wine, str(loader), str(windows_dll)], work, env=env, timeout=30)
    finally:
        wineserver = shutil.which("wineserver")
        if wineserver is not None:
            try:
                subprocess.run([wineserver, "-k"], env=env, capture_output=True, timeout=30)
            except (OSError, subprocess.TimeoutExpired):
                pass
    check(loaded.returncode == 0 and b"shared allocator ok" in loaded.stdout,
          f"windows-x64: shared allocator probe failed (exit {loaded.returncode}): "
          f"stdout={loaded.stdout!r} stderr={loaded.stderr[:1000]!r}")
    print("windows-x64: Wine native loader shared allocator two-slot non-head reuse and concurrent calls passed")


def check_dotnet_host(work, compiler, plugin, target):
    dotnet = shutil.which("dotnet")
    if dotnet is None:
        print("engine host: skipped (dotnet SDK not found)")
        return False
    host_dir = work / "host"
    artifacts = work / "artifacts"
    published = run(
        [dotnet, "publish", str(HOST_PROJECT), "-c", "Release", "-o", str(host_dir),
         "--artifacts-path", str(artifacts), "--nologo", "-v", "q",
         "-p:TreatWarningsAsErrors=true"],
        work,
        timeout=180,
    )
    if published.returncode != 0:
        raise TestFailure(
            f"dotnet publish failed (exit {published.returncode}):\n"
            f"{published.stdout.decode(errors='replace')[-2000:]}\n"
            f"{published.stderr.decode(errors='replace')[-2000:]}"
        )
    suffix = ".exe" if platform.system() == "Windows" else ""
    host = host_dir / ("NifeEngine" + suffix)
    if not host.exists():
        fallback = host_dir / "NifeEngine.dll"
        check(fallback.exists(), "dotnet publish produced no host executable")
        command = [dotnet, str(fallback)]
    else:
        command = [str(host)]
    env = os.environ.copy()
    tested = run(command + ["--plugin", str(plugin), "--test"], work, env=env, timeout=60)
    if tested.returncode != 0 or tested.stdout.decode(errors="replace").strip() != EXPECTED_HOST_OUTPUT:
        raise TestFailure(
            f"C# engine host --test failed (exit {tested.returncode}): "
            f"stdout={tested.stdout!r} stderr={tested.stderr[:1000]!r}"
        )
    print(f"engine host ({target} plugin): {EXPECTED_HOST_OUTPUT}")

    beside = host_dir / plugin.name
    shutil.copyfile(plugin, beside)
    empty_cwd = work / "empty-cwd"
    empty_cwd.mkdir()
    default_run = run(command + ["--test"], empty_cwd, env=env, timeout=60)
    if default_run.returncode != 0 or default_run.stdout.decode(errors="replace").strip() != EXPECTED_HOST_OUTPUT:
        raise TestFailure(
            f"engine host default plugin path failed (exit {default_run.returncode}): "
            f"stdout={default_run.stdout!r} stderr={default_run.stderr[:1000]!r}"
        )
    print("engine host: default plugin lookup beside executable passed")

    missing = run(command + ["--plugin", str(work / "missing-plugin.so"), "--test"], work, timeout=60)
    check(missing.returncode == 2 and b"NifeEngine: error:" in missing.stderr,
          f"engine host missing plugin expected exit 2 and clean error, got {missing.returncode}: {missing.stderr!r}")
    bad_arg = run(command + ["--unknown"], work, timeout=60)
    check(bad_arg.returncode == 1 and b"usage: NifeEngine" in bad_arg.stderr,
          f"engine host bad argument expected exit 1, got {bad_arg.returncode}")

    plugin_target = "windows-x64" if platform.system() == "Windows" else "linux-x64"
    missing_export = compile_shared(
        work, compiler, "broken_missing",
        "namespace Broken;\nusing std;\nexport i32 EntityCount() => 12;\n", plugin_target)
    result = run(command + ["--plugin", str(missing_export), "--test"], work, env=env, timeout=60)
    check(result.returncode == 2 and b"missing required export 'EntityKind'" in result.stderr,
          f"engine host missing export expected exit 2, got {result.returncode}: {result.stderr!r}")
    bad_count = compile_shared(
        work, compiler, "broken_count",
        "namespace Broken;\nusing std;\n"
        "export i32 EntityCount() => 0;\n"
        "export i32 EntityKind(i32 id) => 0;\n"
        "export f32 EntityX(i32 id, f32 time) => 0.0;\n"
        "export f32 EntityY(i32 id, f32 time) => 0.0;\n"
        "export f32 EntityZ(i32 id, f32 time) => 0.0;\n"
        "export f32 EntityScale(i32 id, f32 time) => 1.0;\n"
        "export f32 EntitySpin(i32 id, f32 time) => 0.0;\n"
        "export i32 EntityColor(i32 id, f32 time) => 0;\n",
        plugin_target)
    result = run(command + ["--plugin", str(bad_count), "--test"], work, env=env, timeout=60)
    check(result.returncode == 3 and b"invalid entity count 0" in result.stderr,
          f"engine host invalid plugin data expected exit 3, got {result.returncode}: {result.stderr!r}")
    print("engine host: missing-export (exit 2) and invalid-data (exit 3) paths passed")
    return True


def check_shared_rejections(work, compiler):
    cases = [
        ("no_exports", "E0396", "namespace Bad;\nprivate i32 Helper(i32 x) => x + 1;\n"),
        ("bad_return", "E0391", "namespace Bad;\nusing std;\nexport bool Bad(i32 x) => x != 0;\n"),
        ("bad_mode", "E0392", "namespace Bad;\nusing std;\nexport i32 Bad(in i32 x) => x;\n"),
        ("bad_param", "E0393", "namespace Bad;\nusing std;\nexport i32 Bad(str s) => 0;\n"),
        ("exported_extern", "E0390",
         'namespace Bad;\nusing std;\nexport extern("libc.so.6", "msvcrt.dll") i32 Abs(i32 x);\n'),
        ("args", "E0397", "namespace Bad;\nusing std;\nexport i32 Bad() => Args.Count();\n"),
        ("args_unused", "E0397",
         "namespace Bad;\nusing std;\nprivate i32 Helper() => Args.Count();\nexport i32 Bad() => 1;\n"),
    ]
    for name, code, source in cases:
        path = work / f"reject_{name}.nife"
        path.write_text(source, encoding="utf-8")
        result = run(
            [str(compiler), "--target", "linux-x64", "--shared", "-o", str(work / f"reject_{name}.so"), str(path)],
            work,
            timeout=60,
        )
        check(result.returncode == 1 and f"error[{code}]".encode() in result.stderr,
              f"{name}: expected exit 1 with {code}, got {result.returncode}: {result.stderr.decode(errors='replace')}")
        if name == "args_unused":
            check(b"reject_args_unused.nife:3:" in result.stderr,
                  f"args_unused: expected call-site diagnostic, got {result.stderr!r}")
    left = work / "reject_dup_a.nife"
    right = work / "reject_dup_b.nife"
    left.write_text("namespace A;\nusing std;\nexport i32 Same() => 1;\n", encoding="utf-8")
    right.write_text("namespace B;\nusing std;\nexport i32 Same() => 2;\n", encoding="utf-8")
    result = run(
        [str(compiler), "--target", "windows-x64", "--shared", "-o", str(work / "reject_dup.dll"),
         str(left), str(right)],
        work,
        timeout=60,
    )
    check(result.returncode == 1 and b"error[E0394]" in result.stderr,
          f"duplicate export: expected exit 1 with E0394, got {result.returncode}: {result.stderr!r}")
    print("shared compiler checks: export diagnostics E0390-E0394, E0396, E0397 passed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nifec", type=Path, required=True)
    parser.add_argument("--require-windows", action="store_true")
    args = parser.parse_args()
    compiler = args.nifec.resolve()
    if not compiler.is_file():
        print(f"nifec not found: {compiler}", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="nife-engine-") as directory:
        work = Path(directory)
        check_shared_rejections(work, compiler)
        check_shared_main_helpers(work, compiler)
        check_shared_allocator(work, compiler, args.require_windows)
        import_dll = check_shared_imports(work, compiler)
        linux_so = work / "libgameplay.so"
        windows_dll = work / "gameplay.dll"
        for target, output, validator in (
            ("linux-x64", linux_so, check_elf_plugin),
            ("windows-x64", windows_dll, check_pe_plugin),
        ):
            result = run(
                [str(compiler), "--target", target, "--shared", "-o", str(output), str(PLUGIN_SOURCE)],
                work,
                timeout=60,
            )
            if result.returncode != 0:
                raise TestFailure(
                    f"{target}: nifec --shared failed (exit {result.returncode}): "
                    f"{result.stderr.decode(errors='replace')[:2000]}"
                )
            validator(output.read_bytes())

        host_windows = platform.system() == "Windows"
        if host_windows:
            print("linux-x64: ctypes plugin check skipped on a Windows host")
            imported = ctypes.WinDLL(str(import_dll))
            abs_fn = imported.Abs
            abs_fn.argtypes = [ctypes.c_int32]
            abs_fn.restype = ctypes.c_int32
            check(abs_fn(-123) == 123, "shared PE import plugin returned wrong value")
        else:
            plugin = ctypes.CDLL(str(linux_so))
            exercise_plugin(plugin)
        check_windows_loader(work, windows_dll, import_dll, args.require_windows)
        if host_windows:
            host_ran = check_dotnet_host(work, compiler, windows_dll, "windows-x64")
        else:
            host_ran = check_dotnet_host(work, compiler, linux_so, "linux-x64")
        if not host_ran:
            return 77
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except TestFailure as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
