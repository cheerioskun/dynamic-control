"""Summarize individual observations and independent blocks without dropping slow trials."""

import csv
import gzip
import math
import statistics as st
import sys
from collections import defaultdict
from pathlib import Path

raw, out = map(Path, sys.argv[1:3])
out.mkdir(parents=True, exist_ok=True)


def save(name, rows):
    assert rows
    with (out / (name + ".csv")).open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def q(values, p):
    x = sorted(values)
    at = (len(x) - 1) * p
    return x[math.floor(at)] * (1 - at % 1) + x[math.ceil(at)] * (at % 1)


def summarize(name, keys, groups):
    records = []
    for key, vals in sorted(groups.items()):
        records.append(
            dict(zip(keys, key))
            | dict(
                n=len(vals),
                low=min(vals),
                p10=q(vals, 0.1),
                median=st.median(vals),
                p90=q(vals, 0.9),
                p95=q(vals, 0.95),
                high=max(vals),
            )
        )
    save(name, records)


def summarize_steady(suite, expected_cells):
    steady = defaultdict(list)
    paired = defaultdict(dict)
    for file in sorted((raw / suite).glob("*.csv")):
        for r in csv.DictReader(file.open()):
            block = int(r["block"])
            cell = (r["shape"], int(r["payload"]), int(r["active"]), int(r["shuffled"]))
            ns = int(r["cpu_ns"]) / int(r["calls"])
            steady[(*cell, r["mode"])].append(ns)
            paired[(block, *cell)][r["mode"]] = ns
    assert len(steady) == expected_cells and all(len(v) == 9 for v in steady.values())
    dims = ["shape", "payload", "active", "shuffled"]
    summarize(suite, [*dims, "mode"], steady)
    diff = defaultdict(list)
    for (_, *cell), values in paired.items():
        for a, b in [
            ("xr_on", "dc_on"),
            ("dc_on", "direct"),
            ("dc_on", "plain"),
            ("xr_on", "plain"),
            ("dc_off", "plain"),
            ("xr_off", "plain"),
        ]:
            if a in values and b in values:
                diff[(*cell, a + " minus " + b)].append(values[a] - values[b])
    summarize("paired-" + suite, [*dims, "difference"], diff)

    return sum(map(len, steady.values()))


steady_samples = summarize_steady("steady", 120)
fixed_samples = summarize_steady("fixed", 54)

api, api_net, first, visibility, batches, burst, pairs, rates = (
    defaultdict(list) for _ in range(8)
)
pairing_totals = defaultdict(
    lambda: dict(
        blocks=set(),
        worker_runs=0,
        flips=0,
        calls=0,
        matched=0,
        unmatched_enter=0,
        unmatched_exit=0,
    )
)
missing = defaultdict(int)
throughput_loss = defaultdict(list)
overshoot = defaultdict(list)
burst_block = []
clock = []
for file in sorted(
    list((raw / "toggle").glob("*.gz")) + list((raw / "extra").glob("*.gz"))
):
    block, tech, exp, n = file.name.split(".")[0].split("-")
    n, block = int(n), int(block)
    sampled = defaultdict(list)
    api_trial = defaultdict(dict)
    burst_samples = defaultdict(list)
    rate_samples = defaultdict(list)
    seen_flip_block = set()
    with gzip.open(file, "rt") as stream:
        for kind, *fields in csv.reader(stream):
            if kind == "rate":
                mode, _, _, flips, elapsed, occupied, calls, wall = fields
                rate_samples[mode].append(
                    (
                        int(calls) * 1e9 / int(wall),
                        int(flips) * 1e9 / int(elapsed),
                        int(occupied) / int(elapsed),
                    )
                )
                continue
            v = list(map(int, fields))
            if kind == "first" and exp == "isolated" and n == 0:
                first[tech, 0].append(v[0])
            if kind == "api" and exp == "isolated":
                _, trial, on, sham, elapsed = v
                api[tech, n, on, sham].append(elapsed)
                api_trial[trial, on][sham] = elapsed
            if kind == "batch":
                _, trial, on, sham, w, start, rel, dur = v
                sampled[trial, on, sham, w].append((start, rel, dur))
            if kind == "seen":
                _, trial, on, w, after_start, after_return = v
                if after_start == 2**63 - 1:
                    missing[tech, n, on] += 1
                else:
                    assert after_start >= 0
                    for label, val in [
                        ("start", after_start),
                        ("return", after_return),
                    ]:
                        visibility[tech, n, on, label].append(val)
            if kind == "clock":
                clock.extend(v)
            if kind == "pairs":
                pairs[tech, n].append(v[2] / (v[1] * 2))
            if kind == "pair":
                _, worker_idx, flips, calls, matched, u_enter, u_exit = v
                rec = pairing_totals[tech, n]
                rec["blocks"].add(block)
                rec["worker_runs"] += 1
                if (tech, n, block) not in seen_flip_block:
                    rec["flips"] += flips
                    seen_flip_block.add((tech, n, block))
                rec["calls"] += calls
                rec["matched"] += matched
                rec["unmatched_enter"] += u_enter
                rec["unmatched_exit"] += u_exit
            if kind == "burst":
                on, sham, count, dur, ctrl = v
                burst_samples[on, count, sham].append(dur)
                overshoot[tech, on, sham].append(ctrl > 15000)

    for (trial, on), pair_vals in api_trial.items():
        if 0 in pair_vals and 1 in pair_vals:
            api_net[tech, n, on].append(pair_vals[0] - pair_vals[1])

    for (trial, on, sham, w), ss in sampled.items():
        pre = [d for a, r, d in ss if a + d < 0]
        later = [d for a, r, d in ss if r >= 40000]
        head = [d for a, r, d in ss if 0 <= r <= 15000]
        edge = [d for a, r, d in ss if a < 0 <= a + d]
        for label, ref, obs in [("first_after", later, head), ("at_start", pre, edge)]:
            if ref and obs:
                batches[tech, n, on, sham, label].append(obs[0] - st.median(ref))

    for (on, count, sham), vals in burst_samples.items():
        if sham:
            continue
        assert len(vals) == len(burst_samples[on, count, 1]) == 256
        difference = st.mean(vals) - st.mean(burst_samples[on, count, 1])
        burst[tech, on, count].append(difference)
        burst_block.append(
            dict(
                tech=tech,
                block=block,
                on=on,
                calls=count,
                real=st.mean(vals),
                sham=st.mean(burst_samples[on, count, 1]),
                difference=difference,
            )
        )
    for mode, vals in rate_samples.items():
        assert len(vals) == n
        per_worker = st.mean(x[0] for x in vals)
        for label, val in [
            ("Mcall/s/worker", per_worker / 1e6),
            ("ns/call", 1e9 / per_worker),
            ("toggles/s", vals[0][1]),
            ("on_fraction", vals[0][2]),
        ]:
            rates[tech, n, mode, label].append(val)

    if rate_samples:
        off, on = [st.mean(x[0] for x in rate_samples[m]) for m in ("off", "on")]
        for mode in ("100us", "fast"):
            rate = st.mean(x[0] for x in rate_samples[mode])
            fraction = rate_samples[mode][0][2]
            expected = (1 - fraction) * off + fraction * on
            throughput_loss[tech, n, mode].append(100 * (1 - rate / expected))

assert len(api) in (20, 24) and len(visibility) == 16
assert all(len(vals) == 9 for g in (rates, burst, pairs) for vals in g.values())
summarize("api", ["tech", "callers", "on", "sham"], api)
if api_net:
    summarize("api-net", ["tech", "callers", "on"], api_net)
summarize("first-enable", ["tech", "callers"], first)
summarize("visibility", ["tech", "callers", "on", "relative_to"], visibility)
summarize("caller-batches", ["tech", "callers", "on", "sham", "window"], batches)
summarize("restart", ["tech", "on", "calls"], burst)
save("restart-blocks", burst_block)
save(
    "restart-overruns",
    [
        dict(tech=t, on=o, sham=sh, late=sum(v), total=len(v))
        for (t, o, sh), v in sorted(overshoot.items())
    ],
)
summarize("throughput-loss", ["tech", "callers", "mode"], throughput_loss)
summarize("amortized", ["tech", "callers"], pairs)
summarize("throughput", ["tech", "callers", "mode", "metric"], rates)
summarize("clock", ["measurement"], {("back_to_back_wall_reads",): clock})
if pairing_totals:
    pairing_rows = []
    for (tech, callers), rec in sorted(pairing_totals.items()):
        unmatched = rec["unmatched_enter"] + rec["unmatched_exit"]
        rate_per_m = (unmatched * 1e6 / rec["calls"]) if rec["calls"] else 0.0
        pairing_rows.append(
            dict(
                tech=tech,
                callers=callers,
                blocks=len(rec["blocks"]),
                worker_runs=rec["worker_runs"],
                total_flips=rec["flips"],
                total_calls=rec["calls"],
                total_matched=rec["matched"],
                total_unmatched_enter=rec["unmatched_enter"],
                total_unmatched_exit=rec["unmatched_exit"],
                unmatched_per_million_calls=rate_per_m,
            )
        )
    save("pairing", pairing_rows)
coverage = []
for (tech, callers, on, relative), values in sorted(visibility.items()):
    if relative == "return":
        coverage.append(
            dict(
                tech=tech,
                callers=callers,
                on=on,
                observed=len(values),
                missed=missing[tech, callers, on],
            )
        )
save("visibility-coverage", coverage)
observed = sum(len(v) for k, v in visibility.items() if k[-1] == "return")
assert observed + sum(missing.values()) == 2304
print(
    f"{steady_samples} standard and {fixed_samples} fixed-body measurements; "
    f"{observed} visibility observations, {sum(missing.values())} missed transitions."
)
