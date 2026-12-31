#include <cstdint>
#include <stdexcept>

struct ShedException {
  int code;
};

extern int g_raii_destroyed;
extern int g_inner_body_runs;

struct RaiiGuard {
  ~RaiiGuard() { ++g_raii_destroyed; }
};

extern "C" __attribute__((noinline)) uint64_t eh_inner(uint64_t x,
                                                       bool should_throw) {
  RaiiGuard guard;
  ++g_inner_body_runs;
  volatile uint64_t v = x;
  v = v * 3 + 7;
  v ^= v >> 2;
  v = v * 5 + 11;
  if (should_throw)
    throw std::runtime_error("body_boom");
  return v;
}

extern "C" __attribute__((noinline)) void eh_void_throw(bool should_throw) {
  RaiiGuard guard;
  volatile int k = 1;
  k = k * 3 + 7;
  k ^= k >> 1;
  (void)k;
  if (should_throw)
    throw std::runtime_error("void_boom");
}

extern "C" __attribute__((noinline)) uint64_t eh_outer(uint64_t x,
                                                       bool should_throw) {
  RaiiGuard guard;
  volatile uint64_t v = eh_inner(x + 1, should_throw);
  return v + 1;
}
