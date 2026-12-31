# Closed-Loop Sanity Demo

End-to-end plumbing verification composing four strictly decoupled components:

1. **Application (`workers.cc`):** Plain, unannotated `cpu_worker` and
   `mem_worker` compiled with `-fpass-plugin=ShuntPlugin.so` (default
   10-instruction threshold).
2. **Observer (`perf_sampler.cc`):** Linux `perf_event_open` per-CPU LLC-miss
   (`PERF_COUNT_HW_CACHE_MISSES`) IP sampler writing into `mmap` ring buffers.
3. **Policy (`policy.cc`):** Resolves sampled interior IPs to `ShuntFn*` via
   `shunt_for_each` + binary search, attaches hooks with `shunt_attach`, and
   applies hysteresis to call `shunt_enable`/`shunt_disable`.
4. **Limiter (`acc`):** Standalone adaptive semaphore backed by Linux
   `uncore_imc_*` / `amd_df` DRAM bandwidth counters (`AccCachedSensor`).

## Build and run (bare-metal Linux)

```sh
make plugin
cmake -S examples/closed_loop -B build/closed_loop -DCMAKE_BUILD_TYPE=Release \
  -DSHUNT_CLANG="$(llvm-config --bindir)/clang++" \
  -DSHUNT_PLUGIN="$PWD/build/plugin/ShuntPlugin.so"
cmake --build build/closed_loop --parallel
sudo ./build/closed_loop/closed_loop_demo
```

Optionally pass CPU and memory thread counts (default: half of hardware threads
each):

```sh
sudo ./build/closed_loop/closed_loop_demo 10 10
```

The demo runs three phases without restarting and prints per-phase p50/p99
iteration latency alongside throughput:
1. **Uncontrolled (5 s):** `cpu_worker` and `mem_worker` run unhooked.
2. **Closed-loop active (10 s):** The policy thread discovers `mem_worker` from
   LLC-miss samples, ignores `cpu_worker`, attaches `acc`, and adapts `cap`.
3. **Phase shift (5 s):** `mem_worker` pauses; the policy auto-disables it back
   to the unhooked path.
