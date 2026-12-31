#include "shunt.h"
#include <cstdint>
#include <cstdlib>
#include <cstring>

extern "C" uint64_t weak_override_fn(uint64_t x) noexcept;

static int g_enter = 0, g_leave = 0;

static uintptr_t hook_enter(void *) noexcept {
  return static_cast<uintptr_t>(++g_enter);
}

static void hook_leave(void *, uintptr_t) noexcept {
  ++g_leave;
}

int main() {
  struct State {
    int count = 0;
    const ShuntFn *seen = nullptr;
  } st;
  shunt_for_each(
      [](const ShuntFn *f, void *ctx) noexcept {
        auto *s = static_cast<State *>(ctx);
        if (std::strcmp(f->name, "weak_override_fn") == 0) {
          ++s->count;
          s->seen = f;
        }
        return true;
      },
      &st);
  if (st.count != 1 || !st.seen || (st.seen->flags & SHUNT_FN_WEAK) != 0)
    std::abort();
  const ShuntFn *by_name = shunt_find("weak_override_fn");
  const ShuntFn *by_addr =
      shunt_find_by_addr(reinterpret_cast<const void *>(&weak_override_fn));
  if (by_name != st.seen || by_addr != st.seen)
    std::abort();
  static const ShuntHooks hooks{hook_enter, hook_leave, nullptr};
  if (!shunt_attach(by_name, &hooks) || !shunt_enable(by_name))
    std::abort();
  uint64_t expected = 10;
  expected = expected * 7 + 13;
  expected = expected ^ (expected >> 3);
  expected = expected * 11 + 17;
  if (weak_override_fn(10) != expected)
    std::abort();
  if (g_enter != 1 || g_leave != 1)
    std::abort();
  shunt_disable(by_name);
  if (!shunt_detach(by_name))
    std::abort();
  return 0;
}
