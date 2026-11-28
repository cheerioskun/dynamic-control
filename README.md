# dynamic-control

An out-of-tree LLVM pass plugin (`-fpass-plugin`) and small C/C++ runtime for
toggling per-function hooks at runtime. Dispatch uses atomic function pointers
and `musttail` calls — no LLVM fork, no source annotations, no frame-lowering
changes, and no W^X code patching.

## Build and run

```sh
docker build -t dynamic-control .
docker run --rm -it dynamic-control
```

Inside the container (or on any machine with stock Clang and LLVM development
headers installed):

```sh
make test test-plugin bench
```

`make plugin` builds `build/plugin/DynamicControlPlugin.so` against your
installed LLVM (auto-detected via `llvm-config`, or override `LLVM_DIR` and
`CLANG`). `make bench` builds and runs the empty-hook microbenchmark (and the
LLVM XRay comparison benchmark when `compiler-rt`'s XRay runtime is available,
such as on Linux). See [development](docs/development.md) and
[bench](bench/README.md) for details.

## How it works

At the end of per-file optimization (`OptimizerLastEP`, before LTO), the pass
selects every surviving eligible definition with at least `-dc-min-insts` IR
instructions (default **10**, configurable via `-mllvm -dc-min-insts=N`) and
emits:

```text
foo:          acquire-load foo.dc_target; musttail call destination
foo.dc_body:  original implementation (internal, noinline)
foo.dc_guard: h = __dc_enter(desc); r = call foo.dc_body; __dc_exit(h); return r
foo.dc_target initially points to foo.dc_body
foo.dc_hooks  initially null (const DcHooks *)
```

- **Zero source edits, zero W^X patching:** `musttail` eliminates the
  dispatcher frame, and toggling is a mutex-serialized release-store to
  `foo.dc_hooks` and `foo.dc_target`.
- **Consistent per-function hooks:** `__dc_enter` snapshots `foo.dc_hooks` once
  with acquire ordering and returns that exact pointer to `foo.dc_guard`, which
  passes it to `__dc_exit` after `foo.dc_body` returns. Swapping hooks or
  disabling mid-call never mismatches acquire and release.
- **Discovery & registration:** Each module registers a table of
  `{name, entry, body, guard, target, hooks}` via a module constructor before
  `main` — no custom linker sections or heap allocation.
- **Current assumptions:** Fixed-arity, non-throwing functions (`-fno-exceptions`),
  64-bit pointers, unique linkage names, and modules remaining loaded.

## Discover and toggle functions

Compile application targets with
`-fpass-plugin=build/plugin/DynamicControlPlugin.so` (add `-mllvm -dc-min-insts=N`
to tune the threshold). Full LTO and ThinLTO are supported.

```cpp
#include "dynamic_control.h"

void my_acquire(void *ctx) noexcept { /* e.g., sem->Wait() */ }
void my_release(void *ctx) noexcept { /* e.g., sem->Post() */ }

// Find by linkage name, by function address, or enumerate with dc_for_each:
if (const DcFunction *fn = dc_find("target")) {
    dc_enable(fn, DcHooks{my_acquire, my_release, &my_sem});
    dc_disable(fn);
}
```

## Measurements and source

- [plugin/DynamicControlPlugin.cpp](plugin/DynamicControlPlugin.cpp): Out-of-tree LLVM New Pass Manager plugin.
- [runtime/dynamic_control.h](runtime/dynamic_control.h) & [.cc](runtime/dynamic_control.cc): Runtime descriptor table, discovery API, and serialized per-function hook control.
- [Hook-overhead results](results/hook-overhead/README.md): Baseline, `dynamic-control`, and LLVM XRay empty-hook microbenchmarks (`bench/`).
- [Netbench on Shenango](results/netbench-shenango/README.md): Application parity with hardcoded `Wait()/Post()`.
