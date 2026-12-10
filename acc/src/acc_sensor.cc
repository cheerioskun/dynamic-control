#include "acc_sensor.h"

#include <atomic>
#include <chrono>
#include <thread>

#ifdef __linux__
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/perf_event.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>
#endif

extern "C" uint64_t acc_monotonic_us(void) noexcept {
  using namespace std::chrono;
  return static_cast<uint64_t>(
      duration_cast<microseconds>(steady_clock::now().time_since_epoch())
          .count());
}

// ---------------------------------------------------------------------------
// Background cached sensor poller (keeps syscalls off the semaphore hot path)
// ---------------------------------------------------------------------------

struct AccCachedSensor {
  AccSensor underlying;
  uint64_t refresh_us;
  std::atomic<uint64_t> cached_value{0};
  std::atomic<uint64_t> cached_ts_us{0};
  std::atomic<bool> stop{false};
  std::thread poller;

  uint64_t underlying_now_us() const noexcept {
    return underlying.now_us ? underlying.now_us(underlying.ctx)
                             : acc_monotonic_us();
  }

  void sample_once() noexcept {
    if (!underlying.read)
      return;
    const uint64_t val = underlying.read(underlying.ctx);
    const uint64_t ts = underlying_now_us();
    cached_value.store(val, std::memory_order_relaxed);
    cached_ts_us.store(ts, std::memory_order_release);
  }

  AccCachedSensor(AccSensor u, uint64_t period_us)
      : underlying(u), refresh_us(period_us > 0 ? period_us : 20) {
    sample_once();
    poller = std::thread([this] { run(); });
  }

  ~AccCachedSensor() {
    stop.store(true, std::memory_order_relaxed);
    if (poller.joinable())
      poller.join();
  }

  void run() noexcept {
    while (!stop.load(std::memory_order_relaxed)) {
      std::this_thread::sleep_for(std::chrono::microseconds(refresh_us));
      sample_once();
    }
  }
};

static uint64_t cached_sensor_read(void *ctx) noexcept {
  return static_cast<AccCachedSensor *>(ctx)->cached_value.load(
      std::memory_order_relaxed);
}

static uint64_t cached_sensor_now_us(void *ctx) noexcept {
  return static_cast<AccCachedSensor *>(ctx)->cached_ts_us.load(
      std::memory_order_acquire);
}

extern "C" AccCachedSensor *acc_cached_sensor_create(
    AccSensor underlying, uint64_t refresh_us) noexcept {
  if (!underlying.read)
    return nullptr;
  return new AccCachedSensor(underlying, refresh_us);
}

extern "C" void acc_cached_sensor_destroy(AccCachedSensor *cached) noexcept {
  delete cached;
}

extern "C" AccSensor acc_cached_sensor_view(AccCachedSensor *cached) noexcept {
  AccSensor view{};
  view.read = cached ? cached_sensor_read : nullptr;
  view.now_us = cached ? cached_sensor_now_us : nullptr;
  view.ctx = cached;
  return view;
}

// ---------------------------------------------------------------------------
// Linux perf_event_open uncore DRAM bandwidth sensor (Intel IMC + AMD DF)
// ---------------------------------------------------------------------------

#ifdef __linux__

namespace {

constexpr uint64_t kCacheLineBytes = 64;

struct PerfCounter {
  int fd = -1;
  uint64_t scale_bytes = kCacheLineBytes;
};

bool read_file_str(const std::string &path, std::string &out) {
  int fd = open(path.c_str(), O_RDONLY);
  if (fd < 0)
    return false;
  char buf[256];
  ssize_t n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if (n <= 0)
    return false;
  buf[n] = '\0';
  out.assign(buf, static_cast<size_t>(n));
  return true;
}

long read_sysfs_long(const std::string &path) {
  std::string s;
  if (!read_file_str(path, s))
    return -1;
  char *end = nullptr;
  long v = std::strtol(s.c_str(), &end, 0);
  return (end == s.c_str()) ? -1 : v;
}

std::vector<int> read_cpumask(const std::string &path) {
  std::vector<int> cpus;
  std::string s;
  if (!read_file_str(path, s))
    return {0};
  const char *p = s.c_str();
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == ',' || *p == '\n')
      ++p;
    if (!*p)
      break;
    char *end = nullptr;
    long first = std::strtol(p, &end, 10);
    if (end == p || first < 0)
      break;
    cpus.push_back(static_cast<int>(first));
    p = end;
    // If cpumask contains a range like "0-7", the PMU only needs one
    // representative CPU from that range; skip past the upper bound.
    if (*p == '-') {
      ++p;
      std::strtol(p, &end, 10);
      p = end;
    }
  }
  if (cpus.empty())
    cpus.push_back(0);
  return cpus;
}

// Parse sysfs event descriptor like "event=0x04,umask=0x03" into perf config.
bool parse_intel_event_config(const std::string &path, uint64_t &config_out) {
  std::string s;
  if (!read_file_str(path, s))
    return false;
  uint64_t event = 0, umask = 0;
  bool has_event = false;
  const char *p = s.c_str();
  while (*p) {
    if (std::strncmp(p, "event=", 6) == 0) {
      event = std::strtoull(p + 6, nullptr, 0);
      has_event = true;
    } else if (std::strncmp(p, "umask=", 6) == 0) {
      umask = std::strtoull(p + 6, nullptr, 0);
    }
    while (*p && *p != ',' && *p != '\n')
      ++p;
    if (*p)
      ++p;
  }
  if (!has_event)
    return false;
  config_out = (umask << 8) | event;
  return true;
}

int open_uncore_counter(uint32_t type, uint64_t config, int cpu) {
  struct perf_event_attr pe{};
  pe.size = sizeof(pe);
  pe.type = type;
  pe.config = config;
  pe.disabled = 1;
  pe.read_format =
      PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
  int fd = static_cast<int>(syscall(SYS_perf_event_open, &pe, -1, cpu, -1, 0));
  if (fd >= 0) {
    ioctl(fd, PERF_EVENT_IOC_RESET, 0);
    ioctl(fd, PERF_EVENT_IOC_ENABLE, 0);
  }
  return fd;
}

} // namespace

struct AccLinuxMemBwSensor {
  std::vector<PerfCounter> counters;

  ~AccLinuxMemBwSensor() {
    for (const auto &c : counters) {
      if (c.fd >= 0)
        close(c.fd);
    }
  }
};

static uint64_t linux_membw_read(void *ctx) noexcept {
  auto *s = static_cast<AccLinuxMemBwSensor *>(ctx);
  uint64_t total_bytes = 0;
  struct {
    uint64_t value;
    uint64_t time_enabled;
    uint64_t time_running;
  } data{};

  for (const auto &c : s->counters) {
    if (read(c.fd, &data, sizeof(data)) != static_cast<ssize_t>(sizeof(data)))
      continue;
    uint64_t scaled = data.value;
    if (data.time_running > 0 && data.time_enabled > data.time_running) {
      scaled = static_cast<uint64_t>(
          static_cast<double>(data.value) *
          (static_cast<double>(data.time_enabled) /
           static_cast<double>(data.time_running)));
    }
    total_bytes += scaled * c.scale_bytes;
  }
  return total_bytes;
}

extern "C" AccLinuxMemBwSensor *acc_linux_membw_sensor_create(void) noexcept {
  auto *sensor = new AccLinuxMemBwSensor();
  const std::string base = "/sys/bus/event_source/devices";

  // 1. Try Intel uncore_imc_* devices (cas_count_read + cas_count_write).
  if (DIR *dir = opendir(base.c_str())) {
    while (struct dirent *ent = readdir(dir)) {
      if (std::strncmp(ent->d_name, "uncore_imc", 10) != 0)
        continue;
      std::string dev = base + "/" + ent->d_name;
      long type = read_sysfs_long(dev + "/type");
      if (type < 0)
        continue;
      std::vector<int> cpus = read_cpumask(dev + "/cpumask");
      for (int cpu : cpus) {
        for (const char *ev : {"cas_count_read", "cas_count_write"}) {
          uint64_t cfg = 0;
          if (!parse_intel_event_config(dev + "/events/" + ev, cfg))
            continue;
          int fd = open_uncore_counter(static_cast<uint32_t>(type), cfg, cpu);
          if (fd >= 0)
            sensor->counters.push_back({fd, kCacheLineBytes});
        }
      }
    }
    closedir(dir);
  }

  // 2. Fall back to AMD Data Fabric (/sys/bus/event_source/devices/amd_df).
  if (sensor->counters.empty()) {
    std::string dev = base + "/amd_df";
    long type = read_sysfs_long(dev + "/type");
    if (type >= 0) {
      std::vector<int> cpus = read_cpumask(dev + "/cpumask");
      // Zen2/3 DRAM channel controller read+write event configs (8 channels).
      static constexpr uint64_t kAmdDfConfigs[8] = {
          0x3807, 0x3847, 0x3887, 0x38c7, 0x3907, 0x3947, 0x3987, 0x39c7};
      for (int cpu : cpus) {
        for (uint64_t cfg : kAmdDfConfigs) {
          int fd = open_uncore_counter(static_cast<uint32_t>(type), cfg, cpu);
          if (fd >= 0)
            sensor->counters.push_back({fd, kCacheLineBytes});
        }
      }
    }
  }

  if (sensor->counters.empty()) {
    delete sensor;
    return nullptr;
  }
  return sensor;
}

extern "C" void acc_linux_membw_sensor_destroy(
    AccLinuxMemBwSensor *sensor) noexcept {
  delete sensor;
}

extern "C" AccSensor acc_linux_membw_sensor_view(
    AccLinuxMemBwSensor *sensor) noexcept {
  AccSensor view{};
  view.read = sensor ? linux_membw_read : nullptr;
  view.now_us = nullptr;
  view.ctx = sensor;
  return view;
}

#else

extern "C" AccLinuxMemBwSensor *acc_linux_membw_sensor_create(void) noexcept {
  return nullptr;
}

extern "C" void acc_linux_membw_sensor_destroy(
    AccLinuxMemBwSensor *) noexcept {}

extern "C" AccSensor acc_linux_membw_sensor_view(
    AccLinuxMemBwSensor *) noexcept {
  return AccSensor{nullptr, nullptr, nullptr};
}

#endif
