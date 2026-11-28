#include "acc_controller.h"

#include <algorithm>
#include <random>
#include <vector>

struct AccController {
  AccControllerConfig cfg;
  uint32_t cap;
  uint64_t last_time_us;
  uint64_t last_metric;

  // Sliding-window ring buffer for max-rate normalization.
  std::vector<double> rate_window;
  size_t window_idx = 0;
  size_t window_cnt = 0;

  // EWMA reward per capacity arm, indexed 1..max_cap.
  std::vector<double> ewma_rewards;
  std::mt19937_64 rng;

  AccController(const AccControllerConfig &config, uint64_t now_us,
                uint64_t initial_metric)
      : cfg(config),
        cap(config.init_cap),
        last_time_us(now_us),
        last_metric(initial_metric),
        rate_window(config.max_window_size, 0.0),
        ewma_rewards(config.max_cap + 1, 0.0),
        rng(config.rng_seed ? config.rng_seed : 1) {}
};

extern "C" AccControllerConfig acc_controller_default_config(
    uint32_t max_cap) noexcept {
  AccControllerConfig cfg{};
  cfg.max_cap = max_cap > 0 ? max_cap : 1;
  cfg.init_cap = 1;
  cfg.ctl_delay_us = 500;
  cfg.alpha = 0.8;
  cfg.target_norm_metric = 1.0;
  cfg.ewma_weight = 0.8;
  cfg.explore_prob = 0.3;
  cfg.max_window_size = 50;
  cfg.rng_seed = 1;
  return cfg;
}

extern "C" AccController *acc_controller_create(
    const AccControllerConfig *config, uint64_t initial_time_us,
    uint64_t initial_metric) noexcept {
  if (!config || config->max_cap == 0)
    return nullptr;
  AccControllerConfig cfg = *config;
  if (cfg.init_cap < 1)
    cfg.init_cap = 1;
  if (cfg.init_cap > cfg.max_cap)
    cfg.init_cap = cfg.max_cap;
  if (cfg.max_window_size == 0)
    cfg.max_window_size = 1;
  if (cfg.target_norm_metric <= 0.0)
    cfg.target_norm_metric = 1.0;
  return new AccController(cfg, initial_time_us, initial_metric);
}

extern "C" void acc_controller_destroy(AccController *controller) noexcept {
  delete controller;
}

extern "C" uint32_t acc_controller_update(AccController *c, uint64_t now_us,
                                          uint64_t current_metric) noexcept {
  if (!c)
    return 1;
  if (now_us < c->last_time_us || now_us - c->last_time_us < c->cfg.ctl_delay_us)
    return c->cap;

  const uint64_t dt = now_us - c->last_time_us;
  const double rate =
      (dt > 0 && current_metric >= c->last_metric)
          ? static_cast<double>(current_metric - c->last_metric) /
                static_cast<double>(dt)
          : 0.0;

  // Update sliding-window max rate.
  c->rate_window[c->window_idx] = rate;
  c->window_idx = (c->window_idx + 1) % c->rate_window.size();
  if (c->window_cnt < c->rate_window.size())
    ++c->window_cnt;

  double max_rate = c->rate_window[0];
  for (size_t i = 1; i < c->window_cnt; ++i) {
    if (c->rate_window[i] > max_rate)
      max_rate = c->rate_window[i];
  }

  // Compute normalized throughput vs. capacity reward for the current arm.
  double norm_metric = 0.0;
  if (max_rate > 0.0) {
    norm_metric = std::min(rate / max_rate, c->cfg.target_norm_metric) /
                  c->cfg.target_norm_metric;
  }
  const double norm_cap =
      static_cast<double>(c->cap) / static_cast<double>(c->cfg.max_cap);
  const double reward =
      c->cfg.alpha * norm_metric - (1.0 - c->cfg.alpha) * norm_cap;

  c->ewma_rewards[c->cap] = (1.0 - c->cfg.ewma_weight) * c->ewma_rewards[c->cap] +
                            c->cfg.ewma_weight * reward;

  // Exploit: find the arm with the highest EWMA reward.
  uint32_t best_cap = 1;
  for (uint32_t i = 1; i <= c->cfg.max_cap; ++i) {
    if (c->ewma_rewards[best_cap] < c->ewma_rewards[i])
      best_cap = i;
  }

  // Epsilon-greedy: with explore_prob, step +/-1 from best_cap.
  std::uniform_real_distribution<double> uni(0.0, 1.0);
  if (uni(c->rng) < c->cfg.explore_prob) {
    const int dir = (c->rng() & 1u) ? 1 : -1;
    int next = static_cast<int>(best_cap) + dir;
    if (next < 1)
      next = 1;
    if (next > static_cast<int>(c->cfg.max_cap))
      next = static_cast<int>(c->cfg.max_cap);
    c->cap = static_cast<uint32_t>(next);
  } else {
    c->cap = best_cap;
  }

  c->last_metric = current_metric;
  c->last_time_us = now_us;
  return c->cap;
}

extern "C" uint32_t acc_controller_capacity(
    const AccController *controller) noexcept {
  return controller ? controller->cap : 0;
}
