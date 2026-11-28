#ifndef ACC_CONTROLLER_H
#define ACC_CONTROLLER_H

#include <stdint.h>

#ifdef __cplusplus
#define ACC_NOEXCEPT noexcept
extern "C" {
#else
#define ACC_NOEXCEPT
#endif

// Configuration for the epsilon-greedy adaptive concurrency controller.
typedef struct AccControllerConfig {
  uint32_t max_cap;           // Maximum capacity (>= 1).
  uint32_t init_cap;          // Initial capacity, clamped to [1, max_cap].
  uint64_t ctl_delay_us;      // Minimum interval between control updates.
  double alpha;               // Weight on normalized throughput vs. capacity cost.
  double target_norm_metric;  // Saturation cap for normalized metric (default 1.0).
  double ewma_weight;         // EWMA weight on new reward samples (0..1).
  double explore_prob;        // Probability of +/-1 arm exploration (0..1).
  uint32_t max_window_size;   // Sliding window length for max-rate normalization.
  uint64_t rng_seed;          // Deterministic PRNG seed (0 uses default seed).
} AccControllerConfig;

typedef struct AccController AccController;

// Returns a config populated with Svalinn's epsilon-greedy defaults
// (ctl_delay_us=500, alpha=0.8, ewma=0.8, explore=0.3, window=50).
AccControllerConfig acc_controller_default_config(uint32_t max_cap) ACC_NOEXCEPT;

AccController *acc_controller_create(const AccControllerConfig *config,
                                     uint64_t initial_time_us,
                                     uint64_t initial_metric) ACC_NOEXCEPT;
void acc_controller_destroy(AccController *controller) ACC_NOEXCEPT;

// Advances the controller if at least ctl_delay_us has elapsed since the last
// update, and returns the current target capacity in [1, max_cap].
uint32_t acc_controller_update(AccController *controller,
                               uint64_t now_us,
                               uint64_t current_metric) ACC_NOEXCEPT;

uint32_t acc_controller_capacity(const AccController *controller) ACC_NOEXCEPT;

#ifdef __cplusplus
}
#endif
#undef ACC_NOEXCEPT
#endif
