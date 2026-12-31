#include "shunt.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

extern "C" {
std::uint64_t controlled(std::uint64_t) noexcept;
void notify(std::uint64_t *) noexcept;
std::uint64_t recursive(std::uint64_t) noexcept;
std::uint64_t disable_self(std::uint64_t) noexcept;
std::uint64_t sum10(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                    std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                    std::uint64_t, std::uint64_t) noexcept;
double floating(double, double) noexcept;
struct Big128 {
  std::uint64_t w[16];
};
std::uint64_t sum_struct128(Big128) noexcept;
std::uint64_t other_module(std::uint64_t) noexcept;
}

namespace {
struct Counter {
  std::atomic<unsigned> acquires{0};
  std::atomic<unsigned> releases{0};
};

std::uintptr_t count_acquire(void *ctx) noexcept {
  return static_cast<Counter *>(ctx)->acquires.fetch_add(
             1, std::memory_order_relaxed) +
         1;
}

void count_release(void *ctx, std::uintptr_t) noexcept {
  static_cast<Counter *>(ctx)->releases.fetch_add(1, std::memory_order_relaxed);
}

struct LifoTokenCheck {
  std::uintptr_t next_token = 100;
  std::uintptr_t stack[32]{};
  unsigned depth = 0;
  unsigned max_depth = 0;
  unsigned verified = 0;
  bool ok = true;
};

std::uintptr_t lifo_acquire(void *ctx) noexcept {
  auto *s = static_cast<LifoTokenCheck *>(ctx);
  std::uintptr_t tok = s->next_token++;
  if (s->depth < 32)
    s->stack[s->depth] = tok;
  ++s->depth;
  if (s->depth > s->max_depth)
    s->max_depth = s->depth;
  return tok;
}

void lifo_release(void *ctx, std::uintptr_t token) noexcept {
  auto *s = static_cast<LifoTokenCheck *>(ctx);
  if (s->depth == 0 || s->depth > 32 || s->stack[s->depth - 1] != token)
    s->ok = false;
  else
    ++s->verified;
  if (s->depth > 0)
    --s->depth;
}

Counter counter_a, counter_b;
const ShuntHooks hooks_a{count_acquire, count_release, &counter_a};
const ShuntHooks hooks_b{count_acquire, count_release, &counter_b};

const ShuntFn *disable_current = nullptr;

void check(bool condition, const char *message) {
  if (!condition) {
    std::fprintf(stderr, "smoke failed: %s\n", message);
    std::abort();
  }
}

const ShuntFn *find(const char *name) {
  auto *function = shunt_find(name);
  check(function != nullptr, name);
  return function;
}
}

extern "C" void fixture_disable_current() noexcept {
  if (disable_current)
    shunt_disable(disable_current);
}

int main(int argc, char **argv) {
  check(controlled(7) == 22, "initial result");
  check(shunt_find("missing") == nullptr, "missing name");

  if (argc > 1 && std::strcmp(argv[1], "--expect-unprepared") == 0) {
    check(shunt_find("controlled") == nullptr, "pass disabled");
    check(shunt_find("sum10") == nullptr, "pass disabled (sum10)");
    std::puts("smoke: plugin off leaves targets unprepared");
    return 0;
  }

  if (argc > 1 && std::strcmp(argv[1], "--expect-default-threshold") == 0) {
    // Default -shunt-min-insts=10 skips tiny 3-inst controlled() and prepares >=10-inst sum10().
    check(shunt_find("controlled") == nullptr, "tiny function skipped under default threshold");
    const auto *sum = find("sum10");
    check(shunt_attach(sum, &hooks_a), "attach sum10");
    check(shunt_enable(sum), "enable sum10");
    check(sum10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) == 55, "sum10 result");
    check(counter_a.acquires == 1 && counter_a.releases == 1, "sum10 hooked");
    shunt_disable(sum);
    check(shunt_detach(sum), "detach sum10");
    std::puts("smoke: default 10-instruction threshold verified");
    return 0;
  }

  const auto *function = find("controlled");
  check(shunt_find_by_addr(reinterpret_cast<const void *>(&controlled)) == function,
        "shunt_find_by_addr matches entry");

  unsigned count = 0;
  shunt_for_each(
      [](const ShuntFn *, void *ctx) noexcept {
        ++*static_cast<unsigned *>(ctx);
        return true;
      },
      &count);
  check(count >= 7, "shunt_for_each enumerates both modules");

  check(counter_a.acquires == 0 && counter_a.releases == 0, "starts disabled");
  check(shunt_attach(function, &hooks_a), "attach controlled");
  check(shunt_enable(function), "enable controlled");
  check(controlled(7) == 22 && counter_a.acquires == 1 && counter_a.releases == 1,
        "enabled direct call");
  auto *address = &controlled;
  check(address(8) == 25 && counter_a.acquires == 2 && counter_a.releases == 2,
        "function address");

  // Bind a different hook set to a second function concurrently.
  auto *other = find("other_module");
  check(shunt_attach(other, &hooks_b), "attach other_module");
  check(shunt_enable(other), "enable other_module");
  check(other_module(7) == 9 && counter_b.acquires == 1 && counter_b.releases == 1,
        "second module with independent hook set");
  check(counter_a.acquires == 2, "independent hook counters do not collide");
  shunt_disable(other);
  check(shunt_detach(other), "detach other_module");
  shunt_disable(function);
  check(shunt_detach(function), "detach controlled");
  check(controlled(7) == 22 && counter_a.acquires == 2 && counter_a.releases == 2,
        "disabled again");

  auto *notification = find("notify");
  check(shunt_attach(notification, &hooks_a), "attach notify");
  check(shunt_enable(notification), "enable notify");
  std::uint64_t value = 10;
  notify(&value);
  check(value == 11 && counter_a.acquires == 3 && counter_a.releases == 3,
        "void/pointer forwarding");
  shunt_disable(notification);
  check(shunt_detach(notification), "detach notify");

  auto *recursion = find("recursive");
  LifoTokenCheck lifo{};
  const ShuntHooks lifo_hooks{lifo_acquire, lifo_release, &lifo};
  check(shunt_attach(recursion, &lifo_hooks), "attach recursive");
  check(shunt_enable(recursion), "enable recursive");
  check(recursive(5) == 120 && lifo.ok && lifo.depth == 0 &&
            lifo.verified >= 1 && lifo.max_depth == lifo.verified,
        "recursive result and LIFO per-invocation tokens");
  shunt_disable(recursion);
  check(shunt_detach(recursion), "detach recursive");

  auto *sum = find("sum10");
  check(shunt_attach(sum, &hooks_a), "attach sum10");
  check(shunt_enable(sum), "enable sum10");
  check(sum10(1, 2, 3, 4, 5, 6, 7, 8, 9, 10) == 55, "stack argument forwarding");
  shunt_disable(sum);
  check(shunt_detach(sum), "detach sum10");

  auto *fp = find("floating");
  check(shunt_attach(fp, &hooks_a), "attach floating");
  check(shunt_enable(fp), "enable floating");
  check(floating(1.25, 2.5) == 3.75, "floating-point forwarding");
  shunt_disable(fp);
  check(shunt_detach(fp), "detach floating");

  // 128-byte struct by value: skipped on x86-64 (byval), prepared on ARM64.
  Big128 big{};
  for (std::uint64_t i = 0; i < 16; ++i)
    big.w[i] = i + 1;
  if (const auto *big_fn = shunt_find("sum_struct128")) {
    check(shunt_attach(big_fn, &hooks_a), "attach sum_struct128");
    check(shunt_enable(big_fn), "enable sum_struct128");
    check(sum_struct128(big) == 41, "struct128 hooked forwarding");
    shunt_disable(big_fn);
    check(shunt_detach(big_fn), "detach sum_struct128");
  }
  check(sum_struct128(big) == 41, "struct128 unhooked call");

  disable_current = find("disable_self");
  check(shunt_attach(disable_current, &hooks_a), "attach disable_self");
  check(shunt_enable(disable_current), "enable disable_self");
  auto before = counter_a.acquires.load();
  check(disable_self(7) == 8, "disable inside active invocation");
  check(counter_a.acquires == before + 1 && counter_a.releases == counter_a.acquires,
        "active guard still releases after disable");
  check(disable_self(7) == 8 && counter_a.acquires == before + 1, "next entry unhooked");
  check(shunt_detach(disable_current), "detach disable_self");
  disable_current = nullptr;

  std::thread toggler([&] {
    for (unsigned i = 0; i < 100000; ++i) {
      check(shunt_attach(function, (i & 1) ? &hooks_a : &hooks_b), "attach in toggler");
      check(shunt_enable(function), "enable in toggler");
      shunt_disable(function);
      check(shunt_detach(function), "detach in toggler");
    }
  });
  for (unsigned i = 0; i < 100000; ++i)
    check(controlled(i) == i * 3 + 1, "call racing with toggle/swap");
  toggler.join();
  check(counter_a.acquires == counter_a.releases, "balanced hook A after concurrent swap");
  check(counter_b.acquires == counter_b.releases, "balanced hook B after concurrent swap");

  std::puts("smoke: threshold, discovery, per-function hooks, two modules, recursion, ABI, concurrent swap passed");
}
