# acc — Adaptive Concurrency Controller

A standalone, runtime-agnostic adaptive concurrency limiter extracted from
Svalinn's memory semaphore (`m_semaphore`). It has **no dependency** on
Shenango, Go, Intel PCM, or `dynamic-control` — callers compose it with
whatever hooking or scheduling layer they use.

## Architecture (3 independent layers)

1. **Controller (`acc_controller.h`):** Pure state-machine math with zero OS,
   thread, or hardware dependencies. Given `(now_us, cumulative_metric)` at a
   configurable cadence (`ctl_delay_us`), it computes the rate `Δmetric / Δt`,
   normalizes by a sliding-window max, updates an EWMA reward per capacity arm
   `1..max_cap`, and chooses the next target capacity via epsilon-greedy
   exploration.
2. **Semaphore (`acc_semaphore.h`):** Shrinkable-capacity FIFO semaphore
   (`TryWait`, `Wait`, `Post`, `SetCapacity`, `QueueLength`, `QueueDelay`).
   Unlike standard counting semaphores, capacity can shrink below the active
   holder count: in-flight holders drain without waking queued waiters until
   `holders < cap`, and growing capacity wakes queued waiters in FIFO order.
3. **Sensor (`acc_sensor.h`):** A single monotonic counter callback
   `uint64_t (*read)(void *ctx)` plus an optional background cached poller
   (`AccCachedSensor`) so `Wait`/`Post` never execute syscalls under the lock.
   Includes a zero-dependency Linux `perf_event_open` uncore DRAM bandwidth
   sensor (Intel `uncore_imc_*` via sysfs and AMD `amd_df`, with multiplexing
   scaling).

## Build and test

```sh
cmake -S acc -B build/acc -DCMAKE_BUILD_TYPE=Release
cmake --build build/acc --parallel
ctest --test-dir build/acc --output-on-failure
```

Or from the repository root: `make test-acc`.

## Behavioral contracts (porting spec)

To port `acc` to another language or runtime (Go, Rust, Shenango), implement
the three interfaces above and satisfy the black-box contracts in `acc/tests/`:

- **Controller (`tests/controller_test.cc`):**
  - Capacity always stays within `[1, max_cap]`.
  - Updates faster than `ctl_delay_us` do not churn capacity.
  - On a synthetic saturating curve with knee `K`, capacity converges near `K`.
  - When `K` shifts up or down mid-run, the windowed max allows re-convergence.
  - Zero/constant metric progress never produces NaN or invalid capacity.
- **Semaphore (`tests/semaphore_test.cc`):**
  - `TryWait` succeeds iff `holders < cap` and never blocks.
  - Under contention, active holders never exceed `cap` once drained.
  - Queued waiters wake in strict FIFO order.
  - Shrinking `cap < holders` suppresses wakeups on `Post` until `holders < cap`.
  - Growing `cap` immediately wakes queued waiters up to the new capacity.
  - `QueueLength` and `QueueDelay` reflect live waiters and return to 0 when drained.
