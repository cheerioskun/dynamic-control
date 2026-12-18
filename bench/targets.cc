#include <cstdint>

extern "C" {
// Compiled with -fpass-plugin and -mllvm -shunt-min-insts=1.
__attribute__((noinline))
std::uint64_t bench_controlled(std::uint64_t x) noexcept { return x * 3 + 1; }

const char *bench_target_compiler() noexcept { return __clang_version__; }
}
