#include "acc_semaphore.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

namespace {

void check(bool cond, const char *msg) {
  if (!cond) {
    std::fprintf(stderr, "acc_semaphore_test failed: %s\n", msg);
    std::abort();
  }
}

void wait_until_queue_len(const AccSemaphore *sem, uint64_t target) {
  for (int i = 0; i < 2000; ++i) {
    if (acc_sem_queue_length(sem) == target)
      return;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  check(false, "timed out waiting for expected queue length");
}

void test_try_wait() {
  auto *sem = acc_sem_create(2);
  check(acc_sem_capacity(sem) == 2, "initial capacity");
  check(acc_sem_try_wait(sem), "first try_wait succeeds");
  check(acc_sem_try_wait(sem), "second try_wait succeeds");
  check(!acc_sem_try_wait(sem), "third try_wait fails at capacity");
  check(acc_sem_holders(sem) == 2, "two holders active");
  acc_sem_post(sem);
  check(acc_sem_try_wait(sem), "try_wait succeeds after post");
  acc_sem_post(sem);
  acc_sem_post(sem);
  check(acc_sem_holders(sem) == 0, "holders drained to zero");
  acc_sem_destroy(sem);
}

void test_concurrent_capacity_invariant() {
  constexpr uint32_t kCap = 3;
  auto *sem = acc_sem_create(kCap);
  std::atomic<uint32_t> active{0};
  std::atomic<uint32_t> peak{0};

  std::vector<std::thread> workers;
  for (int t = 0; t < 12; ++t) {
    workers.emplace_back([&] {
      for (int i = 0; i < 400; ++i) {
        acc_sem_wait(sem);
        uint32_t cur = active.fetch_add(1, std::memory_order_acq_rel) + 1;
        uint32_t prev = peak.load(std::memory_order_relaxed);
        while (cur > prev && !peak.compare_exchange_weak(prev, cur)) {
        }
        std::this_thread::yield();
        active.fetch_sub(1, std::memory_order_acq_rel);
        acc_sem_post(sem);
      }
    });
  }
  for (auto &w : workers)
    w.join();

  check(peak.load() <= kCap, "active holders never exceeded capacity");
  check(acc_sem_holders(sem) == 0, "zero holders at end");
  check(acc_sem_queue_length(sem) == 0, "zero waiters at end");
  acc_sem_destroy(sem);
}

void test_fifo_ordering() {
  auto *sem = acc_sem_create(1);
  acc_sem_wait(sem);

  std::mutex order_mu;
  std::vector<int> wake_order;
  std::vector<std::thread> waiters;
  for (int i = 0; i < 5; ++i) {
    waiters.emplace_back([&, i] {
      acc_sem_wait(sem);
      {
        std::lock_guard<std::mutex> lock(order_mu);
        wake_order.push_back(i);
      }
      acc_sem_post(sem);
    });
    // Ensure thread i is enqueued before spawning thread i+1.
    wait_until_queue_len(sem, static_cast<uint64_t>(i + 1));
  }

  // Waiters are parked; queue delay should become non-zero.
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  check(acc_sem_queue_delay_us(sem) > 0, "queue delay > 0 while waiters parked");

  acc_sem_post(sem);
  for (auto &w : waiters)
    w.join();

  check(wake_order.size() == 5, "all 5 waiters woke");
  for (int i = 0; i < 5; ++i)
    check(wake_order[i] == i, "waiters woke in strict FIFO order");
  check(acc_sem_queue_length(sem) == 0, "queue length returns to 0");
  check(acc_sem_queue_delay_us(sem) == 0, "queue delay returns to 0");
  acc_sem_destroy(sem);
}

void test_dynamic_shrink_and_grow() {
  auto *sem = acc_sem_create(4);
  for (int i = 0; i < 4; ++i)
    acc_sem_wait(sem);
  check(acc_sem_holders(sem) == 4, "4 initial holders");

  std::atomic<int> woken{0};
  std::vector<std::thread> waiters;
  for (int i = 0; i < 2; ++i) {
    waiters.emplace_back([&] {
      acc_sem_wait(sem);
      woken.fetch_add(1, std::memory_order_acq_rel);
    });
    wait_until_queue_len(sem, static_cast<uint64_t>(i + 1));
  }

  // Shrink capacity from 4 -> 2 while 4 holders are active.
  acc_sem_set_capacity(sem, 2);
  check(acc_sem_capacity(sem) == 2, "capacity shrunk to 2");

  // First two posts must drain holders (4->3->2) WITHOUT waking waiters.
  acc_sem_post(sem);
  acc_sem_post(sem);
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  check(acc_sem_holders(sem) == 2, "holders drained to new cap=2");
  check(acc_sem_queue_length(sem) == 2, "both waiters still parked after shrink drain");
  check(woken.load() == 0, "no waiter woken while over capacity");

  // Grow capacity from 2 -> 4: both queued waiters must wake immediately.
  acc_sem_set_capacity(sem, 4);
  for (auto &w : waiters)
    w.join();
  check(woken.load() == 2, "growing capacity wakes queued waiters");
  check(acc_sem_holders(sem) == 4, "holders reflects 2 original + 2 woken");

  for (int i = 0; i < 4; ++i)
    acc_sem_post(sem);
  check(acc_sem_holders(sem) == 0, "all permits released");
  acc_sem_destroy(sem);
}

void test_adaptive_with_cached_sensor() {
  struct FakeEnv {
    std::atomic<uint64_t> bytes{0};
  } env;

  AccSensor raw{};
  raw.read = [](void *ctx) noexcept -> uint64_t {
    return static_cast<FakeEnv *>(ctx)->bytes.load(std::memory_order_relaxed);
  };
  raw.now_us = nullptr;
  raw.ctx = &env;

  auto *cached = acc_cached_sensor_create(raw, 200);
  auto cfg = acc_controller_default_config(6);
  cfg.ctl_delay_us = 200;
  cfg.init_cap = 2;

  auto *sem = acc_sem_create_adaptive(&cfg, acc_cached_sensor_view(cached));
  check(sem != nullptr, "adaptive semaphore created");

  std::vector<std::thread> workers;
  for (int t = 0; t < 6; ++t) {
    workers.emplace_back([&] {
      for (int i = 0; i < 100; ++i) {
        acc_sem_wait(sem);
        env.bytes.fetch_add(4096, std::memory_order_relaxed);
        std::this_thread::sleep_for(std::chrono::microseconds(50));
        acc_sem_post(sem);
      }
    });
  }
  for (auto &w : workers)
    w.join();

  check(acc_sem_holders(sem) == 0, "no leaked permits under adaptive control");
  check(acc_sem_queue_length(sem) == 0, "no stuck waiters under adaptive control");
  uint32_t cap = acc_sem_capacity(sem);
  check(cap >= 1 && cap <= 6, "adaptive capacity in bounds");

  acc_sem_destroy(sem);
  acc_cached_sensor_destroy(cached);
}

void test_cached_sensor_slower_than_ctl_delay() {
  // Regression test: when AccCachedSensor refreshes slower than ctl_delay_us,
  // stale reads must NOT advance the controller clock with delta=0 (which
  // previously poisoned the EWMA with rate=0 and drove cap -> 1).
  struct FakeEnv {
    std::atomic<uint64_t> bytes{1000};
  } env;

  AccSensor raw{};
  raw.read = [](void *ctx) noexcept -> uint64_t {
    return static_cast<FakeEnv *>(ctx)->bytes.load(std::memory_order_relaxed);
  };
  raw.now_us = nullptr;
  raw.ctx = &env;

  // Refresh every 25 ms, while ctl_delay_us is 1 ms (25x faster!).
  auto *cached = acc_cached_sensor_create(raw, 25000);
  auto view = acc_cached_sensor_view(cached);
  const uint64_t ts0 = view.now_us(view.ctx);
  check(ts0 > 0, "cached sensor returns non-zero sample timestamp");

  auto cfg = acc_controller_default_config(6);
  cfg.ctl_delay_us = 1000;
  cfg.init_cap = 4;
  cfg.explore_prob = 0.0; // pure exploit: must stay at 4 while no new sample arrives

  auto *sem = acc_sem_create_adaptive(&cfg, view);
  check(acc_sem_capacity(sem) == 4, "starts at init_cap=4");

  // Exercise semaphore repeatedly for 10 ms (< 25 ms refresh period):
  // timestamp hasn't advanced, so controller must skip updates and keep cap=4.
  for (int i = 0; i < 10; ++i) {
    acc_sem_wait(sem);
    acc_sem_post(sem);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  check(acc_sem_capacity(sem) == 4,
        "stale cached reads must not drive capacity down before refresh");

  // Now advance counter and wait for a fresh refresh; timestamp must advance.
  env.bytes.fetch_add(100000, std::memory_order_relaxed);
  std::this_thread::sleep_for(std::chrono::milliseconds(35));
  const uint64_t ts1 = view.now_us(view.ctx);
  check(ts1 > ts0, "cached sensor timestamp advances on fresh refresh");

  acc_sem_destroy(sem);
  acc_cached_sensor_destroy(cached);
}

} // namespace

int main() {
  test_try_wait();
  test_concurrent_capacity_invariant();
  test_fifo_ordering();
  test_dynamic_shrink_and_grow();
  test_adaptive_with_cached_sensor();
  test_cached_sensor_slower_than_ctl_delay();
  std::puts("acc_semaphore: TryWait, capacity invariant, FIFO, shrink/grow, adaptive, cached-ts passed");
}
