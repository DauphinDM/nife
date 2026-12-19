#!/usr/bin/env python3
"""Head-to-head Nife vs Rust benchmark harness for representative fixtures.

Compiles each selected Nife fixture and its hand-written Rust std equivalent
with `rustc -O`, measures cold compile median, warm run median, binary size
(default and `-C strip=symbols` for Rust), and verifies exact stdout parity
plus fixture-expected stdout and output artifacts (example-tone WAV hash).
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TIMEOUT_SECONDS = 120

CASES = [
    {
        "name": "loop",
        "nife": "tests/bench/loop.nife",
        "expected_stdout": "1895130624",
        "notes": "Rust LLVM auto-vectorizes; Nife uses scalar loop. Bound is black_boxed in Rust so loop is not folded.",
    },
    {
        "name": "fib",
        "nife": "tests/bench/fib.nife",
        "expected_stdout": "2178309",
        "notes": "Same naive exponential recursion; input is black_boxed in Rust to keep runtime evaluation.",
    },
    {
        "name": "add",
        "nife": "tests/bench/add.nife",
        "expected_stdout": "0",
        "notes": "Rust inlines Add and black_box keeps the 50M loop from collapsing to t=n; Nife emits loop.",
    },
    {
        "name": "cond",
        "nife": "tests/bench/cond.nife",
        "expected_stdout": "5000000",
        "notes": "Rust LLVM auto-vectorizes the condition mask; Nife stays scalar.",
    },
    {
        "name": "divpow",
        "nife": "tests/bench/divpow.nife",
        "expected_stdout": "-1250000\n250000000\n-878906250",
        "notes": "Signed/unsigned constant division and modulo by powers of two.",
    },
    {
        "name": "magicdiv64",
        "nife": "tests/bench/magicdiv64.nife",
        "expected_stdout": "789424090",
        "notes": "64-bit constant divide/modulo by 97 and 1000 in a wrapping LCG loop.",
    },
    {
        "name": "strlen",
        "nife": "tests/bench/strlen.nife",
        "expected_stdout": "43008",
        "notes": "Both use a constant 72-byte literal length; black_box prevents Rust collapsing sum to n*len.",
    },
    {
        "name": "buffer",
        "nife": "tests/bench/buffer.nife",
        "expected_stdout": "510000000",
        "notes": "Rust Vec<u8> with black_box barrier between fill and sum (LLVM vectorizes sum); Nife bounds-checked Buffer.",
    },
    {
        "name": "bytescopy",
        "nife": "tests/bench/bytescopy.nife",
        "expected_stdout": "60",
        "notes": "Rust slice copy_from_slice/copy_within (memcpy/memmove); Nife Bytes.Copy/Bytes.Move.",
    },
    {
        "name": "jsonlit",
        "nife": "tests/bench/jsonlit.nife",
        "expected_stdout": "true",
        "notes": "Rust recursive-descent validator vs Nife Json.IsValidBytes with native string/number scans; validation only.",
    },
    {
        "name": "base64",
        "nife": "tests/bench/base64.nife",
        "expected_stdout": "0",
        "notes": "Scalar Rust table-driven codec vs Nife Base64 wrapper over native base64 encode/decode.",
    },
    {
        "name": "hex",
        "nife": "tests/bench/hex.nife",
        "expected_stdout": "0",
        "notes": "Scalar Rust table-driven codec vs Nife Hex wrapper over native hex encode/decode.",
    },
    {
        "name": "sort",
        "nife": "tests/bench/sort.nife",
        "expected_stdout": "41260",
        "notes": "Rust Vec::sort_unstable (comparison sort) vs Nife Sort.Ascending 3-pass 11-bit LSD radix sort on packed i32 buffer.",
    },
    {
        "name": "stats",
        "nife": "tests/bench/stats.nife",
        "expected_stdout": "2147483647",
        "notes": "Same min/max, exact i64 mean and compensated variance order; Rust Vec<i32> vs Nife native SSE2 Buffer summaries.",
    },
    {
        "name": "example-tone",
        "nife": "examples/tone.nife",
        "expected_stdout": "",
        "notes": "Same triangle-wave synthesis and 44-byte WAV header; pure std Rust writes the same 132344-byte WAV hash.",
        "artifact": {
            "name": "tone.wav",
            "bytes": 132344,
            "sha256": "078861f36ab809ab049fb0bb9a361c7d424a8cede4fff874fac67b4d98e16c82",
        },
    },
]


def run_subprocess(
    cmd: list[str], cwd: Path, timeout: int = TIMEOUT_SECONDS
) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(
        cmd, cwd=cwd, capture_output=True, timeout=timeout, check=False
    )


def hash_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def compile_nife(
    nifec: Path, source: Path, exe: Path, work_dir: Path, compile_runs: int
) -> tuple[list[float], int]:
    times: list[float] = []
    for _ in range(compile_runs):
        if exe.exists():
            exe.unlink()
        start = time.perf_counter()
        built = run_subprocess(
            [str(nifec), "--target", "linux-x64", "-o", str(exe), str(source)],
            work_dir,
        )
        elapsed = time.perf_counter() - start
        if built.returncode != 0:
            raise RuntimeError(
                f"nife compile failed ({built.returncode}): "
                f"{built.stderr.decode('utf-8', 'replace')[:1000]}"
            )
        if not exe.is_file():
            raise RuntimeError(f"nifec did not create {exe}")
        times.append(elapsed)
    return times, exe.stat().st_size


def compile_rust(
    rustc: str,
    source: Path,
    exe: Path,
    work_dir: Path,
    compile_runs: int,
) -> tuple[list[float], int, int]:
    times: list[float] = []
    base_cmd = [rustc, "-O", "--edition=2021"]
    for _ in range(compile_runs):
        if exe.exists():
            exe.unlink()
        start = time.perf_counter()
        built = run_subprocess(
            [*base_cmd, "-o", str(exe), str(source)], work_dir
        )
        elapsed = time.perf_counter() - start
        if built.returncode != 0:
            raise RuntimeError(
                f"rustc compile failed ({built.returncode}): "
                f"{built.stderr.decode('utf-8', 'replace')[:1000]}"
            )
        if not exe.is_file():
            raise RuntimeError(f"rustc did not create {exe}")
        times.append(elapsed)

    stripped_exe = work_dir / "app_strip"
    if stripped_exe.exists():
        stripped_exe.unlink()
    stripped = run_subprocess(
        [*base_cmd, "-C", "strip=symbols", "-o", str(stripped_exe), str(source)],
        work_dir,
    )
    if stripped.returncode != 0:
        raise RuntimeError(
            f"rustc -C strip=symbols compile failed ({stripped.returncode}): "
            f"{stripped.stderr.decode('utf-8', 'replace')[:1000]}"
        )
    if not stripped_exe.is_file():
        raise RuntimeError(f"rustc did not create stripped binary {stripped_exe}")
    return times, exe.stat().st_size, stripped_exe.stat().st_size


def execute_case_side(
    side: str,
    exe: Path,
    base_dir: Path,
    case: dict,
    runs: int,
    warmup: int,
) -> dict:
    run_dir = base_dir / "run"
    run_dir.mkdir(parents=True, exist_ok=True)
    artifact_spec = case.get("artifact")
    artifact_path = run_dir / artifact_spec["name"] if artifact_spec else None

    def execute_once() -> tuple[float, bytes, bytes | None]:
        if artifact_path is not None and artifact_path.exists():
            artifact_path.unlink()
        argv = [str(exe)]
        if artifact_path is not None:
            argv.append(str(artifact_path))
        start = time.perf_counter()
        result = run_subprocess(argv, run_dir)
        elapsed = time.perf_counter() - start
        if result.returncode != 0:
            raise RuntimeError(
                f"{side} run exited {result.returncode}: "
                f"{result.stderr.decode('utf-8', 'replace')[:1000]}"
            )
        artifact = None
        if artifact_path is not None:
            if not artifact_path.is_file():
                raise RuntimeError(f"{side} missing output artifact {artifact_path}")
            artifact = artifact_path.read_bytes()
            if len(artifact) != artifact_spec["bytes"]:
                raise RuntimeError(
                    f"{side} artifact size {len(artifact)} bytes, "
                    f"expected {artifact_spec['bytes']}"
                )
            digest = hash_bytes(artifact)
            if digest != artifact_spec["sha256"]:
                raise RuntimeError(
                    f"{side} artifact sha256 {digest}, "
                    f"expected {artifact_spec['sha256']}"
                )
        return elapsed, result.stdout, artifact

    for _ in range(warmup):
        execute_once()

    run_times: list[float] = []
    stdout_values: list[bytes] = []
    artifact_digests: list[str] = []
    artifact_sizes: list[int] = []
    for _ in range(runs):
        elapsed, stdout, artifact = execute_once()
        run_times.append(elapsed)
        stdout_values.append(stdout)
        if artifact is not None:
            artifact_digests.append(hash_bytes(artifact))
            artifact_sizes.append(len(artifact))

    if len(set(stdout_values)) > 1:
        raise RuntimeError(f"{side} produced nondeterministic stdout")
    if len(set(artifact_digests)) > 1 or len(set(artifact_sizes)) > 1:
        raise RuntimeError(f"{side} produced nondeterministic artifact")

    stdout = stdout_values[0]
    expected = case.get("expected_stdout")
    if expected is not None:
        actual_text = stdout.decode("utf-8", "replace").strip()
        if actual_text != expected:
            raise RuntimeError(
                f"{side} stdout {actual_text!r}, expected {expected!r}"
            )

    row = {
        "run_ms_median": round(statistics.median(run_times) * 1000, 3),
        "run_ms_min": round(min(run_times) * 1000, 3),
        "run_ms_max": round(max(run_times) * 1000, 3),
        "stdout": stdout.decode("utf-8", "replace"),
        "stdout_sha256": hash_bytes(stdout),
    }
    if artifact_digests:
        row["artifact_bytes"] = artifact_sizes[0]
        row["artifact_sha256"] = artifact_digests[0]
    return row


def measure_case(
    case: dict,
    nifec: Path,
    rustc: str,
    root: Path,
    work: Path,
    runs: int,
    warmup: int,
    compile_runs: int,
) -> dict:
    name = case["name"]
    nife_source = root / case["nife"]
    rust_source = root / "tests" / "bench" / "rust" / f"{name}.rs"
    for label, path in (("nife source", nife_source), ("rust source", rust_source)):
        if not path.is_file():
            raise RuntimeError(f"missing {label}: {path}")

    nife_dir = work / name / "nife"
    rust_dir = work / name / "rust"
    nife_dir.mkdir(parents=True, exist_ok=True)
    rust_dir.mkdir(parents=True, exist_ok=True)

    nife_compile_times, nife_binary_bytes = compile_nife(
        nifec, nife_source, nife_dir / "app", nife_dir, compile_runs
    )
    rust_compile_times, rust_binary_bytes, rust_stripped_bytes = compile_rust(
        rustc, rust_source, rust_dir / "app", rust_dir, compile_runs
    )

    nife_row = execute_case_side(
        "nife", nife_dir / "app", nife_dir, case, runs, warmup
    )
    rust_row = execute_case_side(
        "rust", rust_dir / "app", rust_dir, case, runs, warmup
    )

    if nife_row["stdout_sha256"] != rust_row["stdout_sha256"]:
        raise RuntimeError(
            f"stdout mismatch: nife={nife_row['stdout']!r} rust={rust_row['stdout']!r}"
        )
    if case.get("artifact"):
        if nife_row.get("artifact_sha256") != rust_row.get("artifact_sha256"):
            raise RuntimeError(
                f"artifact mismatch: nife={nife_row.get('artifact_sha256')} "
                f"rust={rust_row.get('artifact_sha256')}"
            )

    nife_row.update(
        {
            "compile_ms_median": round(statistics.median(nife_compile_times) * 1000, 3),
            "compile_ms_min": round(min(nife_compile_times) * 1000, 3),
            "binary_bytes": nife_binary_bytes,
        }
    )
    rust_row.update(
        {
            "compile_ms_median": round(statistics.median(rust_compile_times) * 1000, 3),
            "compile_ms_min": round(min(rust_compile_times) * 1000, 3),
            "binary_bytes": rust_binary_bytes,
            "stripped_binary_bytes": rust_stripped_bytes,
        }
    )
    return {
        "name": name,
        "nife_source": case["nife"],
        "rust_source": f"tests/bench/rust/{name}.rs",
        "notes": case.get("notes", ""),
        "nife": nife_row,
        "rust": rust_row,
    }


def geometric_mean(values: list[float]) -> float | None:
    if not values or any(v <= 0 for v in values):
        return None
    return math.exp(sum(math.log(v) for v in values) / len(values))


def print_table(rows: list[dict]) -> None:
    header = (
        f"{'case':16} {'Nife cmp':>9} {'Rust cmp':>9} {'cmp x':>7} "
        f"{'Nife run':>9} {'Rust run':>9} {'run x':>7} "
        f"{'Nife B':>8} {'Rust B':>9} {'strip B':>9}"
    )
    print(header)
    print("-" * len(header))
    for row in rows:
        nife = row["nife"]
        rust = row["rust"]
        compile_x = rust["compile_ms_median"] / nife["compile_ms_median"]
        run_x = nife["run_ms_median"] / rust["run_ms_median"]
        print(
            f"{row['name']:16} "
            f"{nife['compile_ms_median']:9.2f} {rust['compile_ms_median']:9.2f} "
            f"{compile_x:7.1f} "
            f"{nife['run_ms_median']:9.3f} {rust['run_ms_median']:9.3f} "
            f"{run_x:7.2f} "
            f"{nife['binary_bytes']:8d} {rust['binary_bytes']:9d} "
            f"{rust['stripped_binary_bytes']:9d}"
        )


def build_summary(rows: list[dict]) -> dict:
    compile_ratios = [
        row["rust"]["compile_ms_median"] / row["nife"]["compile_ms_median"]
        for row in rows
    ]
    run_ratios = [
        row["nife"]["run_ms_median"] / row["rust"]["run_ms_median"] for row in rows
    ]
    size_ratios = [
        row["rust"]["binary_bytes"] / row["nife"]["binary_bytes"] for row in rows
    ]
    strip_ratios = [
        row["rust"]["stripped_binary_bytes"] / row["nife"]["binary_bytes"]
        for row in rows
    ]
    rust_faster = sum(1 for ratio in run_ratios if ratio > 1.05)
    nife_faster = sum(1 for ratio in run_ratios if ratio < 0.95)
    ties = len(rows) - rust_faster - nife_faster
    return {
        "cases": len(rows),
        "compile_ratio_geomean_rust_over_nife": geometric_mean(compile_ratios),
        "run_ratio_geomean_nife_over_rust": geometric_mean(run_ratios),
        "binary_ratio_geomean_rust_over_nife": geometric_mean(size_ratios),
        "stripped_binary_ratio_geomean_rust_over_nife": geometric_mean(strip_ratios),
        "rust_runtime_faster_cases": rust_faster,
        "nife_runtime_faster_cases": nife_faster,
        "runtime_tie_cases": ties,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--nifec",
        type=Path,
        default=None,
        help="path to nifec (default: <root>/build/nifec, i.e. ../build/nifec from tests/)",
    )
    parser.add_argument("--rustc", default="rustc", help="rustc executable")
    parser.add_argument("--runs", type=int, default=11)
    parser.add_argument("--warmup", type=int, default=2)
    parser.add_argument("--compile-runs", type=int, default=3)
    parser.add_argument("--json", type=Path, help="write JSON report to this path")
    parser.add_argument(
        "--filter", default="", help="comma-separated case name substrings"
    )
    parser.add_argument("--root", type=Path, default=ROOT, help="repository root")
    parser.add_argument("--list", action="store_true", help="list selected cases")
    args = parser.parse_args()

    if args.runs < 1 or args.compile_runs < 1 or args.warmup < 0:
        parser.error("--runs and --compile-runs must be >= 1; --warmup must be >= 0")

    root = args.root.expanduser().resolve()
    nifec = (
        args.nifec.expanduser().resolve()
        if args.nifec is not None
        else root / "build" / "nifec"
    )
    rustc_arg = args.rustc
    rustc = (
        str(Path(rustc_arg).expanduser().resolve())
        if "/" in rustc_arg
        else (shutil.which(rustc_arg) or rustc_arg)
    )

    cases = list(CASES)
    if args.filter:
        filters = [part.strip() for part in args.filter.split(",") if part.strip()]
        cases = [
            case
            for case in cases
            if any(token in case["name"] for token in filters)
        ]
    if args.list:
        for case in cases:
            print(case["name"])
        return 0
    if not cases:
        print("rust parity: no cases matched filter", file=sys.stderr)
        return 2
    if not nifec.is_file():
        print(f"nifec not found: {nifec}", file=sys.stderr)
        return 2
    if not Path(rustc).is_file() and shutil.which(rustc) is None:
        print(f"rustc not found: {rustc}", file=sys.stderr)
        return 2

    nife_version = subprocess.run(
        [str(nifec), "--version"], capture_output=True, text=True, check=False
    )
    nife_version_text = (
        nife_version.stdout.strip() if nife_version.returncode == 0 else "unknown"
    )
    rust_version = subprocess.run(
        [rustc, "--version"], capture_output=True, text=True, check=False
    )
    rust_version_text = (
        rust_version.stdout.strip() if rust_version.returncode == 0 else "unknown"
    )

    base = Path("/tmp/opencode")
    work = Path(
        tempfile.mkdtemp(
            prefix="nife-rust-parity-", dir=str(base) if base.is_dir() else None
        )
    )
    rows: list[dict] = []
    errors: list[dict] = []
    try:
        for case in cases:
            try:
                row = measure_case(
                    case,
                    nifec,
                    rustc,
                    root,
                    work,
                    args.runs,
                    args.warmup,
                    args.compile_runs,
                )
            except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
                errors.append({"name": case["name"], "error": str(exc)})
                print(f"{case['name']:16} FAILED: {exc}", flush=True)
                continue
            rows.append(row)
            nife = row["nife"]
            rust = row["rust"]
            print(
                f"{row['name']:16} "
                f"compile nife={nife['compile_ms_median']:.2f}ms "
                f"rust={rust['compile_ms_median']:.2f}ms  "
                f"run nife={nife['run_ms_median']:.3f}ms "
                f"rust={rust['run_ms_median']:.3f}ms  "
                f"bin nife={nife['binary_bytes']}B "
                f"rust={rust['binary_bytes']}B "
                f"strip={rust['stripped_binary_bytes']}B",
                flush=True,
            )
    finally:
        shutil.rmtree(work, ignore_errors=True)

    if rows:
        print()
        print_table(rows)
        summary = build_summary(rows)
        print()
        print(
            "ratio legend: cmp x = Rust compile / Nife compile (>1 means Nife compiles faster); "
            "run x = Nife run / Rust run (>1 means Rust runs faster)"
        )
        noted = [row for row in rows if row.get("notes")]
        if noted:
            print("algorithm notes:")
            for row in noted:
                print(f"  {row['name']}: {row['notes']}")
        print(
            f"summary: {summary['cases']} cases; "
            f"runtime faster: Rust {summary['rust_runtime_faster_cases']}, "
            f"Nife {summary['nife_runtime_faster_cases']}, "
            f"tie {summary['runtime_tie_cases']}; "
            f"geomean ratios Rust/Nife: "
            f"compile={summary['compile_ratio_geomean_rust_over_nife']:.2f}x, "
            f"run={1 / summary['run_ratio_geomean_nife_over_rust']:.2f}x, "
            f"binary={summary['binary_ratio_geomean_rust_over_nife']:.2f}x, "
            f"stripped={summary['stripped_binary_ratio_geomean_rust_over_nife']:.2f}x"
        )
    else:
        summary = {}

    if errors:
        print(f"\nFAILED ({len(errors)}):", file=sys.stderr)
        for item in errors:
            print(f"  {item['name']}: {item['error']}", file=sys.stderr)

    report = {
        "nifec": str(nifec),
        "nife_version": nife_version_text,
        "rustc": rustc,
        "rust_version": rust_version_text,
        "platform": platform.platform(),
        "machine": platform.machine(),
        "python": platform.python_version(),
        "root": str(root),
        "runs": args.runs,
        "warmup": args.warmup,
        "compile_runs": args.compile_runs,
        "results": rows,
        "summary": summary,
        "errors": errors,
    }
    if args.json:
        target = args.json.expanduser().resolve()
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        print(f"wrote {target}")

    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
