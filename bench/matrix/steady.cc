#include "shunt.h"
#include "fixture.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <random>
#include <sched.h>
#include <string>
#include <time.h>
#include <unordered_map>
#include <vector>
#include <xray/xray_interface.h>

using Fptr = U (*)(U) noexcept;
static std::array<unsigned, 4096> order;
static void run_set(Fptr *table, int count) {
  U x = 1;
  for (int i = 0; i < count; i++)
    x = table[order[i & 4095]](x);
  asm volatile("" ::"r"(x));
}
struct Case {
  const char *prefix, *shape;
  void (*run)(int);
};
struct Desc {
  const char *name;
  uintptr_t address;
  const ShuntFn *dc = nullptr;
  int32_t id = 0;
  ShuntHooks hooks{};
};
#include "generated.inc"

struct Event {
  U ticks;
  int32_t id;
  int kind;
};
static thread_local Event ring[1024];
static thread_local U cursor = 0;
static inline U counter() {
  U t;
  asm volatile("isb; mrs %0,cntvct_el0" : "=r"(t)::"memory");
  return t;
}
template <bool stamp>
__attribute__((noinline)) static void record(int32_t id, int kind) {
  ring[cursor++ & 1023] = {stamp ? counter() : 0, id, kind};
}
template <bool stamp> static uintptr_t entry(void *ctx) {
  record<stamp>(intptr_t(ctx), 0);
  return 0;
}
template <bool stamp> static void leave(void *ctx, uintptr_t) {
  record<stamp>(intptr_t(ctx), 1);
}
template <bool stamp> static void xlog(int32_t id, XRayEntryType type) {
  record<stamp>(id, type);
}
static uintptr_t empty_enter(void *) { return 0; }
static void empty_leave(void *, uintptr_t) {}
static void xempty(int32_t, XRayEntryType) {}
static void paired(Desc &d, int payload) {
  ShuntEnterFn a = empty_enter;
  ShuntLeaveFn b = empty_leave;
  if (payload == 1) {
    a = entry<false>;
    b = leave<false>;
  }
  if (payload == 2) {
    a = entry<true>;
    b = leave<true>;
  }
  shunt_disable(d.dc);
  shunt_detach(d.dc);
  d.hooks = {a, b, reinterpret_cast<void *>(intptr_t(d.id))};
  assert(shunt_attach(d.dc, &d.hooks));
  assert(shunt_enable(d.dc));
}
static U cpu_time() {
  timespec t;
  if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t))
    abort();
  return U(t.tv_sec) * 1000000000 + t.tv_nsec;
}
static void check_events(Desc &d, Fptr fn, bool enabled, bool stamp) {
  U before = cursor;
  assert(fn(7) == 22);
  assert(cursor - before == (enabled ? 2u : 0u));
  if (!enabled)
    return;
  for (int k = 0; k < 2; k++) {
    auto e = ring[(before + k) & 1023];
    assert(e.id == d.id && e.kind == k && ((e.ticks != 0) == stamp));
  }
}

int main(int argc, char **argv) {
  assert(argc == 3 || (argc == 4 && !strcmp(argv[3], "arguments")));
  unsigned block = atoi(argv[1]);
  int count = atoi(argv[2]);
  cpu_set_t cpus;
  CPU_ZERO(&cpus);
  CPU_SET(1, &cpus);
  assert(!sched_setaffinity(0, sizeof(cpus), &cpus));
  std::unordered_map<uintptr_t, int> ids;
  for (size_t i = 1; i <= __xray_max_function_id(); i++)
    ids[__xray_function_address(i)] = i;
  assert(ids.size() == std::size(descs));
  for (auto &d : descs) {
    d.dc = shunt_find(d.name);
    d.id = ids.at(d.address);
    assert(d.dc && d.id);
  }
  for (int payload : {1, 2}) {
    assert(__xray_set_handler(payload == 1 ? xlog<false> : xlog<true>));
    assert(__xray_patch() == SUCCESS);
    for (auto &d : descs)
      paired(d, payload);
    for (auto f : {xr_u1, dc_u1, direct_u1})
      check_events(descs[0], f, true, payload == 2);
    check_results(block + 1);
    for (int i = 0; i < 256; i++) {
      for (Fptr f :
           {plain_table[i], dc_table[i], direct_table[i], xr_table[i]}) {
        U before = cursor;
        assert(f(7) == U(21 + i + 1));
        if (f == plain_table[i]) {
          assert(cursor == before);
          continue;
        }
        assert(cursor - before == 2);
        for (int event = 0; event < 2; event++) {
          const auto &item = ring[(before + event) & 1023];
          assert(item.id == ids.at(reinterpret_cast<uintptr_t>(xr_table[i])) &&
                 item.kind == event);
        }
      }
    }
    assert(__xray_unpatch() == SUCCESS);
    for (auto &d : descs)
      shunt_disable(d.dc);
    for (auto f : {xr_u1, dc_u1, plain_u1})
      check_events(descs[0], f, false, false);
  }
  struct Job {
    Case c;
    std::string mode;
    int payload, size;
    bool random;
  };
  std::vector<Job> jobs;
  for (auto c : cases) {
    if (argc == 4 && (!strcmp(c.shape, "set") || !strncmp(c.shape, "ret_", 4)))
      continue;
    std::vector<std::string> modes = {c.prefix};
    if (!strcmp(c.prefix, "dc") || !strcmp(c.prefix, "xr"))
      modes = {std::string(c.prefix) + "_off", std::string(c.prefix) + "_on"};
    for (auto mode : modes) {
      if (!strcmp(c.shape, "set")) {
        for (int size : {1, 16, 256})
          for (bool random : {false, true}) {
            if (size > 1 || !random)
              jobs.push_back({c, mode, 0, size, random});
          }
      } else {
        jobs.push_back({c, mode, 0, 0, false});
        if (argc == 3 && !strcmp(c.shape, "u1") &&
            (mode == "dc_on" || mode == "xr_on" || mode == "direct"))
          for (int p : {1, 2})
            jobs.push_back({c, mode, p, 0, false});
      }
    }
  }
  std::mt19937 rng(9167 + block);
  std::shuffle(jobs.begin(), jobs.end(), rng);
  puts("block,mode,shape,payload,active,shuffled,calls,cpu_ns");
  for (auto &j : jobs) {
    bool xr = j.mode == "xr_on";
    bool dc = j.mode == "dc_on" || j.mode == "direct";
    int p = j.payload;
    assert(__xray_set_handler(p == 0   ? xempty
                              : p == 1 ? xlog<false>
                                       : xlog<true>));
    assert((xr ? __xray_patch() : __xray_unpatch()) == SUCCESS);
    for (auto &d : descs) {
      if (dc)
        paired(d, p);
      else
        shunt_disable(d.dc);
    }
    if (j.size) {
      for (size_t i = 0; i < order.size(); i++)
        order[i] = i % j.size;
      std::mt19937 order_rng(0xDAC + block);
      if (j.random)
        std::shuffle(order.begin(), order.end(), order_rng);
    }
    j.c.run(16384);
    U before = cursor;
    U t = cpu_time();
    j.c.run(count);
    U elapsed = cpu_time() - t;
    assert(cursor - before == (p ? U(count) * 2 : 0));
    printf("%u,%s,%s,%d,%d,%d,%d,%lu\n", block, j.mode.c_str(), j.c.shape, p,
           j.size, j.random, count, elapsed);
  }
}
