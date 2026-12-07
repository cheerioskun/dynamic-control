#!/bin/bash
set -eu
script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
src=${SRC:-$(cd "$script_dir/../.." && pwd)}
build=${BUILD:-/tmp/dc-matrix}
plugin=${PLUGIN:-/tmp/matrix-plugin/DynamicControlPlugin.so}
clangxx=${CLANGXX:-clang++}
mkdir -p "$build"
cd "$build"
flags=(-std=c++17 -O2 -g -fno-exceptions -fno-lto -I"$src/runtime")
"$clangxx" "${flags[@]}" -c "$src/runtime/dynamic_control.cc" -o runtime.o
DC_MIN_INSTS=0 "$clangxx" "${flags[@]}" -fpass-plugin="$plugin" -c "$src/bench/matrix/toggle_target.cc" -o tdc.o
"$clangxx" "${flags[@]}" -DXR -fxray-instrument -c "$src/bench/matrix/toggle_target.cc" -o txr.o
"$clangxx" "${flags[@]}" -c "$src/bench/matrix/toggle.cc" -o toggle.o
"$clangxx" -fxray-instrument toggle.o tdc.o txr.o runtime.o -pthread -o toggle
./toggle dc check 1 1
./toggle xr check 1 1
