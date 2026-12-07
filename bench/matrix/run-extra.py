"""Calibrate the wall clock, then run restart, paired-toggle, and pairing-atomicity probes."""

import gzip
from pathlib import Path
import random
import subprocess
import sys

out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
for block in range(9):
    cells = [
        (tech, mode, n)
        for tech in ("dc", "xr")
        for mode, n in [
            ("burst", 1),
            ("pairs", 0),
            ("pairs", 1),
            ("pairs", 3),
            ("pairing", 1),
            ("pairing", 3),
        ]
    ]
    random.Random(7123 + block).shuffle(cells)
    if block == 0:
        cells.append(("dc", "clock", 0))
    for tech, mode, n in cells:
        result = subprocess.run(
            ["./toggle", tech, mode, str(n), str(block)],
            check=True,
            stdout=subprocess.PIPE,
            timeout=60,
        )
        with gzip.open(out / f"{block}-{tech}-{mode}-{n}.csv.gz", "wb") as stream:
            stream.write(result.stdout)
    print(f"Completed extra block {block + 1}", flush=True)
