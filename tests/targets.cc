#include <cstdint>

extern "C" {
void fixture_disable_current() noexcept;

__attribute__((noinline))
std::uint64_t controlled(std::uint64_t x) noexcept { return x * 3 + 1; }

__attribute__((noinline))
void notify(std::uint64_t *value) noexcept { ++*value; }

__attribute__((noinline))
std::uint64_t recursive(std::uint64_t n) noexcept {
  if (n <= 1)
    return 1;
  volatile std::uint64_t child = recursive(n - 1);
  return n * child;
}

__attribute__((noinline))
std::uint64_t disable_self(std::uint64_t x) noexcept {
  fixture_disable_current();
  return x + 1;
}

__attribute__((noinline))
std::uint64_t sum10(std::uint64_t a, std::uint64_t b, std::uint64_t c,
                    std::uint64_t d, std::uint64_t e, std::uint64_t f,
                    std::uint64_t g, std::uint64_t h, std::uint64_t i,
                    std::uint64_t j) noexcept {
  return a + b + c + d + e + f + g + h + i + j;
}

__attribute__((noinline))
double floating(double x, double y) noexcept { return x + y; }

struct Big128 {
  std::uint64_t w[16];
};

__attribute__((noinline))
std::uint64_t sum_struct128(Big128 s) noexcept {
  return s.w[0] + s.w[3] + s.w[7] + s.w[11] + s.w[15];
}
}
