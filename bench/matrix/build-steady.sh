#!/bin/bash
set -eu
script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
src=${SRC:-$(cd "$script_dir/../.." && pwd)}
build=${BUILD:-/tmp/dc-matrix}
plugin=${PLUGIN:-/tmp/matrix-plugin/DynamicControlPlugin.so}
clangxx=${CLANGXX:-clang++}
objcopy=${LLVM_OBJCOPY:-llvm-objcopy}
mkdir -p "$build"
cd "$build"
python3 "$src/bench/matrix/generate.py" . "$@"
flags=(-std=c++17 -O2 -g -fno-exceptions -fno-lto -I. -I"$src/runtime")
"$clangxx" "${flags[@]}" -c "$src/runtime/dynamic_control.cc" -o steady-runtime.o
"$clangxx" "${flags[@]}" -c plain.cc -o plain.o
"$clangxx" "${flags[@]}" -fxray-instrument -c xr.cc -o xr.o
DC_MIN_INSTS=0 "$clangxx" "${flags[@]}" -fpass-plugin="$plugin" -c dc.cc -o dc.o
# Expose identical generated guard entry points to the direct-call control.
"$objcopy" --globalize-symbols=guards.txt dc.o direct_and_dc.o
"$clangxx" "${flags[@]}" -c "$src/bench/matrix/steady.cc" -o steady.o
"$clangxx" -fxray-instrument steady.o plain.o xr.o direct_and_dc.o steady-runtime.o -pthread -o steady
./steady 0 1024 >/dev/null
