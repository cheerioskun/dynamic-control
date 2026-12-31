// Linked with --wrap=main so Redis sources and object files stay untouched.
// Measures log2 latency histograms for setKey (n=1) or setKey + nested lookupKey (n=2).
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#include <vector>
#ifdef USE_SHUNT
#include "shunt.h"
#elif defined(USE_XRAY)
#include <xray/xray_interface.h>
#endif

namespace {
uint64_t now() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

struct Histogram {
  uint64_t bins[65]{};
  void record(uint64_t ns) { ++bins[ns ? 64 - __builtin_clzll(ns) : 0]; }
};

Histogram set_hist, lookup_hist;
uint64_t missing_enter = 0, missing_leave = 0;

#ifdef USE_SHUNT
const ShuntFn *targets[2]{};
uintptr_t enter_hook(void *) { return now(); }
void leave_hook(void *ctx, uintptr_t start) {
  static_cast<Histogram *>(ctx)->record(now() - start);
}
const ShuntHooks set_hooks{enter_hook, leave_hook, &set_hist};
const ShuntHooks lookup_hooks{enter_hook, leave_hook, &lookup_hist};

bool prepare() {
  targets[0] = shunt_find("setKey");
  targets[1] = shunt_find("lookupKey");
  return targets[0] && targets[1] &&
         shunt_attach(targets[0], &set_hooks) &&
         shunt_attach(targets[1], &lookup_hooks);
}
bool toggle(int count, bool enable) {
  for (int i = 0; i < count; ++i) {
    if (enable) {
      if (!shunt_enable(targets[i]))
        return false;
    } else {
      shunt_disable(targets[i]);
    }
  }
  return true;
}
#elif defined(USE_XRAY)
extern "C" void setKey();
extern "C" void lookupKey();

int32_t targets[2]{};
std::vector<Histogram *> hist_by_id;
struct Frame {
  int32_t id;
  uint64_t start;
};
thread_local Frame stack[64];
thread_local size_t depth = 0;

void observe(int32_t id, XRayEntryType kind) {
  if (kind == ENTRY) {
    if (depth < 64)
      stack[depth++] = {id, now()};
  } else {
    uint64_t end = now();
    if (depth && stack[depth - 1].id == id) {
      hist_by_id[size_t(id)]->record(end - stack[--depth].start);
    } else {
      size_t k = depth;
      while (k > 0 && stack[k - 1].id != id)
        --k;
      if (k > 0) {
        missing_leave += (depth - k);
        hist_by_id[size_t(id)]->record(end - stack[k - 1].start);
        depth = k - 1;
      } else {
        ++missing_enter;
      }
    }
  }
}

bool prepare() {
  __xray_init();
  const size_t n = __xray_max_function_id();
  hist_by_id.assign(n + 1, nullptr);
  for (size_t i = 1; i <= n; ++i) {
    uintptr_t addr = __xray_function_address(i);
    if (addr == reinterpret_cast<uintptr_t>(&setKey)) {
      targets[0] = int32_t(i);
      hist_by_id[i] = &set_hist;
    } else if (addr == reinterpret_cast<uintptr_t>(&lookupKey)) {
      targets[1] = int32_t(i);
      hist_by_id[i] = &lookup_hist;
    }
  }
  return targets[0] && targets[1] && __xray_set_handler(observe);
}

bool toggle(int count, bool enable) {
  for (int i = 0; i < count; ++i) {
    auto status = enable ? __xray_patch_function(targets[i])
                         : __xray_unpatch_function(targets[i]);
    if (status != XRayPatchingStatus::SUCCESS)
      return false;
  }
  return true;
}
#else
bool prepare() { return true; }
bool toggle(int, bool) { return true; }
#endif

void dump_hist(FILE *out, const Histogram &h) {
  for (size_t i = 0; i < 65; ++i)
    fprintf(out, "%s%llu", i ? " " : "", (unsigned long long)h.bins[i]);
  fputc('\n', out);
}

void report() {
#ifdef USE_XRAY
  missing_leave += depth;
#endif
  FILE *out = fopen(getenv("BENCH_HISTOGRAM"), "w");
  if (!out)
    abort();
  fprintf(out, "%llu %llu\n", (unsigned long long)missing_enter,
          (unsigned long long)missing_leave);
  dump_hist(out, set_hist);
  dump_hist(out, lookup_hist);
  fclose(out);
}

bool read_all(int fd, void *buf, size_t n) {
  auto *p = static_cast<char *>(buf);
  while (n) {
    ssize_t r = read(fd, p, n);
    if (r <= 0) return false;
    p += r;
    n -= size_t(r);
  }
  return true;
}

bool write_all(int fd, const void *buf, size_t n) {
  auto *p = static_cast<const char *>(buf);
  while (n) {
    ssize_t w = write(fd, p, n);
    if (w <= 0) return false;
    p += w;
    n -= size_t(w);
  }
  return true;
}

void sleep_until(uint64_t target_ns) {
  timespec ts{time_t(target_ns / 1000000000ull), long(target_ns % 1000000000ull)};
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}
}

struct LoopRequest {
  uint64_t start_ns, stop_ns;
  uint32_t min_us, max_us, seed, count;
};
struct ToggleRecord {
  uint64_t start_ns, end_ns, enabled;
};

void *controller(void *) {
  cpu_set_t cpus;
  CPU_ZERO(&cpus);
  CPU_SET(atoi(getenv("BENCH_CONTROL_CPU")), &cpus);
  if (sched_setaffinity(0, sizeof(cpus), &cpus))
    abort();
  int fd = atoi(getenv("BENCH_CONTROL_FD"));
  char op;
  while (read(fd, &op, 1) == 1) {
    if (op == 'E' || op == 'D') {
      uint8_t count = 0;
      if (!read_all(fd, &count, 1) || count < 1 || count > 2)
        abort();
      uint64_t t[2];
      t[0] = now();
      if (!toggle(count, op == 'E'))
        abort();
      t[1] = now();
      if (!write_all(fd, t, sizeof(t)))
        abort();
    } else if (op == 'L') {
      LoopRequest req{};
      if (!read_all(fd, &req, sizeof(req)) || req.min_us > req.max_us ||
          req.count < 1 || req.count > 2)
        abort();
      std::vector<ToggleRecord> records;
      records.reserve(8192);
      uint32_t state = req.seed ? req.seed : 1;
      auto next_delay_ns = [&]() -> uint64_t {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        uint64_t span = uint64_t(req.max_us - req.min_us) + 1;
        return (uint64_t(req.min_us) + (state % span)) * 1000ull;
      };
      bool enabled = false;
      uint64_t next_ns = req.start_ns;
      while (next_ns < req.stop_ns) {
        sleep_until(next_ns);
        enabled = !enabled;
        uint64_t t0 = now();
        if (!toggle(int(req.count), enabled))
          abort();
        uint64_t t1 = now();
        records.push_back({t0, t1, enabled ? 1ull : 0ull});
        next_ns = t1 + next_delay_ns();
      }
      if (enabled) {
        sleep_until(next_ns);
        uint64_t t0 = now();
        if (!toggle(int(req.count), false))
          abort();
        uint64_t t1 = now();
        records.push_back({t0, t1, 0ull});
      }
      uint64_t n = records.size();
      if (!write_all(fd, &n, sizeof(n)) ||
          (n && !write_all(fd, records.data(), n * sizeof(ToggleRecord))))
        abort();
    } else {
      abort();
    }
  }
  return nullptr;
}
} // namespace

extern "C" int __real_main(int, char **);
extern "C" int __wrap_main(int argc, char **argv) {
  if (getenv("BENCH_CONTROL_FD")) {
    pthread_t thread;
    if (!getenv("BENCH_HISTOGRAM") || !getenv("BENCH_CONTROL_CPU") ||
        !prepare() || atexit(report) || pthread_create(&thread, nullptr, controller, nullptr))
      abort();
    pthread_detach(thread);
  }
  return __real_main(argc, argv);
}
