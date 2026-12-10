#include "acc_semaphore.h"

#include <condition_variable>
#include <mutex>

namespace {

// Intrusive FIFO waiter node allocated on the waiting thread's stack.
struct Waiter {
  std::condition_variable cv;
  bool woken = false;
  uint64_t enqueue_us = 0;
  Waiter *next = nullptr;
};

struct WaiterQueue {
  Waiter *head = nullptr;
  Waiter *tail = nullptr;
  uint64_t count = 0;

  bool empty() const noexcept { return head == nullptr; }

  void push_back(Waiter *w) noexcept {
    w->next = nullptr;
    if (tail) {
      tail->next = w;
    } else {
      head = w;
    }
    tail = w;
    ++count;
  }

  Waiter *pop_front() noexcept {
    Waiter *w = head;
    if (!w)
      return nullptr;
    head = w->next;
    if (!head)
      tail = nullptr;
    w->next = nullptr;
    --count;
    return w;
  }
};

} // namespace

struct AccSemaphore {
  mutable std::mutex mu;
  uint32_t cap = 1;
  uint32_t holders = 0;
  WaiterQueue waiters;

  // Optional adaptive controller + sensor.
  AccController *controller = nullptr;
  AccSensor sensor{};

  uint64_t now_us() const noexcept {
    return sensor.now_us ? sensor.now_us(sensor.ctx) : acc_monotonic_us();
  }

  // Must be called with mu held.
  void maybe_update_capacity() noexcept {
    if (!controller || !sensor.read)
      return;
    // Read sample timestamp first (acquire) so cached_value is at least as fresh.
    const uint64_t ts = now_us();
    const uint64_t val = sensor.read(sensor.ctx);
    cap = acc_controller_update(controller, ts, val);
  }

  // Must be called with mu held. Wakes oldest waiters while holders < cap.
  void drain_waiters_locked() noexcept {
    while (holders < cap && !waiters.empty()) {
      Waiter *w = waiters.pop_front();
      ++holders;
      w->woken = true;
      w->cv.notify_one();
    }
  }
};

extern "C" AccSemaphore *acc_sem_create(uint32_t init_cap) noexcept {
  auto *sem = new AccSemaphore();
  sem->cap = init_cap > 0 ? init_cap : 1;
  return sem;
}

extern "C" AccSemaphore *acc_sem_create_adaptive(
    const AccControllerConfig *config, AccSensor sensor) noexcept {
  if (!config || !sensor.read)
    return nullptr;
  const uint64_t t0 =
      sensor.now_us ? sensor.now_us(sensor.ctx) : acc_monotonic_us();
  const uint64_t m0 = sensor.read(sensor.ctx);
  AccController *ctl = acc_controller_create(config, t0, m0);
  if (!ctl)
    return nullptr;
  auto *sem = new AccSemaphore();
  sem->cap = acc_controller_capacity(ctl);
  sem->controller = ctl;
  sem->sensor = sensor;
  return sem;
}

extern "C" void acc_sem_destroy(AccSemaphore *sem) noexcept {
  if (!sem)
    return;
  acc_controller_destroy(sem->controller);
  delete sem;
}

extern "C" bool acc_sem_try_wait(AccSemaphore *sem) noexcept {
  if (!sem)
    return false;
  std::lock_guard<std::mutex> lock(sem->mu);
  sem->maybe_update_capacity();
  sem->drain_waiters_locked();
  if (sem->holders < sem->cap && sem->waiters.empty()) {
    ++sem->holders;
    return true;
  }
  return false;
}

extern "C" void acc_sem_wait(AccSemaphore *sem) noexcept {
  if (!sem)
    return;
  std::unique_lock<std::mutex> lock(sem->mu);
  sem->maybe_update_capacity();
  sem->drain_waiters_locked();

  if (sem->holders < sem->cap) {
    ++sem->holders;
    return;
  }

  // Park on a stack-allocated FIFO waiter node (zero heap allocations).
  Waiter w;
  w.enqueue_us = acc_monotonic_us();
  sem->waiters.push_back(&w);
  w.cv.wait(lock, [&] { return w.woken; });
}

extern "C" void acc_sem_post(AccSemaphore *sem) noexcept {
  if (!sem)
    return;
  std::lock_guard<std::mutex> lock(sem->mu);
  sem->maybe_update_capacity();

  // If over capacity (capacity shrunk while we held a permit) or nobody is
  // waiting, just release the permit without waking a waiter.
  if (sem->holders > sem->cap || sem->waiters.empty()) {
    if (sem->holders > 0)
      --sem->holders;
    return;
  }

  // Direct permit handoff to the oldest waiter (holders stays unchanged).
  Waiter *w = sem->waiters.pop_front();
  w->woken = true;
  w->cv.notify_one();

  // If capacity also grew during this update, drain any additional waiters.
  sem->drain_waiters_locked();
}

extern "C" void acc_sem_set_capacity(AccSemaphore *sem,
                                     uint32_t new_cap) noexcept {
  if (!sem)
    return;
  std::lock_guard<std::mutex> lock(sem->mu);
  sem->cap = new_cap > 0 ? new_cap : 1;
  sem->drain_waiters_locked();
}

extern "C" uint32_t acc_sem_capacity(const AccSemaphore *sem) noexcept {
  if (!sem)
    return 0;
  std::lock_guard<std::mutex> lock(sem->mu);
  return sem->cap;
}

extern "C" uint32_t acc_sem_holders(const AccSemaphore *sem) noexcept {
  if (!sem)
    return 0;
  std::lock_guard<std::mutex> lock(sem->mu);
  return sem->holders;
}

extern "C" uint64_t acc_sem_queue_length(const AccSemaphore *sem) noexcept {
  if (!sem)
    return 0;
  std::lock_guard<std::mutex> lock(sem->mu);
  return sem->waiters.count;
}

extern "C" uint64_t acc_sem_queue_delay_us(const AccSemaphore *sem) noexcept {
  if (!sem)
    return 0;
  std::lock_guard<std::mutex> lock(sem->mu);
  if (sem->waiters.empty())
    return 0;
  const uint64_t now = acc_monotonic_us();
  const uint64_t oldest = sem->waiters.head->enqueue_us;
  return now >= oldest ? (now - oldest) : 0;
}
