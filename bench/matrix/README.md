# ARM64 Linux hook and toggle benchmarks

Run on an ARM64 Linux machine (bare-metal or native ARM64 Linux VM) with four available CPUs numbered 0–3 (`Cpus_allowed_list: 0-3`), Clang/LLVM 17+ development tools, the AArch64 XRay runtime, CMake (and Ninja or Make), Python 3.9+ and POSIX threads.

## Bare-metal ARM64 Linux

From the repository root (or an unpacked bundle):

```sh
bash bench/matrix/run-linux.sh build/matrix-runs/run1
python3 bench/matrix/analyze.py build/matrix-runs/run1 build/matrix-runs/summary
python3 bench/matrix/plot.py build/matrix-runs/summary --subtitle "Grace ARM64 · bare-metal Linux · one controller and one caller"
```

If versioned LLVM binaries are installed (for example `clang++-18`), `run-linux.sh` auto-detects them, or you can override `CLANGXX`, `LLVM_CONFIG`, `LLVM_OBJCOPY`, `LLVM_OBJDUMP`, and `LLVM_XRAY`.

## Docker on Apple Silicon

From the repository root, using a separate writable output mount:

```sh
mkdir -p build/matrix-runs
docker run --rm --platform linux/arm64 \
  -v "$PWD:/src:ro" -v "$PWD/build/matrix-runs:/out" \
  dynamic-control:latest bash /src/bench/matrix/run-linux.sh /out/run1
python3 bench/matrix/analyze.py build/matrix-runs/run1 build/matrix-runs/summary
uv run --isolated --with matplotlib -- python bench/matrix/plot.py build/matrix-runs/summary --subtitle "Apple M5  ·  ARM64 Linux guest  ·  one controller and one caller"
```

## Notes on fairness and schema

- `toggle.cc` initializes a multithreaded libc state (`std::thread([] {}).join()`) before measuring `first` enable or `n=0` isolated toggles so `std::mutex` never takes a single-threaded fast path.
- `first-enable.csv` only aggregates the `n=0` isolated series (since cold first-enable runs before worker threads start).
- `api.csv` includes matched sham trials (`sham=1`) for `callers=0, 1, 3`, and `api-net.csv` reports paired `real - sham` differences to separate toggle work from clock quantization.
- `sustained()` credits dwell time to the held state and splits toggle API duration 50/50 across old and new state so asymmetric enable/disable durations do not skew `on_fraction`.
- `pairing.csv` tests live entry/exit hook atomicity under rapid toggling (`dc_enable`/`dc_disable` vs. `__xray_patch_function`/`__xray_unpatch_function`).
- `steady` uses `DC_MIN_INSTS=0` (same as `toggle`) and exposes generated guards via `llvm-objcopy` for the direct-call control.

[Measured M5 results and experiment definitions](../../results/hook-overhead/m5-linux-matrix/README.md)
