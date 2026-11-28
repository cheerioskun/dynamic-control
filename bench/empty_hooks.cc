#include "dynamic_control.h"

extern "C" __attribute__((noinline))
void bench_empty_acquire(void *) noexcept {}

extern "C" __attribute__((noinline))
void bench_empty_release(void *) noexcept {}
