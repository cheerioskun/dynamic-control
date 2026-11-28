#include <cstdint>

extern "C" {
[[clang::xray_always_instrument]] __attribute__((noinline))
std::uint64_t bench_xray(std::uint64_t x) noexcept { return x * 3 + 1; }

const char *bench_xray_compiler() noexcept { return __clang_version__; }
}
