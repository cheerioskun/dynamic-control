# Hooks Instrumentation Binary Bloat (`min-insts=1`)

- **Environment:** Ubuntu 24.04 ARM64 Linux (`aarch64`), stock Clang 18.1.3,
  `-O2`.
- **Variants:**
  - **Baseline:** stock `clang -O2`
  - **DC (`min-insts=1`):** stock `clang -O2 -fpass-plugin=DynamicControlPlugin.so`
    with `DC_MIN_INSTS=1` + `libdynamic_control.a`
  - **XRay (`min-insts=1`):** stock `clang -O2 -fxray-instrument -fxray-instruction-threshold=1`
- **Applications:** `memcached 1.6.32`, `redis-server 7.4.2` (`MALLOC=libc`),
  and `postgres 18.7` (`src/backend/postgres`).

## Results (`aarch64`, Clang 18.1.3)

| App | Variant | Stripped | Stripped Δ | `.text` | `.text` Δ | `.data` + `.data.rel.ro` | XRay Map | Inst. Fns |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| `memcached` | Baseline | 265,680 B | — | 152,464 B | — | 2,656 B | 0 B | 0 |
| `memcached` | DC (`min-insts=1`) | 400,872 B | +50.89% | 187,072 B | **+22.70%** | 24,464 B | 0 B | 372 |
| `memcached` | XRay (`min-insts=1`) | 538,824 B | +102.81% | 309,964 B | +103.30% | 13,664 B | 33,184 B | 376 |
| `redis-server` | Baseline | 2,503,912 B | — | 1,204,788 B | — | 282,209 B | 0 B | 0 |
| `redis-server` | DC (`min-insts=1`) | 3,978,008 B | +58.87% | 1,518,788 B | **+26.06%** | 485,984 B | 0 B | 3,575 |
| `redis-server` | XRay (`min-insts=1`) | 3,301,312 B | +31.85% | 1,606,764 B | +33.36% | 293,217 B | 329,392 B | 3,605 |
| `postgres` | Baseline | 9,612,896 B | — | 5,485,068 B | — | 248,824 B | 0 B | 0 |
| `postgres` | DC (`min-insts=1`) | 14,747,736 B | +53.42% | 6,871,292 B | **+25.27%** | 1,141,328 B | 0 B | 15,409 |
| `postgres` | XRay (`min-insts=1`) | 12,310,840 B | +28.07% | 6,739,324 B | +22.87% | 259,832 B | 1,371,088 B | 15,429 |

## Interpretation

1. **Comparable coverage:** At `min-insts=1`, DC and XRay instrument virtually
   the same number of functions (372 vs 376 in Memcached, 3,575 vs 3,605 in
   Redis, 15,409 vs 15,429 in Postgres).
2. **`.text` bloat is ~23–26% (~88–93 B/fn) for DC:** Smaller than XRay on
   Memcached (+22.7% vs +103.3%, where XRay's ~125 KiB static runtime
   dominates) and Redis (+26.1% vs +33.4%), and within 2.4 pp on Postgres.
3. **Why stripped total size is larger for DC on Redis/Postgres (+53–59% vs +28–32%):**
   Each `DcFunction` descriptor stores 6 absolute 64-bit pointers (48 B + 6×24 B
   = 144 B of PIE `.rela.dyn` relocations + linkage name string + extra
   `.eh_frame` entries). XRay stores compact PC-relative offsets in
   `xray_instr_map` (~89 B/fn, zero `.rela.dyn` entries). Switching
   `DcFunction` to PC-relative 32-bit offsets would eliminate most of that
   metadata gap.

Raw CSV: [bloat.csv](bloat.csv)
