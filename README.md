# dynamic-control

An out-of-tree LLVM pass plugin (`-fpass-plugin`) and small C/C++ runtime for
toggling hooks on annotated functions at runtime. Dispatch uses atomic function
pointers and `musttail` calls — no LLVM fork, no frame-lowering changes, and no
W^X code patching.

[Start at the checkpoint](CHECKPOINT.md) for a reading order, design choices,
saved artifacts, and verification commands.

[Netbench on Shenango](results/netbench-shenango/README.md) records the application
comparison with hardcoded instrumentation, its results, and the application patch.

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
such as on Linux).

See [development](docs/development.md) and [bench](bench/README.md) for details.

## Select and toggle functions

```cpp
#include "dynamic_control.h"

extern "C" [[clang::annotate("dc")]]
int target(int x) noexcept { return x + 1; }
```

Compile application targets with `-fpass-plugin=build/plugin/DynamicControlPlugin.so`.
The annotation is a hint: the pass runs late in each file's optimization pipeline
(via `OptimizerLastEP`), preparing definitions that survive per-file optimization.
It does not preserve calls or hook copies already inlined. Full LTO and ThinLTO
are supported; the plugin flag is only needed at compilation. Other functions
compile normally.

```cpp
if (const DcFunction *function = dc_find("target")) {
    dc_enable(function);
    dc_disable(function);
}
```

Names are exact linkage names; `extern "C"` keeps them simple. `dc_find` returns
null for missing names; names are unique in this prototype. Prepared functions
start disabled. Toggling affects future entries; calls already in a guard finish
and execute their release hook.

## Measurements and source

- [plugin/DynamicControlPlugin.cpp](plugin/DynamicControlPlugin.cpp): Out-of-tree LLVM New Pass Manager plugin.
- [runtime/dynamic_control.h](runtime/dynamic_control.h) & [.cc](runtime/dynamic_control.cc): Runtime descriptor table and atomic toggle API.
- [Hook-overhead results](results/hook-overhead/README.md): Baseline, unhooked, and empty-hook microbenchmarks (`bench/`).
- [Netbench on Shenango](results/netbench-shenango/README.md): Application parity with hardcoded `Wait()/Post()`.
