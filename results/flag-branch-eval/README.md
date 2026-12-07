# Flag-Branch vs. Pointer Dispatch Exploration (M5 ARM64 Linux)

- **Environment:** Apple M5 ARM64 Linux Docker guest (`7.0.12-linuxkit`,
  `aarch64`), Ubuntu Clang 18.1.3, `-O2`, 8,192 generated functions.
- **Experiment:** Early prototype comparing v1 indirect function-pointer
  dispatch (`dc_ptr`) against a 1-byte `.bss` flag + direct branch (`dc_flag`)
  and LLVM XRay across $N \in \{1, 16, 64, 256, 1024, 4096, 8192\}$ disabled
  targets, $N \in \{1, 256\}$ enabled targets, ELF bloat, and toggle latency.
- **Finding:** Replacing the pointer slot with a `.bss` flag eliminated PIE
  relocations on the slot and shaved disabled overhead (19.92 → 18.12 ns at
  $N=8{,}192$), showing that layout separation still dominated at large $N$.
  Superseded by bare-metal runs in [grace-v2-eval](../grace-v2-eval/README.md)
  and [xl170-v2-eval](../xl170-v2-eval/README.md).

Raw data: `results.json`.
