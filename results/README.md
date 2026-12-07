# Results

Recorded benchmark datasets and short provenance notes (machine, compiler,
experiment setup, and key takeaways). Scripts and binary bundles are omitted.

## Summary of findings

1. **Two distinct regimes across active target sets ($N = 1 \dots 8{,}192$):**
   - **Targeted hooking ($N = 1$ to $\sim 1{,}024$):** `dynamic-control` v2
     (`flag_adj`: 1-byte `.bss` flag, adjacent `[F, F.dc_body]`, cold
     `.text.unlikely` guard) beats LLVM XRay on enabled overhead across all
     tested architectures (**4.4 vs 21.9 ns/call** on Grace, **8.3 vs 22.7 ns**
     on Broadwell `xl170`, **2.6 vs 17.1 ns** on M5 Linux at $N = 1$).
   - **Disabled scaling ($N = 8{,}192$):** Moving from v1 (`ptr_far`) to v2
     (`flag_adj`) cut disabled cost from **85.3 → 24.6 ns** on Grace (beating
     XRay's **64.0 ns**) and **48.9 → 31.5 ns** on Broadwell (vs XRay's
     **29.9 ns**).
   - **Whole-program simultaneous tracing ($N = 4{,}096\text{–}8{,}192$ all enabled):**
     XRay wins (**49.4 ns** vs **75.7–160 ns** on Grace; **51.6 ns** vs
     **74.4 ns** on Broadwell). Broadwell PMU counters show XRay runs more
     instructions (259M vs 168M) at much higher IPC (0.71 vs 0.31) because its
     shared trampoline avoids touching 8,192 per-function guards and slots.
2. **Toggle latency & pairing safety:**
   - Warm 1-caller toggle: **114–192 ns** (`dynamic-control`) vs
     **2.2–6.3 µs** (XRay) — **15–45× faster**, with no `mprotect` patching.
   - Per-invocation entry/exit pairing under live toggling: **0 missing or
     orphan exits** for `dynamic-control` across all runs on Grace and
     Broadwell, versus **85–206 unmatched/1M calls** (Grace) and
     **11k–35k unmatched events** (Broadwell) for XRay.
3. **Binary bloat on real servers (`min-insts=1`, ARM64 Linux):**
   - `.text` overhead is **+22.7% to +26.1%** (~88–93 B/fn) across Memcached,
     Redis, and Postgres; stripped total bloat is higher on Redis/Postgres
     (+53–59% vs XRay's +28–32%) due to 6 absolute 64-bit PIE-relocated
     pointers per `DcFunction` descriptor.

## Datasets

| Folder | Machine / Environment | What it measures |
|---|---|---|
| [grace-v2-eval/](grace-v2-eval/README.md) | Bare-metal NVIDIA Grace (Neoverse V2, `aarch64`) | v2 vs v1 vs `inline` vs XRay scaling ($N=1\dots 8{,}192$), toggle latency, pairing tears, ABI/COMDAT/CFI |
| [xl170-v2-eval/](xl170-v2-eval/README.md) | Bare-metal CloudLab `xl170` (Intel Xeon E5-2640 v4, `x86_64`) | Same 7-variant matrix on x86-64 plus `perf stat` PMU decomposition at $N=256, 4{,}096, 8{,}192$ |
| [hook-overhead/](hook-overhead/README.md) | Apple M5 ARM64 Linux VM, NVIDIA Grace, CloudLab `xl170` | Cross-ISA summary CSVs, realistic ring-recorder workloads, and the M5 multi-caller toggle/ABI matrix ([m5-linux-matrix/](hook-overhead/m5-linux-matrix/README.md)) |
| [hooks-instrumentation-bloat/](hooks-instrumentation-bloat/README.md) | Ubuntu 24.04 ARM64 Linux (Clang 18.1.3) | ELF section and stripped binary size on Memcached 1.6.32, Redis 7.4.2, Postgres 18.7 |
| [netbench-shenango/](netbench-shenango/README.md) | CloudLab `amd134` (EPYC 7302P) & `xl170` Docker (v1 era) | Application parity against hardcoded `Wait()/Post()` in Shenango netbench |
| [flag-branch-eval/](flag-branch-eval/README.md) | Apple M5 ARM64 Linux VM (Clang 18.1.3) | Early design check: 1-byte `.bss` flag vs pointer slot (`dc_ptr` vs `dc_flag` vs XRay) |
| [inline-flag-eval/](inline-flag-eval/README.md) | Apple M5 ARM64 Linux VM (Clang 18.1.3) | Early design check: inlining fast-path body vs separate `musttail` body |
| [v2-adjacent-flag-eval/](v2-adjacent-flag-eval/README.md) | Apple M5 ARM64 Linux VM (Clang 18.1.3) | Before/after v1 vs v2 (`flag_adj` + COMDAT deduplication) in Docker |
| [xray-vs-dc-eval/](xray-vs-dc-eval/README.md) | Apple M5 ARM64 Linux VM (Clang 18.1.3) | COMDAT/`linkonce_odr` failure diagnosis (v1), argument ABI sweep, `-fsanitize=cfi-icall` & ARM64 PAC/BTI checks |
