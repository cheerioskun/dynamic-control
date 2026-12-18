#include "shunt.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <thread>

// Handwritten dispatcher isolates the runtime from the compiler pass.
namespace {
struct Counter {
  std::uint64_t tag;
  std::atomic<unsigned> acquires{0};
  std::atomic<unsigned> releases{0};
  std::atomic<std::uint64_t> acq_token_sum{0};
  std::atomic<std::uint64_t> rel_token_sum{0};
  std::atomic<unsigned> bad_tokens{0};
};

std::uintptr_t count_acquire(void *ctx) noexcept {
  auto *c = static_cast<Counter *>(ctx);
  unsigned seq = c->acquires.fetch_add(1, std::memory_order_relaxed) + 1;
  std::uintptr_t tok = static_cast<std::uintptr_t>(c->tag | seq);
  c->acq_token_sum.fetch_add(tok, std::memory_order_relaxed);
  return tok;
}

void count_release(void *ctx, std::uintptr_t token) noexcept {
  auto *c = static_cast<Counter *>(ctx);
  if ((token & 0xffff000000000000ULL) != c->tag)
    c->bad_tokens.fetch_add(1, std::memory_order_relaxed);
  c->rel_token_sum.fetch_add(token, std::memory_order_relaxed);
  c->releases.fetch_add(1, std::memory_order_relaxed);
}

void expect_zero_release(void *ctx, std::uintptr_t token) noexcept {
  auto *c = static_cast<Counter *>(ctx);
  if (token != 0)
    c->bad_tokens.fetch_add(1, std::memory_order_relaxed);
  c->releases.fetch_add(1, std::memory_order_relaxed);
}

Counter counter_a{0xAAAA000000000000ULL}, counter_b{0xBBBB000000000000ULL},
    counter_rel_only{0};
const ShuntHooks hooks_a{count_acquire, count_release, &counter_a};
const ShuntHooks hooks_b{count_acquire, count_release, &counter_b};
const ShuntHooks hooks_rel_only{nullptr, expect_zero_release, &counter_rel_only};

bool disable_in_body = false;
int dispatch(int);
int body(int);
int guard(int);

uint8_t enabled = 0;
const ShuntHooks *active_hooks = nullptr;
const ShuntFn functions[] = {
    {"fixture", reinterpret_cast<ShuntEntry>(dispatch),
     reinterpret_cast<ShuntEntry>(body), reinterpret_cast<ShuntEntry>(guard),
     &enabled, &active_hooks, 0},
};
ShuntModule module{functions, 1, nullptr};

void check(bool condition) {
  if (!condition)
    std::abort();
}

int body(int x) {
  if (disable_in_body)
    shunt_disable(functions);
  return x + 1;
}

int guard(int x) {
  std::uintptr_t token = 0xdeadbeefULL;
  const ShuntHooks *h = __shunt_fn_enter(&active_hooks, &token);
  int result = body(x);
  __shunt_fn_leave(h, token);
  return result;
}

int dispatch(int x) {
  if (__atomic_load_n(&enabled, __ATOMIC_RELAXED))
    return guard(x);
  return body(x);
}
}

int main() {
  check(shunt_find("fixture") == nullptr);
  __shunt_register_module(&module);
  check(shunt_find("absent") == nullptr);

  const auto *function = shunt_find("fixture");
  check(function == functions);
  check(shunt_find_by_addr(reinterpret_cast<const void *>(dispatch)) == function);
  check(shunt_find_by_addr(reinterpret_cast<const void *>(body)) == function);
  check(shunt_find_by_addr(reinterpret_cast<const void *>(guard)) == function);
  check(shunt_find_by_addr(nullptr) == nullptr);

  unsigned visited = 0;
  shunt_for_each(
      [](const ShuntFn *f, void *ctx) noexcept {
        if (f == functions)
          ++*static_cast<unsigned *>(ctx);
        return true;
      },
      &visited);
  check(visited == 1);

  check(dispatch(41) == 42 && counter_a.acquires == 0 && counter_a.releases == 0);
  shunt_enable(function, hooks_a);
  check(dispatch(41) == 42 && counter_a.acquires == 1 && counter_a.releases == 1);
  shunt_enable(function, hooks_b);
  check(dispatch(41) == 42 && counter_b.acquires == 1 && counter_b.releases == 1);
  shunt_disable(function);
  check(dispatch(41) == 42 && counter_b.acquires == 1 && counter_b.releases == 1);

  shunt_enable(function, hooks_a);
  disable_in_body = true;
  check(dispatch(41) == 42 && counter_a.acquires == 2 && counter_a.releases == 2);
  disable_in_body = false;
  check(dispatch(41) == 42 && counter_a.acquires == 2 && counter_a.releases == 2);

  // Release-only hooks must deterministically receive token == 0 (never stack garbage).
  shunt_enable(function, hooks_rel_only);
  check(dispatch(41) == 42 && counter_rel_only.releases == 1 &&
        counter_rel_only.bad_tokens == 0);
  shunt_disable(function);

  // Concurrent callers + two control-plane threads swapping hooks A/B and disabling.
  std::thread toggler1([&] {
    for (unsigned i = 0; i < 50000; ++i) {
      shunt_enable(function, hooks_a);
      shunt_disable(function);
    }
  });
  std::thread toggler2([&] {
    for (unsigned i = 0; i < 50000; ++i) {
      shunt_enable(function, hooks_b);
      shunt_enable(function, hooks_a);
    }
  });
  for (unsigned i = 0; i < 100000; ++i)
    check(dispatch(41) == 42);
  toggler1.join();
  toggler2.join();
  check(counter_a.acquires == counter_a.releases);
  check(counter_a.acq_token_sum == counter_a.rel_token_sum);
  check(counter_a.bad_tokens == 0);
  check(counter_b.acquires == counter_b.releases);
  check(counter_b.acq_token_sum == counter_b.rel_token_sum);
  check(counter_b.bad_tokens == 0);

  std::puts("runtime: lookup, discovery, per-function hooks, tokens, concurrent swapping passed");
}
