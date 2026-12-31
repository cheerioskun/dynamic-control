#include "shunt.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <sched.h>
#include <thread>
#include <time.h>
#include <vector>
#include <xray/xray_interface.h>

using U = uint64_t;
extern "C" U dc_scalar(U) noexcept;
extern "C" U xr_scalar(U) noexcept;

static U now() {
  timespec t;
  if (clock_gettime(CLOCK_MONOTONIC_RAW, &t))
    std::abort();
  return U(t.tv_sec) * 1000000000 + t.tv_nsec;
}
static void pin(int cpu) {
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  if (sched_setaffinity(0, sizeof(set), &set)) {
    perror("affinity");
    std::abort();
  }
}
static void wait_until(U time) {
  while (now() < time) {
  }
}
static thread_local volatile U entries;
static thread_local int pair_depth;
static thread_local U pair_matched;
static thread_local U pair_unmatched_enter;
static thread_local U pair_unmatched_exit;

static uintptr_t empty_acq(void *) { return 0; }
static void empty_rel(void *, uintptr_t) {}
static uintptr_t observe(void *) {
  ++entries;
  return 0;
}
static void xempty(int32_t, XRayEntryType) {}
static void xobserve(int32_t, XRayEntryType event) {
  if (event == ENTRY)
    ++entries;
}
static uintptr_t dc_pair_enter(void *) {
  if (pair_depth != 0)
    ++pair_unmatched_enter;
  pair_depth = 1;
  return 1;
}
static void dc_pair_exit(void *, uintptr_t) {
  if (pair_depth == 1) {
    pair_depth = 0;
    ++pair_matched;
  } else {
    ++pair_unmatched_exit;
  }
}
static void xr_pair_handler(int32_t, XRayEntryType event) {
  if (event == ENTRY) {
    if (pair_depth != 0)
      ++pair_unmatched_enter;
    pair_depth = 1;
  } else if (event == EXIT || event == TAIL) {
    if (pair_depth == 1) {
      pair_depth = 0;
      ++pair_matched;
    } else {
      ++pair_unmatched_exit;
    }
  }
}

struct Control {
  bool xray, visible, pairing;
  const ShuntFn *dc = shunt_find("dc_scalar");
  int id = 0;
  void attach_hooks() {
    if (xray)
      return;
    static const ShuntHooks pair_hooks{dc_pair_enter, dc_pair_exit, nullptr};
    static const ShuntHooks observe_hooks{observe, empty_rel, nullptr};
    static const ShuntHooks empty_hooks{empty_acq, empty_rel, nullptr};
    shunt_disable(dc);
    shunt_detach(dc);
    assert(shunt_attach(dc, pairing ? &pair_hooks
                                    : (visible ? &observe_hooks : &empty_hooks)));
  }
  Control(bool xr, bool vis, bool pair = false)
      : xray(xr), visible(vis), pairing(pair) {
    assert(dc);
    for (size_t i = 1; i <= __xray_max_function_id(); ++i)
      if (__xray_function_address(i) == reinterpret_cast<uintptr_t>(&xr_scalar))
        id = i;
    assert(id && __xray_set_handler(pairing   ? xr_pair_handler
                                    : visible ? xobserve
                                              : xempty));
    attach_hooks();
  }
  void set(bool on) {
    if (xray) {
      auto status =
          on ? __xray_patch_function(id) : __xray_unpatch_function(id);
      if (status != SUCCESS) {
        fprintf(stderr, "XRay status %d\n", status);
        abort();
      }
    } else if (on) {
      assert(shunt_enable(dc));
    } else
      shunt_disable(dc);
  }
};

constexpr int batch = 128;
struct Interval {
  U start, end;
};
struct alignas(64) Worker {
  std::vector<Interval> samples;
  U seen = 0, calls = 0, start = 0, end = 0;
  U matched = 0, unmatched_enter = 0, unmatched_exit = 0;
};
struct Gate {
  alignas(64) std::atomic<int> ready{0};
  alignas(64) std::atomic<bool> start{false};
  alignas(64) std::atomic<bool> stop{false};
};

template <auto target>
void work(int cpu, Worker &w, Gate &gate, bool visible, bool sustained,
          bool new_on) {
  pin(cpu);
  U value = 1;
  // Fault in the storage before either clock window starts.
  if (!visible && !sustained)
    w.samples.resize(65536);
  for (int i = 0; i < 4096; i++)
    value = target(value);
  if (visible) {
    auto before = entries;
    value = target(value);
    assert((entries != before) != new_on);
  }
  gate.ready.fetch_add(1);
  while (!gate.start.load(std::memory_order_acquire)) {
  }
  size_t count = 0;
  w.start = now();
  if (visible) {
    while (!gate.stop.load(std::memory_order_relaxed)) {
      auto before = entries;
      value = target(value);
      if ((entries != before) == new_on) {
        w.seen = now();
        break;
      }
    }
  } else {
    while (!gate.stop.load(std::memory_order_relaxed)) {
      U t = sustained ? 0 : now();
      for (int j = 0; j < batch; j++)
        value = target(value);
      if (!sustained) {
        if (count == w.samples.size())
          break;
        w.samples[count] = {t, now()};
      }
      ++count;
    }
  }
  w.end = now();
  w.calls = count * batch;
  if (!visible && !sustained)
    w.samples.resize(count);
  asm volatile("" ::"r"(value) : "memory");
}

template <auto target>
void work_pairing(int cpu, Worker &w, Gate &gate) {
  pin(cpu);
  pair_depth = 0;
  pair_matched = 0;
  pair_unmatched_enter = 0;
  pair_unmatched_exit = 0;
  U value = 1;
  for (int i = 0; i < 4096; i++)
    value = target(value);
  pair_depth = 0;
  pair_matched = 0;
  pair_unmatched_enter = 0;
  pair_unmatched_exit = 0;
  gate.ready.fetch_add(1);
  while (!gate.start.load(std::memory_order_acquire)) {
  }
  U calls = 0;
  while (!gate.stop.load(std::memory_order_relaxed)) {
    value = target(value);
    if (pair_depth != 0) {
      ++pair_unmatched_enter;
      pair_depth = 0;
    }
    ++calls;
  }
  w.calls = calls;
  w.matched = pair_matched;
  w.unmatched_enter = pair_unmatched_enter;
  w.unmatched_exit = pair_unmatched_exit;
  asm volatile("" ::"r"(value) : "memory");
}

static int64_t delta(U t, U origin) { return int64_t(t) - int64_t(origin); }
static void isolated(Control &ctl, int n, int trial, bool on, bool sham) {
  // A sham leaves the caller in the destination state for the whole
  // observation.
  ctl.set(sham ? on : !on);
  Gate gate;
  std::vector<Worker> workers(n);
  std::vector<std::thread> threads;
  for (int i = 0; i < n; ++i)
    threads.emplace_back(ctl.xray ? work<xr_scalar> : work<dc_scalar>, i + 1,
                         std::ref(workers[i]), std::ref(gate), ctl.visible,
                         false, on);
  while (gate.ready.load() != n) {
  }
  gate.start.store(true);
  wait_until(now() + 150000);
  U a = now();
  if (!sham)
    ctl.set(on);
  U b = now();
  wait_until(b + (ctl.visible ? 300000 : 150000));
  gate.stop.store(true);
  for (auto &t : threads)
    t.join();
  printf("api,%d,%d,%d,%d,%" PRIu64 "\n", n, trial, on, sham, b - a);
  for (int i = 0; i < n; ++i) {
    auto &w = workers[i];
    if (ctl.visible) {
      printf("seen,%d,%d,%d,%d,%" PRId64 ",%" PRId64 "\n", n, trial, on, i,
             w.seen ? delta(w.seen, a) : INT64_MAX,
             w.seen ? delta(w.seen, b) : INT64_MAX);
    } else {
      // Keep raw batches around the transition, plus a matched later reference
      // window.
      for (const auto &s : w.samples) {
        if (s.end < a - 15000 || (s.start > b + 15000 && s.start < b + 40000) ||
            s.start > b + 90000)
          continue;
        printf("batch,%d,%d,%d,%d,%d,%" PRId64 ",%" PRId64 ",%" PRIu64 "\n", n,
               trial, on, sham, i, delta(s.start, a), delta(s.start, b),
               s.end - s.start);
      }
    }
  }
}

static void sustained(Control &ctl, int n, const char *mode) {
  bool on = strcmp(mode, "on") == 0;
  bool toggle = !strcmp(mode, "fast") || !strcmp(mode, "100us");
  ctl.set(on);
  Gate gate;
  std::vector<Worker> workers(n);
  std::vector<std::thread> threads;
  for (int i = 0; i < n; ++i)
    threads.emplace_back(ctl.xray ? work<xr_scalar> : work<dc_scalar>, i + 1,
                         std::ref(workers[i]), std::ref(gate), false, true,
                         false);
  while (gate.ready.load() != n) {
  }
  U start = now(), deadline = start + 30000000, next = start, flips = 0,
    on_ns = 0, last = start;
  gate.start.store(true);
  do {
    if (toggle) {
      U before = now();
      if (before >= next) {
        if (on)
          on_ns += before - last;
        ctl.set(!on);
        U after = now();
        // Split transition duration evenly across old and new state so
        // asymmetric enable/disable API times do not skew on_fraction.
        on_ns += (after - before) / 2;
        last = after;
        on = !on;
        ++flips;
        // Schedule the next switch from its completion, spacing both states
        // equally.
        next = after + (!strcmp(mode, "100us") ? 100000 : 0);
      }
    }
  } while (now() < deadline);
  U end = now();
  if (on)
    on_ns += end - last;
  gate.stop.store(true);
  for (auto &t : threads)
    t.join();
  for (int i = 0; i < n; ++i)
    printf("rate,%s,%d,%d,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
           ",%" PRIu64 "\n",
           mode, n, i, flips, end - start, on_ns, workers[i].calls,
           workers[i].end - workers[i].start);
}

static void pairing_probe(Control &ctl, int n) {
  bool on = false;
  ctl.set(on);
  Gate gate;
  std::vector<Worker> workers(n);
  std::vector<std::thread> threads;
  for (int i = 0; i < n; ++i)
    threads.emplace_back(
        ctl.xray ? work_pairing<xr_scalar> : work_pairing<dc_scalar>, i + 1,
        std::ref(workers[i]), std::ref(gate));
  while (gate.ready.load() != n) {
  }
  U start = now(), deadline = start + 30000000, flips = 0;
  gate.start.store(true);
  do {
    on = !on;
    ctl.set(on);
    ++flips;
  } while (now() < deadline);
  gate.stop.store(true);
  for (auto &t : threads)
    t.join();
  ctl.set(false);
  for (int i = 0; i < n; ++i)
    printf("pair,%d,%d,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
           ",%" PRIu64 "\n",
           n, i, flips, workers[i].calls, workers[i].matched,
           workers[i].unmatched_enter, workers[i].unmatched_exit);
}

// Resume a warmed caller a fixed interval after the controller starts an
// update. A sham uses the same handshakes and warms the destination state
// throughout.
template <auto target> static void handoff(Control &ctl, int seed) {
  struct Trial {
    bool on, sham;
    int calls;
    U elapsed = 0, controller = 0;
  };
  std::vector<Trial> trials;
  for (int i = 0; i < 256; i++)
    for (bool on : {false, true})
      for (bool sham : {false, true})
        for (int count : {1, 8, 128})
          trials.push_back({on, sham, count});
  std::mt19937 rng(8103 + seed);
  std::shuffle(trials.begin(), trials.end(), rng);
  alignas(64) std::atomic<unsigned> signal{0};
  alignas(64) std::atomic<unsigned> ack{0};
  std::thread caller([&] {
    pin(1);
    U x = 1;
    for (unsigned i = 0; i < trials.size(); i++) {
      auto &t = trials[i];
      unsigned warm = 2 * i + 1, go = warm + 1;
      while (signal.load(std::memory_order_acquire) != warm) {
      }
      for (int j = 0; j < 128; j++)
        x = target(x);
      ack.store(warm, std::memory_order_release);
      while (signal.load(std::memory_order_acquire) != go) {
      }
      U start = now();
      for (int j = 0; j < t.calls; j++)
        x = target(x);
      t.elapsed = now() - start;
      ack.store(go, std::memory_order_release);
    }
    asm volatile("" ::"r"(x) : "memory");
  });
  for (unsigned i = 0; i < trials.size(); i++) {
    auto &t = trials[i];
    unsigned warm = 2 * i + 1, go = warm + 1;
    ctl.set(t.sham ? t.on : !t.on);
    signal.store(warm, std::memory_order_release);
    while (ack.load(std::memory_order_acquire) != warm) {
    }
    U start = now();
    if (!t.sham)
      ctl.set(t.on);
    t.controller = now() - start;
    wait_until(start + 15000);
    signal.store(go, std::memory_order_release);
    while (ack.load(std::memory_order_acquire) != go) {
    }
  }
  caller.join();
  for (const auto &t : trials)
    printf("burst,%d,%d,%d,%lu,%lu\n", t.on, t.sham, t.calls, t.elapsed,
           t.controller);
}

static void amortized(Control &ctl, int n) {
  Gate gate;
  std::vector<Worker> workers(n);
  std::vector<std::thread> threads;
  for (int i = 0; i < n; i++)
    threads.emplace_back(ctl.xray ? work<xr_scalar> : work<dc_scalar>, i + 1,
                         std::ref(workers[i]), std::ref(gate), false, true,
                         false);
  while (gate.ready.load() != n) {
  }
  gate.start.store(true);
  wait_until(now() + 100000);
  int pairs = ctl.xray ? 4096 : 65536;
  U start = now();
  for (int i = 0; i < pairs; i++) {
    ctl.set(true);
    ctl.set(false);
  }
  U elapsed = now() - start;
  gate.stop.store(true);
  for (auto &t : threads)
    t.join();
  printf("pairs,%d,%d,%lu\n", n, pairs, elapsed);
}

int main(int argc, char **argv) {
  assert(argc == 5);
  pin(0);
  // Ensure multithreaded libc mutex semantics for all paths, including
  // first-enable and zero-caller isolated/amortized runs.
  std::thread([] {}).join();
  bool vis = !strcmp(argv[2], "visible");
  bool pair = !strcmp(argv[2], "pairing");
  Control ctl(!strcmp(argv[1], "xr"), vis, pair);
  int n = atoi(argv[3]), reps = atoi(argv[4]);
  assert(n == 0 || n == 1 || n == 3);
  // Measure cold first-enable before warming registration/patching (always
  // zero active callers; analyze.py records it only for the n=0 series).
  U a = now();
  ctl.set(true);
  U b = now();
  printf("first,%" PRIu64 "\n", b - a);
  ctl.set(false);
  if (!strcmp(argv[2], "check")) {
    auto target = ctl.xray ? xr_scalar : dc_scalar;
    assert(__xray_set_handler(xobserve));
    ctl.visible = true;
    ctl.attach_hooks();
    for (int i = 0; i < 40; i++) {
      bool on = (i % 2) == 0;
      ctl.set(on);
      U before = entries;
      assert(target(i) == U(i) * 3 + 1);
      assert(entries - before == U(on));
    }
    return 0;
  }
  if (!strcmp(argv[2], "burst")) {
    if (ctl.xray)
      handoff<xr_scalar>(ctl, reps);
    else
      handoff<dc_scalar>(ctl, reps);
  } else if (!strcmp(argv[2], "pairs")) {
    amortized(ctl, n);
  } else if (!strcmp(argv[2], "pairing")) {
    pairing_probe(ctl, n);
  } else if (!strcmp(argv[2], "clock")) {
    for (int i = 0; i < 4096; i++) {
      U t = now();
      U end = now();
      printf("clock,%lu\n", end - t);
    }
  } else if (!strcmp(argv[2], "rates")) {
    const char *modes[] = {"fast", "on", "100us", "off"};
    for (int i = 0; i < 4; i++)
      sustained(ctl, n, modes[(i + reps) % 4]);
  } else
    for (int i = 0; i < reps; i++) {
      for (int j = 0; j < 2; j++) {
        bool on = (i + j) % 2;
        isolated(ctl, n, i, on, false);
        if (!vis)
          isolated(ctl, n, i, on, true);
      }
    }
}
