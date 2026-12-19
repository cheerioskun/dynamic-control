# shunt

An out-of-tree LLVM pass plugin (`-fpass-plugin`) and small C/C++ runtime for
toggling per-function entry/exit hooks at runtime. Dispatch uses a 1-byte
atomic `.bss` flag, a direct weighted branch, and `musttail` calls — no LLVM
fork, no source annotations, no frame-lowering changes, and no W^X code
patching.

## Features

- **Fast, zero-syscall toggling (~20 ns idle, ~115–135 ns under load):**
  Enabling or disabling a function is a userspace atomic store to a 1-byte
  `.bss` flag — no `mprotect`, no W^X code patching, and no stop-the-world
  pauses.
- **Arbitrary per-function hooks:** Attach independent `(enter, leave, ctx)`
  callbacks per function at runtime instead of multiplexing through a single
  global handler.
- **Strict entry/exit pairing guarantees:** Each guarded call snapshots its hook
  pair once on entry and runs the matching exit hook even if disabled or swapped
  mid-call — zero tearing for stateful control like semaphores and adaptive
  concurrency limiters.
- **Drop-in LLVM plugin:** Runs on stock Clang/LLVM via `-fpass-plugin` with
  zero source edits; supports Full LTO, ThinLTO, C++ COMDAT/`linkonce_odr`
  deduplication, and CFI/PAC.

## How it works

![shunt v2 architecture](assets/architecture.svg)

At the end of per-file optimization (`OptimizerLastEP`, or at LTO PostLink via
`-Wl,--load-pass-plugin=...` with `lld`), the pass instruments every eligible
definition with at least `SHUNT_MIN_INSTS` IR instructions (default **10**):

- `foo` loads its 1-byte `.bss` flag (`foo.shunt_enabled`) with relaxed ordering
  and `musttail`-branches directly to adjacent `foo.shunt_body` (disabled fast
  path) or cold `.text.unlikely` `foo.shunt_guard` (hooked path).
- `foo.shunt_guard` calls `__shunt_fn_enter(&foo.shunt_hooks)` (acquire fence + snapshot
  of `foo.shunt_hooks` + `enter(ctx)`), invokes `foo.shunt_body`, and passes the
  same snapshot to `__shunt_fn_leave(h, token)` to run `leave(ctx, token)`.
- Each module registers a static `{name, entry, body, guard, enabled, hooks, flags}`
  table via a module constructor. Potentially-throwing C++ functions use
  `invoke` + cleanup `landingpad` inside `shunt_guard` (preserving 0-tear pairing
  when the body throws, and skipping body/`__shunt_fn_leave` when `enter` throws);
  `nounwind` functions keep plain calls with zero unwind overhead. Current
  assumptions: fixed-arity, 64-bit pointers, landingpad-based EH (non-MSVC),
  no `byval`/`inalloca`/`preallocated` params, no computed-goto (`blockaddress`)
  tables, and modules remaining loaded.

## Discover and toggle functions

Compile targets with `-fpass-plugin=build/plugin/ShuntPlugin.so`
(override the threshold with `SHUNT_MIN_INSTS=N`; for ThinLTO/FullLTO with `lld`,
load at link time via `-Wl,--load-pass-plugin=...` to preserve cross-TU
inlining):

```cpp
#include "shunt.h"

uintptr_t my_enter(void *ctx) noexcept { /* e.g., sem->Wait(); return start_ns; */ return 0; }
void my_leave(void *ctx, uintptr_t token) noexcept { /* e.g., sem->Post(); */ }

if (const ShuntFn *fn = shunt_find("target")) {
    static const ShuntHooks hooks{my_enter, my_leave, &my_sem};
    shunt_enable(fn, &hooks);
    shunt_disable(fn);
}
```

## Benchmarks

![Intel Xeon Broadwell xl170 benchmark: shunt v2 vs LLVM XRay](assets/bench-broadwell.svg)

Bare-metal CloudLab `xl170` (Intel Xeon E5-2640 v4, 32 KiB L1i / 256 KiB L2,
`clang++ 18`, `-O2`, empty hooks, 7 randomized blocks):

- **Targeted hooking vs. whole-program tracing:** `shunt` runs at
  **8.3 vs 22.7 ns/call** when 1 function is enabled and stays below XRay up to
  ~1K active functions (and tracks XRay within ~1.5 ns when disabled across all
  8K functions). Above 1K simultaneously enabled functions, XRay's shared
  trampoline overtakes per-function guards due to L1i/iTLB pressure.
- **Toggle speed & pairing safety:** Warm 1-caller toggling takes **134 ns** vs
  XRay's **6,303 ns** (~47× faster, zero syscalls) with **0 missing/orphan exit
  tears** across 20k live toggles (vs 11k–35k tears for XRay).
- **Binary size (`min-insts=1`, ARM64 Linux):** `.text` grows +23–26% across
  Memcached, Redis, and Postgres (~88–93 B/fn). Full ARM64 (Grace, M5) and
  x86-64 datasets live in [results/](results/README.md).

## Build and test

Prerequisites: stock Clang and LLVM development headers (`llvm-config` and
`LLVMConfig.cmake`), CMake 3.20+, Ninja or Make, and Python 3.

```sh
make plugin test test-plugin test-acc
```

Override `LLVM_DIR` or `CLANG` to target a specific LLVM install. To verify
Full LTO or ThinLTO:

```sh
python3 tests/compiler.py --lto full
python3 tests/compiler.py --lto thin
```

Or run everything inside Ubuntu 24.04 Docker:

```sh
docker build -t shunt .
docker run --rm -it shunt
```

## Repository layout

```text
shunt/
├── assets/
│   ├── architecture.svg           # v2 dispatch & toggle diagram
│   └── bench-broadwell.svg        # Broadwell x86-64 scaling chart vs LLVM XRay
├── plugin/
│   └── ShuntPlugin.cpp   # Out-of-tree LLVM New Pass Manager plugin
├── runtime/
│   ├── shunt.h          # Public C/C++ descriptor & toggle API
│   ├── shunt.cc         # Registry, lookup, lock-free hook updates
│   ├── shunt_plugin.h   # Shared-object plugin ABI v1 header
│   └── bootstrap.cc     # main() bootstrap, SHUNT_PLUGINS loader & exit hooks
├── tests/                         # Runtime unit tests + FileCheck / LTO plugin tests
├── acc/                           # Standalone adaptive concurrency controller & FIFO semaphore
├── examples/
│   └── closed_loop/               # End-to-end perf LLC-miss sampler + policy + acc demo
├── bench/                         # Empty-hook and multi-caller toggle/matrix harnesses
└── results/                       # Recorded Grace, Broadwell, M5, bloat & Shenango datasets
```
