#include "perf_sampler.h"

#ifdef __linux__
#include <atomic>
#include <cstring>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {

struct CpuRing {
  int fd = -1;
  void *mmap_base = MAP_FAILED;
  size_t mmap_size = 0;
  size_t data_offset = 0;
  size_t data_size = 0;
};

void read_ring_bytes(const uint8_t *data, size_t data_size, uint64_t offset,
                     void *dst, size_t len) noexcept {
  size_t pos = static_cast<size_t>(offset % data_size);
  size_t first = data_size - pos;
  if (first >= len) {
    std::memcpy(dst, data + pos, len);
  } else {
    std::memcpy(dst, data + pos, first);
    std::memcpy(static_cast<uint8_t *>(dst) + first, data, len - first);
  }
}

} // namespace

struct PerfSampler {
  pid_t self_pid = 0;
  std::vector<CpuRing> rings;

  ~PerfSampler() {
    for (auto &r : rings) {
      if (r.mmap_base != MAP_FAILED)
        munmap(r.mmap_base, r.mmap_size);
      if (r.fd >= 0)
        close(r.fd);
    }
  }
};

PerfSampler *perf_sampler_create(uint64_t sample_period) noexcept {
  long ncpus = sysconf(_SC_NPROCESSORS_ONLN);
  if (ncpus <= 0)
    return nullptr;
  long page_size = sysconf(_SC_PAGESIZE);
  if (page_size <= 0)
    return nullptr;

  constexpr size_t kDataPages = 32; // 128 KiB ring per CPU on 4 KiB pages.
  const size_t data_size = static_cast<size_t>(page_size) * kDataPages;
  const size_t mmap_size = static_cast<size_t>(page_size) + data_size;

  auto *sampler = new PerfSampler();
  sampler->self_pid = getpid();

  for (long cpu = 0; cpu < ncpus; ++cpu) {
    struct perf_event_attr pe{};
    pe.size = sizeof(pe);
    pe.type = PERF_TYPE_HARDWARE;
    pe.config = PERF_COUNT_HW_CACHE_MISSES;
    pe.sample_period = sample_period > 0 ? sample_period : 5000;
    pe.sample_type = PERF_SAMPLE_IP | PERF_SAMPLE_TID | PERF_SAMPLE_CALLCHAIN;
    pe.disabled = 1;
    // Include kernel-mode LLC misses (e.g. copy_from_user inside sendmsg/recv)
    // while keeping only user-space callchain frames so misses during syscalls
    // attribute back to the calling application function.
    pe.exclude_kernel = 0;
    pe.exclude_hv = 1;
    pe.exclude_callchain_kernel = 1;

    int fd = static_cast<int>(
        syscall(SYS_perf_event_open, &pe, -1, static_cast<int>(cpu), -1, 0));
    if (fd < 0)
      continue;

    void *base =
        mmap(nullptr, mmap_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) {
      close(fd);
      continue;
    }

    ioctl(fd, PERF_EVENT_IOC_RESET, 0);
    ioctl(fd, PERF_EVENT_IOC_ENABLE, 0);

    CpuRing ring;
    ring.fd = fd;
    ring.mmap_base = base;
    ring.mmap_size = mmap_size;
    ring.data_offset = static_cast<size_t>(page_size);
    ring.data_size = data_size;
    sampler->rings.push_back(ring);
  }

  if (sampler->rings.empty()) {
    delete sampler;
    return nullptr;
  }
  return sampler;
}

void perf_sampler_destroy(PerfSampler *sampler) noexcept { delete sampler; }

void perf_sampler_drain_samples(PerfSampler *sampler,
                                std::vector<PerfSample> &samples_out) noexcept {
  if (!sampler)
    return;

  for (auto &ring : sampler->rings) {
    auto *meta = static_cast<struct perf_event_mmap_page *>(ring.mmap_base);
    uint64_t head = __atomic_load_n(&meta->data_head, __ATOMIC_ACQUIRE);
    uint64_t tail = meta->data_tail;
    const auto *data =
        static_cast<const uint8_t *>(ring.mmap_base) + ring.data_offset;

    while (tail < head) {
      struct perf_event_header hdr{};
      read_ring_bytes(data, ring.data_size, tail, &hdr, sizeof(hdr));
      if (hdr.size == 0 || tail + hdr.size > head)
        break;

      const size_t min_body =
          sizeof(uint64_t) + 2 * sizeof(uint32_t) + sizeof(uint64_t);
      if (hdr.type == PERF_RECORD_SAMPLE &&
          hdr.size >= sizeof(hdr) + min_body) {
        struct {
          uint64_t ip;
          uint32_t pid;
          uint32_t tid;
          uint64_t nr;
        } rec{};
        read_ring_bytes(data, ring.data_size, tail + sizeof(hdr), &rec,
                        sizeof(rec));
        if (static_cast<pid_t>(rec.pid) == sampler->self_pid) {
          PerfSample sample;
          sample.ip = static_cast<uintptr_t>(rec.ip);
          const size_t avail_frames =
              (hdr.size - sizeof(hdr) - sizeof(rec)) / sizeof(uint64_t);
          const size_t nr =
              rec.nr < avail_frames ? static_cast<size_t>(rec.nr) : avail_frames;
          const size_t capped = nr < 32 ? nr : 32;
          sample.callchain.reserve(capped);
          uint64_t pos = tail + sizeof(hdr) + sizeof(rec);
          for (size_t i = 0; i < capped; ++i) {
            uint64_t frame = 0;
            read_ring_bytes(data, ring.data_size, pos + i * sizeof(uint64_t),
                            &frame, sizeof(frame));
            // Skip Linux PERF_CONTEXT_* sentinel values (high bits all 1).
            if (frame < PERF_CONTEXT_MAX)
              sample.callchain.push_back(static_cast<uintptr_t>(frame));
          }
          samples_out.push_back(std::move(sample));
        }
      }
      tail += hdr.size;
    }
    __atomic_store_n(&meta->data_tail, tail, __ATOMIC_RELEASE);
  }
}

void perf_sampler_drain(PerfSampler *sampler,
                        std::vector<uintptr_t> &ips_out) noexcept {
  std::vector<PerfSample> samples;
  perf_sampler_drain_samples(sampler, samples);
  ips_out.reserve(ips_out.size() + samples.size());
  for (const auto &s : samples)
    ips_out.push_back(s.ip);
}

#else

PerfSampler *perf_sampler_create(uint64_t) noexcept { return nullptr; }
void perf_sampler_destroy(PerfSampler *) noexcept {}
void perf_sampler_drain(PerfSampler *, std::vector<uintptr_t> &) noexcept {}
void perf_sampler_drain_samples(PerfSampler *,
                                std::vector<PerfSample> &) noexcept {}

#endif
