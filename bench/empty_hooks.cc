#include "dynamic_control.h"

extern "C" __attribute__((noinline))
std::uintptr_t bench_empty_acquire(void *) noexcept { return 0; }

extern "C" __attribute__((noinline))
void bench_empty_release(void *, std::uintptr_t) noexcept {}
