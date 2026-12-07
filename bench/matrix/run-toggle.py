"""Run independently seeded blocks. Each cell starts a fresh process."""

import argparse
import gzip
import random
import subprocess
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("output", type=Path)
parser.add_argument("--blocks", type=int, default=9)
args = parser.parse_args()
args.output.mkdir(parents=True, exist_ok=True)
for block in range(args.blocks):
    cells = [
        (tech, experiment, callers)
        for tech in ("dc", "xr")
        for experiment in ("isolated", "visible", "rates")
        for callers in (0, 1, 3)
        if callers or experiment == "isolated"
    ]
    random.Random(2197 + block).shuffle(cells)
    for tech, experiment, callers in cells:
        repetitions = block if experiment == "rates" else (60 if callers == 0 else 16)
        path = args.output / f"{block}-{tech}-{experiment}-{callers}.csv.gz"
        result = subprocess.run(
            ["./toggle", tech, experiment, str(callers), str(repetitions)],
            check=True,
            stdout=subprocess.PIPE,
            timeout=60,
        )
        with gzip.open(path, "wb") as sink:
            sink.write(result.stdout)
    print(f"Completed toggle block {block + 1}", flush=True)
