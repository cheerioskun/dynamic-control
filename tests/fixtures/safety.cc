#include "shunt.h"
#include <cstdint>
#include <cstdlib>
#include <execinfo.h>

static int g_bt = 0;

static uintptr_t hook_bt(void *) noexcept {
  void *buf[16];
  g_bt = backtrace(buf, 16);
  return 0;
}

extern "C" __attribute__((noinline)) uint64_t cg_eval(const uint8_t *ops,
                                                      int n) noexcept {
  static const void *dispatch[] = {&&op_add, &&op_mul, &&op_done};
  uint64_t acc = 1;
  int i = 0;
  goto *dispatch[ops[i]];
op_add:
  acc += (uint64_t)(i + 7);
  if (++i >= n)
    goto op_done;
  goto *dispatch[ops[i]];
op_mul:
  acc = acc * 3 + 5;
  if (++i >= n)
    goto op_done;
  goto *dispatch[ops[i]];
op_done:
  return acc;
}

extern "C" __attribute__((noinline)) uint64_t leaf_fn(uint64_t x) noexcept {
  volatile uint64_t v = x;
  v = v * 3 + 7;
  v ^= v >> 2;
  v = v * 5 + 11;
  return v;
}

extern "C" __attribute__((noinline)) uint64_t mid_fn(uint64_t x) noexcept {
  volatile uint64_t y = leaf_fn(x + 1);
  return y + 1;
}

int main() {
  uint8_t prog[] = {0, 1, 0, 1, 2};
  if (cg_eval(prog, 5) != 119)
    std::abort();
  if (shunt_find("cg_eval") != nullptr)
    std::abort();
  const ShuntFn *fn = shunt_find("leaf_fn");
  if (!fn)
    std::abort();
  static const ShuntHooks hooks{hook_bt, nullptr, nullptr};
  if (!shunt_attach(fn, &hooks) || !shunt_enable(fn))
    std::abort();
  volatile uint64_t r = mid_fn(41);
  (void)r;
  if (g_bt < 5)
    std::abort();
  return 0;
}
