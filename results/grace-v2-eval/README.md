# DC Hooks v2 vs. LLVM XRay on Bare-Metal NVIDIA Grace

- **Machine:** `gracegrace1.cc.gatech.edu` — NVIDIA Grace (Neoverse V2, `aarch64`,
  144 CPUs, 64 KiB L1i/L1d per core, 1 MiB L2/core, 228 MiB L3 across 2 NUMA
  nodes), Linux `6.8.0-1067-nvidia-64k`, Slurm allocation `24328`, pinned to
  CPUs 0–3.
- **Compiler:** Ubuntu Clang 18.1.3 (`aarch64-unknown-linux-gnu`), built in
  native ARM64 Ubuntu 24.04 Docker (`-O2`, `DC_MIN_INSTS=5` for main series,
  `DC_MIN_INSTS=1` for supplement) and executed natively on Grace.
- **Date:** December 4, 2026.

## Experiment design

Seven variants (`baseline`, `ptr_far`, `ptr_adj`, `flag_far`, `flag_adj`,
`inline`, `xray`) across seven active-set sizes ($N \in \{1, 16, 64, 256,
1024, 4096, 8192\}$ shuffled targets), disabled and enabled:

- **Steady-state:** 7 randomized blocks, fresh process per cell, 100K warmup +
  2M timed calls per cell (total ns/call including caller/target arithmetic).
  A follow-up campaign (`followup.json`) repeats the large cells across 5 blocks
  and checks ASLR-disabled variance. Hardware counters were unavailable on this
  node (`perf_event_paranoid=4`).
- **Warm toggle latency:** Medians of 80 batches of 16 enable/disable pairs on
  CPU 0 with 0, 1, or 3 active callers on CPUs 1–3 (dummy thread disables
  glibc's single-thread mutex fast path).
- **Per-invocation pairing check:** 20,000 live toggles against 1 and 3 active
  callers, counting missing exits and orphan exits independently per call.
- **Supplement & hardening:** ABI signatures, COMDAT/`linkonce_odr` behavior
  (expected v1 failure vs v2 fix), explicit `musttail` (`-fno-exceptions`), and
  CFI compatibility fixtures.

## Key results

| Variant | Disabled $N=1$ | Disabled $N=1{,}024$ | Disabled $N=8{,}192$ | Enabled $N=1$ | Enabled $N=1{,}024$ | Enabled $N=8{,}192$ |
|---|---:|---:|---:|---:|---:|---:|
| `baseline` | 1.91 ns | 7.62 ns | 11.35 ns | — | — | — |
| `ptr_far` (v1) | 1.93 ns | 10.96 ns | 85.30 ns | 4.12 ns | 17.16 ns | 207.50 ns |
| `flag_adj` (v2) | 1.93 ns | 9.53 ns | **24.64 ns** | **4.42 ns** | **17.42 ns** | 159.94 ns |
| `inline` | 1.92 ns | 8.47 ns | 12.86 ns | 4.42 ns | 18.50 ns | 98.05 ns |
| `xray` | 1.90 ns | 10.84 ns | 64.02 ns | 21.85 ns | 30.74 ns | **49.36 ns** |

- **Toggle latency (1 caller, median / p95):** `flag_adj` **114 / 125 ns** vs
  `xray` **4,035 / 5,747 ns** (~35× faster).
- **Pairing safety (20k live toggles):** Every DC variant recorded **0 missing
  exits, 0 orphan exits** across 5.4M–16.1M calls; `xray` recorded **10,047
  missing / 2 orphan** (1 caller, 26.4M calls) and **2,204 missing / 17,939
  orphan** (3 callers, 74.1M calls).
- **Takeaway:** Layout (`adj` + cold `.text.unlikely` guard) fixes disabled
  scaling at $N=8{,}192$ (85.3 → 24.6 ns, beating XRay's 64.0 ns), and DC wins
  decisively up to $N \approx 1{,}024$ enabled targets. At $N = 8{,}192$
  simultaneously enabled, XRay wins in both the main and follow-up campaigns.

## Files

- `results.json` — Raw main campaign (steady-state, toggle, pairing, extra).
- `summary.json` — Aggregated per-cell medians/min/max across the 7 blocks.
- `followup.json` — 5-block large-$N$ repeat and ASLR-off check.
- `bloat.json`, `layout.json` — ELF section sizes and entry/body/guard offsets.
- `compiler.txt`, `tests.txt`, `validation.txt`, `manifest.json` — Build/run verification metadata.
