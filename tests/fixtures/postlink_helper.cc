#include <cstdint>

uint64_t inlineable_helper(uint64_t x) noexcept {
  x ^= x >> 12;
  x ^= x << 25;
  x ^= x >> 27;
  return x * 0x9e3779b9ULL + 1;
}

extern "C" __attribute__((noinline)) uint64_t kept_target(uint64_t x) noexcept {
  volatile uint64_t v = x;
  v = v * 3 + 7;
  v ^= v >> 2;
  v = v * 5 + 11;
  return v;
}
