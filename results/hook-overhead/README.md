# Hook overhead

We wanted to measure what the pass adds to a function call before putting any
useful work in its acquire/release hooks. The hooks here are empty.

The microbenchmark calls the same tiny `noinline` arithmetic function
(`x * 3 + 1`) across paths:

- **Baseline:** an ordinary, unannotated function.
- **Unhooked:** prepared by the pass, with its target pointing to the original body.
- **Hooked:** target pointing to the guard, which calls acquire, body, and release.
- **XRay unhooked / hooked** (Linux): identical function marked
  `[[clang::xray_always_instrument]]` and compiled with `-fxray-instrument`,
  measured unpatched (`__xray_unpatch()`) and patched (`__xray_patch()`) with an
  empty handler invoked on both entry and exit.

Lookup and toggling happen before timing. The loop feeds each result into the
next call, so the reported time includes that loop and dependency. Code lives in
`bench/`.

## Out-of-tree plugin vs. LLVM XRay (November 28, 2026)

Measured inside the Ubuntu 24.04 ARM64 Docker image (stock `clang++` / LLVM
18.1.3, `DynamicControlPlugin.so`, and `libclang-rt-dev` XRay runtime) running
on an Apple M5 Mac via `make bench` (seven randomized blocks, 0.2 s minimum per
sample):

| Path | Median CPU time | Range | Added vs. baseline |
|---|---:|---:|---:|
| `baseline` | 0.690 ns/call | 0.682–0.782 ns | — |
| `unhooked` (`dynamic-control`) | 0.705 ns/call | 0.695–0.814 ns | +0.015 ns |
| `hooked` (`dynamic-control`) | 1.878 ns/call | 1.852–2.151 ns | +1.188 ns |
| `xray-unhooked` (`-fxray-instrument`) | 0.700 ns/call | 0.696–0.741 ns | +0.010 ns |
| `xray-hooked` (`-fxray-instrument`) | 17.086 ns/call | 16.776–17.781 ns | +16.396 ns |

In this container run, unhooked `dynamic-control` (0.705 ns) and `xray-unhooked`
(0.700 ns) are both within ~0.015 ns of baseline (0.690 ns). When enabled,
`dynamic-control`'s empty guard (+1.19 ns) adds roughly **14× less overhead**
than XRay's entry/exit trampoline (+16.40 ns), without `mprotect` code patching
or a single global handler dispatch.

## Generalized per-function `DcHooks` vs. LLVM XRay on bare-metal x86-64 (November 28, 2026)

### CloudLab `xl170` (`hp126.utah.cloudlab.us`, Intel Xeon E5-2640 v4, Broadwell)

Pinned to CPU 2 (`taskset -c 2 python3 bench/run.py`), stock Ubuntu 24.04 LLVM
18.1.3, seven randomized blocks:

| Path | Median CPU time | Range | Added vs. baseline |
|---|---:|---:|---:|
| `baseline` | 1.186 ns/call | 1.185–1.187 ns | — |
| `unhooked` (`dynamic-control`) | 2.074 ns/call | 2.074–2.078 ns | +0.888 ns |
| `xray-unhooked` (`-fxray-instrument`) | 2.155 ns/call | 2.126–2.160 ns | +0.969 ns |
| `hooked` (`dynamic-control`, per-fn `DcHooks`) | 8.001 ns/call | 7.998–8.023 ns | +6.815 ns |
| `xray-hooked` (`-fxray-instrument`) | 20.185 ns/call | 20.145–38.517 ns | +18.999 ns |

On full-clock bare-metal `xl170`, `dynamic-control` edges out `xray-unhooked`
(2.074 vs. 2.155 ns) and has **~2.8× lower added hooked overhead** than XRay
(+6.82 vs. +19.00 ns) even with generalized per-function `DcHooks` — and ~52×
lower added overhead than `bpftime` ufunc hooks (~353 ns on the same `xl170`
hardware class).

On the same node, `sudo ./build/acc/acc_membw_smoke` measured **`6,501.4 MiB`**
for `101 × 64 MiB` (`6,464 MiB`) of `memset` at **`13,001.5 MiB/s`** via the
standalone Linux `perf_event_open` Intel `uncore_imc_*` sensor.

### CloudLab `c220g5` (`c220g5-111017.wisc.cloudlab.us`, Intel Xeon Silver 4114, Skylake-SP)

After generalizing the plugin to threshold selection (`-dc-min-insts`, default
10) and per-function `DcHooks` via `__dc_enter`/`__dc_exit`, we also ran on
`c220g5-111017` (stock Ubuntu 24.04 LLVM 18.1.3). This blade remained
hardware-clamped at **800 MHz** (`1.25 ns/cycle`) even under `performance`
governor; approximate cycle counts at 800 MHz are shown alongside wall-clock
CPU time:

| Path | Median CPU time (800 MHz) | Range | Approx. cycles |
|---|---:|---:|---:|
| `baseline` | 5.029 ns/call | 5.029–5.029 ns | ~4.0 cyc |
| `xray-unhooked` (`-fxray-instrument`) | 6.140 ns/call | 6.135–6.145 ns | ~4.9 cyc |
| `unhooked` (`dynamic-control`) | 14.447 ns/call | 14.447–14.454 ns | ~11.6 cyc |
| `xray-hooked` (`-fxray-instrument`) | 57.148 ns/call | 56.902–57.227 ns | ~45.8 cyc |
| `hooked` (`dynamic-control`, per-fn `DcHooks`) | 62.314 ns/call | 62.177–68.120 ns | ~49.8 cyc |

On Skylake-SP x86-64, XRay's direct jump/call sled avoids indirect-branch cost
and its x86-64 trampoline is leaner than on ARM64, whereas our generalized
`guard` pays 3 indirect branches (`target`, `hooks->acquire`, `hooks->release`)
plus 2 helper calls (`__dc_enter`/`__dc_exit`). At normal 2.4–3.0 GHz clocks,
~50 cycles is ~17–20 ns — still ~20× faster than `bpftime` and negligible next
to real semaphore or memory-bound work.

On the same bare-metal `c220g5` node, `sudo ./build/acc/acc_membw_smoke`
verified the standalone Linux `perf_event_open` Intel `uncore_imc_*` sensor:
`50 × 64 MiB` `memset` (`3,200 MiB`) measured **`3,190.4 MiB`** (**99.7%**) at
**`6,262.1 MiB/s`**, and `make test-acc` passed 2/2 behavioral contract suites.

## Earlier native runs (November 2026)

These earlier runs used the in-tree patched LLVM 23.1.6 build (O2, no LTO) on
the local Apple M5 Mac and on `hemantp@pc475.emulab.net` (Intel Xeon E5530 at
2.40 GHz). The harness used Apple Clang on the Mac and GCC 13.3 on the Xeon,
with seven randomized blocks, fresh processes per case, and 0.2 s (Mac) / 0.5 s
(Xeon, pinned to CPU 2) minimum sample times.

Median CPU time per call:

| Machine | Baseline | Unhooked | Hooked |
|---|---:|---:|---:|
| Apple M5 (native, LLVM 23.1.6) | 1.369 ns | 1.229 ns | 2.075 ns |
| Xeon E5530 (native, LLVM 23.1.6) | 2.639 ns | 3.018 ns | 8.298 ns |

On the Xeon, preparing the boundary added about **0.38 ns/call**, and enabling
the guard added another **5.28 ns/call**. On the M5, hooked minus unhooked was
about **0.85 ns/call**, while unhooked samples varied from 0.845 to 1.574 ns
(dispatch penalty unresolved in those native samples). Re-running `make bench`
natively on the M5 after extracting the out-of-tree plugin gave matching numbers
(**1.361 / 1.365 / 2.053 ns/call**).

Earlier Docker sanity runs (November 24, patched LLVM 23.1.6 image):

| Docker host | Baseline | Unhooked | Hooked |
|---|---:|---:|---:|
| CloudLab xl170 (Linux amd64) | 1.483 ns | 1.785 ns | 5.041 ns |
| M5 Linux VM (Linux arm64) | 0.702 ns | 0.701 ns | 1.875 ns |

These are small-function measurements of dispatch and empty hooks, not the cost
of a semaphore or evidence of application benefit. With full LTO, empty hook
calls may disappear; the numbers above are non-LTO. For behavior and performance
with a real semaphore, see [netbench on Shenango](../netbench-shenango/README.md).
