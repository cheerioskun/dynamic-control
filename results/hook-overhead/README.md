# Hook Overhead, Toggle Latency, and Realistic Workloads (v1 Cross-ISA Summary)

This folder holds the v1-era cross-ISA single-target microbenchmarks, toggle
latency and pairing-tear measurements, realistic recorder workloads, and the
detailed M5 ARM64 Linux matrix ([m5-linux-matrix/](m5-linux-matrix/README.md)).

> For the v2 (`flag_adj`) 7-variant active-set scaling campaigns ($N = 1 \dots 8{,}192$)
> on bare-metal ARM64 and x86-64, see [grace-v2-eval](../grace-v2-eval/README.md)
> and [xl170-v2-eval](../xl170-v2-eval/README.md).

## Machines and compilers

- **Apple M5 (ARM64 Linux guest):** Docker Ubuntu 24.04 ARM64, stock Clang 18.1.3.
- **NVIDIA Grace (`gracegrace1.cc.gatech.edu`):** Bare-metal Neoverse V2 ARM64,
  Linux 6.8, Clang 18.1.3, CPUs 0–3.
- **CloudLab `xl170` (`hp126.utah.cloudlab.us`):** Bare-metal Intel Xeon
  E5-2640 v4 (Broadwell, `x86_64`), Ubuntu 24.04, Clang 18.1.3, pinned to CPU 2.

## Summary of CSV datasets

- **[steady-state-isas.csv](steady-state-isas.csv):** Single tiny `noinline`
  arithmetic target (`x * 3 + 1`), 7 randomized blocks, comparing `Baseline`,
  `DC Unhooked`, `XRay Unhooked`, `DC Hooked` (empty per-function `DcHooks`),
  and `XRay Hooked` across Apple M5 (0.69 / 0.71 / 0.70 / 1.88 / 17.09 ns),
  NVIDIA Grace (0.63 / 1.26 / 0.95 / 3.47 / 20.37 ns), and Intel Broadwell
  `xl170` (1.19 / 2.07 / 2.16 / 8.00 / 20.19 ns).
- **[toggle-latency.csv](toggle-latency.csv):** Warm isolated single-function
  controller enable/disable latency with 0, 1, and 3 active callers on Apple M5
  and NVIDIA Grace (DC 42–288 ns vs XRay 1.54–5.12 µs).
- **[pairing-tears.csv](pairing-tears.csv):** Live entry/exit hook pairing
  under rapid toggling on NVIDIA Grace with 1 and 3 callers: **0 unmatched**
  for DC across 80.5M and 128.1M calls (~1.7–1.9M flips), vs **85.55** and
  **206.22 unmatched/1M calls** for XRay.
- **[realistic-workloads.csv](realistic-workloads.csv):** Apple M5 & NVIDIA
  Grace comparison with a shared 1,024-entry thread-local ring recorder (empty
  callbacks, 2× ring append, 2× timestamp + append) and a 256-target shuffled
  call set.
- **[m5-linux-matrix/](m5-linux-matrix/README.md):** Full Apple M5 ARM64 Linux
  toggle, handoff restart, visibility, sustained switching, argument/return
  ABI, recorder, and 256-target dataset (`1caf5686`).

## Bare-metal `acc` DRAM bandwidth sensor verification

On `xl170` (`hp126.utah.cloudlab.us`), `sudo ./build/acc/acc_membw_smoke`
measured **6,501.4 MiB** for `101 × 64 MiB` (`6,464 MiB`) of `memset` at
**13,001.5 MiB/s** via the standalone Linux `perf_event_open` Intel
`uncore_imc_*` sensor.
