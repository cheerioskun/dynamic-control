#!/usr/bin/env python3
"""Run matched-coverage Vanilla, Shunt, and XRay Redis benchmarks."""
import argparse
import array
import json
import os
from pathlib import Path
import platform
import random
import shutil
import statistics
import subprocess
import tempfile

from server import (
    check,
    connection,
    finish_toggle_loop,
    receive,
    server,
    start_toggle_loop,
    switch,
)

KEYS_START, KEYS_COUNT, VALUE_BYTES = 10000, 16384, 64


def prepopulate(port):
    payload = b"a" * VALUE_BYTES
    with connection(port) as sock:
        for base in range(KEYS_START, KEYS_START + KEYS_COUNT, 512):
            sock.sendall(b"".join(b"SET %d " % k + payload + b"\r\n" for k in range(base, base + 512)))
            if receive(sock, 512 * 5) != b"+OK\r\n" * 512:
                raise RuntimeError("Prepopulation failed")


def pct(sorted_vals, p):
    return sorted_vals[min(len(sorted_vals) - 1, int(len(sorted_vals) * p))] if sorted_vals else 0


def measure_sizes(redis_dir):
    sizes = {}
    with tempfile.TemporaryDirectory() as tmp:
        for kind in ("vanilla", "shunt", "xray"):
            path = redis_dir / kind / "redis-server"
            cols = subprocess.check_output(["size", str(path)], text=True).splitlines()[1].split()
            stripped = Path(tmp) / kind
            shutil.copy2(path, stripped)
            subprocess.run(["strip", str(stripped)], check=True)
            sizes[kind] = {"text": int(cols[0]), "stripped_bytes": stripped.stat().st_size}
    return sizes


def run_load(load_bin, cpu, port, clients, mix, rate, ms, seed, pipeline, lat_path="/dev/null"):
    cmd = ["taskset", "-c", str(cpu), str(load_bin), str(port), str(clients), str(mix),
           str(rate), str(ms), str(seed), str(lat_path), str(pipeline)]
    out = subprocess.check_output(cmd, text=True).splitlines()
    return int(out[0]), *map(int, out[-1].split())


def calibrate(redis_dir, cpus, clients, mix, pipeline, warmup_ms, load_fraction, seed):
    redis_cpu, load_cpu, ctl_cpu = cpus
    load_bin = redis_dir / "load"
    samples = []
    for rep in range(3):
        with server(redis_dir, "vanilla", redis_cpu, ctl_cpu) as (port, _ctl, _res):
            prepopulate(port)
            run_load(load_bin, load_cpu, port, clients, mix, 0, warmup_ms, seed + rep * 10, pipeline)
            _, completed, _, _ = run_load(load_bin, load_cpu, port, clients, mix, 0, 1500, seed + rep * 10 + 1, pipeline)
        samples.append(completed / 1.5)
    med = statistics.median(samples)
    step = pipeline * 1000
    offered = max(step, int(round(med * load_fraction / step) * step))
    print(f"Calibrated P={pipeline} mix={mix}%: vanilla {med:,.0f} cmd/s -> offered {offered:,} cmd/s", flush=True)
    return {"vanilla_peak_rps": med, "offered_rate": offered}


def run_steady(redis_dir, cpus, clients, mix, rate, pipeline, warmup_ms, duration_ms, seed, variant):
    redis_cpu, load_cpu, ctl_cpu = cpus
    kind, n_fns = {
        "vanilla": ("vanilla", 0),
        "xray-off": ("xray", 0),
        "shunt-off": ("shunt", 0),
        "xray-on": ("xray", 2),
        "shunt-on": ("shunt", 2),
    }[variant]
    with tempfile.NamedTemporaryFile() as tf:
        lat_path = tf.name if rate > 0 else "/dev/null"
        with server(redis_dir, kind, redis_cpu, ctl_cpu) as (port, ctl, res):
            prepopulate(port)
            if n_fns:
                switch(ctl, True, n_fns)
            _, w_c, w_s, _ = run_load(redis_dir / "load", load_cpu, port, clients, mix, rate, warmup_ms, seed, pipeline)
            _, c, s, _ = run_load(redis_dir / "load", load_cpu, port, clients, mix, rate, duration_ms, seed + 1, pipeline, lat_path)
            if n_fns:
                switch(ctl, False, n_fns)
        want_set = (w_s + s) if n_fns else 0
        want_lookup = (w_c + c) if n_fns else 0
        if (res["set_samples"] != want_set or res["lookup_samples"] != want_lookup or
                res["orphan_exits"] or res["missing_exits"]):
            raise RuntimeError(f"{variant}: observation mismatch {res}")
        row = {"variant": variant, "rps": c / (duration_ms / 1000.0)}
        if rate > 0:
            lats = array.array("I")
            lats.frombytes(Path(tf.name).read_bytes())
            s_lats = sorted(lats)
            row["p50_us"] = pct(s_lats, 0.50) / 1e3
            row["p99_us"] = pct(s_lats, 0.99) / 1e3
        return row


def run_switch(redis_dir, cpus, clients, mix, rate, pipeline, warmup_ms, duration_ms, seed, kind, n_fns):
    redis_cpu, load_cpu, ctl_cpu = cpus
    with tempfile.NamedTemporaryFile() as tf:
        with server(redis_dir, kind, redis_cpu, ctl_cpu) as (port, ctl, res):
            prepopulate(port)
            run_load(redis_dir / "load", load_cpu, port, clients, mix, rate, warmup_ms, seed, pipeline)
            cmd = ["taskset", "-c", str(load_cpu), str(redis_dir / "load"), str(port), str(clients),
                   str(mix), str(rate), str(duration_ms), str(seed + 1), tf.name, str(pipeline)]
            proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, text=True)
            start_ns = int(proc.stdout.readline().strip())
            start_toggle_loop(ctl, start_ns + 250_000_000, start_ns + (duration_ms - 250) * 1_000_000,
                              4000, 8000, seed + 2, n_fns)
            proc.stdout.read()
            if proc.wait() != 0:
                raise RuntimeError(f"load failed ({proc.returncode})")
            toggles = finish_toggle_loop(ctl)
    en = sorted((t1 - t0) / 1e3 for t0, t1, e in toggles if e == 1)
    di = sorted((t1 - t0) / 1e3 for t0, t1, e in toggles if e == 0)
    return {
        "kind": kind,
        "n_fns": n_fns,
        "en_med_us": pct(en, 0.50),
        "di_med_us": pct(di, 0.50),
        "toggles": len(toggles),
        "unmatched": res["orphan_exits"] + res["missing_exits"],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--redis-dir", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--repetitions", type=int, default=3)
    parser.add_argument("--duration-ms", type=int, default=3000)
    parser.add_argument("--switch-ms", type=int, default=4000)
    parser.add_argument("--warmup-ms", type=int, default=500)
    parser.add_argument("--clients", type=int, default=64)
    parser.add_argument("--pipeline", type=int, default=16)
    parser.add_argument("--mix", type=int, default=50)
    parser.add_argument("--load-fraction", type=float, default=0.70)
    parser.add_argument("--cpus", default="2,4,6")
    parser.add_argument("--seed", type=int, default=17)
    args = parser.parse_args()

    cpus = tuple(int(c) for c in args.cpus.split(","))
    redis_dir = args.redis_dir.resolve()
    check(redis_dir, cpus[0], cpus[2])
    sizes = measure_sizes(redis_dir)
    cal = calibrate(redis_dir, cpus, args.clients, args.mix, args.pipeline, args.warmup_ms, args.load_fraction, args.seed)
    rate = cal["offered_rate"]

    rng = random.Random(args.seed)
    steady_variants = ["vanilla", "xray-off", "shunt-off", "xray-on", "shunt-on"]
    peak, load, sw = [], [], []

    for blk in range(args.repetitions):
        for rate_now, dst in ((0, peak), (rate, load)):
            order = list(steady_variants)
            rng.shuffle(order)
            for v in order:
                dst.append(run_steady(redis_dir, cpus, args.clients, args.mix, rate_now, args.pipeline,
                                      args.warmup_ms, args.duration_ms, args.seed + blk * 100 + (rate_now > 0) * 10, v))
        for n_fns in (1, 2):
            order = ["shunt", "xray"]
            rng.shuffle(order)
            for k in order:
                sw.append(run_switch(redis_dir, cpus, args.clients, args.mix, rate, args.pipeline,
                                     args.warmup_ms, args.switch_ms, args.seed + 2000 + blk * 100 + n_fns, k, n_fns))
        print(f"Block {blk + 1}/{args.repetitions} done", flush=True)

    vt = sizes["vanilla"]["text"]
    print("\nBinary .text:")
    for k in ("vanilla", "xray", "shunt"):
        t = sizes[k]["text"]
        print(f"  {k:8s} {t:9,d} ({(t / vt - 1) * 100:+5.1f}%)")

    vp = statistics.median(r["rps"] for r in peak if r["variant"] == "vanilla")
    vl = statistics.median(r["p99_us"] for r in load if r["variant"] == "vanilla")
    print(f"\nRedis P={args.pipeline} {100 - args.mix}/{args.mix} (offered {rate:,} cmd/s):")
    for v in steady_variants:
        ps = [r["rps"] for r in peak if r["variant"] == v]
        ls = [r["p99_us"] for r in load if r["variant"] == v]
        mp, ml = statistics.median(ps), statistics.median(ls)
        print(f"  {v:10s} peak={mp:9,.0f} ({(mp / vp - 1) * 100:+5.1f}%)  p99={ml:6.1f} us ({(ml / vl - 1) * 100:+5.1f}%)")

    print("\nLive switching:")
    for n_fns in (1, 2):
        for k in ("shunt", "xray"):
            rows = [r for r in sw if r["n_fns"] == n_fns and r["kind"] == k]
            en = statistics.median(r["en_med_us"] for r in rows)
            di = statistics.median(r["di_med_us"] for r in rows)
            un = sum(r["unmatched"] for r in rows)
            tg = sum(r["toggles"] for r in rows)
            print(f"  {n_fns}-fn {k:6s} enable={en:5.2f} us  disable={di:5.2f} us  unmatched={un}/{tg}")

    if args.output:
        args.output.write_text(json.dumps({
            "platform": platform.platform(), "sizes": sizes, "calibration": cal,
            "peak": peak, "load": load, "switch": sw,
        }, indent=2) + "\n")


if __name__ == "__main__":
    main()
