# Development

`dynamic-control` builds as a standalone out-of-tree LLVM New Pass Manager
plugin (`plugin/DynamicControlPlugin.cpp`) against stock Clang/LLVM — no LLVM
fork or source rebuild is required.

## Prerequisites

- Stock Clang and LLVM development headers (`llvm-config` and `LLVMConfig.cmake`)
  - Ubuntu: `sudo apt-get install build-essential clang lld llvm llvm-dev cmake ninja-build python3`
  - macOS: `brew install llvm cmake ninja` (pass `LLVM_DIR=$(brew --prefix llvm)/lib/cmake/llvm` if not on `PATH`)
- CMake 3.20+, Ninja, Python 3

## Common commands

```sh
make plugin          # build build/plugin/DynamicControlPlugin.so
make test            # runtime unit tests
make test-plugin     # IR FileCheck + O0/O2 execution checks via -fpass-plugin
make bench           # build and run empty-hook microbenchmarks (plus XRay on Linux)
make clean           # remove build/runtime, build/plugin, build/bench, build/tests
```

To test Full LTO or ThinLTO:

```sh
python3 tests/compiler.py --lto full
python3 tests/compiler.py --lto thin
```

Override `LLVM_DIR` or `CLANG` on the command line when targeting a specific
LLVM installation (for example, `make plugin LLVM_DIR=/path/to/cmake/llvm`).

Application-specific patches and result notes live under `results/`.
The benchmark source and empty hooks live in `bench/`.
