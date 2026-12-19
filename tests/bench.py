#!/usr/bin/env python3
"""Measure generated-program runtime and compile time for Nife."""

from __future__ import annotations

import argparse
import json
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BENCH = ROOT / "tests" / "bench"
EXAMPLES = ROOT / "examples"

FIXTURES = [
    ("loop", BENCH / "loop.nife", [], "1895130624"),
    ("fib", BENCH / "fib.nife", [], "2178309"),
    ("buffer", BENCH / "buffer.nife", [], "510000000"),
    ("json", BENCH / "json.nife", [], "true"),
    ("base64", BENCH / "base64.nife", [], "0"),
    ("glob", BENCH / "glob.nife", [], "true"),
    ("strlen", BENCH / "strlen.nife", [], "43008"),
    ("cond", BENCH / "cond.nife", [], "5000000"),
    ("add", BENCH / "add.nife", [], "0"),
    ("utf8", BENCH / "utf8.nife", [], "true"),
    ("divpow", BENCH / "divpow.nife", [], "-1250000\n250000000\n-878906250"),
    ("adler", BENCH / "adler.nife", [], "604180008"),
    ("alloc", BENCH / "alloc.nife", [], "13000000"),
    ("magicdiv", BENCH / "magicdiv.nife", [], "489209807"),
]

EXAMPLE_CASES = [
    ("example-landscape", EXAMPLES / "landscape.nife", "bmp"),
    ("example-terrain", EXAMPLES / "terrain.nife", "ppm"),
    ("example-tone", EXAMPLES / "tone.nife", "wav"),
]


def run(cmd: list[str], cwd: Path, timeout: int = 180) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(cmd, cwd=cwd, capture_output=True, timeout=timeout)


def build_cases(include_examples: bool) -> list[dict]:
    cases = [
        {"name": name, "source": source, "args": args, "expected": expected, "example": False}
        for name, source, args, expected in FIXTURES
    ]
    if include_examples:
        cases.extend(
            {"name": name, "source": source, "args": [], "expected": None,
             "example": True, "extension": extension}
            for name, source, extension in EXAMPLE_CASES
        )
    return cases


def measure_case(
    compiler: Path,
    case: dict,
    work: Path,
    runs: int,
    warmup: int,
    compile_runs: int,
) -> dict:
    case_dir = work / case["name"]
    case_dir.mkdir(parents=True)
    (work / "bin").mkdir(parents=True, exist_ok=True)
    exe = work / "bin" / case["name"]
    compile_times = []
    for _ in range(compile_runs):
        start = time.perf_counter()
        built = run(
            [str(compiler), "--target", "linux-x64", "-o", str(exe), str(case["source"])],
            work,
        )
        compile_times.append(time.perf_counter() - start)
        if built.returncode != 0:
            raise RuntimeError(
                f"{case['name']}: compile failed ({built.returncode}): "
                f"{built.stderr.decode('utf-8', 'replace')[:1000]}"
            )
    if not exe.is_file():
        raise RuntimeError(f"{case['name']}: compiler did not create {exe}")

    args = list(case["args"])
    if case["example"]:
        output = {"bmp": "landscape.bmp", "ppm": "terrain.ppm", "wav": "tone.wav"}
        args.append(str(case_dir / output[case["extension"]]))
    for _ in range(warmup):
        result = run([str(exe), *args], case_dir)
        if result.returncode != 0:
            raise RuntimeError(
                f"{case['name']}: warmup exited {result.returncode}: "
                f"{result.stderr.decode('utf-8', 'replace')[:1000]}"
            )

    run_times = []
    outputs = []
    for _ in range(runs):
        start = time.perf_counter()
        result = run([str(exe), *args], case_dir)
        run_times.append(time.perf_counter() - start)
        if result.returncode != 0:
            raise RuntimeError(
                f"{case['name']}: run exited {result.returncode}: "
                f"{result.stderr.decode('utf-8', 'replace')[:1000]}"
            )
        outputs.append(result.stdout.decode("utf-8", "replace").strip())
    expected = case["expected"]
    if expected is not None and any(output != expected for output in outputs):
        raise RuntimeError(f"{case['name']}: expected stdout {expected!r}, got {outputs!r}")
    if len(set(outputs)) > 1:
        raise RuntimeError(f"{case['name']}: nondeterministic output: {outputs!r}")
    return {
        "name": case["name"],
        "source": str(case["source"].relative_to(ROOT)),
        "compile_ms_median": round(statistics.median(compile_times) * 1000, 3),
        "run_ms_median": round(statistics.median(run_times) * 1000, 3),
        "run_ms_min": round(min(run_times) * 1000, 3),
        "run_ms_max": round(max(run_times) * 1000, 3),
        "runs": runs,
        "warmup": warmup,
        "stdout": outputs[0] if outputs else "",
        "binary_bytes": exe.stat().st_size,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nifec", type=Path, default=ROOT / "build" / "nifec")
    parser.add_argument("--runs", type=int, default=7)
    parser.add_argument("--warmup", type=int, default=2)
    parser.add_argument("--compile-runs", type=int, default=3)
    parser.add_argument("--filter", default="", help="comma-separated case name filters")
    parser.add_argument("--no-examples", action="store_true")
    parser.add_argument("--json", type=Path)
    parser.add_argument("--list", action="store_true")
    args = parser.parse_args()
    compiler = args.nifec.expanduser().resolve()
    cases = build_cases(not args.no_examples)
    if args.filter:
        filters = [part.strip() for part in args.filter.split(",") if part.strip()]
        cases = [case for case in cases if any(f in case["name"] for f in filters)]
    if args.list:
        for case in cases:
            print(case["name"])
        return 0
    if not compiler.is_file():
        print(f"nifec not found: {compiler}", file=sys.stderr)
        return 2
    if not cases:
        print("no benchmark cases matched", file=sys.stderr)
        return 2
    version = subprocess.run([str(compiler), "--version"], capture_output=True, text=True)
    version_text = version.stdout.strip() if version.returncode == 0 else "unknown"
    base = Path("/tmp/opencode") if Path("/tmp/opencode").is_dir() else None
    work = Path(tempfile.mkdtemp(prefix="nife-bench-", dir=str(base) if base else None))
    results = []
    try:
        for case in cases:
            result = measure_case(
                compiler, case, work, args.runs, args.warmup, args.compile_runs
            )
            results.append(result)
            print(
                f"{result['name']:19} "
                f"compile={result['compile_ms_median']:6.2f}ms  "
                f"median={result['run_ms_median']:8.3f}ms  "
                f"min={result['run_ms_min']:8.3f}ms  "
                f"binary={result['binary_bytes']} bytes",
                flush=True,
            )
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
        print(f"benchmark failed: {exc}", file=sys.stderr)
        return 1
    finally:
        shutil.rmtree(work, ignore_errors=True)

    report = {
        "nifec": str(compiler),
        "version": version_text,
        "platform": platform.platform(),
        "machine": platform.machine(),
        "python": platform.python_version(),
        "runs": args.runs,
        "warmup": args.warmup,
        "compile_runs": args.compile_runs,
        "results": results,
    }
    if args.json:
        target = args.json.expanduser().resolve()
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"wrote {target}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
