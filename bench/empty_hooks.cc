#include "shunt.h"

extern "C" __attribute__((noinline))
uintptr_t bench_empty_enter(void *) noexcept { return 0; }

extern "C" __attribute__((noinline))
void bench_empty_leave(void *, uintptr_t) noexcept {}
