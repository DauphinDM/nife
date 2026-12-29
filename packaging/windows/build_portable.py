#!/usr/bin/env python3
"""Build the portable Windows toolchain zip from NifeInstaller.exe under Wine."""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import tempfile
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SCRIPT_DIR = Path(__file__).resolve().parent
VERSION = (REPO / "VERSION").read_text(encoding="utf-8").strip()


def run(cmd: list[str], *, env: dict[str, str] | None = None, cwd: Path | None = None,
        timeout: int = 300) -> subprocess.CompletedProcess[bytes]:
    proc = subprocess.run(cmd, env=env, cwd=str(cwd) if cwd else None,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
    if proc.returncode != 0:
        raise SystemExit(
            f"command failed ({proc.returncode}): {' '.join(cmd)}\n"
            + proc.stdout.decode("utf-8", "replace")[-2000:] + "\n"
            + proc.stderr.decode("utf-8", "replace")[-2000:]
        )
    return proc


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def verify_staging(staged: Path, wine: str, env: dict[str, str],
                   work: Path) -> None:
    compiler = staged / "bin" / "nifec.exe"
    if not compiler.is_file():
        raise SystemExit("portable staging did not produce bin/nifec.exe")
    expected = {p.name: p for p in (REPO / "lib").glob("*.nife") if p.is_file()}
    lib = staged / "share" / "nife" / "lib"
    actual = {p.relative_to(lib).as_posix() for p in lib.rglob("*") if p.is_file()}
    if not expected or actual != expected.keys():
        raise SystemExit(f"portable library files differ: {sorted(actual ^ expected.keys())}")
    for name, source in expected.items():
        if (lib / name).read_bytes() != source.read_bytes():
            raise SystemExit(f"portable library content differs: {name}")
    proc = run([wine, str(compiler), "--list-libs"], env=env)
    names = proc.stdout.decode("utf-8").splitlines()
    if names != sorted(p.stem for p in expected.values()):
        raise SystemExit(f"unexpected portable nifec --list-libs output: {names!r}")

    tool = staged / "bin" / "nifeweb-pack.exe"
    helper = staged / "share" / "nife" / "native" / "windows-x64" / "nifeweb.dll"
    if not tool.is_file():
        raise SystemExit("portable staging did not produce bin/nifeweb-pack.exe")
    if not helper.is_file():
        raise SystemExit(
            "portable staging did not produce "
            "share/nife/native/windows-x64/nifeweb.dll")
    if tool.read_bytes()[:2] != b"MZ" or helper.read_bytes()[:2] != b"MZ":
        raise SystemExit("portable WebFrame payload is not a PE image")
    proc = run([wine, str(tool), "--version"], env=env)
    version = proc.stdout.decode("utf-8").strip()
    if version != f"nifeweb-pack {VERSION}":
        raise SystemExit(f"unexpected portable nifeweb-pack --version: {version!r}")
    probe = work / "portable-webframe"
    probe.mkdir(parents=True)
    run([wine, str(tool), "create", "demo", "--name", "Portable"], cwd=probe, env=env)
    run([wine, str(tool), "pack", "demo", "-o", "demo.nwap"], cwd=probe, env=env)
    packed = probe / "demo.nwap"
    if not packed.is_file() or not packed.read_bytes().startswith(b"NWPK"):
        raise SystemExit("portable nifeweb-pack did not create an NWPK pack")
    inspect = run([wine, str(tool), "inspect", str(packed), "--json"],
                  cwd=probe, env=env)
    if b'"format": "NWPK"' not in inspect.stdout or b'"version": 1' not in inspect.stdout:
        raise SystemExit("portable nifeweb-pack inspect --json output is unexpected")
    mingw = shutil.which("x86_64-w64-mingw32-gcc")
    if mingw:
        loader_source = work / "nifeweb_loader.c"
        loader_source.write_text(
            "#include <windows.h>\n"
            "#include <stdio.h>\n"
            "typedef int (__cdecl *abi_fn)(void);\n"
            "typedef unsigned long long (__cdecl *create_fn)(const char *, int, int, const char *);\n"
            "int main(void) {\n"
            "    HMODULE mod = LoadLibraryA(\"nifeweb.dll\");\n"
            "    if (!mod) { fprintf(stderr, \"LoadLibrary failed: %lu\\n\", (unsigned long)GetLastError()); return 1; }\n"
            "    const char *names[] = {\"nifeweb_abi_version\", \"nifeweb_host_create\",\n"
            "        \"nifeweb_host_load\", \"nifeweb_host_wait\", \"nifeweb_poll_event\",\n"
            "        \"nifeweb_host_poll_message\", \"nifeweb_host_send_buffer\",\n"
            "        \"nifeweb_last_error\", \"nifeweb_metrics\", \"nifeweb_host_destroy\",\n"
            "        \"nifeweb_window_set_decorations\", \"nifeweb_window_set_title\",\n"
            "        \"nifeweb_window_minimize\", \"nifeweb_window_toggle_maximize\",\n"
            "        \"nifeweb_window_begin_move\", \"nifeweb_window_request_close\",\n"
            "        \"nifeweb_window_begin_resize\"};\n"
            "    for (size_t i = 0; i < sizeof(names)/sizeof(names[0]); ++i) { if (!GetProcAddress(mod, names[i])) return 2; }\n"
            "    abi_fn abi = (abi_fn)GetProcAddress(mod, \"nifeweb_abi_version\");\n"
            "    if (!abi || abi() != 3) return 3;\n"
            "    create_fn create = (create_fn)GetProcAddress(mod, \"nifeweb_host_create\");\n"
            "    if (!create || create(\"stub\", 320, 200, \"missing.nwap\") != 0) return 4;\n"
            "    return 0;\n"
            "}\n",
            encoding="utf-8",
        )
        loader = work / "nifeweb_loader.exe"
        run([mingw, "-O2", "-static", "-o", str(loader), str(loader_source)],
            cwd=work, timeout=120)
        run([wine, str(loader)], cwd=helper.parent, env=env, timeout=120)
        print("  verified nifeweb.dll exports and missing-pack rejection under Wine")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--installer", type=Path, default=REPO / "dist" / "windows" / "NifeInstaller.exe")
    parser.add_argument("--output", type=Path,
                        default=REPO / "dist" / "windows" / f"nife-{VERSION}-windows-x64.zip")
    parser.add_argument("--wine", default=shutil.which("wine") or "wine")
    parser.add_argument("--keep-temp", action="store_true")
    args = parser.parse_args()

    installer = args.installer.resolve()
    if not installer.is_file():
        raise SystemExit(f"installer not found: {installer}; run packaging/windows/build_installer.py first")
    output = args.output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)

    base = Path("/tmp/opencode")
    temp = Path(tempfile.mkdtemp(prefix="nife-win-portable-", dir=str(base) if base.is_dir() else None))
    try:
        root = temp / "root"
        root.mkdir()
        prefix = temp / "wineprefix"
        env = os.environ.copy()
        for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
            env.pop(key, None)
        env.update(WINEPREFIX=str(prefix), WINEDEBUG="-all", WINEDLLOVERRIDES="mscoree,mshtml=")
        win_root = "Z:" + str(root).replace("/", "\\")
        staged = root / VERSION
        try:
            run([args.wine, str(installer), "--install", win_root, VERSION, "all"], env=env)
            verify_staging(staged, args.wine, env, temp / "verify")
        finally:
            wineserver = shutil.which("wineserver")
            if wineserver:
                subprocess.run([wineserver, "-k"], env=env, stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, timeout=30)
        files = sorted(
            path for path in staged.rglob("*")
            if path.is_file() and ".installed" not in path.relative_to(staged).parts
        )
        if not files:
            raise SystemExit("nothing to package")
        temp_zip = output.with_name(output.name + ".tmp")
        with zipfile.ZipFile(temp_zip, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
            for path in files:
                rel = path.relative_to(staged).as_posix()
                info = zipfile.ZipInfo(rel, date_time=(1980, 1, 1, 0, 0, 0))
                info.compress_type = zipfile.ZIP_DEFLATED
                info.external_attr = (0o755 if rel.endswith(".exe") else 0o644) << 16
                archive.writestr(info, path.read_bytes(), compresslevel=9)
        temp_zip.replace(output)
        digest = sha256_file(output)
        output.with_name(output.name + ".sha256").write_text(digest + "\n", encoding="ascii")
        print(f"Built {output.relative_to(REPO) if output.is_relative_to(REPO) else output}")
        print(f"  files: {len(files)}  size: {output.stat().st_size}  sha256: {digest}")
    finally:
        if args.keep_temp:
            print(f"kept {temp}")
        else:
            shutil.rmtree(temp, ignore_errors=True)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except subprocess.TimeoutExpired as exc:
        raise SystemExit(f"timed out: {exc}") from exc
