#ifndef EXAMPLES_CLOSED_LOOP_POLICY_H
#define EXAMPLES_CLOSED_LOOP_POLICY_H

#include "dynamic_control.h"
#include "perf_sampler.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct PolicyConfig {
  double enable_share = 0.30;  // Enable if function >= 30% of window samples.
  double disable_share = 0.10; // Disable if function < 10% of window samples.
  size_t min_samples = 20;     // Ignore quiet windows below this sample floor.
  unsigned enable_streak = 2;  // Consecutive high windows before enabling.
  unsigned disable_streak = 3; // Consecutive low windows before disabling.
  uintptr_t max_fn_span = 64 * 1024; // Max byte span for body-address matching.
  bool dry_run = false;              // Log top functions without enabling hooks.
  std::unordered_set<std::string> denylist; // Functions never to hook.
};

struct PolicyFunctionState {
  const DcFunction *fn = nullptr;
  bool enabled = false;
  unsigned high_windows = 0;
  unsigned low_windows = 0;
};

// Maps sampled IPs (or callchains) to registered DcFunctions and applies
// hysteresis to dynamically enable/disable the provided DcHooks.
class ClosedLoopPolicy {
public:
  ClosedLoopPolicy(PolicyConfig cfg, DcHooks hooks);

  // Resolves an interior instruction pointer to its enclosing DcFunction*.
  const DcFunction *resolve_ip(uintptr_t ip) const noexcept;

  // Resolves leaf IP first, then walks user callchain frames (attributing
  // libc/memcpy LLC misses back to the calling DcFunction).
  const DcFunction *resolve_sample(const PerfSample &sample) const noexcept;

  // Evaluates one window of leaf IPs or full callchain samples.
  void step(const std::vector<uintptr_t> &ips);
  void step_samples(const std::vector<PerfSample> &samples);

  // Disables all currently enabled functions cleanly.
  void disable_all();

  // Returns names of currently enabled functions.
  std::vector<std::string> enabled_names() const;

private:
  void apply_counts(const std::unordered_map<const DcFunction *, size_t> &counts,
                    size_t resolved_total);

  struct AddrEntry {
    uintptr_t start;
    const DcFunction *fn;
  };

  PolicyConfig cfg_;
  DcHooks hooks_;
  std::vector<AddrEntry> sorted_addrs_;
  std::unordered_map<const DcFunction *, PolicyFunctionState> states_;
};

#endif
