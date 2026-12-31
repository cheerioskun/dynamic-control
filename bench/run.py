#!/usr/bin/env python3
"""Measure calls and single-function toggle pairs in randomized blocks."""

import argparse
import json
from pathlib import Path
import random
import statistics
import subprocess

ROOT = Path(__file__).resolve().parents[1]
SHUNT_MODES = ("baseline", "unhooked", "hooked", "toggle")
XRAY_MODES = ("xray-unhooked", "xray-hooked", "xray-toggle")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=ROOT / "build/bench/shunt_bench")
    parser.add_argument("--xray-binary", type=Path, default=ROOT / "build/bench/shunt_xray_bench")
    parser.add_argument("--repetitions", type=int, default=7)
    parser.add_argument("--min-time", default="0.2s")
    parser.add_argument("--output", type=Path, help="Save every timed iteration group as JSON")
    args = parser.parse_args()
    if args.repetitions < 1:
        parser.error("repetitions must be positive")

    cases = [(mode, args.binary) for mode in SHUNT_MODES]
    if args.xray_binary.is_file():
        cases.extend((mode, args.xray_binary) for mode in XRAY_MODES)

    samples = {mode: [] for mode, _ in cases}
    rng = random.Random(0)
    records = []
    for block in range(args.repetitions):
        order = list(cases)
        rng.shuffle(order)
        for mode, binary in order:
            result = subprocess.run(
                [str(binary.resolve()), f"--shunt-mode={mode}",
                 f"--benchmark_min_time={args.min_time}", "--benchmark_min_warmup_time=0.05",
                 "--benchmark_format=json"],
                capture_output=True, text=True, check=True)
            rows = [row for row in json.loads(result.stdout)["benchmarks"]
                    if row.get("run_type") == "iteration"]
            if len(rows) != 1 or rows[0].get("error_occurred") or rows[0]["time_unit"] != "ns":
                raise RuntimeError(f"Unexpected benchmark output: {result.stdout}")
            records.append(dict(block=block, mode=mode, **rows[0]))
            samples[mode].append(rows[0]["cpu_time"])
    if args.output:
        args.output.write_text(json.dumps(records, indent=2) + "\n")
    for mode, values in samples.items():
        unit = "enable+disable" if mode.endswith("toggle") else "call"
        print(f"{mode}: {statistics.median(values):.3f} ns/{unit} "
              f"(range {min(values):.3f}–{max(values):.3f})")


if __name__ == "__main__":
    main()
