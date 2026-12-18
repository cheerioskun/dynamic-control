#include "acc_semaphore.h"
#include "acc_sensor.h"
#include "dynamic_control.h"
#include "perf_sampler.h"
#include "policy.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

extern "C" {
uint64_t cpu_worker(uint64_t seed, uint64_t iters) noexcept;
uint64_t mem_worker(uint64_t *buf, size_t count) noexcept;
}

namespace {

constexpr size_t kMaxSamplesPerThread = 200000;

std::uintptr_t sem_acquire_hook(void *ctx) noexcept {
  acc_sem_wait(static_cast<AccSemaphore *>(ctx));
  return 0;
}

void sem_release_hook(void *ctx, std::uintptr_t) noexcept {
  acc_sem_post(static_cast<AccSemaphore *>(ctx));
}

std::string join_names(const std::vector<std::string> &names) {
  if (names.empty())
    return "none";
  std::string out;
  for (size_t i = 0; i < names.size(); ++i) {
    if (i > 0)
      out += ",";
    out += names[i];
  }
  return out;
}

void print_latency_summary(const char *label,
                           const std::vector<std::vector<uint32_t>> &per_thread) {
  std::vector<uint32_t> all;
  size_t total = 0;
  for (const auto &v : per_thread)
    total += v.size();
  if (total == 0) {
    std::printf("  %-14s n=0\n", label);
    return;
  }
  all.reserve(total);
  for (const auto &v : per_thread)
    all.insert(all.end(), v.begin(), v.end());
  std::sort(all.begin(), all.end());
  auto pct = [&](double p) -> uint32_t {
    size_t idx = static_cast<size_t>(p * static_cast<double>(all.size() - 1));
    return all[idx];
  };
  std::printf("  %-14s n=%-8zu p50=%5u us  p99=%6u us  max=%6u us\n", label,
              all.size(), pct(0.50), pct(0.99), all.back());
}

} // namespace

int main(int argc, char **argv) {
  const unsigned hw = std::thread::hardware_concurrency();
  unsigned n_cpu_threads = hw >= 4 ? hw / 2 : 2;
  unsigned n_mem_threads = hw >= 4 ? hw / 2 : 2;
  int phase1_sec = 5;
  int phase2_sec = 10;
  int phase3_sec = 5;

  if (argc >= 3) {
    n_cpu_threads = static_cast<unsigned>(std::atoi(argv[1]));
    n_mem_threads = static_cast<unsigned>(std::atoi(argv[2]));
  }

  std::printf("closed_loop: cpu_threads=%u mem_threads=%u\n", n_cpu_threads,
              n_mem_threads);
  std::printf("closed_loop: registered DcFunctions:");
  dc_for_each(
      [](const DcFunction *fn, void *) noexcept {
        std::printf(" %s", fn->name);
        return true;
      },
      nullptr);
  std::printf("\n");

  // Layer 3 + Layer 2: adaptive semaphore backed by Linux uncore IMC sensor
  // (falls back to a manual semaphore when uncore PMU is unavailable).
  AccLinuxMemBwSensor *hw_sensor = acc_linux_membw_sensor_create();
  AccCachedSensor *cached_sensor = nullptr;
  AccSemaphore *sem = nullptr;

  if (hw_sensor) {
    cached_sensor =
        acc_cached_sensor_create(acc_linux_membw_sensor_view(hw_sensor), 200);
    auto cfg = acc_controller_default_config(n_mem_threads);
    cfg.init_cap = n_mem_threads > 1 ? n_mem_threads / 2 : 1;
    // 2 ms control cadence stays well above Linux CFS wake-up jitter for the
    // 200 us background sensor poller.
    cfg.ctl_delay_us = 2000;
    sem = acc_sem_create_adaptive(&cfg, acc_cached_sensor_view(cached_sensor));
    std::puts("closed_loop: using adaptive AccSemaphore + Linux uncore DRAM sensor");
  } else {
    sem = acc_sem_create(n_mem_threads > 2 ? 2 : 1);
    std::puts("closed_loop: no uncore PMU available; using fixed-cap AccSemaphore");
  }

  // Observer: Linux perf_event_open LLC-miss IP sampler.
  PerfSampler *sampler = perf_sampler_create(/*sample_period=*/5000);
  if (sampler) {
    std::puts("closed_loop: perf_event_open LLC-miss IP sampler active");
  } else {
    std::puts("closed_loop: perf_event_open sampler unavailable (run with sudo on bare-metal Linux)");
  }

  // Policy: composes dynamic-control + acc with zero coupling inside either lib.
  PolicyConfig pcfg{};
  ClosedLoopPolicy policy(pcfg, DcHooks{sem_acquire_hook, sem_release_hook, sem});

  // Allocate per-thread 32 MiB buffers for mem_worker (exceeds L3 cache).
  constexpr size_t kBufElements = (32 * 1024 * 1024) / sizeof(uint64_t);
  std::vector<std::vector<uint64_t>> mem_bufs(n_mem_threads);
  for (auto &b : mem_bufs)
    b.assign(kBufElements, 1);

  // Per-phase, per-thread latency histograms (zero locking on worker hot path).
  std::vector<std::vector<uint32_t>> cpu_lats[3];
  std::vector<std::vector<uint32_t>> mem_lats[3];
  for (int p = 0; p < 3; ++p) {
    cpu_lats[p].resize(n_cpu_threads);
    for (auto &v : cpu_lats[p])
      v.reserve(65536);
    mem_lats[p].resize(n_mem_threads);
    for (auto &v : mem_lats[p])
      v.reserve(16384);
  }

  std::atomic<int> current_phase{0};
  std::atomic<bool> stop{false};
  std::atomic<bool> run_mem{true};
  std::atomic<bool> policy_active{false};
  std::atomic<uint64_t> cpu_ops{0};
  std::atomic<uint64_t> mem_ops{0};
  std::atomic<uint64_t> sink{0};

  // Spawn CPU worker threads.
  std::vector<std::thread> workers;
  for (unsigned t = 0; t < n_cpu_threads; ++t) {
    workers.emplace_back([&, t] {
      uint64_t local = t + 1;
      while (!stop.load(std::memory_order_relaxed)) {
        const int p = current_phase.load(std::memory_order_relaxed);
        const uint64_t t0 = acc_monotonic_us();
        local = cpu_worker(local, 50000);
        const uint64_t dt = acc_monotonic_us() - t0;
        if (p >= 0 && p < 3 && cpu_lats[p][t].size() < kMaxSamplesPerThread)
          cpu_lats[p][t].push_back(static_cast<uint32_t>(dt));
        cpu_ops.fetch_add(1, std::memory_order_relaxed);
      }
      sink.fetch_xor(local, std::memory_order_relaxed);
    });
  }

  // Spawn memory worker threads.
  for (unsigned t = 0; t < n_mem_threads; ++t) {
    workers.emplace_back([&, t] {
      uint64_t local = 0;
      auto &buf = mem_bufs[t];
      while (!stop.load(std::memory_order_relaxed)) {
        if (!run_mem.load(std::memory_order_relaxed)) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
          continue;
        }
        // 4 MiB slice per invocation (~300-600 us per call).
        constexpr size_t kSlice = (4 * 1024 * 1024) / sizeof(uint64_t);
        for (size_t off = 0; off < buf.size() &&
                             run_mem.load(std::memory_order_relaxed) &&
                             !stop.load(std::memory_order_relaxed);
             off += kSlice) {
          const int p = current_phase.load(std::memory_order_relaxed);
          const uint64_t t0 = acc_monotonic_us();
          local ^= mem_worker(buf.data() + off, kSlice);
          const uint64_t dt = acc_monotonic_us() - t0;
          if (p >= 0 && p < 3 && mem_lats[p][t].size() < kMaxSamplesPerThread)
            mem_lats[p][t].push_back(static_cast<uint32_t>(dt));
          mem_ops.fetch_add(1, std::memory_order_relaxed);
        }
      }
      sink.fetch_xor(local, std::memory_order_relaxed);
    });
  }

  // Background policy thread (100 ms windows).
  std::thread policy_thread([&] {
    std::vector<uintptr_t> ips;
    while (!stop.load(std::memory_order_relaxed)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      ips.clear();
      perf_sampler_drain(sampler, ips);
      if (policy_active.load(std::memory_order_relaxed))
        policy.step(ips);
    }
  });

  AccSensor bw_view =
      cached_sensor ? acc_cached_sensor_view(cached_sensor) : AccSensor{};

  auto run_phase = [&](int phase_idx, const char *name, int seconds) {
    current_phase.store(phase_idx, std::memory_order_relaxed);
    uint64_t prev_cpu = cpu_ops.load(std::memory_order_relaxed);
    uint64_t prev_mem = mem_ops.load(std::memory_order_relaxed);
    uint64_t prev_bytes = bw_view.read ? bw_view.read(bw_view.ctx) : 0;
    uint64_t prev_us = acc_monotonic_us();

    for (int s = 1; s <= seconds; ++s) {
      std::this_thread::sleep_for(std::chrono::seconds(1));
      uint64_t now_cpu = cpu_ops.load(std::memory_order_relaxed);
      uint64_t now_mem = mem_ops.load(std::memory_order_relaxed);
      uint64_t now_bytes = bw_view.read ? bw_view.read(bw_view.ctx) : 0;
      uint64_t now_us = acc_monotonic_us();
      double dt = static_cast<double>(now_us - prev_us) / 1e6;
      double bw_mib_s =
          (dt > 0.0 && now_bytes >= prev_bytes)
              ? (static_cast<double>(now_bytes - prev_bytes) /
                 (1024.0 * 1024.0)) /
                    dt
              : 0.0;
      auto enabled = policy.enabled_names();
      std::printf(
          "[%-12s %2ds] cpu_ops/s=%7.0f  mem_ops/s=%6.0f  dram=%7.1f MiB/s  "
          "cap=%2u  qlen=%2llu  enabled=[%s]\n",
          name, s, static_cast<double>(now_cpu - prev_cpu) / dt,
          static_cast<double>(now_mem - prev_mem) / dt, bw_mib_s,
          acc_sem_capacity(sem),
          static_cast<unsigned long long>(acc_sem_queue_length(sem)),
          join_names(enabled).c_str());
      std::fflush(stdout);
      prev_cpu = now_cpu;
      prev_mem = now_mem;
      prev_bytes = now_bytes;
      prev_us = now_us;
    }
  };

  std::puts("\n--- Phase 1: Uncontrolled baseline ---");
  run_phase(0, "uncontrolled", phase1_sec);

  std::puts("\n--- Phase 2: Closed-loop profiler + policy active ---");
  policy_active.store(true, std::memory_order_relaxed);
  run_phase(1, "closed-loop", phase2_sec);

  std::puts("\n--- Phase 3: Phase shift (mem_worker paused -> auto-disable) ---");
  run_mem.store(false, std::memory_order_relaxed);
  run_phase(2, "mem-paused", phase3_sec);

  current_phase.store(-1, std::memory_order_relaxed);
  stop.store(true, std::memory_order_relaxed);
  policy_thread.join();
  policy.disable_all();
  for (auto &w : workers)
    w.join();

  const char *phase_names[3] = {"Phase 1 (uncontrolled)",
                                "Phase 2 (closed-loop)",
                                "Phase 3 (mem-paused)"};
  std::puts("\n--- Per-op latency summary (includes semaphore wait for mem_worker) ---");
  for (int p = 0; p < 3; ++p) {
    std::printf("%s:\n", phase_names[p]);
    print_latency_summary("cpu_worker", cpu_lats[p]);
    print_latency_summary("mem_worker", mem_lats[p]);
  }

  const uint32_t leaked = acc_sem_holders(sem);
  std::printf("\nclosed_loop: done (active_holders=%u, sink=%llu)\n", leaked,
              static_cast<unsigned long long>(sink.load()));

  perf_sampler_destroy(sampler);
  acc_sem_destroy(sem);
  acc_cached_sensor_destroy(cached_sensor);
  acc_linux_membw_sensor_destroy(hw_sensor);
  return leaked == 0 ? 0 : 1;
}
