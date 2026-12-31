#include "comdat_test.h"
#include "shunt.h"
#include <cstdlib>
#include <cstring>

static int g_acq = 0, g_rel = 0;

static uintptr_t acq(void *) noexcept {
  return static_cast<uintptr_t>(++g_acq);
}

static void rel(void *, uintptr_t) noexcept {
  ++g_rel;
}

int main() {
  struct State {
    int count = 0;
    const char *name = nullptr;
  } st;
  shunt_for_each(
      [](const ShuntFn *f, void *ctx) noexcept {
        auto *s = static_cast<State *>(ctx);
        if (std::strstr(f->name, "comdat_fn")) {
          s->count++;
          s->name = f->name;
        }
        return true;
      },
      &st);
  if (st.count != 1 || !st.name)
    std::abort();
  const ShuntFn *fn = shunt_find(st.name);
  if (!fn)
    std::abort();
  static const ShuntHooks hooks{acq, rel, nullptr};
  if (!shunt_attach(fn, &hooks) || !shunt_enable(fn))
    std::abort();
  volatile uint64_t r1 = call_comdat_a(10);
  volatile uint64_t r2 = call_comdat_b(20);
  (void)r1;
  (void)r2;
  if (g_acq != 2 || g_rel != 2)
    std::abort();
  return 0;
}
