#include "policy.h"

#include <algorithm>
#include <cstdio>

ClosedLoopPolicy::ClosedLoopPolicy(PolicyConfig cfg, DcHooks hooks)
    : cfg_(std::move(cfg)), hooks_(hooks) {
  dc_for_each(
      [](const DcFunction *fn, void *ctx) noexcept {
        auto *self = static_cast<ClosedLoopPolicy *>(ctx);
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

const DcFunction *ClosedLoopPolicy::resolve_ip(uintptr_t ip) const noexcept {
  if (sorted_addrs_.empty())
    return nullptr;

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

const DcFunction *ClosedLoopPolicy::resolve_sample(
    const PerfSample &sample) const noexcept {
  if (const DcFunction *fn = resolve_ip(sample.ip))
    return fn;
  for (uintptr_t frame : sample.callchain) {
    if (const DcFunction *fn = resolve_ip(frame))
      return fn;
  }
  return nullptr;
}

void ClosedLoopPolicy::step(const std::vector<uintptr_t> &ips) {
  std::unordered_map<const DcFunction *, size_t> counts;
  size_t resolved_total = 0;
  for (uintptr_t ip : ips) {
    if (const DcFunction *fn = resolve_ip(ip)) {
      ++counts[fn];
      ++resolved_total;
    }
  }
  apply_counts(counts, resolved_total);
}

void ClosedLoopPolicy::step_samples(const std::vector<PerfSample> &samples) {
  std::unordered_map<const DcFunction *, size_t> counts;
  size_t resolved_total = 0;
  for (const auto &s : samples) {
    if (const DcFunction *fn = resolve_sample(s)) {
      ++counts[fn];
      ++resolved_total;
    }
  }
  apply_counts(counts, resolved_total);
}

void ClosedLoopPolicy::apply_counts(
    const std::unordered_map<const DcFunction *, size_t> &counts,
    size_t resolved_total) {
  if (cfg_.dry_run && resolved_total >= cfg_.min_samples) {
    std::vector<std::pair<size_t, const DcFunction *>> ranked;
    ranked.reserve(counts.size());
    for (const auto &[fn, cnt] : counts)
      ranked.push_back({cnt, fn});
    std::sort(ranked.begin(), ranked.end(),
              [](const auto &a, const auto &b) { return a.first > b.first; });
    std::fprintf(stderr, "[policy dry-run] top LLC-miss functions (n=%zu):",
                 resolved_total);
    for (size_t i = 0; i < ranked.size() && i < 5; ++i) {
      double pct = 100.0 * static_cast<double>(ranked[i].first) /
                   static_cast<double>(resolved_total);
      std::fprintf(stderr, " %s(%.1f%%)", ranked[i].second->name, pct);
    }
    std::fprintf(stderr, "\n");
    return;
  }

  for (auto &[fn, st] : states_) {
    if (cfg_.denylist.count(fn->name) > 0)
      continue;

    const auto it = counts.find(fn);
    const size_t fn_count = it != counts.end() ? it->second : 0;
    const double share =
        resolved_total > 0
            ? static_cast<double>(fn_count) / static_cast<double>(resolved_total)
            : 0.0;

    if (resolved_total >= cfg_.min_samples && share >= cfg_.enable_share) {
      ++st.high_windows;
      st.low_windows = 0;
      if (!st.enabled && st.high_windows >= cfg_.enable_streak) {
        dc_enable(fn, hooks_);
        st.enabled = true;
        std::fprintf(stderr,
                     "[policy] ENABLE  %s (share=%.1f%%, samples=%zu/%zu)\n",
                     fn->name, share * 100.0, fn_count, resolved_total);
      }
    } else if (resolved_total < cfg_.min_samples ||
               share < cfg_.disable_share) {
      ++st.low_windows;
      st.high_windows = 0;
      if (st.enabled && st.low_windows >= cfg_.disable_streak) {
        dc_disable(fn);
        st.enabled = false;
        std::fprintf(stderr,
                     "[policy] DISABLE %s (share=%.1f%%, samples=%zu/%zu)\n",
                     fn->name, share * 100.0, fn_count, resolved_total);
      }
    } else {
      st.high_windows = 0;
      st.low_windows = 0;
    }
  }
}

void ClosedLoopPolicy::disable_all() {
  for (auto &[fn, st] : states_) {
    if (st.enabled) {
      dc_disable(fn);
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
