#include "acc_controller.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

void check(bool cond, const char *msg) {
  if (!cond) {
    std::fprintf(stderr, "acc_controller_test failed: %s\n", msg);
    std::abort();
  }
}

// Synthetic saturating throughput curve: linear up to knee K, flat above K.
double synthetic_rate(uint32_t cap, uint32_t knee) {
  const uint32_t effective = std::min(cap, knee);
  return static_cast<double>(effective) * 100.0;
}

void test_bounds_and_cadence() {
  auto cfg = acc_controller_default_config(8);
  cfg.ctl_delay_us = 500;
  cfg.init_cap = 3;
  auto *ctl = acc_controller_create(&cfg, 1000, 0);
  check(ctl != nullptr, "controller created");
  check(acc_controller_capacity(ctl) == 3, "initial capacity honored");

  // Calls faster than ctl_delay_us must not change capacity.
  for (uint64_t t = 1000; t < 1500; t += 50) {
    uint32_t cap = acc_controller_update(ctl, t, t * 10);
    check(cap == 3, "cadence gate suppresses early updates");
  }

  // Constant zero metric must never produce NaN or out-of-bounds capacity.
  for (uint64_t step = 1; step <= 200; ++step) {
    uint32_t cap = acc_controller_update(ctl, 1000 + step * 500, 0);
    check(cap >= 1 && cap <= 8, "capacity stays within [1, max_cap] on zero metric");
  }
  acc_controller_destroy(ctl);
}

void test_knee_convergence_and_shift() {
  auto cfg = acc_controller_default_config(12);
  cfg.ctl_delay_us = 500;
  cfg.explore_prob = 0.25;
  cfg.max_window_size = 30;
  cfg.rng_seed = 42;

  uint64_t now_us = 0;
  uint64_t metric = 0;
  auto *ctl = acc_controller_create(&cfg, now_us, metric);
  check(ctl != nullptr, "controller created");

  auto run_phase = [&](uint32_t knee, int warmup_steps, int eval_steps) {
    std::vector<uint32_t> samples;
    for (int i = 0; i < warmup_steps + eval_steps; ++i) {
      uint32_t cur_cap = acc_controller_capacity(ctl);
      now_us += cfg.ctl_delay_us;
      metric += static_cast<uint64_t>(synthetic_rate(cur_cap, knee) *
                                      static_cast<double>(cfg.ctl_delay_us));
      uint32_t next_cap = acc_controller_update(ctl, now_us, metric);
      check(next_cap >= 1 && next_cap <= cfg.max_cap, "cap in bounds");
      if (i >= warmup_steps)
        samples.push_back(next_cap);
    }
    std::sort(samples.begin(), samples.end());
    return samples[samples.size() / 2];
  };

  // Phase 1: knee at 4 (out of 12).
  uint32_t med1 = run_phase(4, 120, 120);
  check(med1 >= 3 && med1 <= 5, "converges near knee=4");

  // Phase 2: knee shifts up to 8.
  uint32_t med2 = run_phase(8, 160, 120);
  check(med2 >= 7 && med2 <= 9, "re-converges upward to knee=8");

  // Phase 3: knee shifts back down to 2 (tests sliding-window max).
  uint32_t med3 = run_phase(2, 160, 120);
  check(med3 >= 1 && med3 <= 3, "re-converges downward to knee=2");

  acc_controller_destroy(ctl);
}

} // namespace

int main() {
  test_bounds_and_cadence();
  test_knee_convergence_and_shift();
  std::puts("acc_controller: bounds, cadence, knee convergence, and up/down shift passed");
}
