#!/usr/bin/env python3
import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile


from applications import shared_export_names

ROOT = Path(__file__).resolve().parents[1]
INTEROP = ROOT / "tests" / "interop"
LIB_SOURCE = INTEROP / "struct_abi_lib.c"
HOST_SOURCE = INTEROP / "struct_abi_host.c"
EXPORTS_SOURCE = INTEROP / "struct_abi_exports.nife"
CALLS_SOURCE = INTEROP / "struct_abi_calls.nife"
INTERFACE_EXPORTS_SOURCE = INTEROP / "interface_abi_exports.nife"
INTERFACE_HOST_SOURCE = INTEROP / "interface_abi_host.c"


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


def output_text(result):
    return (
        result.stdout.decode(errors="replace")[:2000],
        result.stderr.decode(errors="replace")[:2000],
    )


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def compile_c(cmd, cwd, label):
    result = run(cmd, cwd, timeout=180)
    if result.returncode != 0:
        stdout, stderr = output_text(result)
        raise TestFailure(
            f"{label} compile failed (exit {result.returncode}): "
            f"stdout={stdout!r} stderr={stderr!r}"
        )


def compile_nife(nifec, target, output, source, cwd, shared=False):
    cmd = [str(nifec), "--target", target]
    if shared:
        cmd.append("--shared")
    cmd.extend(["-o", str(output), str(source)])
    result = run(cmd, cwd, timeout=120)
    if result.returncode != 0:
        stdout, stderr = output_text(result)
        raise TestFailure(
            f"{target} nifec {'--shared ' if shared else ''}compile of {source.name} failed "
            f"(exit {result.returncode}): stdout={stdout!r} stderr={stderr!r}"
        )


def build_c_library(work, compiler, target):
    output = work / ("struct_abi.dll" if target == "windows-x64" else "libstruct_abi.so")
    cmd = [compiler, "-shared", "-O2", "-std=c11", "-Wall", "-Wextra", "-I", str(INTEROP)]
    if target == "linux-x64":
        cmd.append("-fPIC")
    cmd.extend(["-o", str(output), str(LIB_SOURCE)])
    compile_c(cmd, work, f"{target} C shared library")
    return output


def build_c_host(work, compiler, target):
    suffix = ".exe" if target == "windows-x64" else ""
    output = work / ("struct_abi_host" + suffix)
    cmd = [compiler, "-O2", "-std=c11", "-Wall", "-Wextra", "-I", str(INTEROP),
           "-o", str(output), str(HOST_SOURCE)]
    if target == "linux-x64":
        cmd.append("-ldl")
    compile_c(cmd, work, f"{target} C host")
    return output


def check_elf_probe(path):
    data = path.read_bytes()
    check(data[:4] == b"\x7fELF" and data[4] == 2 and data[5] == 1,
          "shared Nife probe is not ELF64 little-endian")
    check(u16(data, 16) == 3, "shared Nife probe e_type must be ET_DYN")
    for required in (b".dynsym", b".dynstr", b".hash", b".dynamic", b".rela.dyn", b".got"):
        check(required in data, f"shared Nife probe missing {required.decode()} section")
    check(b"RoundTripPairI64" in data, "shared Nife probe missing exported struct function")
    check(b"libstruct_abi.so" in data, "shared Nife probe missing C struct import library")
    check(b"c_add_pair_i64" in data, "shared Nife probe missing imported C struct function")


def check_interface_exports(path, target):
    names = shared_export_names(path.read_bytes(), target)
    check(names == {"InterfaceScore"},
          f"{target} interface impl export surface should be only InterfaceScore, got {sorted(names)}")


def check_pe_probe(path):
    data = path.read_bytes()
    check(data[:2] == b"MZ", "shared Nife probe is not a PE image")
    pe = u32(data, 0x3C)
    check(data[pe:pe + 4] == b"PE\0\0", "shared Nife probe missing PE signature")
    check(u16(data, pe + 4) == 0x8664, "shared Nife probe machine must be x86-64")
    optional = pe + 24
    check(u16(data, optional) == 0x20B, "shared Nife probe must be PE32+")
    directories = optional + 112
    export_rva = u32(data, directories)
    import_rva = u32(data, directories + 8)
    check(export_rva != 0, "shared Nife probe missing export directory (.edata)")
    check(import_rva != 0, "shared Nife probe missing import directory (IAT)")
    check(b"RoundTripPairI64" in data, "shared Nife probe missing exported struct function")
    check(b"struct_abi.dll" in data, "shared Nife probe missing C struct import library")
    check(b"c_add_pair_i64" in data, "shared Nife probe missing imported C struct function")


def run_linux(work, nifec, gcc):
    build_c_library(work, gcc, "linux-x64")
    host = build_c_host(work, gcc, "linux-x64")
    exports_so = work / "libnife_struct_abi.so"
    calls_exe = work / "struct_abi_calls"
    compile_nife(nifec, "linux-x64", exports_so, EXPORTS_SOURCE, work, shared=True)
    compile_nife(nifec, "linux-x64", calls_exe, CALLS_SOURCE, work)
    check_elf_probe(exports_so)

    env = os.environ.copy()
    env["LD_LIBRARY_PATH"] = str(work) + (
        ":" + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else ""
    )

    calls = run([str(calls_exe)], work, env=env, timeout=60)
    if calls.returncode != 0:
        stdout, stderr = output_text(calls)
        raise TestFailure(
            f"linux-x64 Nife executable calling C struct library failed "
            f"(exit {calls.returncode}): stdout={stdout!r} stderr={stderr!r}"
        )

    loaded = run([str(host), str(exports_so)], work, env=env, timeout=60)
    if loaded.returncode != 0 or b"struct_abi_host: PASS" not in loaded.stdout:
        stdout, stderr = output_text(loaded)
        raise TestFailure(
            f"linux-x64 C host loading Nife struct library failed "
            f"(exit {loaded.returncode}): stdout={stdout!r} stderr={stderr!r}"
        )

    interface_so = work / "libnife_interface_abi.so"
    interface_host = work / "interface_abi_host"
    compile_nife(nifec, "linux-x64", interface_so, INTERFACE_EXPORTS_SOURCE, work, shared=True)
    check_interface_exports(interface_so, "linux-x64")
    compile_c([gcc, "-O2", "-std=c11", "-Wall", "-Wextra", "-o", str(interface_host),
               str(INTERFACE_HOST_SOURCE), "-ldl"], work, "linux-x64 interface ABI C host")
    loaded = run([str(interface_host), str(interface_so)], work, timeout=60)
    if loaded.returncode != 0 or b"interface_abi_host: PASS" not in loaded.stdout:
        stdout, stderr = output_text(loaded)
        raise TestFailure(
            f"linux-x64 C host loading Nife interface impl struct library failed "
            f"(exit {loaded.returncode}): stdout={stdout!r} stderr={stderr!r}"
        )

    print("linux-x64: C host called Nife struct and interface-impl exports; Nife executable called "
          "C struct library; shared Nife probe ELF exports/GOT/imports verified")


def run_wine_command(wine, command, work, env, timeout=180):
    try:
        return run([wine, *command], work, env=env, timeout=timeout)
    finally:
        wineserver = shutil.which("wineserver")
        if wineserver is not None:
            try:
                subprocess.run([wineserver, "-k"], env=env, capture_output=True, timeout=30)
            except (OSError, subprocess.TimeoutExpired):
                pass


def run_windows(work, nifec, require_windows):
    mingw = shutil.which("x86_64-w64-mingw32-gcc")
    wine = shutil.which("wine")
    if mingw is None or wine is None:
        message = "windows-x64: skipped (needs x86_64-w64-mingw32-gcc and wine)"
        if require_windows:
            raise TestFailure(message)
        print(message)
        return False

    build_c_library(work, mingw, "windows-x64")
    host = build_c_host(work, mingw, "windows-x64")
    exports_dll = work / "nife_struct_abi.dll"
    calls_exe = work / "struct_abi_calls.exe"
    compile_nife(nifec, "windows-x64", exports_dll, EXPORTS_SOURCE, work, shared=True)
    compile_nife(nifec, "windows-x64", calls_exe, CALLS_SOURCE, work)
    check_pe_probe(exports_dll)

    env = os.environ.copy()
    for key in ("WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
        env.pop(key, None)
    env.update(WINEDEBUG="-all", WINEDLLOVERRIDES="mscoree,mshtml=")
    env["WINEPREFIX"] = str(work / "wineprefix")

    calls = run_wine_command(wine, [str(calls_exe)], work, env)
    if calls.returncode != 0:
        stdout, stderr = output_text(calls)
        raise TestFailure(
            f"windows-x64 Nife executable calling C struct DLL failed under Wine "
            f"(exit {calls.returncode}): stdout={stdout!r} stderr={stderr!r}"
        )

    loaded = run_wine_command(wine, [str(host), str(exports_dll)], work, env)
    if loaded.returncode != 0 or b"struct_abi_host: PASS" not in loaded.stdout:
        stdout, stderr = output_text(loaded)
        raise TestFailure(
            f"windows-x64 C host loading Nife struct DLL failed under Wine "
            f"(exit {loaded.returncode}): stdout={stdout!r} stderr={stderr!r}"
        )

    interface_dll = work / "nife_interface_abi.dll"
    interface_host = work / "interface_abi_host.exe"
    compile_nife(nifec, "windows-x64", interface_dll, INTERFACE_EXPORTS_SOURCE, work, shared=True)
    check_interface_exports(interface_dll, "windows-x64")
    compile_c([mingw, "-O2", "-std=c11", "-Wall", "-Wextra", "-o", str(interface_host),
               str(INTERFACE_HOST_SOURCE)], work, "windows-x64 interface ABI C host")
    loaded = run_wine_command(wine, [str(interface_host), str(interface_dll)], work, env)
    if loaded.returncode != 0 or b"interface_abi_host: PASS" not in loaded.stdout:
        stdout, stderr = output_text(loaded)
        raise TestFailure(
            f"windows-x64 C host loading Nife interface impl struct DLL failed under Wine "
            f"(exit {loaded.returncode}): stdout={stdout!r} stderr={stderr!r}"
        )

    print("windows-x64: Wine C host called Nife struct and interface-impl exports; Wine Nife "
          "executable called C struct DLL; shared Nife probe PE exports/IAT/imports verified")
    return True


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--nifec", type=Path, required=True)
    parser.add_argument("--require-windows", action="store_true")
    args = parser.parse_args()

    nifec = args.nifec.resolve()
    if not nifec.is_file():
        print(f"nifec not found: {nifec}", file=sys.stderr)
        return 2

    gcc = shutil.which("gcc")
    if gcc is None:
        message = "linux-x64: skipped (gcc not found)"
        if args.require_windows:
            raise TestFailure(message)
        print(message)
        print("struct_abi: SKIPPED (no C compiler)")
        return 77

    with tempfile.TemporaryDirectory(prefix="nife-struct-abi-") as directory:
        work = Path(directory)
        run_linux(work, nifec, gcc)
        windows_ran = run_windows(work, nifec, args.require_windows)

    if not windows_ran:
        print("struct_abi: PASS linux; windows skipped (toolchain missing)")
        return 77
    print("struct_abi: PASS (linux and windows)")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except TestFailure as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1)
