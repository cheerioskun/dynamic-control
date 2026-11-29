#ifndef EXAMPLES_CLOSED_LOOP_PERF_SAMPLER_H
#define EXAMPLES_CLOSED_LOOP_PERF_SAMPLER_H

#include <cstdint>
#include <vector>

// Lightweight Linux perf_event_open LLC-miss IP sampler.
// Opens one per-CPU mmap ring buffer filtering samples to the current PID.
// Returns nullptr on non-Linux platforms or when perf_event_open is unavailable.
struct PerfSampler;

PerfSampler *perf_sampler_create(uint64_t sample_period) noexcept;
void perf_sampler_destroy(PerfSampler *sampler) noexcept;

// Drains all pending instruction-pointer samples for this process into ips_out.
void perf_sampler_drain(PerfSampler *sampler,
                        std::vector<uintptr_t> &ips_out) noexcept;

#endif
