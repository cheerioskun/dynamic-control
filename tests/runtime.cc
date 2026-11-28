#include "dynamic_control.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

// Handwritten dispatcher isolates the runtime from the compiler pass.
namespace {
struct Counter {
  std::atomic<unsigned> acquires{0};
  std::atomic<unsigned> releases{0};
};

void count_acquire(void *ctx) noexcept {
  static_cast<Counter *>(ctx)->acquires.fetch_add(1, std::memory_order_relaxed);
}

void count_release(void *ctx) noexcept {
  static_cast<Counter *>(ctx)->releases.fetch_add(1, std::memory_order_relaxed);
}

Counter counter_a, counter_b;
const DcHooks hooks_a{count_acquire, count_release, &counter_a};
const DcHooks hooks_b{count_acquire, count_release, &counter_b};

bool disable_in_body = false;
int dispatch(int);
int body(int);
int guard(int);

DcEntry target = reinterpret_cast<DcEntry>(body);
const DcHooks *active_hooks = nullptr;
const DcFunction functions[] = {
    {"fixture", reinterpret_cast<DcEntry>(dispatch),
     reinterpret_cast<DcEntry>(body), reinterpret_cast<DcEntry>(guard),
     &target, &active_hooks},
};
DcModule module{functions, 1, nullptr};

void check(bool condition) {
  if (!condition)
    std::abort();
}

int body(int x) {
  if (disable_in_body)
    dc_disable(functions);
  return x + 1;
}

int guard(int x) {
  const DcHooks *h = __dc_enter(functions);
  int result = body(x);
  __dc_exit(h);
  return result;
}

int dispatch(int x) {
  auto destination = __atomic_load_n(&target, __ATOMIC_ACQUIRE);
  return reinterpret_cast<int (*)(int)>(destination)(x);
}
}

int main() {
  check(dc_find("fixture") == nullptr);
  __dc_register_module(&module);
  check(dc_find("absent") == nullptr);

  const auto *function = dc_find("fixture");
  check(function == functions);
  check(dc_find_by_addr(reinterpret_cast<const void *>(dispatch)) == function);
  check(dc_find_by_addr(reinterpret_cast<const void *>(body)) == function);
  check(dc_find_by_addr(reinterpret_cast<const void *>(guard)) == function);
  check(dc_find_by_addr(nullptr) == nullptr);

  unsigned visited = 0;
  dc_for_each(
      [](const DcFunction *f, void *ctx) noexcept {
        if (f == functions)
          ++*static_cast<unsigned *>(ctx);
        return true;
      },
      &visited);
  check(visited == 1);

  check(dispatch(41) == 42 && counter_a.acquires == 0 && counter_a.releases == 0);
  dc_enable(function, hooks_a);
  check(dispatch(41) == 42 && counter_a.acquires == 1 && counter_a.releases == 1);
  dc_enable(function, hooks_b);
  check(dispatch(41) == 42 && counter_b.acquires == 1 && counter_b.releases == 1);
  dc_disable(function);
  check(dispatch(41) == 42 && counter_b.acquires == 1 && counter_b.releases == 1);

  dc_enable(function, hooks_a);
  disable_in_body = true;
  check(dispatch(41) == 42 && counter_a.acquires == 2 && counter_a.releases == 2);
  disable_in_body = false;
  check(dispatch(41) == 42 && counter_a.acquires == 2 && counter_a.releases == 2);

  // Concurrent callers + two control-plane threads swapping hooks A/B and disabling.
  std::thread toggler1([&] {
    for (unsigned i = 0; i < 50000; ++i) {
      dc_enable(function, hooks_a);
      dc_disable(function);
    }
  });
  std::thread toggler2([&] {
    for (unsigned i = 0; i < 50000; ++i) {
      dc_enable(function, hooks_b);
      dc_enable(function, hooks_a);
    }
  });
  for (unsigned i = 0; i < 100000; ++i)
    check(dispatch(41) == 42);
  toggler1.join();
  toggler2.join();
  check(counter_a.acquires == counter_a.releases);
  check(counter_b.acquires == counter_b.releases);

  std::puts("runtime: lookup, discovery, per-function hooks, concurrent swapping passed");
}
