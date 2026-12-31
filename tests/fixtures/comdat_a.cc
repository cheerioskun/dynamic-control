#include "comdat_test.h"

uint64_t call_comdat_a(uint64_t x) noexcept {
  return comdat_fn<uint64_t>(x + 1);
}
