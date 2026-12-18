#!/usr/bin/env python3
"""Offline matrix runner. Does not open a device, build, or change CPU/power settings."""
import argparse
import hashlib
import json
import os
import pathlib
import platform
import subprocess
import time


def command(args):
    result = subprocess.run(args, text=True, capture_output=True, check=False)
    return result.stdout.strip() if result.returncode == 0 else None


def workloads(args):
    if args.compare_reflections:
        profiles = ("reflections", "octave")
        for block in (128, 256):
            for sources in args.sources:
                for repeat in range(args.repeats):
                    for profile in (profiles if repeat % 2 == 0 else profiles[::-1]):
                        yield profile, block, sources, repeat
    else:
        for profile in ("direct", "overflow", "reflections", "stereo"):
            for block in (128, 256):
                for sources in args.sources:
                    for repeat in range(args.repeats):
                        yield profile, block, sources, repeat


def compare_pair(first, second):
    a, b = sorted((first, second), key=lambda run: run["metrics"]["reflection_bands"])
    base, octave = a["metrics"], b["metrics"]
    keys = ("sample_rate", "block_frames", "sources", "hrtf_voice_limit", "reflections_per_source",
            "iterations", "measured_hrtf", "moving_taps")
    if (a["repeat"] != b["repeat"] or any(base[k] != octave[k] for k in keys)
            or (base["profile"], octave["profile"]) != ("reflections", "octave")
            or (base["reflection_bands"], octave["reflection_bands"]) != (3, 8)
            or base["reflection_sources"] != min(base["sources"], base["hrtf_voice_limit"])
            or octave["reflection_sources"] != octave["sources"] or base["median_ms"] <= 0):
        raise ValueError("Mismatched reflection workloads")
    return {**{key: base[key] for key in keys}, "repeat": a["repeat"],
            "first_profile": first["metrics"]["profile"],
            "additional_reflected_sources": octave["reflection_sources"] - base["reflection_sources"],
            "median_delta_ms": octave["median_ms"] - base["median_ms"],
            "median_ratio": octave["median_ms"] / base["median_ms"],
            "p99_delta_ms": octave["p99_ms"] - base["p99_ms"],
            "deadline_miss_delta": octave["deadline_misses"] - base["deadline_misses"],
            "both_within_regression_guard": a["exit_code"] == b["exit_code"] == 0}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--executable", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    parser.add_argument("--sources", type=int, nargs="+", default=[16, 32, 64, 96, 128])
    parser.add_argument("--iterations", type=int, default=3000)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--compare-reflections", action="store_true",
                        help="Pair three-band and eight-band workloads, alternating execution order")
    parser.add_argument("--moving-taps", action="store_true",
                        help="Republish every reflection tap before every block with drifting delay, gains and direction")
    args = parser.parse_args()
    if not 1 <= args.repeats <= 10 or not 100 <= args.iterations <= 100000 or any(n < 1 or n > 128 for n in args.sources):
        parser.error("repeats 1..10, iterations 100..100000, sources 1..128 required")
    if args.output.exists():
        parser.error("output already exists; choose a new evidence file to preserve prior results")
    executable = args.executable.resolve(strict=True)
    root = pathlib.Path(__file__).resolve().parents[1]
    hrtf = pathlib.Path(os.environ.get("MS_TEST_HRTF_DIR", root / "data/hrtf")) / "sadie2_d2_kemar.mshrtf"
    report = {"schema": 1, "created_unix": time.time(), "machine": {
        "platform": platform.platform(), "architecture": platform.machine(),
        "cpu_brand": command(["sysctl", "-n", "machdep.cpu.brand_string"]),
        "model": command(["sysctl", "-n", "hw.model"]),
        "memory_bytes": command(["sysctl", "-n", "hw.memsize"])},
        "revision": command(["git", "-C", str(root), "rev-parse", "HEAD"]),
        "working_tree": command(["git", "-C", str(root), "status", "--porcelain"]),
        "executable_sha256": hashlib.sha256(executable.read_bytes()).hexdigest(),
        "hrtf_sha256": hashlib.sha256(hrtf.read_bytes()).hexdigest() if hrtf.exists() else None,
        "interpretation": "Offline render costs on the reported host only; no automatic M3 claim or production voice-budget change.",
        "runs": []}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    # Exclusive creation protects previous reports; flush every run so interruption preserves completed evidence.
    with args.output.open("x") as destination:
        if args.compare_reflections:
            report["reflection_pairs"] = []
        for profile, block, sources, repeat in workloads(args):
            invocation = [str(executable), "--profile", profile, "--block", str(block),
                          "--sources", str(sources), "--iterations", str(args.iterations)] + (["--moving-taps"] if args.moving_taps else [])
            result = subprocess.run(invocation, text=True, capture_output=True, check=False,
                                    env={**os.environ, "MS_TEST_HRTF_DIR": str(hrtf.parent)})
            records = [line.split("=", 1)[1] for line in result.stdout.splitlines() if line.startswith("MS_BENCHMARK_JSON=")]
            record = {"repeat": repeat, "command": invocation, "exit_code": result.returncode,
                      "stdout": result.stdout, "stderr": result.stderr,
                      "metrics": json.loads(records[-1]) if records else None}
            report["runs"].append(record)
            destination.seek(0); json.dump(report, destination, indent=2); destination.truncate(); destination.flush()
            print(f"{profile} block={block} sources={sources} repeat={repeat} exit={result.returncode}", flush=True)
            if not records:
                raise SystemExit("No benchmark metrics; preserved completed runs and stopping.")
            if args.compare_reflections and len(report["runs"]) % 2 == 0:
                pair = compare_pair(*report["runs"][-2:])
                report["reflection_pairs"].append(pair)
                destination.seek(0)
                json.dump(report, destination, indent=2)
                destination.truncate()
                destination.flush()
                print(f"Octave / three-band median {pair['median_ratio']:.3f}x, "
                      f"p99 delta {pair['p99_delta_ms']:+.3f} ms", flush=True)
    print(args.output)
    if args.compare_reflections and not all(pair["both_within_regression_guard"] for pair in report["reflection_pairs"]):
        raise SystemExit("At least one render exceeded its median guard. Review the saved pairs.")


if __name__ == "__main__":
    main()
