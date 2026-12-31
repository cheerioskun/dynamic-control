#include "shunt.h"
#include <cstdint>
#include <cstdlib>

uint64_t inlineable_helper(uint64_t x) noexcept;
extern "C" uint64_t kept_target(uint64_t x) noexcept;

static int g_acq = 0, g_rel = 0;

static uintptr_t acq(void *) noexcept {
  return static_cast<uintptr_t>(++g_acq);
}

static void rel(void *, uintptr_t) noexcept {
  ++g_rel;
}

int main() {
  const ShuntFn *fn = shunt_find("kept_target");
  if (!fn)
    std::abort();
  static const ShuntHooks hooks{acq, rel, nullptr};
  if (!shunt_attach(fn, &hooks) || !shunt_enable(fn))
    std::abort();
  volatile uint64_t r = kept_target(inlineable_helper(42));
  (void)r;
  if (g_acq != 1 || g_rel != 1)
    std::abort();
  return 0;
}
