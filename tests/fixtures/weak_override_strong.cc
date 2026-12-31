#include <cstdint>

extern "C" __attribute__((noinline)) uint64_t
weak_override_fn(uint64_t x) noexcept {
  volatile uint64_t v = x;
  v = v * 7 + 13;
  v = v ^ (v >> 3);
  v = v * 11 + 17;
  return v;
}
