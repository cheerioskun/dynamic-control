# DC Hooks vs. XRay: COMDAT, Argument ABIs, and CFI/PAC (M5 ARM64 Linux)

- **Environment:** Apple M5 ARM64 Linux Docker guest (`7.0.12-linuxkit`,
  `aarch64`), Ubuntu Clang 18.1.3, `-O2`.
- **Experiments (`results.json`):**
  - **Exp 5 (COMDAT/`linkonce_odr`):** Reproduced the v1 silent disconnect on
    a C++ template instantiated across two TUs (`descriptor_count: 2`,
    `fired_from_a/b: 0`) — fixed in v2 ([v2-adjacent-flag-eval](../v2-adjacent-flag-eval/README.md)).
  - **Exp 6 (Argument ABI sweep):** Single-target timings across `0arg`,
    `6arg`, `10arg`, and `struct128` (`dc_enabled` 3.04–3.73 ns vs
    `xray_enabled` 16.47–17.68 ns; 88.8M verified entry/exit pairs).
  - **Exp 7 (Hardening):** `-fsanitize=cfi-icall` (trap and diagnostic modes)
    and ARM64 PAC/BTI (`-mbranch-protection=standard`). DC compiled, linked,
    and ran in both trap and diagnostic CFI modes (XRay failed to link in
    diagnostic mode due to duplicate `__sanitizer::internal_allocator` symbols
    between `libclang_rt.ubsan_standalone` and `libclang_rt.xray`).

Raw data: `results.json`.
