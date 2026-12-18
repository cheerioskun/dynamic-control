#!/bin/bash
# Run on ARM64 Linux (bare-metal or container) with CPUs 0-3 available.
set -euo pipefail
script_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
src=${SRC:-$(cd "$script_dir/../.." && pwd)}
out=${1:?provide a new output directory}
mkdir -p "$out"
out=$(cd "$out" && pwd)
build=$(mktemp -d /tmp/dc-benchmark.XXXXXX)
trap 'rm -rf "$build"' EXIT

pick_tool() {
  local override=$1
  shift
  if [[ -n "$override" ]]; then
    command -v "$override" || { echo "Missing required tool: $override" >&2; exit 1; }
    return
  fi
  for cand in "$@"; do
    if command -v "$cand" >/dev/null 2>&1; then
      command -v "$cand"
      return
    fi
  done
  echo "Missing required tool (tried: $*)" >&2
  exit 1
}

export CLANGXX=$(pick_tool "${CLANGXX:-}" clang++ clang++-18 clang++-19 clang++-17)
export LLVM_CONFIG=$(pick_tool "${LLVM_CONFIG:-}" llvm-config llvm-config-18 llvm-config-19 llvm-config-17)
export LLVM_OBJCOPY=$(pick_tool "${LLVM_OBJCOPY:-}" llvm-objcopy llvm-objcopy-18 llvm-objcopy-19 llvm-objcopy-17)
export LLVM_OBJDUMP=$(pick_tool "${LLVM_OBJDUMP:-}" llvm-objdump llvm-objdump-18 llvm-objdump-19 llvm-objdump-17)
export LLVM_XRAY=$(pick_tool "${LLVM_XRAY:-}" llvm-xray llvm-xray-18 llvm-xray-19 llvm-xray-17)
command -v cmake >/dev/null 2>&1 || { echo "Missing required tool: cmake" >&2; exit 1; }
command -v python3 >/dev/null 2>&1 || { echo "Missing required tool: python3" >&2; exit 1; }

cmake_gen="Unix Makefiles"
if command -v ninja >/dev/null 2>&1; then
  cmake_gen="Ninja"
fi

export SRC="$src" BUILD="$build/default" PLUGIN="$build/plugin/ShuntPlugin.so"
mkdir -p "$out"/{evidence,steady,fixed}
cmake -S "$src/plugin" -B "$build/plugin" -G "$cmake_gen" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER="$CLANGXX" -DLLVM_DIR="$("$LLVM_CONFIG" --cmakedir)" >"$out/build.log"
cmake --build "$build/plugin" -j4 >>"$out/build.log"
bash "$src/bench/matrix/build-toggle.sh" >>"$out/build.log"
bash "$src/bench/matrix/build-steady.sh" >>"$out/build.log"
BUILD="$build/fixed" bash "$src/bench/matrix/build-steady.sh" --fixed-body >>"$out/build.log"
cd "$BUILD"
{
  uname -a
  "$CLANGXX" --version
  lscpu || true
  grep -E '^(Cpus_allowed_list|Mems_allowed_list):' /proc/self/status || true
  cat /sys/devices/system/clocksource/clocksource0/current_clocksource 2>/dev/null || true
  cat /sys/fs/cgroup/cpu.max 2>/dev/null || true
} >"$out/evidence/machine.txt"
"$CLANGXX" -O2 -x c - -o "$build/cntfrq" <<'EOF'
#include <stdint.h>
#include <stdio.h>
int main(void) {
  uint64_t f;
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
  printf("%llu Hz\n", (unsigned long long)f);
  return 0;
}
EOF
"$build/cntfrq" >"$out/evidence/counter.txt"
sha256sum toggle steady "$build/fixed/steady" "$PLUGIN" >"$out/evidence/binaries.sha256"
"$LLVM_XRAY" extract toggle >"$out/evidence/toggle-sleds.yaml"
"$LLVM_XRAY" extract steady >"$out/evidence/steady-sleds.yaml"
for sym in dc_u1.shunt_guard dc_f8.shunt_guard dc_ret_hfa.shunt_guard dc_u1 xr_u1 __xray_FunctionEntry; do
  "$LLVM_OBJDUMP" --disassemble-symbols="$sym" steady
done >"$out/evidence/disassembly.txt"
"$LLVM_OBJDUMP" --disassemble-symbols=dc_f8.shunt_guard,dc_f8.shunt_body,plain_f8,plain_f1 \
  "$build/fixed/steady" >"$out/evidence/fixed-disassembly.txt"
python3 "$src/bench/matrix/run-toggle.py" "$out/toggle"
python3 "$src/bench/matrix/run-extra.py" "$out/extra"
for b in {0..8}; do
  if (( b % 2 )); then
    "$build/fixed/steady" "$b" 2097152 arguments >"$out/fixed/$b.csv"
    ./steady "$b" 2097152 >"$out/steady/$b.csv"
  else
    ./steady "$b" 2097152 >"$out/steady/$b.csv"
    "$build/fixed/steady" "$b" 2097152 arguments >"$out/fixed/$b.csv"
  fi
  echo "Completed ABI and recorder block $((b+1))"
done
