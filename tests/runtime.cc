#include "shunt.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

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

  // Strict lifecycle checks: cannot enable or detach before attach; null args fail cleanly.
  check(!shunt_enable(function));
  check(!shunt_detach(function));
  check(!shunt_attach(nullptr, &hooks_a));
  check(!shunt_attach(function, nullptr));
  check(!shunt_detach(nullptr));
  check(!shunt_enable(nullptr));
  shunt_disable(nullptr);

  // Attach -> single-owner rejection (even while disabled) -> enable -> reject attach/detach.
  check(shunt_attach(function, &hooks_a));
  check(!shunt_attach(function, &hooks_b));
  check(dispatch(41) == 42 && counter_a.acquires == 0 && counter_a.releases == 0);
  check(shunt_enable(function));
  check(dispatch(41) == 42 && counter_a.acquires == 1 && counter_a.releases == 1);
  check(!shunt_attach(function, &hooks_b));
  check(!shunt_detach(function));
  check(dispatch(41) == 42 && counter_a.acquires == 2 && counter_a.releases == 2);

  // Disable -> detach -> attach(B) -> enable.
  shunt_disable(function);
  check(dispatch(41) == 42 && counter_a.acquires == 2 && counter_a.releases == 2);
  check(shunt_detach(function));
  check(!shunt_detach(function));
  check(!shunt_enable(function));
  check(shunt_attach(function, &hooks_b));
  check(shunt_enable(function));
  check(dispatch(41) == 42 && counter_b.acquires == 1 && counter_b.releases == 1);
  shunt_disable(function);
  check(dispatch(41) == 42 && counter_b.acquires == 1 && counter_b.releases == 1);
  check(shunt_detach(function));

  // Disable inside active invocation still runs matching leave hook.
  check(shunt_attach(function, &hooks_a));
  check(shunt_enable(function));
  disable_in_body = true;
  check(dispatch(41) == 42 && counter_a.acquires == 3 && counter_a.releases == 3);
  disable_in_body = false;
  check(dispatch(41) == 42 && counter_a.acquires == 3 && counter_a.releases == 3);
  check(shunt_detach(function));

  // Release-only hooks must deterministically receive token == 0 (never stack garbage).
  check(shunt_attach(function, &hooks_rel_only));
  check(shunt_enable(function));
  check(dispatch(41) == 42 && counter_rel_only.releases == 1 &&
        counter_rel_only.bad_tokens == 0);
  shunt_disable(function);
  check(shunt_detach(function));

  // Concurrent single-owner CAS race: across 4 threads racing to attach, exactly 1 wins.
  for (unsigned round = 0; round < 200; ++round) {
    std::atomic<unsigned> winners{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> racers;
    for (int t = 0; t < 4; ++t) {
      racers.emplace_back([&, t] {
        while (!go.load(std::memory_order_acquire)) {
        }
        if (shunt_attach(function, (t & 1) ? &hooks_a : &hooks_b))
          winners.fetch_add(1, std::memory_order_relaxed);
      });
    }
    go.store(true, std::memory_order_release);
    for (auto &th : racers)
      th.join();
    check(winners.load() == 1);
    check(shunt_detach(function));
  }

  // Concurrent callers + control thread cycling attach/enable/disable/detach between A and B.
  std::thread toggler([&] {
    for (unsigned i = 0; i < 50000; ++i) {
      const ShuntHooks *h = (i & 1) ? &hooks_a : &hooks_b;
      check(shunt_attach(function, h));
      check(shunt_enable(function));
      shunt_disable(function);
      check(shunt_detach(function));
    }
  });
  for (unsigned i = 0; i < 100000; ++i)
    check(dispatch(41) == 42);
  toggler.join();
  check(counter_a.acquires == counter_a.releases);
  check(counter_a.acq_token_sum == counter_a.rel_token_sum);
  check(counter_a.bad_tokens == 0);
  check(counter_b.acquires == counter_b.releases);
  check(counter_b.acq_token_sum == counter_b.rel_token_sum);
  check(counter_b.bad_tokens == 0);

  // Bulk O(1) lock-free attach/enable/disable/detach across 2,553 distinct functions and hooks
  // (matching Redis 7.2.5's 2,553 prepared functions).
  constexpr size_t kBulkCount = 2553;
  std::vector<uint8_t> bulk_enabled(kBulkCount, 0);
  std::vector<const ShuntHooks *> bulk_hook_slots(kBulkCount, nullptr);
  std::vector<ShuntHooks> bulk_hooks(kBulkCount);
  std::vector<ShuntFn> bulk_fns(kBulkCount);
  for (size_t i = 0; i < kBulkCount; ++i) {
    bulk_hooks[i] = ShuntHooks{count_acquire, count_release,
                               reinterpret_cast<void *>(i)};
    bulk_fns[i] = ShuntFn{
        "bulk",
        reinterpret_cast<ShuntEntry>(dispatch),
        reinterpret_cast<ShuntEntry>(body),
        reinterpret_cast<ShuntEntry>(guard),
        &bulk_enabled[i],
        &bulk_hook_slots[i],
        0,
    };
  }
  const auto attach_start = std::chrono::steady_clock::now();
  for (size_t i = 0; i < kBulkCount; ++i)
    check(shunt_attach(&bulk_fns[i], &bulk_hooks[i]));
  const auto enable_start = std::chrono::steady_clock::now();
  for (size_t i = 0; i < kBulkCount; ++i)
    check(shunt_enable(&bulk_fns[i]));
  const auto enable_end = std::chrono::steady_clock::now();
  for (size_t i = 0; i < kBulkCount; ++i) {
    check(bulk_enabled[i] == 1);
    check(bulk_hook_slots[i] == &bulk_hooks[i]);
  }
  const auto disable_start = std::chrono::steady_clock::now();
  for (size_t i = 0; i < kBulkCount; ++i)
    shunt_disable(&bulk_fns[i]);
  const auto detach_start = std::chrono::steady_clock::now();
  for (size_t i = 0; i < kBulkCount; ++i)
    check(shunt_detach(&bulk_fns[i]));
  const auto detach_end = std::chrono::steady_clock::now();
  for (size_t i = 0; i < kBulkCount; ++i) {
    check(bulk_enabled[i] == 0);
    check(bulk_hook_slots[i] == nullptr);
  }
  const auto attach_us = std::chrono::duration_cast<std::chrono::microseconds>(
                             enable_start - attach_start)
                             .count();
  const auto enable_us = std::chrono::duration_cast<std::chrono::microseconds>(
                             enable_end - enable_start)
                             .count();
  const auto disable_us = std::chrono::duration_cast<std::chrono::microseconds>(
                              detach_start - disable_start)
                              .count();
  const auto detach_us = std::chrono::duration_cast<std::chrono::microseconds>(
                             detach_end - detach_start)
                             .count();
  std::printf("runtime: bulk %zu functions attach=%lld us enable=%lld us "
              "disable=%lld us detach=%lld us\n",
              kBulkCount, static_cast<long long>(attach_us),
              static_cast<long long>(enable_us),
              static_cast<long long>(disable_us),
              static_cast<long long>(detach_us));

  // Weak-vs-strong resolution and zero-alloc weak dedup:
  // Even when a weak module is registered AFTER the strong module (so it sits
  // earlier in the linked list), find/find_by_addr/for_each must pick strong.
  uint8_t weak_en_override = 0, strong_en_override = 0;
  uint8_t weak_en_dup1 = 0, weak_en_dup2 = 0;
  const ShuntHooks *weak_h_override = nullptr, *strong_h_override = nullptr;
  const ShuntHooks *weak_h_dup1 = nullptr, *weak_h_dup2 = nullptr;
  auto strong_entry = reinterpret_cast<ShuntEntry>(&count_acquire);
  auto weak_only_entry = reinterpret_cast<ShuntEntry>(&count_release);
  auto strong_body = reinterpret_cast<ShuntEntry>(&expect_zero_release);
  auto weak_body = reinterpret_cast<ShuntEntry>(&check);

  const ShuntFn strong_fns[] = {
      {"overridden", strong_entry, strong_body, strong_body,
       &strong_en_override, &strong_h_override, 0},
  };
  const ShuntFn weak_fns_a[] = {
      {"overridden", strong_entry, weak_body, weak_body,
       &weak_en_override, &weak_h_override, SHUNT_FN_WEAK},
      {"weak_only", weak_only_entry, weak_body, weak_body,
       &weak_en_dup1, &weak_h_dup1, SHUNT_FN_WEAK},
  };
  const ShuntFn weak_fns_b[] = {
      {"weak_only", weak_only_entry, weak_body, weak_body,
       &weak_en_dup2, &weak_h_dup2, SHUNT_FN_WEAK},
  };
  ShuntModule strong_mod{strong_fns, 1, nullptr};
  ShuntModule weak_mod_a{weak_fns_a, 2, nullptr};
  ShuntModule weak_mod_b{weak_fns_b, 1, nullptr};
  __shunt_register_module(&strong_mod);
  __shunt_register_module(&weak_mod_a);
  __shunt_register_module(&weak_mod_b);

  check(shunt_find("overridden") == &strong_fns[0]);
  check(shunt_find_by_addr(reinterpret_cast<const void *>(strong_entry)) ==
        &strong_fns[0]);
  check(shunt_find_by_addr(reinterpret_cast<const void *>(weak_body)) ==
        &weak_fns_a[0] ||
        shunt_find_by_addr(reinterpret_cast<const void *>(weak_body)) ==
        &weak_fns_b[0]);

  struct WeakVisitState {
    unsigned overridden_count = 0;
    unsigned weak_only_count = 0;
    const ShuntFn *overridden_fn = nullptr;
  } wvs;
  shunt_for_each(
      [](const ShuntFn *f, void *ctx) noexcept {
        auto *s = static_cast<WeakVisitState *>(ctx);
        if (f->entry == reinterpret_cast<ShuntEntry>(&count_acquire)) {
          ++s->overridden_count;
          s->overridden_fn = f;
        } else if (f->entry == reinterpret_cast<ShuntEntry>(&count_release)) {
          ++s->weak_only_count;
        }
        return true;
      },
      &wvs);
  check(wvs.overridden_count == 1 && wvs.overridden_fn == &strong_fns[0]);
  check(wvs.weak_only_count == 1);

  std::puts("runtime: lookup, discovery, attach/detach, tokens, concurrent toggle, bulk, weak passed");
}
