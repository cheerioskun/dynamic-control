# Open-Loop Memcached Sanity Test

Zero-patch integration of stock upstream Memcached with `dynamic-control` +
`acc`, driven by an open-loop Poisson client (`mc_loadgen`) with two request
classes:

- **`Rcpu`:** small 64 B `GET`s (`cpu_*`).
- **`Rmem`:** large 256 KiB `GET`s (`mem_*`, 512 MiB total working set >> L3).

## 1. Build the plugin, `libdc_agent.a`, and `mc_loadgen`

```sh
make plugin
cmake -S examples/memcached -B build/memcached -DCMAKE_BUILD_TYPE=Release
cmake --build build/memcached --parallel
```

## 2. Build stock Memcached (baseline + plugin-instrumented, zero source edits)

```sh
sudo apt-get install -y libevent-dev
git clone --depth 1 --branch 1.6.32 https://github.com/memcached/memcached.git /tmp/memcached
cd /tmp/memcached && ./autogen.sh

# Baseline binary
./configure CC=clang CFLAGS="-O2 -fno-omit-frame-pointer"
make -j$(nproc) && cp memcached /tmp/memcached-baseline

# Plugin-instrumented binary (links libdc_agent.a + dynamic_control + acc)
make clean
DC_ROOT=~/dynamic-control
./configure CC=clang \
  CFLAGS="-O2 -fno-omit-frame-pointer -fpass-plugin=${DC_ROOT}/build/plugin/DynamicControlPlugin.so" \
  LDFLAGS="-Wl,--whole-archive ${DC_ROOT}/build/memcached/libdc_agent.a -Wl,--no-whole-archive ${DC_ROOT}/build/memcached/runtime/libdynamic_control.a ${DC_ROOT}/build/memcached/acc/libacc.a -lstdc++ -lpthread"
make -j$(nproc) && cp memcached /tmp/memcached-dc
```

## 3. Run the test matrix

Start Memcached with enough memory (`-m 2048`) and worker threads (`-t 16`)
matching the host:

```sh
# A. Baseline
/tmp/memcached-baseline -m 2048 -t 16 -p 11211

# B. Prepared / Unhooked (same binary, agent disabled)
/tmp/memcached-dc -m 2048 -t 16 -p 11211

# C. Dry-run discovery (logs top LLC-miss Memcached functions via callchain)
sudo DC_AGENT_DRY_RUN=1 /tmp/memcached-dc -m 2048 -t 16 -p 11211

# D. Active closed-loop (use DC_AGENT_DENYLIST=fn1,fn2 if needed)
sudo DC_AGENT_ENABLE=1 DC_AGENT_MAX_CAP=10 /tmp/memcached-dc -m 2048 -t 16 -p 11211
```

In a second terminal, run the open-loop Poisson load generator:

```sh
./build/memcached/mc_loadgen --cpu-rps 20000 --mem-rps 2000 --duration 10
```
