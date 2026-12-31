#pragma once
#include <cstdint>

template <typename T>
__attribute__((noinline)) T comdat_fn(T x) noexcept {
  volatile T v = x;
  v = v * 3 + 7;
  v = v ^ (v >> 2);
  v = v * 5 + 11;
  return v;
}

uint64_t call_comdat_a(uint64_t x) noexcept;
uint64_t call_comdat_b(uint64_t x) noexcept;
