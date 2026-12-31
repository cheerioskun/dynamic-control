#include <stdint.h>

__attribute__((noinline))
uint64_t c_only_work(uint64_t x) {
  volatile uint64_t v = x;
  v = v * 3 + 7;
  v = v ^ (v >> 2);
  v = v * 5 + 11;
  return v;
}
