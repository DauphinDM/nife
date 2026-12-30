#!/usr/bin/env python3
"""Integration tests for the offline Windows Nife Installer.

Drives the GUI-subsystem executable through its headless CLI under Wine and,
when Xvfb/xdotool/ImageMagick are available, drives the real Win32 window on a
fresh, private Xvfb display. Never touches the caller's DISPLAY.

Usage:
    python3 tests/windows_installer.py
    python3 tests/windows_installer.py --installer dist/windows/NifeInstaller.exe
    python3 tests/windows_installer.py --no-gui
"""

from __future__ import annotations

import argparse
import json
import os
import secrets
import shutil
import subprocess
import sys
import tempfile
import time
import traceback
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
DEFAULT_INSTALLER = REPO / "dist" / "windows" / "NifeInstaller.exe"
PREVIOUS_REF = "8f69ed1"
PREVIOUS_VERSION = "0.4.0"
LATEST_VERSION = (REPO / "VERSION").read_text(encoding="utf-8").strip()


def _catalog_at(ref: str) -> list[dict]:
    if shutil.which("git") is None:
        return CATALOG
    proc = subprocess.run(
        ["git", "-C", str(REPO), "show", f"{ref}:lib/catalog.json"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=60,
    )
    if proc.returncode != 0:
        return CATALOG
    return json.loads(proc.stdout)


CATALOG = json.loads((REPO / "lib/catalog.json").read_text(encoding="utf-8"))
LIBRARIES = {entry["name"]: "lib-" + entry["name"].lower() for entry in CATALOG}
LATEST_COMPONENTS = ["compiler", *LIBRARIES.values(), "examples", "engine", "docs"]
REF_084 = "4c7ecce"
CATALOG_084 = _catalog_at(REF_084)
LIBRARIES_084 = {entry["name"]: "lib-" + entry["name"].lower() for entry in CATALOG_084}
EXPECTED_084_COMPONENTS = ["compiler", *LIBRARIES_084.values(), "examples", "engine", "docs"]
REF_083 = "1488d38"
CATALOG_083 = _catalog_at(REF_083)
LIBRARIES_083 = {entry["name"]: "lib-" + entry["name"].lower() for entry in CATALOG_083}
EXPECTED_083_COMPONENTS = ["compiler", *LIBRARIES_083.values(), "examples", "engine", "docs"]
REF_081 = "5e6571b"
CATALOG_081 = _catalog_at(REF_081)
LIBRARIES_081 = {entry["name"]: "lib-" + entry["name"].lower() for entry in CATALOG_081}
EXPECTED_081_COMPONENTS = ["compiler", *LIBRARIES_081.values(), "examples", "engine", "docs"]
REF_080 = "31d4d92"
CATALOG_080 = _catalog_at(REF_080)
LIBRARIES_080 = {entry["name"]: "lib-" + entry["name"].lower() for entry in CATALOG_080}
EXPECTED_080_COMPONENTS = ["compiler", *LIBRARIES_080.values(), "examples", "engine", "docs"]
REF_070 = "799991c"
CATALOG_070 = _catalog_at(REF_070)
LIBRARIES_070 = {entry["name"]: "lib-" + entry["name"].lower() for entry in CATALOG_070}
EXPECTED_070_COMPONENTS = ["compiler", *LIBRARIES_070.values(), "examples", "engine", "docs"]
REF_062 = "3d6ce3b"
CATALOG_062 = _catalog_at(REF_062)
LIBRARIES_062 = {entry["name"]: "lib-" + entry["name"].lower() for entry in CATALOG_062}
EXPECTED_062_COMPONENTS = ["compiler", *LIBRARIES_062.values(), "examples", "engine", "docs"]
REF_061 = "8464a5c"
CATALOG_061 = _catalog_at(REF_061)
LIBRARIES_061 = {entry["name"]: "lib-" + entry["name"].lower() for entry in CATALOG_061}
EXPECTED_061_COMPONENTS = ["compiler", *LIBRARIES_061.values(), "examples", "engine", "docs"]
REF_06 = "3308ec1"
CATALOG_06 = _catalog_at(REF_06)
LIBRARIES_06 = {entry["name"]: "lib-" + entry["name"].lower() for entry in CATALOG_06}
EXPECTED_06_COMPONENTS = ["compiler", *LIBRARIES_06.values(), "examples", "engine", "docs"]
REF_05 = "569af62"

EXPECTED_05_COMPONENTS = ["compiler", "libraries", "examples", "engine", "docs"]
EXPECTED_04_COMPONENTS = ["compiler", "libraries", "examples", "docs"]
EXPECTED_04_LIBS = ["Graphics.nife", "OpenGL.nife", "Vulkan.nife", "Window.nife"]
EXPECTED_05_EXAMPLES = ["bmp.nife", "crystal.nife", "landscape.nife", "preview.nife",
                        "vulkan_scene.nife", "wc.nife"]
EXPECTED_06_EXAMPLES = ["bmp.nife", "codec.nife", "crystal.nife", "landscape.nife",
                        "preview.nife", "stats.nife", "terrain.nife", "tone.nife",
                        "vulkan_scene.nife", "wc.nife"]
EXPECTED_061_EXAMPLES = EXPECTED_06_EXAMPLES
EXPECTED_062_EXAMPLES = EXPECTED_06_EXAMPLES
EXPECTED_070_EXAMPLES = EXPECTED_06_EXAMPLES
EXPECTED_081_EXAMPLES = EXPECTED_06_EXAMPLES
EXPECTED_083_EXAMPLES = ["bmp.nife", "codec.nife", "crystal.nife", "generics.nife",
                         "landscape.nife", "preview.nife", "stats.nife", "terrain.nife",
                         "tone.nife", "vulkan_scene.nife", "wc.nife"]
EXPECTED_084_EXAMPLES = EXPECTED_083_EXAMPLES
EXPECTED_080_EXAMPLES = EXPECTED_06_EXAMPLES

GUI_TOOL_BASE = Path("/tmp/opencode/tgr-verify")


class Failure(RuntimeError):
    pass


def check(condition: bool, message: str) -> None:
    if not condition:
        raise Failure(message)


def ok(message: str) -> None:
    print(f"  [ok] {message}", flush=True)


def clean_output(text: str) -> str:
    lines = []
    for line in (text or "").replace("\r", "").splitlines():
        if line.startswith((
            "MESA-EGL:",
            "pci id for fd ",
            "wine: created the configuration directory",
            "fixme:",
        )):
            continue
        lines.append(line)
    return "\n".join(lines).strip()


def tail_text(text: str, limit: int = 18) -> str:
    cleaned = clean_output(text)
    lines = cleaned.splitlines()
    if len(lines) > limit:
        lines = lines[-limit:]
    return "\n".join(lines)


def describe_failure(what: str, proc: subprocess.CompletedProcess[str]) -> str:
    return (
        f"{what}: exit code {proc.returncode}\n"
        f"--- stdout ---\n{tail_text(proc.stdout)}\n"
        f"--- stderr ---\n{tail_text(proc.stderr)}"
    )


def read_tail(path: Path, limit: int = 40) -> str:
    try:
        text = path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return ""
    return tail_text(text, limit)


class Harness:
    def __init__(self, args: argparse.Namespace) -> None:
        self.args = args
        temp_base = Path("/tmp/opencode") if Path("/tmp/opencode").is_dir() else None
        self.work_dir = Path(
            tempfile.mkdtemp(prefix="nife-win-test-",
                             dir=str(temp_base) if temp_base else None)
        )
        self.wine = shutil.which("wine")
        self.wineboot = shutil.which("wineboot")
        self.wineserver = shutil.which("wineserver")
        self.winepath = shutil.which("winepath")
        self.winpath_cache: dict[str, str] = {}
        self.owned_prefixes: list[Path] = []
        self.child_processes: list[subprocess.Popen[bytes]] = []

        for name, value in (
            ("wine", self.wine),
            ("wineboot", self.wineboot),
            ("wineserver", self.wineserver),
            ("winepath", self.winepath),
        ):
            if not value:
                raise Failure(f"required Wine tool not found in PATH: {name}")

        env_prefix = os.environ.get("WINEPREFIX", "").strip()
        if env_prefix:
            self.prefix = Path(env_prefix).expanduser().resolve()
            self.owned_prefix = False
        else:
            self.prefix = self.work_dir / "wineprefix"
            self.owned_prefix = True
            self.owned_prefixes.append(self.prefix)
        self.cli_env = self.make_env(self.prefix)

    def make_env(self, prefix: Path) -> dict[str, str]:
        env = os.environ.copy()
        for key in ("DISPLAY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
            env.pop(key, None)
        env["WINEPREFIX"] = str(prefix)
        env["WINEDEBUG"] = "-all"
        env["WINEDLLOVERRIDES"] = "mscoree,mshtml="
        return env

    def prepare(self) -> None:
        print(f"Work directory: {self.work_dir}", flush=True)
        print(f"Wine prefix: {self.prefix} "
              f"({'temporary' if self.owned_prefix else 'existing from WINEPREFIX'})",
              flush=True)
        if self.owned_prefix:
            log = self.work_dir / "wineboot.log"
            with log.open("wb") as handle:
                try:
                    subprocess.run(
                        [self.wineboot, "-u"],
                        env=self.cli_env,
                        stdout=handle,
                        stderr=subprocess.STDOUT,
                        stdin=subprocess.DEVNULL,
                        timeout=180,
                    )
                except (OSError, subprocess.TimeoutExpired) as exc:
                    raise Failure(f"wineboot failed: {exc}") from exc
            time.sleep(0.4)

    def cleanup(self) -> None:
        for proc in self.child_processes:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    try:
                        proc.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        pass
        killed: set[str] = set()
        for prefix in self.owned_prefixes:
            key = str(prefix)
            if key in killed:
                continue
            killed.add(key)
            if self.wineserver and prefix.exists():
                env = os.environ.copy()
                env["WINEPREFIX"] = key
                try:
                    subprocess.run(
                        [self.wineserver, "-k"],
                        env=env,
                        stdout=subprocess.DEVNULL,
                        stderr=subprocess.DEVNULL,
                        timeout=15,
                    )
                except (OSError, subprocess.TimeoutExpired):
                    pass
        for _ in range(5):
            shutil.rmtree(self.work_dir, ignore_errors=True)
            if not self.work_dir.exists():
                break
            time.sleep(0.25)

    def run(
        self,
        cmd: list[str],
        *,
        env: dict[str, str] | None = None,
        cwd: Path | None = None,
        timeout: int = 180,
    ) -> subprocess.CompletedProcess[str]:
        try:
            return subprocess.run(
                cmd,
                env=env,
                cwd=str(cwd) if cwd is not None else None,
                capture_output=True,
                text=True,
                errors="replace",
                timeout=timeout,
            )
        except subprocess.TimeoutExpired as exc:
            raise Failure(f"command timed out after {timeout}s: {' '.join(cmd)}") from exc

    def win_path(self, linux_path: Path, env: dict[str, str] | None = None) -> str:
        key = str(linux_path)
        if env is None and key in self.winpath_cache:
            return self.winpath_cache[key]
        use_env = env or self.cli_env
        proc = self.run([self.winepath, "-w", key], env=use_env, timeout=60)
        if proc.returncode != 0:
            raise Failure(describe_failure(f"winepath -w {key}", proc))
        lines = [line.strip() for line in proc.stdout.replace("\r", "").splitlines()
                 if line.strip()]
        converted = next(
            (line for line in reversed(lines) if len(line) >= 3 and line[1] == ":"
             and line[2] == "\\"),
            None,
        )
        if converted is None:
            raise Failure(f"winepath returned no Windows path for {key}: {proc.stdout!r}")
        if env is None:
            self.winpath_cache[key] = converted
        return converted

    def cli(self, installer: Path, *args: str, timeout: int = 180) -> subprocess.CompletedProcess[str]:
        if self.args.verbose:
            print(f"    + wine {installer.name} {' '.join(args)}", flush=True)
        return self.run([self.wine, str(installer), *args], env=self.cli_env, timeout=timeout)

    def cli_ok(self, installer: Path, *args: str, timeout: int = 180) -> subprocess.CompletedProcess[str]:
        proc = self.cli(installer, *args, timeout=timeout)
        if proc.returncode != 0:
            raise Failure(describe_failure(
                f"installer {' '.join(args)}", proc))
        return proc

    def expect_cli_error(
        self,
        installer: Path,
        args: tuple[str, ...],
        expected: str | None = None,
    ) -> None:
        proc = self.cli(installer, *args)
        if proc.returncode == 0:
            raise Failure(
                f"expected failure for installer {' '.join(args)}, got success\n"
                f"--- stdout ---\n{tail_text(proc.stdout)}"
            )
        combined = (proc.stderr or "") + "\n" + (proc.stdout or "")
        if "error:" not in combined.lower():
            raise Failure(
                f"expected an error message for installer {' '.join(args)}\n"
                f"--- stderr ---\n{tail_text(proc.stderr)}"
            )
        if expected and expected.casefold() not in combined.casefold():
            raise Failure(
                f"expected {expected!r} in error for installer {' '.join(args)}\n"
                f"--- stderr ---\n{tail_text(proc.stderr)}"
            )


# ---------------------------------------------------------------------------
# Payload verification helpers
# ---------------------------------------------------------------------------

def read_default(root: Path) -> str:
    path = root / ".default"
    if not path.is_file():
        return ""
    return path.read_text(encoding="utf-8", errors="replace").strip()


def marker_set(root: Path, version: str) -> list[str]:
    marker_dir = root / version / ".installed"
    if not marker_dir.is_dir():
        return []
    return sorted(p.name for p in marker_dir.iterdir() if p.is_file())


def check_regular_file(path: Path, minimum: int = 1) -> None:
    check(path.is_file(), f"missing installed file: {path}")
    size = path.stat().st_size
    check(size >= minimum, f"installed file is too small ({size} bytes): {path}")


def check_mz(path: Path, what: str) -> None:
    check_regular_file(path, 1024)
    check(path.read_bytes()[:2] == b"MZ", f"{what} is not a PE executable: {path}")


def git_show(rel_path: str, ref: str = PREVIOUS_REF) -> bytes | None:
    if shutil.which("git") is None:
        return None
    proc = subprocess.run(
        ["git", "-C", str(REPO), "show", f"{ref}:{rel_path}"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=60,
    )
    if proc.returncode != 0:
        return None
    return proc.stdout


def verify_selection(root: Path, names: list[str], extras: tuple[str, ...] = (),
                     version: str = LATEST_VERSION) -> list[str]:
    if version == LATEST_VERSION:
        libraries = LIBRARIES
        source_ref = None
    elif version == "0.8.4":
        libraries = LIBRARIES_084
        source_ref = REF_084
    elif version == "0.8.3":
        libraries = LIBRARIES_083
        source_ref = REF_083
    elif version == "0.8.1":
        libraries = LIBRARIES_081
        source_ref = REF_081
    elif version == "0.8.0":
        libraries = LIBRARIES_080
        source_ref = REF_080
    elif version == "0.7.0":
        libraries = LIBRARIES_070
        source_ref = REF_070
    elif version == "0.6.2":
        libraries = LIBRARIES_062
        source_ref = REF_062
    elif version == "0.6.1":
        libraries = LIBRARIES_061
        source_ref = REF_061
    else:
        libraries = LIBRARIES_06
        source_ref = REF_06
    selected = ["compiler", *(cid for name, cid in libraries.items() if name in names), *extras]
    markers = marker_set(root, version)
    check(markers == sorted(selected), f"expected {selected}, got markers {markers}")
    lib_dir = root / version / "share" / "nife" / "lib"
    installed = sorted(p.stem for p in lib_dir.glob("*.nife"))
    check(installed == sorted(names), f"expected libraries {names}, got {installed}")
    for path in lib_dir.glob("*.nife"):
        expected = ((REPO / "lib" / path.name).read_bytes() if source_ref is None
                    else git_show(f"lib/{path.name}", source_ref))
        if expected is not None:
            check(path.read_bytes() == expected,
                  f"library differs from {version}: {path}")
    return selected


def verify_compiler_native_payload(version_dir: Path, latest: bool, version: str) -> None:
    tool = version_dir / "bin" / "nifeweb-pack.exe"
    helper = version_dir / "share" / "nife" / "native" / "windows-x64" / "nifeweb.dll"
    if latest or version in ("0.8.4", "0.8.3"):
        label = "latest" if latest else version
        check_mz(tool, f"{label} nifeweb-pack.exe")
        check_mz(helper, f"{label} nifeweb.dll")
        check(tool.stat().st_size > 10_000,
              f"{label} nifeweb-pack.exe unexpectedly small: {tool.stat().st_size}")
        check(helper.stat().st_size > 1_024,
              f"{label} nifeweb.dll unexpectedly small: {helper.stat().st_size}")
        neatui = helper.parent / "neatui.dll"
        check_mz(neatui, f"{label} neatui.dll")
        check(neatui.stat().st_size > 1_024,
              f"{label} neatui.dll unexpectedly small: {neatui.stat().st_size}")
        if latest or version == "0.8.4":
            check_mz(helper.parent / "WebView2Loader.dll", f"{label} WebView2 loader")
            check((helper.parent / "WebView2-LICENSE.txt").is_file(),
                  f"missing {label} WebView2 license")
    else:
        check(not tool.exists(), f"{version} unexpectedly includes nifeweb-pack.exe")
        check(not helper.exists(), f"{version} unexpectedly includes nifeweb.dll")
        check(not (version_dir / "share" / "nife" / "native").exists(),
              f"{version} unexpectedly includes native helpers")


def verify_full(root: Path, version: str = "0.5.0") -> None:
    version_dir = root / version
    latest = version == LATEST_VERSION
    if latest:
        verify_selection(root, list(LIBRARIES), ("examples", "engine", "docs"))
        source_ref = None
    elif version == "0.8.4":
        verify_selection(root, list(LIBRARIES_084), ("examples", "engine", "docs"),
                         version)
        source_ref = REF_084
    elif version == "0.8.3":
        verify_selection(root, list(LIBRARIES_083), ("examples", "engine", "docs"),
                         version)
        source_ref = REF_083
    elif version == "0.8.1":
        verify_selection(root, list(LIBRARIES_081), ("examples", "engine", "docs"),
                         version)
        source_ref = REF_081
    elif version == "0.8.0":
        verify_selection(root, list(LIBRARIES_080), ("examples", "engine", "docs"),
                         version)
        source_ref = REF_080
    elif version == "0.7.0":
        verify_selection(root, list(LIBRARIES_070), ("examples", "engine", "docs"),
                         version)
        source_ref = REF_070
    elif version == "0.6.2":
        verify_selection(root, list(LIBRARIES_062), ("examples", "engine", "docs"),
                         version)
        source_ref = REF_062
    elif version == "0.6.1":
        verify_selection(root, list(LIBRARIES_061), ("examples", "engine", "docs"),
                         version)
        source_ref = REF_061
    elif version == "0.6.0":
        verify_selection(root, list(LIBRARIES_06), ("examples", "engine", "docs"),
                         version)
        source_ref = REF_06
    else:
        markers = marker_set(root, version)
        check(markers == sorted(EXPECTED_05_COMPONENTS), f"{version} markers mismatch: {markers}")
        source_ref = REF_05

    compiler = version_dir / "bin" / "nifec.exe"
    check_mz(compiler, f"{version} compiler")
    check(compiler.stat().st_size > 1_000_000,
          f"{version} compiler unexpectedly small: {compiler.stat().st_size}")
    verify_compiler_native_payload(version_dir, latest, version)

    if latest:
        examples = sorted(p.name for p in (REPO / "examples").glob("*.nife"))
    elif version == "0.8.4":
        examples = EXPECTED_084_EXAMPLES
    elif version == "0.8.3":
        examples = EXPECTED_083_EXAMPLES
    elif version == "0.8.1":
        examples = EXPECTED_081_EXAMPLES
    elif version == "0.8.0":
        examples = EXPECTED_080_EXAMPLES
    elif version == "0.7.0":
        examples = EXPECTED_070_EXAMPLES
    elif version == "0.6.2":
        examples = EXPECTED_062_EXAMPLES
    elif version == "0.6.1":
        examples = EXPECTED_061_EXAMPLES
    elif version == "0.6.0":
        examples = EXPECTED_06_EXAMPLES
    else:
        examples = EXPECTED_05_EXAMPLES
    payload = {"examples": examples, "shaders": ["vulkan.frag", "vulkan.vert"]}
    if not latest and version not in ("0.8.4", "0.8.3", "0.8.1", "0.8.0", "0.7.0", "0.6.2", "0.6.1", "0.6.0"):
        payload["lib"] = EXPECTED_04_LIBS
    for folder, names in payload.items():
        directory = version_dir / "share" / "nife" / folder
        if folder != "shaders":
            installed = sorted(p.name for p in directory.glob("*.nife"))
            check(installed == names, f"{version} {folder} mismatch: {installed} != {names}")
        for name in names:
            path = directory / name
            check_regular_file(path)
            rel = f"{folder}/{name}"
            expected = (REPO / rel).read_bytes() if latest else git_show(rel, source_ref)
            if expected is not None:
                check(path.read_bytes() == expected, f"{version} payload mismatch: {rel}")
    check_regular_file(version_dir / "share" / "nife" / "shaders" / "README.md")

    engine_dir = version_dir / "engine"
    for name in (
        "NifeEngine.exe",
        "NifeEngine.dll",
        "NifeEngine.deps.json",
        "NifeEngine.runtimeconfig.json",
        "gameplay.dll",
        "README.md",
    ):
        check_regular_file(engine_dir / name)
    check_mz(engine_dir / "NifeEngine.exe", "NifeEngine.exe")
    check_mz(engine_dir / "NifeEngine.dll", "NifeEngine.dll")
    check_mz(engine_dir / "gameplay.dll", "gameplay.dll")
    check("NifeEngine" in (engine_dir / "NifeEngine.deps.json").read_text(
        encoding="utf-8", errors="replace"), "NifeEngine.deps.json is unexpected")
    runtimeconfig = (engine_dir / "NifeEngine.runtimeconfig.json").read_text(
        encoding="utf-8", errors="replace")
    check("Microsoft.NETCore.App" in runtimeconfig and "net10.0" in runtimeconfig,
          "NifeEngine.runtimeconfig.json is unexpected")

    docs = version_dir / "share" / "doc" / "nife"
    for rel in (
        "README.md",
        "lib/README.md",
        "examples/README.md",
        "src/README.md",
        "tests/README.md",
        "engine/README.md",
        "plans/README.md",
        "plans/v0.2-core-compiler.md",
        "plans/v0.3-applications.md",
        "plans/v0.4-vulkan.md",
        "plans/v0.5-engine.md",
        "plans/v0.6-distribution.md",
    ):
        check_regular_file(docs / rel, 20)
    check("# Nife" in (docs / "README.md").read_text(encoding="utf-8", errors="replace"),
          f"{version} docs README.md does not look like the Nife README")


def verify_040_libraries(version_dir: Path) -> None:
    lib_dir = version_dir / "share" / "nife" / "lib"
    installed = sorted(p.name for p in lib_dir.glob("*.nife"))
    check(installed == EXPECTED_04_LIBS,
          f"0.4.0 libraries mismatch: {installed}")
    used_git = False
    for name in EXPECTED_04_LIBS:
        installed_path = lib_dir / name
        check_regular_file(installed_path, 100)
        expected = git_show(f"lib/{name}")
        if expected is not None:
            used_git = True
            check(installed_path.read_bytes() == expected,
                  f"0.4.0 library differs from {PREVIOUS_REF}: {name}")
    return used_git


def verify_status(root_win: str, status_out: str, expected_default: str,
                  expected_installed: dict[str, list[str]]) -> None:
    lines = [line.strip() for line in status_out.replace("\r", "").splitlines()]
    check(any(line.casefold() == f"root: {root_win}".casefold() for line in lines),
          f"status Root line missing/wrong; expected Root: {root_win}\n{status_out}")
    default_line = f"Default: {expected_default}" if expected_default else "Default: none"
    check(default_line in lines, f"status missing {default_line!r}\n{status_out}")
    for version, comps in expected_installed.items():
        if comps:
            expected_line = f"{version}: installed " + ", ".join(comps)
        else:
            expected_line = f"{version}: not installed"
        check(expected_line in lines,
              f"status missing {expected_line!r}\n{status_out}")


def verify_path_registry(harness: Harness, root_win: str) -> None:
    proc = harness.run(
        [harness.wine, "reg", "query", r"HKCU\Environment", "/v", "Path"],
        env=harness.cli_env,
        timeout=60,
    )
    if proc.returncode != 0:
        raise Failure(describe_failure("reg query HKCU\\Environment Path", proc))
    needle = (root_win.rstrip("\\") + "\\bin").casefold()
    output = proc.stdout.casefold()
    count = output.count(needle)
    check(count == 1,
          f"expected HKCU\\Environment Path to contain {root_win}\\bin once, "
          f"found {count}\n{proc.stdout}")
    ok(f"PATH registry includes {root_win}\\bin exactly once")


def verify_path_absent(harness: Harness, root_win: str) -> None:
    proc = harness.run(
        [harness.wine, "reg", "query", r"HKCU\Environment", "/v", "Path"],
        env=harness.cli_env,
        timeout=60,
    )
    if proc.returncode not in (0, 1):
        raise Failure(describe_failure("reg query HKCU\\Environment Path", proc))
    needle = (root_win.rstrip("\\") + "\\bin").casefold()
    if proc.returncode == 0:
        check(needle not in proc.stdout.casefold(),
              f"expected HKCU\\Environment Path to drop {root_win}\\bin after the last uninstall\n"
              f"{proc.stdout}")
    ok("PATH registry entry removed when the last release is uninstalled")


def verify_nifec_version(harness: Harness, exe: Path, version: str) -> None:
    proc = harness.run([harness.wine, str(exe), "--version"],
                       env=harness.cli_env, timeout=120)
    if proc.returncode != 0:
        raise Failure(describe_failure(f"{exe.name} --version", proc))
    check(f"nifec {version}" in proc.stdout.replace("\r", ""),
          f"expected 'nifec {version}' from {exe}, got: {proc.stdout!r}")


def verify_nifec_help(harness: Harness, exe: Path) -> None:
    proc = harness.run([harness.wine, str(exe), "--help"],
                       env=harness.cli_env, timeout=120)
    if proc.returncode != 0:
        raise Failure(describe_failure(f"{exe.name} --help", proc))
    combined = (proc.stdout or "") + (proc.stderr or "")
    check("usage: nifec" in combined.replace("\r", ""),
          f"expected usage text from {exe}, got stdout={proc.stdout!r}")


# ---------------------------------------------------------------------------
# CLI lifecycle tests
# ---------------------------------------------------------------------------

def verify_catalog_builder() -> None:
    import importlib.util

    script = REPO / "packaging" / "windows" / "build_installer.py"
    spec = importlib.util.spec_from_file_location("nife_build_installer", script)
    if spec is None or spec.loader is None:
        raise Failure(f"could not load {script}")
    builder = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(builder)

    def write_tree(root: Path, entries: list[dict],
                   overrides: dict[str, str] | None = None) -> None:
        lib = root / "lib"
        lib.mkdir(parents=True, exist_ok=True)
        (lib / "catalog.json").write_text(json.dumps(entries), encoding="utf-8")
        for entry in entries:
            source = f'namespace {entry["name"]};\n' + "".join(
                f'using {dep};\n' for dep in entry.get("requires", []))
            (lib / f'{entry["name"]}.nife').write_text(source, encoding="utf-8")
        for name, source in (overrides or {}).items():
            (lib / name).write_text(source, encoding="utf-8")

    base = Path("/tmp/opencode") if Path("/tmp/opencode").is_dir() else None
    with tempfile.TemporaryDirectory(prefix="nife-builder-",
                                     dir=str(base) if base else None) as temp:
        root = Path(temp)
        nine = [{"name": f"M{group}_{module}", "group": f"Group {group}",
                 "description": "module", "requires": []}
                for group in range(9)
                for module in range(6 if group == 0 else 5)]
        write_tree(root / "nine", nine)
        components = builder.library_components(root / "nine")
        check(len(components) == 46, f"expected 46 modules, got {len(components)}")
        check(len({c["group"] for c in components}) == 9,
              "expected nine library groups")
        check(max(sum(1 for c in components if c["group"] == g["group"])
                  for g in components) == 6, "expected a six-module group")

        wide = [{"name": f"W{group}_{module}", "group": f"Wide {group}",
                 "description": "module", "requires": []}
                for group in range(10)
                for module in range(7 if group == 0 else 1)]
        write_tree(root / "wide", wide)
        components = builder.library_components(root / "wide")
        check(len(components) == 16, f"expected 16 modules, got {len(components)}")
        check(len({c["group"] for c in components}) == 10,
              "expected ten library groups")
        check(sum(1 for c in components if c["group"] == "Wide 0") == 7,
              "expected a seven-module group")

        invalid = (
            ("duplicate", [
                {"name": "A", "group": "G", "description": "d", "requires": []},
                {"name": "A", "group": "G", "description": "d", "requires": []}], None),
            ("unknown dependency", [
                {"name": "A", "group": "G", "description": "d", "requires": ["B"]}], None),
            ("cycle", [
                {"name": "A", "group": "G", "description": "d", "requires": ["B"]},
                {"name": "B", "group": "G", "description": "d", "requires": ["A"]}], None),
            ("namespace", [
                {"name": "A", "group": "G", "description": "d", "requires": []}],
             {"A.nife": "namespace B;\n"}),
        )
        for index, (label, entries, overrides) in enumerate(invalid):
            tree = root / f"invalid-{index}"
            write_tree(tree, entries, overrides)
            try:
                builder.library_components(tree)
            except builder.BuildError:
                continue
            raise Failure(f"expected invalid catalog rejection: {label}")


def verify_catalog(listing: str) -> None:
    lines = [line.strip() for line in listing.splitlines() if line.strip()]
    headers = [f"{LATEST_VERSION} (Latest)", "0.8.4", "0.8.3", "0.8.1", "0.8.0", "0.7.0",
               "0.6.2", "0.6.1", "0.6.0", "0.5.0", "0.4.0"]
    check(all(header in lines for header in headers), f"missing release in --list:\n{listing}")
    positions = [lines.index(header) for header in headers]
    rows = [lines[positions[i] + 1:positions[i + 1]] for i in range(len(headers) - 1)]
    rows.append(lines[positions[-1] + 1:])
    expected_components = [LATEST_COMPONENTS, EXPECTED_084_COMPONENTS,
                           EXPECTED_083_COMPONENTS, EXPECTED_081_COMPONENTS,
                           EXPECTED_080_COMPONENTS, EXPECTED_070_COMPONENTS,
                           EXPECTED_062_COMPONENTS, EXPECTED_061_COMPONENTS,
                           EXPECTED_06_COMPONENTS, EXPECTED_05_COMPONENTS,
                           EXPECTED_04_COMPONENTS]
    for version_rows, expected in zip(rows, expected_components):
        check([row.split()[0] for row in version_rows] == expected,
              f"wrong components: {version_rows}")
    check(sorted(LIBRARIES) == sorted(p.stem for p in (REPO / "lib").glob("*.nife")),
          "catalog does not match library sources")
    for catalog, version_rows, libraries in (
        (CATALOG, rows[0], LIBRARIES),
        (CATALOG_084, rows[1], LIBRARIES_084),
        (CATALOG_083, rows[2], LIBRARIES_083),
        (CATALOG_081, rows[3], LIBRARIES_081),
        (CATALOG_080, rows[4], LIBRARIES_080),
        (CATALOG_070, rows[5], LIBRARIES_070),
        (CATALOG_062, rows[6], LIBRARIES_062),
        (CATALOG_061, rows[7], LIBRARIES_061),
        (CATALOG_06, rows[8], LIBRARIES_06),
    ):
        check(len(version_rows) == len(catalog) + 4,
              f"unexpected component count: {len(version_rows)}")
        for entry, line in zip(catalog, version_rows[1:]):
            name = entry["name"]
            expected = f"{libraries[name]} - {name}: {entry['description']}"
            if entry["requires"]:
                expected += "; requires " + ", ".join(libraries[dep] for dep in entry["requires"])
            check(line.rpartition(" (")[0] == expected, f"expected {expected!r}, got {line!r}")


def verify_compiler_libraries(harness: Harness, exe: Path, names: list[str]) -> None:
    work = harness.work_dir / "installed sample"
    work.mkdir(exist_ok=True)
    proc = harness.run([harness.wine, str(exe), "--list-libs"], env=harness.cli_env, cwd=work)
    if proc.returncode:
        raise Failure(describe_failure(f"{exe} --list-libs", proc))
    check(proc.stdout.splitlines() == sorted(names), f"{exe} --list-libs: {proc.stdout!r}")
    (work / "sample.nife").write_text(
        'using std;\nusing Base64;\nusing Json;\n'
        'public i32 Main() {\n'
        '    buffer raw = Str.ToBuffer("abc");\n'
        '    buffer text = Base64.Encode(in raw);\n'
        '    if (!Json.IsValid("[1]") || Json.IsValid("[1,]")) { return 1; }\n'
        '    return Console.WriteBytes(in text, Buffer.Length(in text)) ? 0 : 2;\n'
        '}\n', encoding="utf-8")
    (work / "sample.exe").unlink(missing_ok=True)
    proc = harness.run([harness.wine, str(exe), "--target", "windows-x64",
                        "-o", "sample.exe", "sample.nife"], env=harness.cli_env, cwd=work)
    if proc.returncode:
        raise Failure(describe_failure(f"{exe} compile with installed libraries", proc))
    check_mz(work / "sample.exe", "installed library sample")
    proc = harness.run([harness.wine, "sample.exe"], env=harness.cli_env, cwd=work)
    if proc.returncode or proc.stdout != "YWJj":
        raise Failure(describe_failure("installed library sample (expected YWJj)", proc))


def run_catalog_tests(harness: Harness, installer: Path, root: Path, root_win: str) -> None:
    version_dir = root / LATEST_VERSION
    compiler = version_dir / "bin" / "nifec.exe"
    default_copy = root / "bin" / "nifec.exe"

    def status(components: list[str], default: str,
               installed_06: list[str] | None = None,
               installed_061: list[str] | None = None,
               installed_062: list[str] | None = None,
               installed_070: list[str] | None = None,
               installed_080: list[str] | None = None,
               installed_081: list[str] | None = None,
               installed_083: list[str] | None = None,
               installed_084: list[str] | None = None) -> None:
        proc = harness.cli_ok(installer, "--status", root_win)
        verify_status(root_win, proc.stdout, default, {
            LATEST_VERSION: components,
            "0.8.4": installed_084 or [],
            "0.8.3": installed_083 or [],
            "0.8.1": installed_081 or [],
            "0.8.0": installed_080 or [],
            "0.7.0": installed_070 or [],
            "0.6.2": installed_062 or [],
            "0.6.1": installed_061 or [],
            "0.6.0": installed_06 or [],
            "0.5.0": EXPECTED_05_COMPONENTS,
            "0.4.0": ["compiler", "libraries"],
        })

    proc = harness.cli_ok(installer, "--install", root_win, LATEST_VERSION, "all")
    check(f"Installed Nife {LATEST_VERSION}" in proc.stdout, proc.stdout)
    verify_full(root, LATEST_VERSION)
    status(LATEST_COMPONENTS, "0.5.0")
    verify_nifec_version(harness, compiler, LATEST_VERSION)
    harness.cli_ok(installer, "--default", root_win, LATEST_VERSION)
    check(read_default(root) == LATEST_VERSION and default_copy.read_bytes() == compiler.read_bytes(),
          "latest default compiler copy mismatch")
    verify_compiler_libraries(harness, compiler, list(LIBRARIES))
    for requested, required in (
        (["Window", "Vector"], ["Graphics", "Math"]),
        (["Image", "Quaternion"], ["Graphics", "Math"]),
        (["Ppm", "Base64", "Json"], ["Graphics", "Utf8"]),
    ):
        ids = ",".join(["compiler", *(LIBRARIES[name] for name in requested)])
        proc = harness.cli_ok(installer, "--install", root_win, LATEST_VERSION, ids)
        check(f"Modified Nife {LATEST_VERSION}" in proc.stdout, proc.stdout)
        names = requested + required
        status(verify_selection(root, names), LATEST_VERSION)
        verify_compiler_native_payload(version_dir, True, LATEST_VERSION)
    check(not (version_dir / "engine").exists(), "partial modification left engine files")
    for name in ("Base64", "Utf8"):
        (version_dir / "share" / "nife" / "lib" / f"{name}.nife").unlink()
    default_copy.unlink()
    harness.cli_ok(installer, "--repair", root_win, LATEST_VERSION)
    status(verify_selection(root, names), LATEST_VERSION)
    check(default_copy.read_bytes() == compiler.read_bytes(), "repair missed default copy")
    for exe in (compiler, default_copy):
        verify_compiler_libraries(harness, exe, names)
    harness.cli_ok(installer, "--install", root_win, LATEST_VERSION, "compiler,libraries")
    status(verify_selection(root, list(LIBRARIES)), LATEST_VERSION)
    harness.cli_ok(installer, "--install", root_win, LATEST_VERSION, "compiler")
    status(verify_selection(root, []), LATEST_VERSION)
    verify_compiler_native_payload(version_dir, True, LATEST_VERSION)
    harness.cli_ok(installer, "--uninstall", root_win, LATEST_VERSION)
    check(not version_dir.exists() and not default_copy.exists() and not read_default(root),
          "latest uninstall left version or default behind")
    status([], "")
    verify_full(root)
    verify_040_libraries(root / PREVIOUS_VERSION)
    harness.cli_ok(installer, "--default", root_win, "0.5.0")

    # Legacy 0.8.4 also keeps individual library components and its WebView2/WebFrame helpers.
    harness.cli_ok(installer, "--install", root_win, "0.8.4", "all")
    verify_full(root, "0.8.4")
    verify_nifec_version(harness, root / "0.8.4" / "bin" / "nifec.exe", "0.8.4")
    check(read_default(root) == "0.5.0",
          f"installing 0.8.4 changed default to {read_default(root)!r}")
    status([], "0.5.0", installed_084=EXPECTED_084_COMPONENTS)
    harness.cli_ok(installer, "--uninstall", root_win, "0.8.4")
    check(not (root / "0.8.4").exists(),
          "0.8.4 uninstall left its version directory behind")
    status([], "0.5.0")

    # Legacy 0.8.3 also keeps individual library components and its WebFrame/Neat helpers.
    harness.cli_ok(installer, "--install", root_win, "0.8.3", "all")
    verify_full(root, "0.8.3")
    verify_nifec_version(harness, root / "0.8.3" / "bin" / "nifec.exe", "0.8.3")
    check(read_default(root) == "0.5.0",
          f"installing 0.8.3 changed default to {read_default(root)!r}")
    status([], "0.5.0", installed_083=EXPECTED_083_COMPONENTS)
    harness.cli_ok(installer, "--uninstall", root_win, "0.8.3")
    check(not (root / "0.8.3").exists(),
          "0.8.3 uninstall left its version directory behind")
    status([], "0.5.0")

    # Legacy 0.8.1 also keeps individual library components.
    harness.cli_ok(installer, "--install", root_win, "0.8.1", "all")
    verify_full(root, "0.8.1")
    verify_nifec_version(harness, root / "0.8.1" / "bin" / "nifec.exe", "0.8.1")
    check(read_default(root) == "0.5.0",
          f"installing 0.8.1 changed default to {read_default(root)!r}")
    status([], "0.5.0", installed_081=EXPECTED_081_COMPONENTS)
    harness.cli_ok(installer, "--uninstall", root_win, "0.8.1")
    check(not (root / "0.8.1").exists(),
          "0.8.1 uninstall left its version directory behind")
    status([], "0.5.0")

    # Legacy 0.8.0 also keeps individual library components.
    harness.cli_ok(installer, "--install", root_win, "0.8.0", "all")
    verify_full(root, "0.8.0")
    verify_nifec_version(harness, root / "0.8.0" / "bin" / "nifec.exe", "0.8.0")
    check(read_default(root) == "0.5.0",
          f"installing 0.8.0 changed default to {read_default(root)!r}")
    status([], "0.5.0", installed_080=EXPECTED_080_COMPONENTS)
    harness.cli_ok(installer, "--uninstall", root_win, "0.8.0")
    check(not (root / "0.8.0").exists(),
          "0.8.0 uninstall left its version directory behind")
    status([], "0.5.0")

    # Legacy 0.7.0 also keeps individual library components.
    harness.cli_ok(installer, "--install", root_win, "0.7.0", "all")
    verify_full(root, "0.7.0")
    verify_nifec_version(harness, root / "0.7.0" / "bin" / "nifec.exe", "0.7.0")
    check(read_default(root) == "0.5.0",
          f"installing 0.7.0 changed default to {read_default(root)!r}")
    status([], "0.5.0", installed_070=EXPECTED_070_COMPONENTS)
    harness.cli_ok(installer, "--uninstall", root_win, "0.7.0")
    check(not (root / "0.7.0").exists(),
          "0.7.0 uninstall left its version directory behind")
    status([], "0.5.0")

    # Legacy 0.6.2 also keeps individual library components.
    harness.cli_ok(installer, "--install", root_win, "0.6.2", "all")
    verify_full(root, "0.6.2")
    verify_nifec_version(harness, root / "0.6.2" / "bin" / "nifec.exe", "0.6.2")
    check(read_default(root) == "0.5.0",
          f"installing 0.6.2 changed default to {read_default(root)!r}")
    status([], "0.5.0", installed_062=EXPECTED_062_COMPONENTS)
    harness.cli_ok(installer, "--uninstall", root_win, "0.6.2")
    check(not (root / "0.6.2").exists(),
          "0.6.2 uninstall left its version directory behind")
    status([], "0.5.0")

    # Legacy 0.6.1 also keeps individual library components.
    harness.cli_ok(installer, "--install", root_win, "0.6.1", "all")
    verify_full(root, "0.6.1")
    verify_nifec_version(harness, root / "0.6.1" / "bin" / "nifec.exe", "0.6.1")
    check(read_default(root) == "0.5.0",
          f"installing 0.6.1 changed default to {read_default(root)!r}")
    status([], "0.5.0", installed_061=EXPECTED_061_COMPONENTS)
    harness.cli_ok(installer, "--uninstall", root_win, "0.6.1")
    check(not (root / "0.6.1").exists(),
          "0.6.1 uninstall left its version directory behind")
    status([], "0.5.0")

    # Legacy 0.6.0 also keeps individual library components.
    harness.cli_ok(installer, "--install", root_win, "0.6.0", "all")
    verify_full(root, "0.6.0")
    verify_nifec_version(harness, root / "0.6.0" / "bin" / "nifec.exe", "0.6.0")
    check(read_default(root) == "0.5.0",
          f"installing 0.6.0 changed default to {read_default(root)!r}")
    status([], "0.5.0", EXPECTED_06_COMPONENTS)
    ids_06 = ",".join(["compiler", LIBRARIES_06["Ppm"], LIBRARIES_06["Json"]])
    proc = harness.cli_ok(installer, "--install", root_win, "0.6.0", ids_06)
    check("Modified Nife 0.6.0" in proc.stdout, proc.stdout)
    names_06 = ["Ppm", "Json", "Graphics", "Utf8"]
    verify_selection(root, names_06, version="0.6.0")
    status([], "0.5.0", ["compiler", *(LIBRARIES_06[name] for name in ["Utf8", "Json", "Ppm", "Graphics"])])
    harness.cli_ok(installer, "--uninstall", root_win, "0.6.0")
    check(not (root / "0.6.0").exists(),
          "0.6.0 uninstall left its version directory behind")
    status([], "0.5.0")
    harness.cli_ok(installer, "--default", root_win, "0.5.0")
    ok("catalog selection, dependencies, installed compilers, repair, alias, legacy 0.8.4/0.8.3/0.8.1/0.8.0/0.7.0/0.6.2/0.6.1/0.6.0 and removal")


def run_cli_tests(harness: Harness, installer: Path) -> None:
    print("== CLI: catalog, install, default, modify, repair, uninstall, errors ==",
          flush=True)
    work = harness.work_dir
    root = work / "root"
    root.mkdir()
    root_win = harness.win_path(root)

    # --help
    proc = harness.cli_ok(installer, "--help")
    help_out = proc.stdout.replace("\r", "")
    check("Usage:" in help_out and "--install" in help_out and "--default" in help_out,
          f"unexpected --help output:\n{help_out}")
    ok("--help prints usage")

    # --list
    proc = harness.cli_ok(installer, "--list")
    verify_catalog(proc.stdout)
    ok("--list matches catalog and all legacy releases")

    # Empty status.
    proc = harness.cli_ok(installer, "--status", root_win)
    verify_status(root_win, proc.stdout, "", {
        LATEST_VERSION: [], "0.8.4": [], "0.8.3": [], "0.8.1": [], "0.8.0": [], "0.7.0": [],
        "0.6.2": [], "0.6.1": [], "0.6.0": [], "0.5.0": [], "0.4.0": [],
    })
    ok("--status reports an empty root")

    # Install all 0.5.0 components.
    proc = harness.cli_ok(
        installer, "--install", root_win, "0.5.0",
        "compiler,libraries,examples,engine,docs",
    )
    check("Installed Nife 0.5.0" in proc.stdout.replace("\r", ""),
          f"unexpected --install output: {proc.stdout!r}")
    verify_full(root)
    ok("0.5.0 installed; legacy payload files and markers verified")

    # Compiler and default copy.
    verify_nifec_version(harness, root / "0.5.0" / "bin" / "nifec.exe", "0.5.0")
    check(read_default(root) == "0.5.0",
          f"expected auto default 0.5.0, got {read_default(root)!r}")
    default_copy = root / "bin" / "nifec.exe"
    check_regular_file(default_copy, 1_000_000)
    check(default_copy.read_bytes() == (root / "0.5.0" / "bin" / "nifec.exe").read_bytes(),
          "auto-default nifec.exe copy does not match installed 0.5.0 compiler")
    verify_nifec_version(harness, default_copy, "0.5.0")
    ok("installed nifec.exe --version prints 'nifec 0.5.0'; first compiler install auto-defaults")
    verify_path_registry(harness, root_win)

    # Compile and run a sample with the installed compiler under Wine.
    sample_dir = work / "sample"
    sample_dir.mkdir()
    (sample_dir / "hello.nife").write_text(
        'using std;\n\n'
        'public i32 Main() {\n'
        '    Console.WriteLine("hello from windows nifec");\n'
        '    return 7;\n'
        '}\n',
        encoding="utf-8",
    )
    proc = harness.run(
        [harness.wine, str(root / "0.5.0" / "bin" / "nifec.exe"),
         "--target", "windows-x64", "-o", "hello.exe", "hello.nife"],
        env=harness.cli_env, cwd=sample_dir, timeout=120,
    )
    if proc.returncode != 0:
        raise Failure(describe_failure("installed nifec sample compile", proc))
    hello_exe = sample_dir / "hello.exe"
    check_mz(hello_exe, "sample hello.exe")
    run_proc = harness.run([harness.wine, "hello.exe"], env=harness.cli_env,
                           cwd=sample_dir, timeout=120)
    if run_proc.returncode != 7:
        raise Failure(describe_failure("sample hello.exe run (expected exit 7)", run_proc))
    check("hello from windows nifec" in run_proc.stdout.replace("\r", ""),
          f"sample program output mismatch: {run_proc.stdout!r}")
    ok("installed nifec.exe compiles and runs a sample Windows .nife program under Wine")

    # Install 0.4.0 compiler + libraries; versions coexist.
    proc = harness.cli_ok(installer, "--install", root_win, PREVIOUS_VERSION,
                          "compiler,libraries")
    check("Installed Nife 0.4.0" in proc.stdout.replace("\r", ""),
          f"unexpected 0.4.0 install output: {proc.stdout!r}")
    checksum_040 = root / "0.4.0" / "bin" / "nifec.exe"
    check_mz(checksum_040, "0.4.0 compiler")
    check(marker_set(root, PREVIOUS_VERSION) == ["compiler", "libraries"],
          f"0.4.0 markers wrong: {marker_set(root, PREVIOUS_VERSION)}")
    verify_040_libraries(root / "0.4.0")
    verify_nifec_help(harness, checksum_040)
    # 0.5.0 remains untouched and still the default.
    verify_full(root)
    check(read_default(root) == "0.5.0",
          f"installing 0.4.0 changed default to {read_default(root)!r}")
    check(default_copy.read_bytes() == (root / "0.5.0" / "bin" / "nifec.exe").read_bytes(),
          "default copy changed after installing 0.4.0")
    verify_nifec_version(harness, default_copy, "0.5.0")
    ok("0.4.0 compiler+libraries installed and validated via --help; both versions coexist")

    # Status with both versions.
    proc = harness.cli_ok(installer, "--status", root_win)
    verify_status(root_win, proc.stdout, "0.5.0", {
        "0.8.4": [],
        "0.8.3": [],
        "0.8.1": [],
        "0.8.0": [],
        "0.7.0": [],
        "0.6.2": [],
        "0.6.1": [],
        "0.6.0": [],
        "0.5.0": EXPECTED_05_COMPONENTS,
        "0.4.0": ["compiler", "libraries"],
    })
    ok("--status reports both installed versions and default")
    run_catalog_tests(harness, installer, root, root_win)

    # Default switching.
    proc = harness.cli_ok(installer, "--default", root_win, PREVIOUS_VERSION)
    check("Default version set to 0.4.0" in proc.stdout.replace("\r", ""),
          f"unexpected --default output: {proc.stdout!r}")
    check(read_default(root) == "0.4.0", "default file was not updated to 0.4.0")
    check(default_copy.read_bytes() == (root / "0.4.0" / "bin" / "nifec.exe").read_bytes(),
          "default copy does not match 0.4.0 compiler")
    verify_nifec_help(harness, default_copy)
    proc = harness.cli_ok(installer, "--status", root_win)
    verify_status(root_win, proc.stdout, "0.4.0", {
        "0.8.4": [],
        "0.8.3": [],
        "0.8.1": [],
        "0.8.0": [],
        "0.7.0": [],
        "0.6.2": [],
        "0.6.1": [],
        "0.6.0": [],
        "0.5.0": EXPECTED_05_COMPONENTS,
        "0.4.0": ["compiler", "libraries"],
    })
    proc = harness.cli_ok(installer, "--default", root_win, "0.5.0")
    check("Default version set to 0.5.0" in proc.stdout.replace("\r", ""),
          f"unexpected --default output: {proc.stdout!r}")
    check(read_default(root) == "0.5.0", "default file was not updated to 0.5.0")
    check(default_copy.read_bytes() == (root / "0.5.0" / "bin" / "nifec.exe").read_bytes(),
          "default copy does not match 0.5.0 compiler")
    verify_nifec_version(harness, default_copy, "0.5.0")
    ok("--default switches the default file and <root>\\bin\\nifec.exe copy")

    # Modify 0.5.0: remove engine, then restore it.
    proc = harness.cli_ok(installer, "--install", root_win, "0.5.0",
                          "compiler,libraries,examples,docs")
    check("Modified Nife 0.5.0" in proc.stdout.replace("\r", ""),
          f"unexpected modify output: {proc.stdout!r}")
    check(marker_set(root, "0.5.0") == sorted(
        ["compiler", "libraries", "examples", "docs"]),
        f"modify remove did not update markers: {marker_set(root, '0.5.0')}")
    check(not (root / "0.5.0" / "engine").exists(),
          "removed engine directory still exists")
    check((root / "0.5.0" / "share" / "nife" / "lib" / "Graphics.nife").is_file(),
          "modify removed unrelated libraries")
    proc = harness.cli_ok(installer, "--status", root_win)
    verify_status(root_win, proc.stdout, "0.5.0", {
        "0.8.4": [],
        "0.8.3": [],
        "0.8.1": [],
        "0.8.0": [],
        "0.7.0": [],
        "0.6.2": [],
        "0.6.1": [],
        "0.6.0": [],
        "0.5.0": ["compiler", "libraries", "examples", "docs"],
        "0.4.0": ["compiler", "libraries"],
    })
    proc = harness.cli_ok(installer, "--install", root_win, "0.5.0",
                          "compiler,libraries,examples,engine,docs")
    check("Modified Nife 0.5.0" in proc.stdout.replace("\r", ""),
          f"unexpected modify output: {proc.stdout!r}")
    verify_full(root)
    ok("modify removes unticked components and adds newly ticked ones (engine)")

    # Modify 0.4.0: remove compiler while 0.5.0 is default; default is unaffected.
    proc = harness.cli_ok(installer, "--install", root_win, PREVIOUS_VERSION, "libraries")
    check("Modified Nife 0.4.0" in proc.stdout.replace("\r", ""),
          f"unexpected modify output: {proc.stdout!r}")
    check(marker_set(root, PREVIOUS_VERSION) == ["libraries"],
          f"0.4.0 markers after removing compiler: {marker_set(root, PREVIOUS_VERSION)}")
    check(not (root / "0.4.0" / "bin" / "nifec.exe").exists(),
          "0.4.0 compiler file still exists after removal")
    check(read_default(root) == "0.5.0" and default_copy.is_file(),
          "removing compiler from non-default 0.4.0 affected the default")
    verify_nifec_version(harness, default_copy, "0.5.0")
    proc = harness.cli_ok(installer, "--install", root_win, PREVIOUS_VERSION,
                          "compiler,libraries")
    check(marker_set(root, PREVIOUS_VERSION) == ["compiler", "libraries"],
          "failed to restore 0.4.0 compiler")
    ok("modify can remove a component from a non-default version")

    # Removing the compiler from the default version clears the default copy.
    harness.cli_ok(installer, "--default", root_win, PREVIOUS_VERSION)
    proc = harness.cli_ok(installer, "--install", root_win, PREVIOUS_VERSION, "libraries")
    check("Modified Nife 0.4.0" in proc.stdout.replace("\r", ""),
          f"unexpected modify output: {proc.stdout!r}")
    check(read_default(root) == "", "default should be cleared when compiler is removed")
    check(not (root / "bin" / "nifec.exe").exists(),
          "default nifec.exe copy should be removed when compiler is removed")
    proc = harness.cli_ok(installer, "--status", root_win)
    verify_status(root_win, proc.stdout, "", {
        "0.8.4": [],
        "0.8.3": [],
        "0.8.1": [],
        "0.8.0": [],
        "0.7.0": [],
        "0.6.2": [],
        "0.6.1": [],
        "0.6.0": [],
        "0.5.0": EXPECTED_05_COMPONENTS,
        "0.4.0": ["libraries"],
    })
    # Reinstalling the compiler with no default auto-defaults 0.4.0.
    harness.cli_ok(installer, "--install", root_win, PREVIOUS_VERSION,
                   "compiler,libraries")
    check(read_default(root) == PREVIOUS_VERSION,
          "expected auto-default after compiler install with no default")
    check(default_copy.read_bytes() == (root / "0.4.0" / "bin" / "nifec.exe").read_bytes(),
          "auto-default copy does not match 0.4.0 after restore")
    harness.cli_ok(installer, "--default", root_win, "0.5.0")
    check(read_default(root) == "0.5.0", "failed to restore default 0.5.0")
    ok("removing a default version's compiler clears the default copy; reinstall auto-defaults")

    # Repair overwrites deleted files and restores the default copy.
    deleted_lib = root / "0.5.0" / "share" / "nife" / "lib" / "Graphics.nife"
    deleted_engine = root / "0.5.0" / "engine" / "NifeEngine.exe"
    deleted_default = root / "bin" / "nifec.exe"
    expected_lib = deleted_lib.read_bytes()
    deleted_lib.unlink()
    deleted_engine.unlink()
    deleted_default.unlink()
    proc = harness.cli_ok(installer, "--repair", root_win, "0.5.0")
    check("Repaired Nife 0.5.0" in proc.stdout.replace("\r", ""),
          f"unexpected --repair output: {proc.stdout!r}")
    check(deleted_lib.is_file() and
           deleted_lib.read_bytes() == expected_lib,
          "repair did not restore Graphics.nife")
    check_mz(deleted_engine, "repaired NifeEngine.exe")
    check(deleted_default.is_file() and
          deleted_default.read_bytes() == (root / "0.5.0" / "bin" / "nifec.exe").read_bytes(),
          "repair did not restore the default compiler copy")
    check(marker_set(root, "0.5.0") == sorted(EXPECTED_05_COMPONENTS),
          "repair altered installed markers")
    ok("--repair re-extracts installed components and restores the default copy")

    # PATH must still contain the root bin directory only once.
    verify_path_registry(harness, root_win)

    # Uninstall default 0.5.0: removes files, markers and default copy; 0.4.0 stays.
    proc = harness.cli_ok(installer, "--uninstall", root_win, "0.5.0")
    check("Uninstalled Nife 0.5.0" in proc.stdout.replace("\r", ""),
          f"unexpected --uninstall output: {proc.stdout!r}")
    check(not (root / "0.5.0").exists(), "0.5.0 version directory still exists")
    check(read_default(root) == "", ".default still exists after uninstalling default version")
    check(not (root / "bin" / "nifec.exe").exists(),
          "default compiler copy still exists after uninstalling default version")
    check((root / "0.4.0" / "bin" / "nifec.exe").is_file(),
          "uninstalling 0.5.0 removed 0.4.0 files")
    proc = harness.cli_ok(installer, "--status", root_win)
    verify_status(root_win, proc.stdout, "", {
        "0.8.4": [],
        "0.8.3": [],
        "0.8.1": [],
        "0.8.0": [],
        "0.7.0": [],
        "0.6.2": [],
        "0.6.1": [],
        "0.6.0": [],
        "0.5.0": [],
        "0.4.0": ["compiler", "libraries"],
    })
    # Uninstall 0.4.0 as default: clears everything.
    harness.cli_ok(installer, "--default", root_win, PREVIOUS_VERSION)
    check(default_copy.is_file(), "failed to set 0.4.0 default before uninstall")
    proc = harness.cli_ok(installer, "--uninstall", root_win, PREVIOUS_VERSION)
    check("Uninstalled Nife 0.4.0" in proc.stdout.replace("\r", ""),
          f"unexpected --uninstall output: {proc.stdout!r}")
    check(not (root / "0.4.0").exists(), "0.4.0 version directory still exists")
    check(read_default(root) == "", ".default still exists after uninstalling 0.4.0")
    check(not (root / "bin" / "nifec.exe").exists(),
          "default compiler copy still exists after uninstalling 0.4.0")
    proc = harness.cli_ok(installer, "--status", root_win)
    verify_status(root_win, proc.stdout, "", {
        "0.8.4": [], "0.8.3": [], "0.8.1": [], "0.8.0": [], "0.7.0": [], "0.6.2": [],
        "0.6.1": [], "0.6.0": [], "0.5.0": [], "0.4.0": [],
    })
    verify_path_absent(harness, root_win)
    ok("--uninstall removes version files, markers and the default compiler copy")

    # Error cases.
    err_root = work / "error-root"
    err_root.mkdir()
    err_win = harness.win_path(err_root)
    harness.expect_cli_error(installer, ("--install", err_win, "9.9.9", "compiler"),
                             "unknown version")
    harness.expect_cli_error(installer, ("--install", err_win, "0.5.0", "compiler,nope"),
                             "unknown component")
    for version, component in ((LATEST_VERSION, "lib-nope"), ("0.8.4", "lib-nope"),
                               ("0.8.3", "lib-nope"), ("0.8.1", "lib-nope"),
                               ("0.8.0", "lib-nope"),
                               ("0.7.0", "lib-nope"), ("0.6.2", "lib-nope"),
                               ("0.5.0", "lib-base64"), ("0.4.0", "lib-window")):
        harness.expect_cli_error(installer, ("--install", err_win, version, component),
                                 "unknown component")
    harness.expect_cli_error(installer, ("--install", err_win, "0.4.0", "engine"),
                             "unknown component")
    harness.expect_cli_error(installer, ("--install", err_win, "0.5.0", ""),
                             "empty")
    harness.expect_cli_error(installer, ("--install", err_win, "0.5.0", "compiler,,libraries"),
                             "empty component")
    harness.expect_cli_error(installer, ("--repair", err_win, "9.9.9"), "unknown version")
    harness.expect_cli_error(installer, ("--uninstall", err_win, "9.9.9"), "unknown version")
    harness.expect_cli_error(installer, ("--default", err_win, "9.9.9"), "unknown version")
    harness.expect_cli_error(installer, ("--repair", err_win, "0.5.0"), "not installed")
    harness.expect_cli_error(installer, ("--uninstall", err_win, "0.5.0"), "not installed")
    harness.expect_cli_error(installer, ("--status",), "expects")
    harness.expect_cli_error(installer, ("--status", err_win, "extra"), "expects")
    harness.expect_cli_error(installer, ("--status", ""), "empty")
    harness.expect_cli_error(installer, ("--install", err_win, "0.5.0"), "expects")
    harness.expect_cli_error(installer, ("--install",), "expects")
    harness.expect_cli_error(installer, ("--repair", err_win), "expects")
    harness.expect_cli_error(installer, ("--uninstall", err_win), "expects")
    harness.expect_cli_error(installer, ("--default", err_win), "expects")
    harness.expect_cli_error(installer, ("--bogus",), "unknown option")
    harness.expect_cli_error(installer, ("--list", "extra"), "does not take")
    check(not any(err_root.iterdir()), "error cases created files in the install root")
    ok("error cases return nonzero with clear stderr and do not modify the root")

    # Default requires the compiler component.
    harness.cli_ok(installer, "--install", err_win, PREVIOUS_VERSION, "libraries")
    check(read_default(err_root) == "",
          "default should not be set when installing libraries without compiler")
    check(not (err_root / "bin" / "nifec.exe").exists(),
          "default copy should not exist when compiler is not installed")
    harness.expect_cli_error(installer, ("--default", err_win, PREVIOUS_VERSION),
                             "compiler component is not installed")
    ok("--default rejects a version without the compiler component")

    # Long install roots (> MAX_PATH) work through the extended-length path path.
    long_root = work / "long" / ("a" * 80) / ("b" * 80) / ("c" * 80) / ("d" * 80) / "root"
    long_root.mkdir(parents=True)
    # winepath truncates around MAX_PATH on some Wine builds, so construct the
    # Windows path directly from Wine's default Z: drive mapping (Z: -> /).
    long_win = "Z:" + str(long_root).replace("/", "\\")
    check(len(long_win) > 300,
          f"long path test root is not actually long ({len(long_win)} chars)")
    harness.cli_ok(installer, "--install", long_win, PREVIOUS_VERSION, "compiler")
    long_exe = long_root / PREVIOUS_VERSION / "bin" / "nifec.exe"
    check_mz(long_exe, "long-path installed compiler")
    check((long_root / "bin" / "nifec.exe").is_file(),
          "long-path default compiler copy missing")
    proc = harness.cli_ok(installer, "--status", long_win)
    check(f"{PREVIOUS_VERSION}: installed compiler" in proc.stdout.replace("\r", ""),
          f"long-path status output unexpected:\n{proc.stdout}")
    harness.cli_ok(installer, "--uninstall", long_win, PREVIOUS_VERSION)
    check(not (long_root / PREVIOUS_VERSION).exists(),
          "long-path uninstall left version directory behind")
    check(not (long_root / ".default").exists() and
          not (long_root / "bin" / "nifec.exe").exists(),
          "long-path uninstall left default files behind")
    ok(f"long install root ({len(long_win)} Windows chars) install/status/uninstall works")


# ---------------------------------------------------------------------------
# GUI test under a private Xvfb display
# ---------------------------------------------------------------------------

def find_gui_tool(name: str, candidates: list[Path]) -> str | None:
    for candidate in candidates:
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return str(candidate)
    return shutil.which(name)


def find_gui_tools() -> tuple[dict[str, str | None], str | None, list[str]]:
    xvfb = find_gui_tool("Xvfb", [GUI_TOOL_BASE / "x/usr/bin/Xvfb"])
    xauth = find_gui_tool("xauth", [GUI_TOOL_BASE / "x/usr/bin/xauth"])
    xdotool = find_gui_tool("xdotool", [GUI_TOOL_BASE / "x/usr/bin/xdotool"])
    import_tool = find_gui_tool("import", [Path("/usr/bin/import")])
    lib_dir = GUI_TOOL_BASE / "x/usr/lib"
    ld_path = str(lib_dir) if lib_dir.is_dir() else None
    tools = {
        "Xvfb": xvfb,
        "xauth": xauth,
        "xdotool": xdotool,
        "import": import_tool,
    }
    missing = [name for name, path in tools.items() if not path]
    return tools, ld_path, missing


def tool_environment(ld_path: str | None) -> dict[str, str]:
    env = os.environ.copy()
    for key in ("DISPLAY", "XAUTHORITY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET"):
        env.pop(key, None)
    if ld_path:
        existing = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = ld_path + (":" + existing if existing else "")
    return env


def local_appdata_linux(harness: Harness, env: dict[str, str]) -> Path:
    proc = harness.run([harness.wine, "cmd", "/c", "echo %LOCALAPPDATA%"],
                       env=env, timeout=120)
    if proc.returncode != 0:
        raise Failure(describe_failure("wine cmd echo %LOCALAPPDATA%", proc))
    lines = [line.strip() for line in proc.stdout.replace("\r", "").splitlines()
             if line.strip()]
    win_lp = next(
        (line for line in reversed(lines)
         if len(line) >= 3 and line[1] == ":" and line[2] == "\\"),
        None,
    )
    if not win_lp:
        raise Failure(f"could not determine %LOCALAPPDATA% under Wine: {proc.stdout!r}")
    conv = harness.run([harness.winepath, "-u", win_lp],
                       env=env, timeout=60)
    if conv.returncode != 0:
        raise Failure(describe_failure("winepath -u LOCALAPPDATA", conv))
    linux_lines = [line.strip() for line in conv.stdout.replace("\r", "").splitlines()
                   if line.strip()]
    if not linux_lines:
        raise Failure("winepath -u returned no path for LOCALAPPDATA")
    return Path(linux_lines[-1])


def run_gui_tests(
    harness: Harness,
    installer: Path,
    screenshots_dir: Path,
    require_gui: bool,
) -> list[Path]:
    print("== GUI: isolated Xvfb window drive ==", flush=True)
    tools, ld_path, missing = find_gui_tools()
    if missing:
        message = "GUI test skipped: missing " + ", ".join(missing)
        if require_gui:
            raise Failure(message)
        print(f"  [skip] {message}", flush=True)
        return []

    auth_file = harness.work_dir / "xauth-gui"
    auth_file.touch(mode=0o600)
    base_tool_env = tool_environment(ld_path)
    xauth = tools["xauth"]
    assert xauth is not None

    # Pick a private display. Try candidates in shuffled order and verify that
    # our own Xvfb survives and accepts our auth cookie, so concurrent test
    # runs cannot share a display by accident.
    candidates = list(range(150, 420))
    for i in range(len(candidates) - 1, 0, -1):
        j = secrets.randbelow(i + 1)
        candidates[i], candidates[j] = candidates[j], candidates[i]

    display: str | None = None
    tool_env: dict[str, str] | None = None
    xvfb: subprocess.Popen[bytes] | None = None
    xvfb_log = None
    xvfb_log_path: Path | None = None
    last_xvfb_error = ""
    for number in candidates[:60]:
        if Path(f"/tmp/.X11-unix/X{number}").exists() or Path(f"/tmp/.X{number}-lock").exists():
            continue
        candidate_display = f":{number}"
        candidate_env = base_tool_env.copy()
        candidate_env["DISPLAY"] = candidate_display
        candidate_env["XAUTHORITY"] = str(auth_file)
        cookie_proc = harness.run(
            [xauth, "add", candidate_display, ".", secrets.token_hex(16)],
            env=candidate_env, timeout=30,
        )
        if cookie_proc.returncode != 0:
            last_xvfb_error = clean_output(cookie_proc.stderr)
            continue
        log_path = harness.work_dir / f"xvfb-{number}.log"
        log_handle = log_path.open("wb")
        candidate_xvfb = subprocess.Popen(
            [
                tools["Xvfb"], candidate_display, "-nolisten", "tcp", "-noreset",
                "-auth", str(auth_file), "-screen", "0", "1920x1080x24",
                "-dpi", "96", "+extension", "GLX",
            ],
            env=candidate_env, stdout=log_handle, stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
        )
        ready = False
        deadline = time.time() + 4.0
        while time.time() < deadline:
            if candidate_xvfb.poll() is not None:
                break
            probe = harness.run(
                [tools["xdotool"], "getdisplaygeometry"],
                env=candidate_env, timeout=10,
            )
            if probe.returncode == 0 and probe.stdout.strip():
                time.sleep(0.2)
                if candidate_xvfb.poll() is None:
                    ready = True
                break
            time.sleep(0.15)
        if ready:
            display = candidate_display
            tool_env = candidate_env
            xvfb = candidate_xvfb
            xvfb_log = log_handle
            xvfb_log_path = log_path
            break
        if candidate_xvfb.poll() is None:
            candidate_xvfb.terminate()
            try:
                candidate_xvfb.wait(timeout=2)
            except subprocess.TimeoutExpired:
                candidate_xvfb.kill()
                try:
                    candidate_xvfb.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    pass
        log_handle.close()
        last_xvfb_error = read_tail(log_path)
    if display is None or tool_env is None or xvfb is None or xvfb_log is None:
        raise Failure(f"could not start a private Xvfb display\n{last_xvfb_error}")
    harness.child_processes.append(xvfb)

    def xdo(*args: str, check_return: bool = True,
            timeout: int = 30) -> subprocess.CompletedProcess[str]:
        result = harness.run([tools["xdotool"], *args], env=tool_env, timeout=timeout)
        if check_return and result.returncode != 0:
            raise Failure(describe_failure(f"xdotool {' '.join(args)}", result))
        return result

    gui_proc: subprocess.Popen[bytes] | None = None
    gui_log_path = harness.work_dir / "gui.log"
    gui_log = None
    try:
        ready = False
        for _ in range(40):
            if xvfb.poll() is not None:
                break
            probe = xdo("getdisplaygeometry", check_return=False, timeout=10)
            if probe.returncode == 0 and probe.stdout.strip():
                ready = True
                break
            time.sleep(0.25)
        if not ready:
            raise Failure(f"Xvfb {display} failed to start:\n{read_tail(xvfb_log_path)}")
        print(f"  [gui] isolated Xvfb display {display} ready", flush=True)

        # Always use a fresh Wine prefix for the GUI test. The CLI tests start
        # their prefix's wineserver headlessly, and reusing that server for a
        # Win32 window fails under Wine with "no driver could be loaded".
        # Initialize this prefix only after DISPLAY/XAUTHORITY are in place.
        gui_prefix = harness.work_dir / "gui-prefix"
        harness.owned_prefixes.append(gui_prefix)
        gui_env = harness.make_env(gui_prefix)
        gui_env["DISPLAY"] = display
        gui_env["XAUTHORITY"] = str(auth_file)
        log = harness.work_dir / "gui-wineboot.log"
        with log.open("wb") as handle:
            boot = subprocess.run(
                [harness.wineboot, "-u"], env=gui_env, stdout=handle,
                stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, timeout=180,
            )
        if boot.returncode != 0:
            raise Failure(
                f"GUI wineboot failed with code {boot.returncode}\n"
                f"{read_tail(log)}"
            )
        harness.run([harness.wine, str(installer), "--list"],
                    env=gui_env, timeout=180)
        time.sleep(0.5)

        local_app_data = local_appdata_linux(harness, gui_env)
        default_root = local_app_data / "Nife"
        check(default_root.resolve().is_relative_to(gui_prefix.resolve()),
              f"GUI install root outside isolated prefix: {default_root}")
        check(not default_root.exists(), f"GUI default root is not clean: {default_root}")

        gui_log = gui_log_path.open("wb")
        gui_proc = subprocess.Popen(
            [harness.wine, str(installer)],
            cwd=str(REPO), env=gui_env, stdout=gui_log, stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
        )
        harness.child_processes.append(gui_proc)

        window_id: str | None = None
        deadline = time.time() + 30
        while time.time() < deadline:
            if gui_proc.poll() is not None:
                raise Failure(
                    f"GUI exited early with code {gui_proc.returncode}\n"
                    f"{read_tail(gui_log_path)}"
                )
            probe = xdo("search", "--onlyvisible", "--name", "Nife Installer",
                        check_return=False)
            ids = [line.strip() for line in probe.stdout.splitlines() if line.strip()]
            if ids:
                window_id = ids[-1]
                break
            time.sleep(0.4)
        if window_id is None:
            raise Failure(f"GUI window did not appear\n{read_tail(gui_log_path)}")
        print(f"  [gui] window id {window_id}", flush=True)

        geometry: dict[str, int] = {}

        def refresh_geometry() -> bool:
            deadline_geom = time.time() + 10
            while time.time() < deadline_geom:
                probe = xdo("getwindowgeometry", "--shell", window_id, check_return=False)
                for line in probe.stdout.splitlines():
                    if "=" in line:
                        key, value = line.split("=", 1)
                        try:
                            geometry[key.strip()] = int(value.strip())
                        except ValueError:
                            pass
                if {"X", "Y", "WIDTH", "HEIGHT"} <= set(geometry):
                    return True
                time.sleep(0.2)
            return False

        check(refresh_geometry(), f"could not read window geometry: {geometry}")
        width = geometry["WIDTH"]
        height = geometry["HEIGHT"]
        check(width >= 1000 and height >= 660,
              f"unexpected GUI window size: {width}x{height}")
        print(
            f"  [gui] geometry: x={geometry['X']} y={geometry['Y']} "
            f"size={width}x{height}",
            flush=True,
        )
        xdo("windowfocus", window_id, check_return=False)
        time.sleep(1.0)

        screenshots: list[Path] = []
        screenshots_dir.mkdir(parents=True, exist_ok=True)

        def screenshot(label: str) -> Path:
            path = screenshots_dir / f"windows-installer-{label}.png"
            last_error = ""
            targets: list[tuple[str, str | None]] = [("window", window_id), ("root", None)]
            for kind, target in targets:
                for _ in range(2):
                    tmp = screenshots_dir / f".{label}-{secrets.token_hex(6)}.png"
                    try:
                        window_arg = "root" if target is None else target
                        proc_import = subprocess.run(
                            [tools["import"], "-display", display, "-window", window_arg,
                             str(tmp)],
                            env=tool_env, capture_output=True, text=True,
                            errors="replace", timeout=30,
                        )
                        if (
                            proc_import.returncode == 0
                            and tmp.is_file()
                            and tmp.stat().st_size >= 2000
                            and tmp.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n"
                        ):
                            os.replace(tmp, path)
                            screenshots.append(path)
                            print(f"  [gui] screenshot: {path}", flush=True)
                            return path
                        last_error = (
                            clean_output(proc_import.stderr)
                            or f"import exit code {proc_import.returncode}"
                        )
                    finally:
                        try:
                            tmp.unlink()
                        except OSError:
                            pass
                    time.sleep(0.2)
                if kind == "window":
                    print(
                        f"  [gui] window screenshot failed ({last_error}); "
                        "trying root window capture",
                        flush=True,
                    )
            raise Failure(f"failed to capture screenshot {path}: {last_error}")

        def click_client(cx: float, cy: float) -> None:
            check(refresh_geometry(), "installer window disappeared")
            border = (geometry["WIDTH"] - 1040) // 2
            sx = geometry["X"] + border + int(cx)
            sy = geometry["Y"] + geometry["HEIGHT"] - 700 - border + int(cy)
            # Move off-target first so Wine sees fresh motion/hover events
            # before the button press; this makes synthetic clicks reliable.
            xdo("mousemove", str(sx - 10), str(sy - 6))
            time.sleep(0.12)
            xdo("mousemove", str(sx), str(sy))
            time.sleep(0.35)
            xdo("click", "1")
            time.sleep(0.4)

        def wait_until(predicate, description: str, timeout: float = 20.0) -> None:
            deadline_local = time.time() + timeout
            while time.time() < deadline_local:
                if gui_proc is not None and gui_proc.poll() is not None:
                    raise Failure(
                        f"GUI exited with code {gui_proc.returncode} while waiting for "
                        f"{description}\n{read_tail(gui_log_path)}"
                    )
                if predicate():
                    return
                time.sleep(0.2)
            raise Failure(f"timed out waiting for {description}")

        def click_and_wait(cx: float, cy: float, predicate, description: str) -> None:
            # Wine occasionally drops the first synthetic click while a fresh
            # window is settling; focus, refresh geometry, and retry before
            # declaring failure.
            for attempt in range(3):
                xdo("windowfocus", window_id, check_return=False)
                click_client(cx, cy)
                wait_limit = 2.5 if attempt == 0 else 10.0
                deadline_local = time.time() + wait_limit
                while time.time() < deadline_local:
                    if gui_proc is not None and gui_proc.poll() is not None:
                        raise Failure(
                            f"GUI exited with code {gui_proc.returncode} while waiting for "
                            f"{description}\n{read_tail(gui_log_path)}"
                        )
                    if predicate():
                        return
                    time.sleep(0.15)
            raise Failure(f"timed out waiting for {description}")

        def marker_exists(version: str, component: str) -> bool:
            return (default_root / version / ".installed" / component).is_file()

        screenshot("initial")

        click_and_wait(
            954, 642,
            lambda: all(marker_exists(LATEST_VERSION, comp)
                        for comp in LATEST_COMPONENTS)
            and (default_root / ".default").is_file()
            and (default_root / "bin" / "nifec.exe").is_file()
            and (default_root / LATEST_VERSION / "bin" / "nifec.exe").is_file(),
            f"GUI {LATEST_VERSION} install to finish",
        )
        time.sleep(0.6)
        screenshot("installed")
        verify_full(default_root, LATEST_VERSION)
        check(read_default(default_root) == LATEST_VERSION,
              f"GUI install default was {read_default(default_root)!r}")
        check((default_root / "bin" / "nifec.exe").read_bytes() ==
              (default_root / LATEST_VERSION / "bin" / "nifec.exe").read_bytes(),
              "GUI default compiler copy does not match installed compiler")
        print(f"  [gui] installed root: {default_root}", flush=True)
        ok(f"GUI installed {LATEST_VERSION} with default copy and embedded payload")

        groups: dict[str, list[str]] = {}
        for entry in CATALOG:
            groups.setdefault(entry["group"], []).append(entry["name"])

        def category(group: str) -> None:
            click_client(126, 166 + 50 * list(groups).index(group))

        def module(group: str, name: str) -> None:
            click_client(600, 168 + 53 * groups[group].index(name))

        def keys(*sequence: str) -> None:
            xdo("key", "--delay", "100", *sequence)
            time.sleep(0.35)

        # Eleven release rows precede the component rows; the thirteenth Tab
        # lands on the Standard libraries row so Right opens the picker.
        keys(*(["Tab"] * 13), "Right")
        click_client(950, 124)
        category("Math")
        click_client(815, 124)
        category("Data formats")
        module("Data formats", "Json")
        category("Text & paths")
        module("Text & paths", "Utf8")
        category("Binary")
        module("Binary", "Hex")
        click_client(345, 60)
        click_client(600, 235)
        keys("Up", "Down", "Right", *(["Down"] * groups["Binary"].index("Base64")),
             "space", "Left")
        screenshot("picker")
        keys("Escape")
        screenshot("changes")
        subset = [*groups["Math"], "Hex", "Base64", "Json", "Utf8"]
        extras = ("examples", "engine", "docs")
        expected = sorted(["compiler", *extras, *(LIBRARIES[name] for name in subset)])
        click_client(954, 642)
        wait_until(lambda: marker_set(default_root, LATEST_VERSION) == expected,
                   f"GUI subset markers {expected}")
        verify_selection(default_root, subset, extras)
        screenshot("modified")
        ok("GUI picker selected group, individual libraries and required Utf8")

        click_client(310, 235)
        click_client(954, 642)
        wait_until(lambda: marker_set(default_root, LATEST_VERSION) == sorted(LATEST_COMPONENTS),
                   "GUI overview restore all libraries")
        verify_full(default_root, LATEST_VERSION)

        # Select 0.4.0 in the sidebar: 0.5.0 is the tenth visible row (ultra-dense
        # 48px pitch, 44px height: 144 + 9*48 + 22 = 598). Down moves focus to
        # the hidden eleventh row (0.4.0), scrolling the sidebar, and Space
        # selects it. Then untick Examples and shaders and click Install.
        click_client(126, 598)
        keys("Down", "space")
        time.sleep(0.3)
        screenshot("release-040")
        click_client(600, 298)
        time.sleep(0.3)
        screenshot("unticked")
        click_and_wait(
            954, 642,
            lambda: marker_exists(PREVIOUS_VERSION, "compiler")
            and marker_exists(PREVIOUS_VERSION, "libraries")
            and marker_exists(PREVIOUS_VERSION, "docs"),
            "GUI 0.4.0 install to finish",
        )
        time.sleep(0.7)
        screenshot("040-installed")
        check(marker_set(default_root, PREVIOUS_VERSION) == ["compiler", "docs", "libraries"],
              f"GUI 0.4.0 markers wrong: {marker_set(default_root, PREVIOUS_VERSION)}")
        check((default_root / PREVIOUS_VERSION / "bin" / "nifec.exe").is_file(),
              "GUI 0.4.0 compiler missing")
        check(not (default_root / PREVIOUS_VERSION / "share" / "nife" / "examples").exists(),
              "GUI 0.4.0 examples directory exists even though the row was unticked")
        verify_040_libraries(default_root / PREVIOUS_VERSION)
        verify_full(default_root, LATEST_VERSION)
        check(read_default(default_root) == LATEST_VERSION,
              "GUI 0.4.0 install unexpectedly changed the default")
        check((default_root / "bin" / "nifec.exe").read_bytes() ==
              (default_root / LATEST_VERSION / "bin" / "nifec.exe").read_bytes(),
              "GUI 0.4.0 install changed the latest default copy")
        ok("GUI selected 0.4.0, unticked a component, clicked Install, and verified files")

        # Escape closes the window.
        xdo("windowfocus", window_id, check_return=False)
        time.sleep(0.3)
        xdo("key", "Escape", check_return=False)
        try:
            exit_code = gui_proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            xdo("key", "--window", window_id, "Escape", check_return=False)
            try:
                exit_code = gui_proc.wait(timeout=5)
            except subprocess.TimeoutExpired as exc:
                raise Failure("Escape did not close the GUI window") from exc
        check(exit_code == 0, f"GUI exited with nonzero code after Escape: {exit_code}")
        ok("GUI Escape closes the window")
        return screenshots
    finally:
        if gui_proc is not None and gui_proc.poll() is None:
            gui_proc.terminate()
            try:
                gui_proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                gui_proc.kill()
                try:
                    gui_proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    pass
        if gui_log is not None:
            gui_log.close()
        if xvfb.poll() is None:
            xvfb.terminate()
            try:
                xvfb.wait(timeout=3)
            except subprocess.TimeoutExpired:
                xvfb.kill()
                try:
                    xvfb.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    pass
        xvfb_log.close()


def main() -> int:
    parser = argparse.ArgumentParser(description="Test the Nife Windows installer")
    parser.add_argument("--installer", default=str(DEFAULT_INSTALLER),
                        help="path to NifeInstaller.exe (default: dist/windows/NifeInstaller.exe)")
    parser.add_argument("--no-gui", action="store_true", help="skip the Xvfb GUI test")
    parser.add_argument("--require-gui", action="store_true",
                        help="fail instead of skipping when Xvfb/xdotool/import are unavailable")
    parser.add_argument("--screenshots-dir",
                        default="/tmp/opencode" if Path("/tmp/opencode").is_dir() else None,
                        help="where to save windows-installer-*.png GUI screenshots")
    parser.add_argument("--verbose", action="store_true", help="print Wine CLI commands")
    args = parser.parse_args()

    installer = Path(args.installer).expanduser()
    if not installer.is_absolute():
        installer = (Path.cwd() / installer).resolve()
    if not installer.is_file():
        print(f"FAIL: installer not found: {installer}", file=sys.stderr)
        print("Build it with: python3 packaging/windows/build_installer.py", file=sys.stderr)
        return 1
    args.installer = str(installer)

    screenshots_dir = Path(args.screenshots_dir) if args.screenshots_dir else None
    harness: Harness | None = None
    try:
        verify_catalog_builder()
        ok("library catalog builder accepts dynamic groups and rejects invalid entries")
        harness = Harness(args)
        harness.prepare()
        run_cli_tests(harness, installer)
        screenshots: list[Path] = []
        if not args.no_gui:
            shots_dir = screenshots_dir or (harness.work_dir / "screenshots")
            screenshots = run_gui_tests(harness, installer, shots_dir, args.require_gui)
        print("")
        print("All Windows installer tests passed.")
        if screenshots:
            print("GUI screenshots:")
            for path in screenshots:
                print(f"  {path}")
        return 0
    except Failure as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    except Exception:  # pragma: no cover - diagnostic path
        traceback.print_exc()
        return 1
    finally:
        if harness is not None:
            harness.cleanup()


if __name__ == "__main__":
    sys.exit(main())
