#include "shunt.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>
#include <vector>

extern "C" uint64_t lat_inner(uint64_t x) noexcept;
extern "C" uint64_t lat_outer(uint64_t x) noexcept;
extern "C" uint64_t lat_recurse(uint64_t depth, uint64_t x) noexcept;
extern "C" uint64_t lat_throwing(uint64_t x, bool fail);

struct FnLatency {
  const char *name;
  std::atomic<uint64_t> count{0};
  std::atomic<uint64_t> total_ns{0};
  std::atomic<uint64_t> inversions{0};
  std::atomic<uint64_t> buckets[64]{};
};

static inline uint64_t now_ns() noexcept {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

static uintptr_t latency_enter(void *) noexcept {
  return static_cast<uintptr_t>(now_ns());
}

static void latency_leave(void *ctx, uintptr_t start_tok) noexcept {
  auto *st = static_cast<FnLatency *>(ctx);
  uint64_t end = now_ns();
  uint64_t start = static_cast<uint64_t>(start_tok);
  if (end < start) {
    st->inversions.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  uint64_t dt = end - start;
  int b = dt ? 63 - __builtin_clzll(dt) : 0;
  st->buckets[b].fetch_add(1, std::memory_order_relaxed);
  st->total_ns.fetch_add(dt, std::memory_order_relaxed);
  st->count.fetch_add(1, std::memory_order_relaxed);
}

static void check(bool ok, const char *msg) {
  if (!ok) {
    std::fprintf(stderr, "latency test failed: %s\n", msg);
    std::abort();
  }
}

int main() {
  const ShuntFn *f_outer = shunt_find("lat_outer");
  const ShuntFn *f_inner = shunt_find("lat_inner");
  const ShuntFn *f_rec = shunt_find("lat_recurse");
  const ShuntFn *f_thr = shunt_find("lat_throwing");
  check(f_outer && f_inner && f_rec && f_thr, "all targets found");
  FnLatency h_outer{"lat_outer"}, h_inner{"lat_inner"}, h_rec{"lat_recurse"},
      h_thr{"lat_throwing"};
  const ShuntHooks hooks_outer{latency_enter, latency_leave, &h_outer};
  const ShuntHooks hooks_inner{latency_enter, latency_leave, &h_inner};
  const ShuntHooks hooks_rec{latency_enter, latency_leave, &h_rec};
  const ShuntHooks hooks_thr{latency_enter, latency_leave, &h_thr};
  check(shunt_attach(f_outer, &hooks_outer) && shunt_enable(f_outer), "outer");
  check(shunt_attach(f_inner, &hooks_inner) && shunt_enable(f_inner), "inner");
  check(shunt_attach(f_rec, &hooks_rec) && shunt_enable(f_rec), "rec");
  check(shunt_attach(f_thr, &hooks_thr) && shunt_enable(f_thr), "thr");
  constexpr int kThreads = 4;
  constexpr int kIters = 100;
  std::vector<std::thread> threads;
  std::atomic<uint64_t> sink{0};
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&, t] {
      uint64_t acc = static_cast<uint64_t>(t + 1);
      for (int i = 0; i < kIters; ++i) {
        acc ^= lat_outer(acc);
        acc ^= lat_recurse(5, acc);
        try {
          acc ^= lat_throwing(acc, (i & 1) != 0);
        } catch (const std::runtime_error &) {
        }
      }
      sink.fetch_xor(acc, std::memory_order_relaxed);
    });
  }
  for (auto &th : threads)
    th.join();
  shunt_disable(f_outer);
  shunt_disable(f_inner);
  shunt_disable(f_rec);
  shunt_disable(f_thr);
  check(shunt_detach(f_outer) && shunt_detach(f_inner) &&
            shunt_detach(f_rec) && shunt_detach(f_thr),
        "detach");
  check(h_outer.count == kThreads * kIters, "outer count");
  check(h_inner.count == kThreads * kIters, "inner count");
  check(h_rec.count == kThreads * kIters * 6, "recursive depth-6 count");
  check(h_thr.count == kThreads * kIters, "throwing count (normal + unwind)");
  check(h_outer.inversions == 0 && h_inner.inversions == 0 &&
            h_rec.inversions == 0 && h_thr.inversions == 0,
        "zero timestamp inversions");
  check(h_outer.total_ns >= h_inner.total_ns,
        "outer duration >= nested inner duration");
  check(h_rec.total_ns > 0 && h_thr.total_ns > 0, "positive measured latency");
  for (FnLatency *h : {&h_outer, &h_inner, &h_rec, &h_thr}) {
    uint64_t bsum = 0;
    for (int b = 0; b < 64; ++b)
      bsum += h->buckets[b].load();
    check(bsum == h->count.load(), "histogram bucket sum == count");
    std::printf("latency[%s]: calls=%llu avg=%llu ns\n", h->name,
                (unsigned long long)h->count.load(),
                (unsigned long long)(h->total_ns.load() / h->count.load()));
  }
  (void)sink.load();
  return 0;
}
