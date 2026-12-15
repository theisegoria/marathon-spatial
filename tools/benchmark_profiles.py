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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--executable", required=True, type=pathlib.Path)
    parser.add_argument("--output", required=True, type=pathlib.Path)
    parser.add_argument("--sources", type=int, nargs="+", default=[16, 32, 64, 96, 128])
    parser.add_argument("--iterations", type=int, default=3000)
    parser.add_argument("--repeats", type=int, default=3)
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
        for profile in ("direct", "overflow", "reflections", "stereo"):
            for block in (128, 256):
                for sources in args.sources:
                    for repeat in range(args.repeats):
                        invocation = [str(executable), "--profile", profile, "--block", str(block),
                                      "--sources", str(sources), "--iterations", str(args.iterations)]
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
    print(args.output)


if __name__ == "__main__":
    main()
