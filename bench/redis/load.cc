// Loopback RESP2 client. One outstanding request per connection. With a positive
// rate every arrival has a scheduled timestamp even when all sockets are busy.
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace std;
constexpr uint64_t second = 1000000000;
constexpr unsigned keys = 16384;
const string payload(64, 'a');
const string ok = "+OK\r\n";
const string hit = "$64\r\n" + payload + "\r\n";

static uint64_t now() {
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * second + ts.tv_nsec;
}

static void require(bool valid, const char *message) {
  if (!valid) {
    fprintf(stderr, "Client error: %s\n", message);
    exit(1);
  }
}

int main(int argc, char **argv) {
  require(argc == 8 || argc == 9,
          "usage: load PORT CLIENTS SET_PERCENT RATE MS SEED LATENCY_FILE [PIPELINE]");
  int clients = atoi(argv[2]), writes = atoi(argv[3]);
  uint64_t rate = strtoull(argv[4], nullptr, 10);
  uint64_t ms = strtoull(argv[5], nullptr, 10);
  int pipeline = argc == 9 ? atoi(argv[8]) : 1;
  require(ms && clients > 0 && pipeline > 0 && (writes == 10 || writes == 50), "invalid workload");
  require(!rate || rate % uint64_t(pipeline) == 0, "rate must be a multiple of pipeline");
  mt19937 rng(atoi(argv[6]));
  vector<string> get(keys), set(keys);
  for (unsigned i = 0; i < keys; ++i) {
    string key = "$5\r\n" + to_string(i + 10000) + "\r\n";
    get[i] = "*2\r\n$3\r\nGET\r\n" + key;
    set[i] = "*3\r\n$3\r\nSET\r\n" + key + hit;
  }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(atoi(argv[1]));
  vector<pollfd> sockets(clients);
  vector<int> idle;
  vector<uint64_t> index(clients);
  vector<string> req_buf(clients), exp_buf(clients);
  vector<char> reply(size_t(pipeline) * hit.size());
  for (int i = 0; i < clients; ++i) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), on = 1;
    require(fd >= 0 && !connect(fd, (sockaddr *)&addr, sizeof(addr)), "connect");
    require(!setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on)), "TCP_NODELAY");
    sockets[i] = {fd, 0, 0};
    req_buf[i].reserve(size_t(pipeline) * 128);
    exp_buf[i].reserve(size_t(pipeline) * hit.size());
    idle.push_back(i);
  }

  // Store per-batch latency in scheduled order. No allocations in the loop.
  uint64_t batch_rate = rate / uint64_t(pipeline);
  uint64_t count = batch_rate * ms / 1000;
  vector<uint32_t> latency(count);
  uint64_t start = now() + 30000000, stop = start + ms * 1000000;
  printf("%llu\n", (unsigned long long)start);
  fflush(stdout);
  uint64_t sent = 0, completed = 0, sets = 0, on_time = 0;
  auto due = [&](uint64_t i) { return start + i * second / batch_rate; };
  while (now() < start) {}
  while (true) {
    uint64_t t = now();
    bool more = batch_rate ? sent < count : t < stop;
    if (!more && sent == completed)
      break;
    if (more && !idle.empty() && (!batch_rate || due(sent) <= t)) {
      int i = idle.back();
      idle.pop_back();
      req_buf[i].clear();
      exp_buf[i].clear();
      for (int p = 0; p < pipeline; ++p) {
        bool write = rng() % 100 < unsigned(writes);
        const auto &msg = (write ? set : get)[rng() % keys];
        sets += write;
        req_buf[i].append(msg);
        exp_buf[i].append(write ? ok : hit);
      }
      index[i] = sent++;
      require(send(sockets[i].fd, req_buf[i].data(), req_buf[i].size(), 0) == ssize_t(req_buf[i].size()),
              "short send");
      sockets[i].events = POLLIN;
      continue;
    }
    if (sent == completed)
      continue;
    int ready = poll(sockets.data(), clients, more && !idle.empty() ? 0 : 2000);
    require(ready >= 0, "poll");
    for (int i = 0; ready && i < clients; ++i) {
      if (!sockets[i].revents)
        continue;
      --ready;
      const auto &answer = exp_buf[i];
      auto n = recv(sockets[i].fd, reply.data(), answer.size(), MSG_WAITALL);
      t = now();
      require(n == ssize_t(answer.size()) && !memcmp(reply.data(), answer.data(), n),
              "unexpected Redis reply");
      if (batch_rate) {
        auto delta = t - due(index[i]);
        require(delta <= UINT32_MAX, "queue delay exceeds 4.29 s");
        latency[index[i]] = delta;
      }
      on_time += t < stop;
      ++completed;
      sockets[i].events = 0;
      idle.push_back(i);
    }
  }
  if (batch_rate) {
    FILE *f = fopen(argv[7], "wb");
    require(f && fwrite(latency.data(), sizeof(uint32_t), count, f) == count && !fclose(f), "latency file");
  }
  printf("%llu %llu %llu\n", (unsigned long long)(completed * uint64_t(pipeline)),
         (unsigned long long)sets, (unsigned long long)(on_time * uint64_t(pipeline)));
}
