#include <cstdint>
#include <stdexcept>

static uint64_t burn(uint64_t n, uint64_t seed) noexcept {
  volatile uint64_t v = seed;
  for (uint64_t i = 0; i < n; ++i)
    v = v * 6364136223846793005ULL + 1;
  return v;
}

extern "C" __attribute__((noinline)) uint64_t lat_inner(uint64_t x) noexcept {
  return burn(200, x ^ 0x55aaULL);
}

extern "C" __attribute__((noinline)) uint64_t lat_outer(uint64_t x) noexcept {
  uint64_t a = burn(150, x);
  uint64_t b = lat_inner(a);
  return burn(150, b);
}

extern "C" __attribute__((noinline)) uint64_t lat_recurse(uint64_t depth,
                                                          uint64_t x) noexcept {
  uint64_t v = burn(80, x + depth);
  if (depth == 0)
    return v;
  uint64_t child = lat_recurse(depth - 1, v);
  return burn(40, child ^ v);
}

extern "C" __attribute__((noinline)) uint64_t lat_throwing(uint64_t x,
                                                           bool fail) {
  uint64_t v = burn(100, x);
  if (fail)
    throw std::runtime_error("lat_fail");
  return v;
}
