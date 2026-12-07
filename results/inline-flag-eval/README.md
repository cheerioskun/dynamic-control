# Inline Flag-Branch Exploration (M5 ARM64 Linux)

- **Environment:** Apple M5 ARM64 Linux Docker guest (`7.0.12-linuxkit`,
  `aarch64`), Ubuntu Clang 18.1.3, `-O2`, 8,192 generated functions.
- **Experiment:** 5-way comparison (`baseline`, `dc_ptr`, `dc_flag_sep`,
  `dc_flag_inline`, `xray`) across $N = 1 \dots 8{,}192$ disabled/enabled,
  binary bloat, and batched toggle latency, testing whether inlining the fast
  body into the entry stub beats a separate `musttail` body.
- **Finding:** Inlining cut $N=8{,}192$ disabled cost from 17.32 → 11.68 ns
  (baseline 10.07 ns, XRay 13.84 ns) at the expense of larger `.text` and
  higher enabled cost at $N=8{,}192$ (34.01 vs 29.42 ns). Superseded by
  bare-metal runs in [grace-v2-eval](../grace-v2-eval/README.md) and
  [xl170-v2-eval](../xl170-v2-eval/README.md).

Raw data: `results.json`.
