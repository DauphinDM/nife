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
LATEST_VERSION = "0.5.0"

EXPECTED_05_COMPONENTS = ["compiler", "libraries", "examples", "engine", "docs"]
EXPECTED_04_COMPONENTS = ["compiler", "libraries", "examples", "docs"]
EXPECTED_04_LIBS = ["Graphics.nife", "OpenGL.nife", "Vulkan.nife", "Window.nife"]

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
        if line.startswith("MESA-EGL:"):
            continue
        if line.startswith("pci id for fd "):
            continue
        if line.startswith("wine: created the configuration directory"):
            continue
        if line.startswith("fixme:"):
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
    cleaned = clean_output(text).splitlines()
    return "\n".join(cleaned[-limit:])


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
        self.logs: list[Path] = []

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
            self.logs.append(log)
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
            if not self.work_dir.exists():
                break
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


def git_show(rel_path: str) -> bytes | None:
    if shutil.which("git") is None:
        return None
    proc = subprocess.run(
        ["git", "-C", str(REPO), "show", f"{PREVIOUS_REF}:{rel_path}"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=60,
    )
    if proc.returncode != 0:
        return None
    return proc.stdout


def verify_050_full(root: Path) -> None:
    version_dir = root / LATEST_VERSION
    markers = marker_set(root, LATEST_VERSION)
    check(markers == sorted(EXPECTED_05_COMPONENTS),
          f"0.5.0 markers mismatch: {markers}")

    compiler = version_dir / "bin" / "nifec.exe"
    check_mz(compiler, "0.5.0 compiler")
    check(compiler.stat().st_size > 1_000_000,
          f"0.5.0 compiler unexpectedly small: {compiler.stat().st_size}")

    repo_libs = sorted(p.name for p in (REPO / "lib").glob("*.nife"))
    installed_libs = sorted(p.name for p in (version_dir / "share" / "nife" / "lib").glob("*.nife"))
    check(installed_libs == repo_libs,
          f"0.5.0 libraries mismatch: {installed_libs} != {repo_libs}")
    for name in repo_libs:
        installed = version_dir / "share" / "nife" / "lib" / name
        expected = (REPO / "lib" / name).read_bytes()
        check(installed.read_bytes() == expected,
              f"0.5.0 library content differs from worktree: {name}")

    repo_examples = sorted(p.name for p in (REPO / "examples").glob("*.nife"))
    installed_examples = sorted(
        p.name for p in (version_dir / "share" / "nife" / "examples").glob("*.nife"))
    check(installed_examples == repo_examples,
          f"0.5.0 examples mismatch: {installed_examples} != {repo_examples}")
    for name in repo_examples:
        installed = version_dir / "share" / "nife" / "examples" / name
        expected = (REPO / "examples" / name).read_bytes()
        check(installed.read_bytes() == expected,
              f"0.5.0 example content differs from worktree: {name}")

    for shader in ("vulkan.frag", "vulkan.vert"):
        installed = version_dir / "share" / "nife" / "shaders" / shader
        check(installed.is_file(), f"0.5.0 shader missing: {shader}")
        check(installed.read_bytes() == (REPO / "shaders" / shader).read_bytes(),
              f"0.5.0 shader content differs from worktree: {shader}")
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
          "0.5.0 docs README.md does not look like the Nife README")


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
    listing = proc.stdout.replace("\r", "")
    lines = [line.strip() for line in listing.splitlines()]
    check("0.5.0 (Latest)" in lines, f"--list missing 0.5.0 (Latest):\n{listing}")
    check("0.4.0" in lines, f"--list missing 0.4.0:\n{listing}")
    idx052 = lines.index("0.5.0 (Latest)")
    idx04 = lines.index("0.4.0")
    comps_05 = [line.split()[0] for line in lines[idx052 + 1:idx04] if line]
    comps_04 = [line.split()[0] for line in lines[idx04 + 1:] if line]
    check(comps_05 == EXPECTED_05_COMPONENTS,
          f"--list 0.5.0 components wrong: {comps_05}")
    check(comps_04 == EXPECTED_04_COMPONENTS,
          f"--list 0.4.0 components wrong: {comps_04}")
    ok("--list prints both releases and their components")

    # Empty status.
    proc = harness.cli_ok(installer, "--status", root_win)
    verify_status(root_win, proc.stdout, "", {
        "0.5.0": [], "0.4.0": [],
    })
    ok("--status reports an empty root")

    # Install all 0.5.0 components.
    proc = harness.cli_ok(
        installer, "--install", root_win, LATEST_VERSION,
        "compiler,libraries,examples,engine,docs",
    )
    check("Installed Nife 0.5.0" in proc.stdout.replace("\r", ""),
          f"unexpected --install output: {proc.stdout!r}")
    verify_050_full(root)
    ok("0.5.0 installed; payload files and markers match expected worktree files")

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
    verify_050_full(root)
    check(read_default(root) == "0.5.0",
          f"installing 0.4.0 changed default to {read_default(root)!r}")
    check(default_copy.read_bytes() == (root / "0.5.0" / "bin" / "nifec.exe").read_bytes(),
          "default copy changed after installing 0.4.0")
    verify_nifec_version(harness, default_copy, "0.5.0")
    ok("0.4.0 compiler+libraries installed and validated via --help; both versions coexist")

    # Status with both versions.
    proc = harness.cli_ok(installer, "--status", root_win)
    verify_status(root_win, proc.stdout, "0.5.0", {
        "0.5.0": EXPECTED_05_COMPONENTS,
        "0.4.0": ["compiler", "libraries"],
    })
    ok("--status reports both installed versions and default")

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
        "0.5.0": EXPECTED_05_COMPONENTS,
        "0.4.0": ["compiler", "libraries"],
    })
    proc = harness.cli_ok(installer, "--default", root_win, LATEST_VERSION)
    check("Default version set to 0.5.0" in proc.stdout.replace("\r", ""),
          f"unexpected --default output: {proc.stdout!r}")
    check(read_default(root) == "0.5.0", "default file was not updated to 0.5.0")
    check(default_copy.read_bytes() == (root / "0.5.0" / "bin" / "nifec.exe").read_bytes(),
          "default copy does not match 0.5.0 compiler")
    verify_nifec_version(harness, default_copy, "0.5.0")
    ok("--default switches the default file and <root>\\bin\\nifec.exe copy")

    # Modify 0.5.0: remove engine, then restore it.
    proc = harness.cli_ok(installer, "--install", root_win, LATEST_VERSION,
                          "compiler,libraries,examples,docs")
    check("Modified Nife 0.5.0" in proc.stdout.replace("\r", ""),
          f"unexpected modify output: {proc.stdout!r}")
    check(marker_set(root, LATEST_VERSION) == sorted(
        ["compiler", "libraries", "examples", "docs"]),
        f"modify remove did not update markers: {marker_set(root, LATEST_VERSION)}")
    check(not (root / "0.5.0" / "engine").exists(),
          "removed engine directory still exists")
    check((root / "0.5.0" / "share" / "nife" / "lib" / "Graphics.nife").is_file(),
          "modify removed unrelated libraries")
    proc = harness.cli_ok(installer, "--status", root_win)
    verify_status(root_win, proc.stdout, "0.5.0", {
        "0.5.0": ["compiler", "libraries", "examples", "docs"],
        "0.4.0": ["compiler", "libraries"],
    })
    proc = harness.cli_ok(installer, "--install", root_win, LATEST_VERSION,
                          "compiler,libraries,examples,engine,docs")
    check("Modified Nife 0.5.0" in proc.stdout.replace("\r", ""),
          f"unexpected modify output: {proc.stdout!r}")
    verify_050_full(root)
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
    harness.cli_ok(installer, "--default", root_win, LATEST_VERSION)
    check(read_default(root) == LATEST_VERSION, "failed to restore default 0.5.0")
    ok("removing a default version's compiler clears the default copy; reinstall auto-defaults")

    # Repair overwrites deleted files and restores the default copy.
    deleted_lib = root / "0.5.0" / "share" / "nife" / "lib" / "Graphics.nife"
    deleted_engine = root / "0.5.0" / "engine" / "NifeEngine.exe"
    deleted_default = root / "bin" / "nifec.exe"
    deleted_lib.unlink()
    deleted_engine.unlink()
    deleted_default.unlink()
    proc = harness.cli_ok(installer, "--repair", root_win, LATEST_VERSION)
    check("Repaired Nife 0.5.0" in proc.stdout.replace("\r", ""),
          f"unexpected --repair output: {proc.stdout!r}")
    check(deleted_lib.is_file() and
          deleted_lib.read_bytes() == (REPO / "lib" / "Graphics.nife").read_bytes(),
          "repair did not restore Graphics.nife")
    check_mz(deleted_engine, "repaired NifeEngine.exe")
    check(deleted_default.is_file() and
          deleted_default.read_bytes() == (root / "0.5.0" / "bin" / "nifec.exe").read_bytes(),
          "repair did not restore the default compiler copy")
    check(marker_set(root, LATEST_VERSION) == sorted(EXPECTED_05_COMPONENTS),
          "repair altered installed markers")
    ok("--repair re-extracts installed components and restores the default copy")

    # PATH must still contain the root bin directory only once.
    verify_path_registry(harness, root_win)

    # Uninstall default 0.5.0: removes files, markers and default copy; 0.4.0 stays.
    proc = harness.cli_ok(installer, "--uninstall", root_win, LATEST_VERSION)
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
    verify_status(root_win, proc.stdout, "", {"0.5.0": [], "0.4.0": []})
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
        if default_root.exists():
            shutil.rmtree(default_root)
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
        # (click_client re-reads geometry and scales from it on every click.)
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
            refresh_geometry()
            scale = geometry["WIDTH"] / 1040.0
            scale_h = geometry["HEIGHT"] / 700.0
            sx = geometry["X"] + int(round(cx * scale))
            sy = geometry["Y"] + int(round(cy * scale_h))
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

        # Click Install for the preselected 0.5.0 components.
        click_and_wait(
            954, 642,
            lambda: all(marker_exists(LATEST_VERSION, comp)
                        for comp in EXPECTED_05_COMPONENTS)
            and (default_root / ".default").is_file()
            and (default_root / "bin" / "nifec.exe").is_file()
            and (default_root / LATEST_VERSION / "bin" / "nifec.exe").is_file(),
            "GUI 0.5.0 install to finish",
        )
        time.sleep(0.6)
        screenshot("installed")
        verify_050_full(default_root)
        check(read_default(default_root) == LATEST_VERSION,
              f"GUI install default was {read_default(default_root)!r}")
        check((default_root / "bin" / "nifec.exe").read_bytes() ==
              (default_root / LATEST_VERSION / "bin" / "nifec.exe").read_bytes(),
              "GUI default compiler copy does not match installed 0.5.0 compiler")
        print(f"  [gui] installed root: {default_root}", flush=True)
        ok("GUI click Install installed 0.5.0 with default copy and embedded payload")

        # Select 0.4.0 in the sidebar, untick Examples and shaders, click Install.
        click_client(126, 256)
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
        verify_050_full(default_root)
        check(read_default(default_root) == LATEST_VERSION,
              "GUI 0.4.0 install unexpectedly changed the default")
        check((default_root / "bin" / "nifec.exe").read_bytes() ==
              (default_root / LATEST_VERSION / "bin" / "nifec.exe").read_bytes(),
              "GUI 0.4.0 install changed the 0.5.0 default copy")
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
