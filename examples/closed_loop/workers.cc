#include <cstddef>
#include <cstdint>

extern "C" {

// Pure CPU-bound work (zero DRAM traffic, >= 10 IR instructions).
// Compiled with -fpass-plugin=DynamicControlPlugin.so (no annotations!).
__attribute__((noinline))
uint64_t cpu_worker(uint64_t seed, uint64_t iters) noexcept {
  uint64_t x = seed | 1ull;
  uint64_t acc = 0x9e3779b97f4a7c15ull;
  for (uint64_t i = 0; i < iters; ++i) {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    acc = (acc * 0x100000001b3ull) ^ x;
  }
  return acc;
}

// Memory-bandwidth-bound work (explicit cache-line read-modify-write loop so
// LLC misses occur directly inside mem_worker.dc_body, >= 10 IR instructions).
// Compiled with -fpass-plugin=DynamicControlPlugin.so (no annotations!).
__attribute__((noinline))
uint64_t mem_worker(uint64_t *buf, size_t count) noexcept {
  uint64_t sum = 0;
  // Step by 8 uint64_t (64 bytes = 1 cache line) to maximize DRAM traffic.
  for (size_t i = 0; i < count; i += 8) {
    uint64_t v = buf[i];
    v = (v ^ 0x55aa55aa55aa55aaull) + 1;
    buf[i] = v;
    sum += v;
  }
  return sum;
}

} // extern "C"
