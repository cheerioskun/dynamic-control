#include "shunt.h"
#include <stdint.h>
#include <stdlib.h>

uint64_t c_only_work(uint64_t x);

static int g_enter = 0, g_leave = 0;

static uintptr_t hook_enter(void *ctx) {
  (void)ctx;
  return (uintptr_t)(++g_enter);
}

static void hook_leave(void *ctx, uintptr_t token) {
  (void)ctx;
  if (token != (uintptr_t)g_enter)
    abort();
  ++g_leave;
}

int main(void) {
  const ShuntFn *fn = shunt_find("c_only_work");
  if (!fn)
    abort();
  static const ShuntHooks hooks = {hook_enter, hook_leave, NULL};
  if (!shunt_attach(fn, &hooks) || !shunt_enable(fn))
    abort();
  uint64_t expected = 42;
  expected = expected * 3 + 7;
  expected = expected ^ (expected >> 2);
  expected = expected * 5 + 11;
  if (c_only_work(42) != expected)
    abort();
  if (g_enter != 1 || g_leave != 1)
    abort();
  shunt_disable(fn);
  if (!shunt_detach(fn))
    abort();
  return 0;
}
