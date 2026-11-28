#include "acc_sensor.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

// Bare-metal Linux smoke test for the uncore DRAM bandwidth sensor.
int main() {
  auto *hw = acc_linux_membw_sensor_create();
  if (!hw) {
    std::puts("acc_membw_smoke: no Linux uncore DRAM PMU available (VM/macOS or permissions)");
    return 0;
  }

  AccSensor sensor = acc_linux_membw_sensor_view(hw);
  constexpr size_t kBufSize = 64 * 1024 * 1024;  // 64 MiB > typical LLC
  std::vector<uint8_t> buf(kBufSize, 1);

  const uint64_t t0 = acc_monotonic_us();
  const uint64_t b0 = sensor.read(sensor.ctx);

  // Stream through memory for ~500 ms.
  uint64_t passes = 0;
  while (acc_monotonic_us() - t0 < 500000) {
    std::memset(buf.data(), static_cast<int>(passes & 0xff), buf.size());
    ++passes;
  }

  const uint64_t t1 = acc_monotonic_us();
  const uint64_t b1 = sensor.read(sensor.ctx);
  acc_linux_membw_sensor_destroy(hw);

  const double dt_s = static_cast<double>(t1 - t0) / 1e6;
  const double mb = static_cast<double>(b1 >= b0 ? (b1 - b0) : 0) / (1024.0 * 1024.0);
  std::printf("acc_membw_smoke: passes=%llu elapsed=%.3fs dram_bytes=%.1f MiB bw=%.1f MiB/s\n",
              static_cast<unsigned long long>(passes), dt_s, mb,
              dt_s > 0.0 ? mb / dt_s : 0.0);
  return b1 > b0 ? 0 : 1;
}
