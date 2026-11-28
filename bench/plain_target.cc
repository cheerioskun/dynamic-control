#include <cstdint>

extern "C" {
// Compiled without the pass plugin so baseline has zero instrumentation.
__attribute__((noinline))
std::uint64_t bench_plain(std::uint64_t x) noexcept { return x * 3 + 1; }
}
