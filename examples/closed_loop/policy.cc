#include "policy.h"

#include <algorithm>
#include <cstdio>

ClosedLoopPolicy::ClosedLoopPolicy(PolicyConfig cfg, ShuntHooks hooks)
    : cfg_(cfg), hooks_(hooks) {
  shunt_for_each(
      [](const ShuntFn *fn, void *ctx) noexcept {
        auto *self = static_cast<ClosedLoopPolicy *>(ctx);
        if (!shunt_attach(fn, &self->hooks_))
          return true;
        self->sorted_addrs_.push_back(
            {reinterpret_cast<uintptr_t>(fn->body), fn});
        self->states_[fn] = PolicyFunctionState{fn, false, 0, 0};
        return true;
      },
      this);

  std::sort(sorted_addrs_.begin(), sorted_addrs_.end(),
            [](const AddrEntry &a, const AddrEntry &b) {
              return a.start < b.start;
            });
}

ClosedLoopPolicy::~ClosedLoopPolicy() {
  disable_all();
  for (auto &[fn, st] : states_)
    shunt_detach(fn);
}

const ShuntFn *ClosedLoopPolicy::resolve_ip(uintptr_t ip) const noexcept {
  if (sorted_addrs_.empty())
    return nullptr;

  // Binary search for the largest body start address <= ip.
  auto it = std::upper_bound(
      sorted_addrs_.begin(), sorted_addrs_.end(), ip,
      [](uintptr_t addr, const AddrEntry &e) { return addr < e.start; });
  if (it == sorted_addrs_.begin())
    return nullptr;
  --it;

  if (ip - it->start > cfg_.max_fn_span)
    return nullptr;
  return it->fn;
}

void ClosedLoopPolicy::step(const std::vector<uintptr_t> &ips) {
  std::unordered_map<const ShuntFn *, size_t> counts;
  size_t resolved_total = 0;

  for (uintptr_t ip : ips) {
    if (const ShuntFn *fn = resolve_ip(ip)) {
      ++counts[fn];
      ++resolved_total;
    }
  }

  for (auto &[fn, st] : states_) {
    const size_t fn_count = counts[fn];
    const double share =
        resolved_total > 0
            ? static_cast<double>(fn_count) / static_cast<double>(resolved_total)
            : 0.0;

    if (resolved_total >= cfg_.min_samples && share >= cfg_.enable_share) {
      ++st.high_windows;
      st.low_windows = 0;
      if (!st.enabled && st.high_windows >= cfg_.enable_streak) {
        shunt_enable(fn);
        st.enabled = true;
        std::printf("[policy] ENABLE  %s (share=%.1f%%, samples=%zu/%zu)\n",
                    fn->name, share * 100.0, fn_count, resolved_total);
        std::fflush(stdout);
      }
    } else if (resolved_total < cfg_.min_samples ||
               share < cfg_.disable_share) {
      ++st.low_windows;
      st.high_windows = 0;
      if (st.enabled && st.low_windows >= cfg_.disable_streak) {
        shunt_disable(fn);
        st.enabled = false;
        std::printf("[policy] DISABLE %s (share=%.1f%%, samples=%zu/%zu)\n",
                    fn->name, share * 100.0, fn_count, resolved_total);
        std::fflush(stdout);
      }
    } else {
      // Inside hysteresis deadband: hold current state, reset streaks.
      st.high_windows = 0;
      st.low_windows = 0;
    }
  }
}

void ClosedLoopPolicy::disable_all() {
  for (auto &[fn, st] : states_) {
    if (st.enabled) {
      shunt_disable(fn);
      st.enabled = false;
    }
  }
}

std::vector<std::string> ClosedLoopPolicy::enabled_names() const {
  std::vector<std::string> names;
  for (const auto &[fn, st] : states_) {
    if (st.enabled)
      names.emplace_back(fn->name);
  }
  std::sort(names.begin(), names.end());
  return names;
}
