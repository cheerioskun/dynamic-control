# Microbenchmarks

- **Single-target empty-hook harness (`bench/`):** `targets.cc` contains
  identical plain and plugin-instrumented arithmetic functions; `bench.cc`
  times baseline, disabled, and enabled paths (plus `xray_bench.cc` when the
  LLVM XRay runtime is available). `empty_hooks.cc` supplies no-op
  enter/leave hooks. Lookup and toggling happen outside timing, and
  `bench/run.py` reports medians across seven randomized blocks.
- **Multi-caller toggle, visibility, ABI & active-set harness (`bench/matrix/`):**
  See [bench/matrix/README.md](matrix/README.md).

## Running `bench/` directly

```sh
make plugin
cmake -S . -B build/bench -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DSHUNT_BUILD_BENCH=ON -DBUILD_TESTING=OFF \
  -DSHUNT_CLANG="$(llvm-config --bindir)/clang++" \
  -DSHUNT_PLUGIN="$PWD/build/plugin/ShuntPlugin.so"
cmake --build build/bench --parallel
python3 bench/run.py
```

For a single mode:

```sh
build/bench/shunt_bench --shunt-mode=hooked --benchmark_min_time=0.2s
```

`SHUNT_LTO=ON` enables Full LTO (note that empty hooks may be optimized away under
LTO). Recorded datasets and provenance notes live in
[results/](../results/README.md).
