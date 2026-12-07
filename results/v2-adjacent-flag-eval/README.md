# DC v1 vs. v2 Adjacent Flag-Branch + COMDAT Evaluation (M5 ARM64 Linux)

- **Environment:** Apple M5 ARM64 Linux Docker guest (`7.0.12-linuxkit`,
  `aarch64`), Ubuntu Clang 18.1.3, `-O2`, 8,192 generated functions.
- **Experiment:** Before/after check of the staged v2 plugin (`flag_adj`:
  1-byte `.bss` flag, adjacent `[F, F.dc_body]`, cold `.text.unlikely` guard,
  `linkonce_odr` + hidden/COMDAT helpers, deduplicated `dc_for_each`) vs v1
  (`dc_v1`) and XRay across $N = 1 \dots 8{,}192$, COMDAT linkage, and bloat.
- **Finding:** Fixed v1's silent COMDAT disconnect (`descriptors: 2 → 1`,
  `fired_a/b: 0/0 → 1/1`, single ELF body/guard copy) and cut $N=8{,}192$
  disabled cost from 19.16 → 11.67 ns (beating XRay's 13.46 ns). Bare-metal
  validation lives in [grace-v2-eval](../grace-v2-eval/README.md) and
  [xl170-v2-eval](../xl170-v2-eval/README.md).

Raw data: `results.json`.
