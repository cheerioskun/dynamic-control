#include <cstdint>

extern "C" __attribute__((weak, noinline)) uint64_t
weak_override_fn(uint64_t x) noexcept {
  volatile uint64_t v = x;
  v = v * 2 + 1;
  v = v ^ (v >> 1);
  v = v * 3 + 5;
  return v;
}
