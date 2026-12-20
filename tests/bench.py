#!/usr/bin/env python3
"""Measure generated-program runtime and compile time for Nife."""

from __future__ import annotations

import argparse
import hashlib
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
    ("floatmath", BENCH / "floatmath.nife", [], "9158538323264798720"),
    ("floatops", BENCH / "floatops.nife", [], "6622879761729323008"),
    ("adler", BENCH / "adler.nife", [], "604180008"),
    ("alloc", BENCH / "alloc.nife", [], "13000000"),
    ("mem_frame_baseline", BENCH / "mem_frame_baseline.nife", [], "647204608"),
    ("mem_frame_arena", BENCH / "mem_frame_arena.nife", [], "647204608"),
    ("mem_moves", BENCH / "mem_moves.nife", [], "1481662592"),
    ("mem_view_copy", BENCH / "mem_view_copy.nife", [], "4266347456"),
    ("mem_view_parse", BENCH / "mem_view_parse.nife", [], "4266347456"),
    ("mem_slice_copy", BENCH / "mem_slice_copy.nife", [], "483917824"),
    ("mem_shared_probe", BENCH / "mem_shared_probe.nife", [], "16310623854364927088"),
    ("magicdiv", BENCH / "magicdiv.nife", [], "489209807"),
    ("ppm", BENCH / "ppm.nife", [], "25720138"),
    ("audio", BENCH / "audio.nife", [], "1499834588"),
    ("jsonlit", BENCH / "jsonlit.nife", [], "true"),
    ("magicdiv64", BENCH / "magicdiv64.nife", [], "789424090"),
    ("i64fmt", BENCH / "i64fmt.nife", [], "566513766"),
    ("strcompare", BENCH / "strcompare.nife",
     ["0123456789abcdef" * 16, "0123456789abcdef" * 16, "0123456789abcdef" * 15 + "0123456789abcdeZ"],
     "600000"),
    ("text", BENCH / "text.nife", [], "400000"),
    ("trim", BENCH / "trim.nife", [], "true"),
    ("csv", BENCH / "csv.nife", [], "25200000"),
    ("hex", BENCH / "hex.nife", [], "0"),
    ("ascii", BENCH / "ascii.nife", [], "100000"),
    ("bytescompare", BENCH / "bytescompare.nife", [], "100"),
    ("bytescopy", BENCH / "bytescopy.nife", [], "60"),
    ("numberparse", BENCH / "numberparse.nife", [], "300000"),
    ("smalldecode", BENCH / "smalldecode.nife", [], "1400000"),
    ("textreplace", BENCH / "textreplace.nife", [], "1291520"),
    ("wav", BENCH / "wav.nife", [], "5684320"),
    ("smallencode", BENCH / "smallencode.nife", [], "1600000"),
    ("strtobuf", BENCH / "strtobuf.nife", [], "27392"),
    ("crc32", BENCH / "crc32.nife", [], "3550519002"),
    ("fillrect", BENCH / "fillrect.nife", [], "1193046"),
    ("image", BENCH / "image.nife", [], "767295420"),
    ("resize", BENCH / "resize.nife", [], "618428100"),
    ("sort", BENCH / "sort.nife", [], "41260"),
    ("stats", BENCH / "stats.nife", [], "2147483647"),
    ("collections", BENCH / "collections.nife", [], "266356320"),
    ("endian", BENCH / "endian.nife", [], "1765636213"),
    ("path", BENCH / "path.nife", [], "24100000"),
    ("jsonstr", BENCH / "jsonstr.nife", [], "true"),
    ("line", BENCH / "line.nife", [], "1348146815"),
    ("jsonlookup", BENCH / "jsonlookup.nife", [], "20000"),
    ("url", BENCH / "url.nife", [], "1427200"),
    ("ini", BENCH / "ini.nife", [], "3200"),
    ("varint", BENCH / "varint.nife", [], "1533945"),
    ("datetime", BENCH / "datetime.nife", [], "55592270346"),
]

SINK_FIXTURES = [
    ("intfmt", BENCH / "intfmt.nife", []),
]

EXAMPLE_CASES = [
    ("example-landscape", EXAMPLES / "landscape.nife", "bmp"),
    ("example-terrain", EXAMPLES / "terrain.nife", "ppm"),
    ("example-tone", EXAMPLES / "tone.nife", "wav"),
]

EXAMPLE_ARTIFACTS = {
    "bmp": ("landscape.bmp", 1440054,
            "bed931cd259940d041f4e5fa7ec8fcacfa57d65266a174bf4ce3b46703d7a9bc"),
    "ppm": ("terrain.ppm", 172815,
            "e345a37930f6117179e0455cf4da9c979cb8c6d133857af7367f64c283b3aa62"),
    "wav": ("tone.wav", 132344,
            "078861f36ab809ab049fb0bb9a361c7d424a8cede4fff874fac67b4d98e16c82"),
}


def run(cmd: list[str], cwd: Path, timeout: int = 180) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run(cmd, cwd=cwd, capture_output=True, timeout=timeout)


def build_cases(include_examples: bool) -> list[dict]:
    cases = [
        {"name": name, "source": source, "args": args, "expected": expected,
         "example": False, "sink": False}
        for name, source, args, expected in FIXTURES
    ]
    cases.extend(
        {"name": name, "source": source, "args": args, "expected": None,
         "example": False, "sink": True}
        for name, source, args in SINK_FIXTURES
    )
    if include_examples:
        cases.extend(
            {"name": name, "source": source, "args": [], "expected": None,
             "example": True, "extension": extension, "sink": False}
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
    artifact_path = None
    if case["example"]:
        output = EXAMPLE_ARTIFACTS[case["extension"]][0]
        args.append(str(case_dir / output))
        artifact_path = Path(args[-1])

    def execute():
        if artifact_path is not None and artifact_path.exists():
            artifact_path.unlink()
        if case["sink"]:
            return subprocess.run(
                [str(exe), *args], cwd=case_dir, stdout=subprocess.DEVNULL,
                stderr=subprocess.PIPE, timeout=180,
            )
        return run([str(exe), *args], case_dir)

    for _ in range(warmup):
        result = execute()
        if result.returncode != 0:
            raise RuntimeError(
                f"{case['name']}: warmup exited {result.returncode}: "
                f"{result.stderr.decode('utf-8', 'replace')[:1000]}"
            )

    run_times = []
    outputs = []
    artifact_hashes = []
    artifact_sizes = []
    for _ in range(runs):
        start = time.perf_counter()
        result = execute()
        run_times.append(time.perf_counter() - start)
        if result.returncode != 0:
            raise RuntimeError(
                f"{case['name']}: run exited {result.returncode}: "
                f"{result.stderr.decode('utf-8', 'replace')[:1000]}"
            )
        if case["example"]:
            if not artifact_path.is_file():
                raise RuntimeError(f"{case['name']}: missing output artifact {artifact_path}")
            data = artifact_path.read_bytes()
            _, expected_size, expected_hash = EXAMPLE_ARTIFACTS[case["extension"]]
            digest = hashlib.sha256(data).hexdigest()
            if len(data) != expected_size or digest != expected_hash:
                raise RuntimeError(
                    f"{case['name']}: artifact mismatch: {len(data)} bytes sha256={digest}, "
                    f"expected {expected_size} bytes sha256={expected_hash}"
                )
            artifact_hashes.append(digest)
            artifact_sizes.append(len(data))
        outputs.append("" if case["sink"] else result.stdout.decode("utf-8", "replace").strip())
    expected = case["expected"]
    if expected is not None and any(output != expected for output in outputs):
        raise RuntimeError(f"{case['name']}: expected stdout {expected!r}, got {outputs!r}")
    if len(set(outputs)) > 1:
        raise RuntimeError(f"{case['name']}: nondeterministic output: {outputs!r}")
    if len(set(artifact_hashes)) > 1 or len(set(artifact_sizes)) > 1:
        raise RuntimeError(f"{case['name']}: nondeterministic output artifact")
    result_row = {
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
    if case["example"]:
        result_row["artifact_bytes"] = artifact_sizes[0]
        result_row["artifact_sha256"] = artifact_hashes[0]
    return result_row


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
    base = Path("/tmp/opencode")
    work = Path(tempfile.mkdtemp(prefix="nife-bench-", dir=str(base) if base.is_dir() else None))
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
