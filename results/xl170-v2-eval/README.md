# DC Hooks v2 vs. LLVM XRay on Bare-Metal Intel Xeon Broadwell (`xl170`)

- **Machine:** CloudLab `xl170` (`node0.dc-vs-xray.cc-profiler-pg0.utah.cloudlab.us`)
  — Intel Xeon E5-2640 v4 @ 2.40 GHz (Broadwell, `x86_64`, 10 physical cores /
  20 hardware threads, 32 KiB L1i/L1d per core, 256 KiB L2/core, 25 MiB L3),
  Linux `5.15.0-203-generic`, pinned to CPUs 0–3.
- **Compiler:** Ubuntu Clang 18.1.8 (`x86_64-pc-linux-gnu`), `-O2`.
- **Date:** December 4, 2026.

## Experiment design

Same 7-variant matrix (`baseline`, `ptr_far`, `ptr_adj`, `flag_far`, `flag_adj`,
`inline`, `xray`) and protocol as [grace-v2-eval](../grace-v2-eval/README.md):
7 randomized blocks across $N \in \{1, 16, 64, 256, 1024, 4096, 8192\}$ shuffled
targets (2M calls/cell), warm batched toggle latency (0/1/3 callers), 20k-flip
per-invocation pairing audit, 5-block large-$N$ follow-up (`followup.json`), and
hardware PMU profiling (`perf stat`) at $N \in \{256, 4096, 8192\}$
(`perf_matrix.json`).

## Key results

| Variant | Disabled $N=1$ | Disabled $N=1{,}024$ | Disabled $N=8{,}192$ | Enabled $N=1$ | Enabled $N=1{,}024$ | Enabled $N=8{,}192$ |
|---|---:|---:|---:|---:|---:|---:|
| `baseline` | 2.70 ns | 12.69 ns | 23.91 ns | — | — | — |
| `ptr_far` (v1) | 2.71 ns | 14.62 ns | 48.89 ns | 9.12 ns | 31.67 ns | 94.05 ns |
| `flag_adj` (v2) | 2.70 ns | 14.22 ns | **31.49 ns** | **8.26 ns** | 35.39 ns | 74.41 ns |
| `inline` | 2.71 ns | 13.21 ns | 25.68 ns | 8.63 ns | 32.85 ns | 87.95 ns |
| `xray` | 2.70 ns | 13.67 ns | 29.93 ns | 22.66 ns | 34.89 ns | **51.62 ns** |

- **Toggle latency (1 caller, median / p95):** `flag_adj` **134.0 / 143.0 ns**
  vs `xray` **6,303 / 7,444 ns** (~47× faster).
- **Pairing safety (20k live toggles):** Every DC variant recorded **0 missing
  exits, 0 orphan exits** across 1.85M–4.55M calls; `xray` recorded **7,814
  missing / 3,383 orphan** (1 caller, 6.99M calls) and **24,598 missing /
  10,899 orphan** (3 callers, 23.78M calls).
- **PMU decomposition at $N = 8{,}192$ (`perf_matrix.json`):**
  - *Disabled:* Switching `ptr_far` → `flag_adj` drops branch misses from
    3.61M to 2.08M (matching baseline's 2.00M), L1i misses from 11.48M to
    6.75M, and L1d misses from 3.84M to 1.65M (355M → 229M cycles vs XRay's
    219M).
  - *Enabled:* XRay retires *more* instructions (259M vs 168M) yet finishes in
    fewer cycles (367M vs 541M; IPC 0.71 vs 0.31) because `flag_adj` incurs
    12.13M L1i, 6.81M L1d, and 11.5k iTLB misses across 8,192 distinct guards
    and slots, whereas XRay funnels into one shared trampoline (7.17M L1i,
    1.40M L1d, 1.5k iTLB).

## Files

- `results.json` — Raw main campaign (steady-state, toggle, pairing, extra).
- `followup.json` — 5-block large-$N$ repeat.
- `perf_matrix.json` — Hardware `perf stat` counters at $N=256, 4{,}096, 8{,}192$.
- `bloat.json`, `machine.json`, `compiler.txt`, `tests.txt` — Binary sizes and machine/build metadata.
