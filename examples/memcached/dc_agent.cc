#include "acc_semaphore.h"
#include "acc_sensor.h"
#include "dynamic_control.h"
#include "perf_sampler.h"
#include "policy.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

void sem_acquire_hook(void *ctx) noexcept {
  acc_sem_wait(static_cast<AccSemaphore *>(ctx));
}

void sem_release_hook(void *ctx) noexcept {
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

bool env_flag(const char *name) noexcept {
  const char *v = std::getenv(name);
  return v && std::strcmp(v, "0") != 0 && std::strcmp(v, "") != 0;
}

unsigned env_uint(const char *name, unsigned fallback) noexcept {
  const char *v = std::getenv(name);
  if (!v || !*v)
    return fallback;
  unsigned long parsed = std::strtoul(v, nullptr, 10);
  return parsed > 0 ? static_cast<unsigned>(parsed) : fallback;
}

struct AgentState {
  AccLinuxMemBwSensor *hw_sensor = nullptr;
  AccCachedSensor *cached_sensor = nullptr;
  AccSemaphore *sem = nullptr;
  PerfSampler *sampler = nullptr;
  ClosedLoopPolicy *policy = nullptr;
  std::atomic<bool> stop{false};
  std::thread thread;
};

AgentState *g_agent = nullptr;

// Run after all module __dc_init constructors (priority 65535).
__attribute__((constructor)) void dc_agent_start() noexcept {
  const bool enable = env_flag("DC_AGENT_ENABLE");
  const bool dry_run = env_flag("DC_AGENT_DRY_RUN");
  if (!enable && !dry_run)
    return;

  unsigned registered = 0;
  dc_for_each(
      [](const DcFunction *, void *ctx) noexcept {
        ++*static_cast<unsigned *>(ctx);
        return true;
      },
      &registered);

  const unsigned hw = std::thread::hardware_concurrency();
  const unsigned max_cap = env_uint("DC_AGENT_MAX_CAP", hw >= 4 ? hw / 2 : 2);
  const unsigned sample_period = env_uint("DC_AGENT_PERIOD", 5000);
  const unsigned window_ms = env_uint("DC_AGENT_WINDOW_MS", 200);

  auto *st = new AgentState();
  st->hw_sensor = acc_linux_membw_sensor_create();
  if (st->hw_sensor) {
    st->cached_sensor = acc_cached_sensor_create(
        acc_linux_membw_sensor_view(st->hw_sensor), 200);
    auto cfg = acc_controller_default_config(max_cap);
    cfg.init_cap = max_cap > 1 ? max_cap / 2 : 1;
    cfg.ctl_delay_us = 2000;
    st->sem =
        acc_sem_create_adaptive(&cfg, acc_cached_sensor_view(st->cached_sensor));
  } else {
    st->sem = acc_sem_create(max_cap > 2 ? 2 : 1);
  }

  st->sampler = perf_sampler_create(sample_period);

  PolicyConfig pcfg{};
  pcfg.dry_run = dry_run && !enable;
  if (const char *deny = std::getenv("DC_AGENT_DENYLIST")) {
    std::stringstream ss(deny);
    std::string item;
    while (std::getline(ss, item, ',')) {
      if (!item.empty())
        pcfg.denylist.insert(item);
    }
  }

  st->policy = new ClosedLoopPolicy(
      std::move(pcfg), DcHooks{sem_acquire_hook, sem_release_hook, st->sem});

  std::fprintf(stderr,
               "[dc_agent] started: mode=%s registered=%u max_cap=%u "
               "hw_sensor=%s perf_sampler=%s\n",
               (dry_run && !enable) ? "dry-run" : "active", registered, max_cap,
               st->hw_sensor ? "yes" : "no", st->sampler ? "yes" : "no");

  st->thread = std::thread([st, window_ms] {
    std::vector<PerfSample> samples;
    AccSensor bw_view = st->cached_sensor
                            ? acc_cached_sensor_view(st->cached_sensor)
                            : AccSensor{};
    uint64_t prev_bytes = bw_view.read ? bw_view.read(bw_view.ctx) : 0;
    uint64_t prev_us = acc_monotonic_us();
    size_t window_samples = 0;
    unsigned ticks = 0;

    while (!st->stop.load(std::memory_order_relaxed)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(window_ms));
      samples.clear();
      perf_sampler_drain_samples(st->sampler, samples);
      window_samples += samples.size();
      st->policy->step_samples(samples);

      // Print a 1-second telemetry summary.
      if (++ticks * window_ms >= 1000) {
        ticks = 0;
        uint64_t now_bytes = bw_view.read ? bw_view.read(bw_view.ctx) : 0;
        uint64_t now_us = acc_monotonic_us();
        double dt = static_cast<double>(now_us - prev_us) / 1e6;
        double bw =
            (dt > 0.0 && now_bytes >= prev_bytes)
                ? (static_cast<double>(now_bytes - prev_bytes) /
                   (1024.0 * 1024.0)) /
                      dt
                : 0.0;
        auto enabled = st->policy->enabled_names();
        std::fprintf(stderr,
                     "[dc_agent] dram=%7.1f MiB/s  samples/s=%5zu  cap=%2u  "
                     "qlen=%2llu  holders=%2u  enabled=[%s]\n",
                     bw, window_samples, acc_sem_capacity(st->sem),
                     static_cast<unsigned long long>(
                         acc_sem_queue_length(st->sem)),
                     acc_sem_holders(st->sem), join_names(enabled).c_str());
        window_samples = 0;
        prev_bytes = now_bytes;
        prev_us = now_us;
      }
    }
  });

  g_agent = st;
}

__attribute__((destructor)) void dc_agent_stop() noexcept {
  if (!g_agent)
    return;
  g_agent->stop.store(true, std::memory_order_relaxed);
  if (g_agent->thread.joinable())
    g_agent->thread.join();
  if (g_agent->policy)
    g_agent->policy->disable_all();
  delete g_agent->policy;
  perf_sampler_destroy(g_agent->sampler);
  acc_sem_destroy(g_agent->sem);
  acc_cached_sensor_destroy(g_agent->cached_sensor);
  acc_linux_membw_sensor_destroy(g_agent->hw_sensor);
  delete g_agent;
  g_agent = nullptr;
}

} // namespace
