#ifndef ACC_SENSOR_H
#define ACC_SENSOR_H

#include <stdint.h>

#ifdef __cplusplus
#define ACC_NOEXCEPT noexcept
extern "C" {
#else
#define ACC_NOEXCEPT
#endif

// Minimal monotonic resource sensor interface.
// read(ctx) returns a monotonically non-decreasing cumulative resource counter
// (e.g., cumulative DRAM bytes transferred across memory channels).
// now_us(ctx) returns monotonic microseconds; if NULL, acc_monotonic_us() is used.
typedef struct AccSensor {
  uint64_t (*read)(void *ctx);
  uint64_t (*now_us)(void *ctx);
  void *ctx;
} AccSensor;

// Portable monotonic clock in microseconds.
uint64_t acc_monotonic_us(void) ACC_NOEXCEPT;

// Background poller that refreshes any underlying AccSensor into an atomic
// cache every refresh_us microseconds, keeping syscalls off the hot path.
typedef struct AccCachedSensor AccCachedSensor;

AccCachedSensor *acc_cached_sensor_create(AccSensor underlying,
                                          uint64_t refresh_us) ACC_NOEXCEPT;
void acc_cached_sensor_destroy(AccCachedSensor *cached) ACC_NOEXCEPT;
AccSensor acc_cached_sensor_view(AccCachedSensor *cached) ACC_NOEXCEPT;

// Linux perf_event_open uncore DRAM bandwidth sensor (auto-discovers Intel
// uncore_imc_* via sysfs or AMD amd_df, with multiplexing scaling).
// Returns NULL on unsupported platforms (e.g., macOS) or if PMU access is
// unavailable.
typedef struct AccLinuxMemBwSensor AccLinuxMemBwSensor;

AccLinuxMemBwSensor *acc_linux_membw_sensor_create(void) ACC_NOEXCEPT;
void acc_linux_membw_sensor_destroy(AccLinuxMemBwSensor *sensor) ACC_NOEXCEPT;
AccSensor acc_linux_membw_sensor_view(AccLinuxMemBwSensor *sensor) ACC_NOEXCEPT;

#ifdef __cplusplus
}
#endif
#undef ACC_NOEXCEPT
#endif
