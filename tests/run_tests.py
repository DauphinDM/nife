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

    shutil.rmtree(temp_root, ignore_errors=True)

    for f in failures:
        print("FAIL:", f)
    print(f"passed={passed} failures={len(failures)} windows_runtime={'yes' if windows_runtime else 'no'}"
          + (f" windows_skipped={skipped_windows}" if skipped_windows else ""))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
