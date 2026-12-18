#ifndef EXAMPLES_CLOSED_LOOP_POLICY_H
#define EXAMPLES_CLOSED_LOOP_POLICY_H

#include "shunt.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct PolicyConfig {
  double enable_share = 0.30;  // Enable if function >= 30% of window samples.
  double disable_share = 0.10; // Disable if function < 10% of window samples.
  size_t min_samples = 20;     // Ignore quiet windows below this sample floor.
  unsigned enable_streak = 2;  // Consecutive high windows before enabling.
  unsigned disable_streak = 3; // Consecutive low windows before disabling.
  uintptr_t max_fn_span = 64 * 1024; // Max byte span for body-address matching.
};

struct PolicyFunctionState {
  const ShuntFn *fn = nullptr;
  bool enabled = false;
  unsigned high_windows = 0;
  unsigned low_windows = 0;
};

// Maps sampled IPs to registered ShuntFns and applies hysteresis to
// dynamically enable/disable the provided ShuntHooks.
class ClosedLoopPolicy {
public:
  ClosedLoopPolicy(PolicyConfig cfg, ShuntHooks hooks);
  ~ClosedLoopPolicy();
  ClosedLoopPolicy(const ClosedLoopPolicy &) = delete;
  ClosedLoopPolicy &operator=(const ClosedLoopPolicy &) = delete;

  // Resolves an interior instruction pointer to its enclosing ShuntFn*.
  const ShuntFn *resolve_ip(uintptr_t ip) const noexcept;

  // Evaluates one window of sampled IPs and calls shunt_enable / shunt_disable.
  void step(const std::vector<uintptr_t> &ips);

  // Disables all currently enabled functions cleanly.
  void disable_all();

  // Returns names of currently enabled functions.
  std::vector<std::string> enabled_names() const;

private:
  struct AddrEntry {
    uintptr_t start;
    const ShuntFn *fn;
  };

  PolicyConfig cfg_;
  ShuntHooks hooks_;
  std::vector<AddrEntry> sorted_addrs_;
  std::unordered_map<const ShuntFn *, PolicyFunctionState> states_;
};

#endif
