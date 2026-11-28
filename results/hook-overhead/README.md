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
