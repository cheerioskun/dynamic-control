// Open-loop Poisson Memcached ASCII client measuring per-class (Rcpu vs Rmem)
// goodput and p50/p95/p99 latency without coordinated omission.

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

uint64_t now_us() noexcept {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          Clock::now().time_since_epoch())
          .count());
}

int connect_tcp(const char *host, int port) {
  struct addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo *res = nullptr;
  std::string port_s = std::to_string(port);
  if (getaddrinfo(host, port_s.c_str(), &hints, &res) != 0)
    return -1;

  int fd = -1;
  for (auto *p = res; p; p = p->ai_next) {
    fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (fd < 0)
      continue;
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    if (connect(fd, p->ai_addr, p->ai_addrlen) == 0)
      break;
    close(fd);
    fd = -1;
  }
  freeaddrinfo(res);
  return fd;
}

bool send_all(int fd, const void *buf, size_t len) {
  const auto *p = static_cast<const uint8_t *>(buf);
  while (len > 0) {
    ssize_t n = send(fd, p, len, 0);
    if (n <= 0)
      return false;
    p += n;
    len -= static_cast<size_t>(n);
  }
  return true;
}

// Buffered socket reader for Memcached ASCII responses.
class Conn {
public:
  explicit Conn(int fd) : fd_(fd) {}
  ~Conn() {
    if (fd_ >= 0)
      close(fd_);
  }

  bool set_key(const std::string &key, const std::string &val) {
    std::string hdr = "set " + key + " 0 0 " + std::to_string(val.size()) + "\r\n";
    if (!send_all(fd_, hdr.data(), hdr.size()) ||
        !send_all(fd_, val.data(), val.size()) || !send_all(fd_, "\r\n", 2))
      return false;
    std::string line;
    return read_line(line) && line.rfind("STORED", 0) == 0;
  }

  bool get_key(const std::string &key, size_t &bytes_out) {
    std::string cmd = "get " + key + "\r\n";
    if (!send_all(fd_, cmd.data(), cmd.size()))
      return false;
    bytes_out = 0;
    std::string line;
    while (read_line(line)) {
      if (line == "END")
        return true;
      if (line.rfind("VALUE ", 0) == 0) {
        // VALUE <key> <flags> <bytes>
        size_t last_sp = line.rfind(' ');
        if (last_sp == std::string::npos)
          return false;
        size_t nbytes = std::strtoull(line.c_str() + last_sp + 1, nullptr, 10);
        if (!skip_bytes(nbytes + 2)) // payload + "\r\n"
          return false;
        bytes_out += nbytes;
      } else {
        return false;
      }
    }
    return false;
  }

private:
  bool refill() {
    if (pos_ < end_)
      return true;
    ssize_t n = recv(fd_, buf_, sizeof(buf_), 0);
    if (n <= 0)
      return false;
    pos_ = 0;
    end_ = static_cast<size_t>(n);
    return true;
  }

  bool read_line(std::string &out) {
    out.clear();
    while (true) {
      if (!refill())
        return false;
      while (pos_ < end_) {
        char c = buf_[pos_++];
        if (c == '\n') {
          if (!out.empty() && out.back() == '\r')
            out.pop_back();
          return true;
        }
        out.push_back(c);
      }
    }
  }

  bool skip_bytes(size_t n) {
    while (n > 0) {
      if (!refill())
        return false;
      size_t avail = end_ - pos_;
      size_t take = avail < n ? avail : n;
      pos_ += take;
      n -= take;
    }
    return true;
  }

  int fd_ = -1;
  char buf_[65536];
  size_t pos_ = 0;
  size_t end_ = 0;
};

struct ClassStats {
  std::vector<uint32_t> lats_us;
  uint64_t ok = 0;
  uint64_t err = 0;
};

void print_class(const char *name, const std::vector<ClassStats> &per_thread,
                 double elapsed_s, double target_rps) {
  std::vector<uint32_t> all;
  uint64_t ok = 0, err = 0;
  for (const auto &s : per_thread) {
    ok += s.ok;
    err += s.err;
    all.insert(all.end(), s.lats_us.begin(), s.lats_us.end());
  }
  if (all.empty()) {
    std::printf("  %-6s target=%7.0f rps  achieved=%7.0f rps  err=%llu\n", name,
                target_rps, 0.0, static_cast<unsigned long long>(err));
    return;
  }
  std::sort(all.begin(), all.end());
  auto pct = [&](double p) -> uint32_t {
    return all[static_cast<size_t>(p * static_cast<double>(all.size() - 1))];
  };
  std::printf(
      "  %-6s target=%7.0f rps  achieved=%7.0f rps  p50=%5u us  p95=%6u us  "
      "p99=%6u us  max=%6u us  err=%llu\n",
      name, target_rps, static_cast<double>(ok) / elapsed_s, pct(0.50),
      pct(0.95), pct(0.99), all.back(), static_cast<unsigned long long>(err));
}

} // namespace

int main(int argc, char **argv) {
  std::string host = "127.0.0.1";
  int port = 11211;
  double cpu_rps = 20000.0;
  double mem_rps = 2000.0;
  int duration_s = 10;
  int cpu_conns = 16;
  int mem_conns = 16;
  int cpu_keys = 4096;
  int mem_keys = 2048;
  size_t cpu_val_bytes = 64;
  size_t mem_val_bytes = 256 * 1024; // 256 KiB * 2048 = 512 MiB >> L3
  bool preload = true;

  for (int i = 1; i < argc; ++i) {
    auto next = [&](const char *flag) -> const char * {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "Missing value for %s\n", flag);
        std::exit(1);
      }
      return argv[++i];
    };
    if (std::strcmp(argv[i], "--host") == 0) host = next("--host");
    else if (std::strcmp(argv[i], "--port") == 0) port = std::atoi(next("--port"));
    else if (std::strcmp(argv[i], "--cpu-rps") == 0) cpu_rps = std::atof(next("--cpu-rps"));
    else if (std::strcmp(argv[i], "--mem-rps") == 0) mem_rps = std::atof(next("--mem-rps"));
    else if (std::strcmp(argv[i], "--duration") == 0) duration_s = std::atoi(next("--duration"));
    else if (std::strcmp(argv[i], "--cpu-conns") == 0) cpu_conns = std::atoi(next("--cpu-conns"));
    else if (std::strcmp(argv[i], "--mem-conns") == 0) mem_conns = std::atoi(next("--mem-conns"));
    else if (std::strcmp(argv[i], "--mem-keys") == 0) mem_keys = std::atoi(next("--mem-keys"));
    else if (std::strcmp(argv[i], "--mem-bytes") == 0) mem_val_bytes = std::strtoull(next("--mem-bytes"), nullptr, 10);
    else if (std::strcmp(argv[i], "--no-preload") == 0) preload = false;
    else {
      std::fprintf(stderr,
                   "Usage: %s [--host H] [--port P] [--cpu-rps R] [--mem-rps R] "
                   "[--duration S] [--cpu-conns N] [--mem-conns N] [--mem-keys N] "
                   "[--mem-bytes B] [--no-preload]\n",
                   argv[0]);
      return 1;
    }
  }

  if (preload) {
    int fd = connect_tcp(host.c_str(), port);
    if (fd < 0) {
      std::fprintf(stderr, "mc_loadgen: failed to connect to %s:%d\n",
                   host.c_str(), port);
      return 1;
    }
    Conn conn(fd);
    std::string small_val(cpu_val_bytes, 'c');
    std::string large_val(mem_val_bytes, 'm');
    std::printf("mc_loadgen: preloading %d cpu keys (%zu B) + %d mem keys (%zu KiB = %.1f MiB)...\n",
                cpu_keys, cpu_val_bytes, mem_keys, mem_val_bytes / 1024,
                static_cast<double>(mem_keys) * static_cast<double>(mem_val_bytes) /
                    (1024.0 * 1024.0));
    std::fflush(stdout);
    for (int i = 0; i < cpu_keys; ++i) {
      if (!conn.set_key("cpu_" + std::to_string(i), small_val)) {
        std::fprintf(stderr, "mc_loadgen: failed preloading cpu_%d\n", i);
        return 1;
      }
    }
    for (int i = 0; i < mem_keys; ++i) {
      if (!conn.set_key("mem_" + std::to_string(i), large_val)) {
        std::fprintf(stderr, "mc_loadgen: failed preloading mem_%d (check memcached -m memory limit)\n", i);
        return 1;
      }
    }
    std::puts("mc_loadgen: preload complete");
  }

  auto run_worker = [&](const char *prefix, int nkeys, double total_rps,
                        int nconns, std::vector<ClassStats> &stats_vec,
                        uint64_t end_us, std::vector<std::thread> &threads) {
    if (total_rps <= 0.0 || nconns <= 0)
      return;
    stats_vec.resize(static_cast<size_t>(nconns));
    const double per_conn_rate = total_rps / static_cast<double>(nconns);
    for (int c = 0; c < nconns; ++c) {
      threads.emplace_back([&, c, prefix, nkeys, per_conn_rate, end_us] {
        int fd = connect_tcp(host.c_str(), port);
        if (fd < 0) {
          stats_vec[c].err++;
          return;
        }
        Conn conn(fd);
        std::mt19937_64 rng(0x9e3779b97f4a7c15ull ^ static_cast<uint64_t>(c + 1));
        std::exponential_distribution<double> exp_dist(per_conn_rate / 1e6);
        std::uniform_int_distribution<int> key_dist(0, nkeys - 1);

        auto &st = stats_vec[c];
        st.lats_us.reserve(65536);

        double next_t = static_cast<double>(now_us());
        while (true) {
          next_t += exp_dist(rng);
          const uint64_t intended_us = static_cast<uint64_t>(next_t);
          if (intended_us >= end_us)
            break;

          // Wait until the Poisson arrival time (open-loop: do not reset next_t
          // if the previous request finished late!).
          uint64_t cur = now_us();
          if (cur + 50 < intended_us) {
            std::this_thread::sleep_for(
                std::chrono::microseconds(intended_us - cur - 25));
          }
          while (now_us() < intended_us) {
          }

          size_t got = 0;
          std::string key = std::string(prefix) + std::to_string(key_dist(rng));
          if (conn.get_key(key, got) && got > 0) {
            const uint64_t done = now_us();
            st.lats_us.push_back(
                static_cast<uint32_t>(done >= intended_us ? done - intended_us : 0));
            ++st.ok;
          } else {
            ++st.err;
          }
        }
      });
    }
  };

  const uint64_t start_us = now_us();
  const uint64_t end_us = start_us + static_cast<uint64_t>(duration_s) * 1000000ull;

  std::vector<ClassStats> cpu_stats, mem_stats;
  std::vector<std::thread> threads;
  run_worker("cpu_", cpu_keys, cpu_rps, cpu_conns, cpu_stats, end_us, threads);
  run_worker("mem_", mem_keys, mem_rps, mem_conns, mem_stats, end_us, threads);

  for (auto &t : threads)
    t.join();

  const double elapsed_s = static_cast<double>(now_us() - start_us) / 1e6;
  std::printf("\n--- mc_loadgen open-loop Poisson results (%.2fs) ---\n", elapsed_s);
  print_class("Rcpu", cpu_stats, elapsed_s, cpu_rps);
  print_class("Rmem", mem_stats, elapsed_s, mem_rps);
  return 0;
}
