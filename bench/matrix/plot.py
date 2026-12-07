"""Render the paper-sized figures from reviewed summary CSVs."""

import argparse
import csv
import statistics
from pathlib import Path
import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.lines import Line2D

parser = argparse.ArgumentParser()
parser.add_argument("summary_dir", type=Path)
parser.add_argument(
    "--subtitle",
    default="ARM64 Linux  ·  one controller and one caller, each pinned to a CPU",
    help="Subtitle line for toggle.png",
)
args = parser.parse_args()
root = args.summary_dir


def rows(name):
    with (root / (name + ".csv")).open() as f:
        return list(csv.DictReader(f))


def find(table, **filters):
    return next(r for r in table if all(r[k] == str(v) for k, v in filters.items()))


def fmt_duration_ns(ns):
    if ns < 1000.0:
        return f"{ns:.0f} ns"
    return f"{ns / 1000.0:.2f} µs"


blue = "#126397"
orange = "#b74919"
gray = "#566773"
light_gray = "#7d8b95"
teal = "#2b7a78"
ink = "#202c36"
plt.rcParams.update(
    {
        "font.size": 10,
        "font.family": "DejaVu Sans",
        "axes.spines.top": False,
        "axes.spines.right": False,
        "axes.spines.left": False,
        "text.color": ink,
        "axes.labelcolor": ink,
        "xtick.color": gray,
        "ytick.color": ink,
        "axes.edgecolor": "#c7d0d5",
        "savefig.facecolor": "white",
    }
)


def tidy(ax):
    ax.grid(axis="x", color="#e6ebed", linewidth=0.8)
    ax.set_axisbelow(True)
    ax.tick_params(axis="y", length=0, pad=5)


def heading(fig, title, sub):
    fig.text(0.035, 0.93, title, fontsize=19, weight="bold")
    fig.text(0.035, 0.855, sub, color=gray, fontsize=10)


def persist(fig, name):
    fig.savefig(root / (name + ".png"), dpi=170)
    plt.close(fig)


# Figure 1: Toggle API latency and first resumed call
api, blocks = rows("api"), rows("restart-blocks")
fig, axes = plt.subplots(1, 2, figsize=(10.8, 4.0))
fig.subplots_adjust(left=0.17, right=0.96, top=0.67, bottom=0.19, wspace=0.5)
heading(fig, "A toggle seen from two CPUs", args.subtitle)
a, b = axes
labels = ["DC enable", "DC disable", "XRay enable", "XRay disable"]
max_api_us = 0.0
for i, (tech, on) in enumerate([("dc", 1), ("dc", 0), ("xr", 1), ("xr", 0)]):
    y = 3 - i
    color = blue if tech == "dc" else orange
    r = find(api, tech=tech, callers=1, on=on, sham=0)
    mid_ns, hi_ns = float(r["median"]), float(r["p95"])
    mid, hi = mid_ns / 1000.0, hi_ns / 1000.0
    max_api_us = max(max_api_us, hi)
    a.plot([mid, hi], [y, y], color=color, lw=1.8)
    a.plot(mid, y, "o", color=color)
    a.plot(hi, y, "|", color=color, ms=9)
    a.annotate(
        fmt_duration_ns(mid_ns),
        (mid, y),
        xytext=(3, 7),
        textcoords="offset points",
        fontsize=9,
        color=color,
    )
    vals = [
        float(r["difference"])
        for r in blocks
        if r["tech"] == tech and int(r["on"]) == on and r["calls"] == "1"
    ]
    for j, v in enumerate(vals):
        b.plot(v, y + (j - 4) * 0.035, "o", mfc="none", mec=color, alpha=0.6, ms=4)
    m = statistics.median(vals)
    b.plot(m, y, "D", color=color, ms=6)
    b.annotate(
        f"{m:.0f} ns",
        (m, y),
        xytext=(4, 8),
        textcoords="offset points",
        color=color,
        fontsize=9,
    )
a.set_title(
    "Time inside the toggle API", loc="left", weight="bold", fontsize=12, pad=12
)
b.set_title(
    "Extra time for the first resumed call",
    loc="left",
    weight="bold",
    fontsize=12,
    pad=12,
)
a.set_xlabel("µs per toggle   ·   dot = median, cap = p95")
b.set_xlabel("ns above matched sham   ·   diamond = median")
for ax in axes:
    ax.set_yticks([3, 2, 1, 0], labels)
    ax.set_ylim(-0.45, 3.55)
    tidy(ax)
a.set_xlim(0, max(1.0, max_api_us * 1.12))
b.set_xlim(min(-5, b.get_xlim()[0]), b.get_xlim()[1] + 6)
b.axvline(0, lw=1, color="#aab6bd")
persist(fig, "toggle")

# Figure 2: Enabled path across signatures (with plain baseline) and shared recorder
table = rows("steady")
fixed = rows("fixed")
fig, axes = plt.subplots(1, 2, figsize=(10.8, 4.3))
fig.subplots_adjust(left=0.15, right=0.95, top=0.66, bottom=0.21, wspace=0.5)
heading(
    fig,
    "Where the enabled-path advantage survives",
    "Median CPU time per complete call, including entry and exit  ·  nine randomized blocks",
)
a, b = axes
for ax, dataset, cases, series in [
    (
        a,
        fixed,
        [
            ("1 integer", "u1", 0),
            ("8 integers", "u8", 0),
            ("1 double", "f1", 0),
            ("8 doubles", "f8", 0),
            ("4 of each", "mixed", 0),
        ],
        [
            ("plain", light_gray, "^"),
            ("dc_on", blue, "o"),
            ("xr_on", orange, "s"),
        ],
    ),
    (
        b,
        table,
        [("Empty", "u1", 0), ("Append", "u1", 1), ("Timestamp\n+ append", "u1", 2)],
        [("dc_on", blue, "o"), ("xr_on", orange, "s")],
    ),
]:
    for i, (label, shape, payload) in enumerate(cases):
        y = len(cases) - 1 - i
        values = []
        for mode, color, mark in series:
            r = find(
                dataset, shape=shape, payload=payload, mode=mode, active=0, shuffled=0
            )
            val = float(r["median"])
            values.append(val)
            ax.plot(val, y, mark, color=color, ms=7)
            if ax is b:
                ax.annotate(
                    f"{val:.1f}",
                    (val, y),
                    xytext=(0, 8),
                    ha="center",
                    textcoords="offset points",
                    fontsize=9,
                    color=color,
                )
        ax.plot([min(values), max(values)], [y, y], color="#cdd6db", lw=1.4, zorder=0)
    ax.set_yticks(range(len(cases)), [c[0] for c in reversed(cases)])
    ax.set_ylim(-0.55, len(cases) - 0.40)
    ax.set_xlabel("ns/call")
    ax.set_xlim(left=0)
    tidy(ax)
a.set_title(
    "Fixed arithmetic, live arguments", loc="left", weight="bold", fontsize=12, pad=12
)
b.set_title(
    "Same thread-local recorder", loc="left", weight="bold", fontsize=12, pad=12
)
fig.legend(
    handles=[
        Line2D([], [], color=light_gray, marker="^", lw=0, label="Plain (no hooks)"),
        Line2D([], [], color=blue, marker="o", lw=0, label="Dynamic-control"),
        Line2D([], [], color=orange, marker="s", lw=0, label="XRay"),
    ],
    loc="lower left",
    bbox_to_anchor=(0.025, -0.005),
    ncol=3,
    frameon=False,
)
persist(fig, "enabled")

# Figure 3: Unhooked overhead (including independent return-shape calls) and active target set
fig, axes = plt.subplots(1, 2, figsize=(10.8, 4.3))
fig.subplots_adjust(left=0.16, right=0.95, top=0.66, bottom=0.21, wspace=0.5)
heading(
    fig,
    "Unhooked overhead and active target diversity",
    "Median CPU time per call  ·  showing both independent return loops and indirect target sets",
)
a, b = axes
unhooked_cases = [
    ("1 int (dep.)", "u1", 0, 0),
    ("Void ret (indep.)", "ret_void", 0, 0),
    ("4-dbl ret (indep.)", "ret_hfa", 0, 0),
    ("16 shuffled", "set", 16, 1),
    ("256 shuffled", "set", 256, 1),
]
for i, (label, shape, active, shuf) in enumerate(unhooked_cases):
    y = len(unhooked_cases) - 1 - i
    vals = []
    for mode, color, mark in [
        ("plain", light_gray, "^"),
        ("dc_off", blue, "o"),
        ("xr_off", orange, "s"),
    ]:
        r = find(
            table, shape=shape, payload=0, active=active, shuffled=shuf, mode=mode
        )
        v = float(r["median"])
        vals.append(v)
        a.plot(v, y, mark, color=color, ms=7)
    a.plot([min(vals), max(vals)], [y, y], color="#cdd6db", lw=1.4, zorder=0)
a.set_yticks(range(len(unhooked_cases)), [c[0] for c in reversed(unhooked_cases)])
a.set_ylim(-0.55, len(unhooked_cases) - 0.40)
a.set_xlabel("ns/call (disabled)")
a.set_xlim(left=0)
a.set_title("Disabled path vs. plain", loc="left", weight="bold", fontsize=12, pad=12)
tidy(a)

set_cases = [
    ("1 target", 1, 0),
    ("16 ordered", 16, 0),
    ("16 shuffled", 16, 1),
    ("256 ordered", 256, 0),
    ("256 shuffled", 256, 1),
]
for i, (label, active, shuf) in enumerate(set_cases):
    y = len(set_cases) - 1 - i
    vals = []
    for mode, color, mark in [
        ("direct", teal, "D"),
        ("dc_on", blue, "o"),
        ("xr_on", orange, "s"),
    ]:
        r = find(table, shape="set", payload=0, active=active, shuffled=shuf, mode=mode)
        v = float(r["median"])
        vals.append(v)
        b.plot(v, y, mark, color=color, ms=7)
    b.plot([min(vals), max(vals)], [y, y], color="#cdd6db", lw=1.4, zorder=0)
b.set_yticks(range(len(set_cases)), [c[0] for c in reversed(set_cases)])
b.set_ylim(-0.55, len(set_cases) - 0.40)
b.set_xlabel("ns/call (enabled)")
b.set_xlim(left=0)
b.set_title(
    "Enabled target set & direct-guard control",
    loc="left",
    weight="bold",
    fontsize=12,
    pad=12,
)
tidy(b)

fig.legend(
    handles=[
        Line2D([], [], color=light_gray, marker="^", lw=0, label="Plain"),
        Line2D([], [], color=teal, marker="D", lw=0, label="Direct guard (no dispatch)"),
        Line2D([], [], color=blue, marker="o", lw=0, label="Dynamic-control"),
        Line2D([], [], color=orange, marker="s", lw=0, label="XRay"),
    ],
    loc="lower left",
    bbox_to_anchor=(0.025, -0.005),
    ncol=4,
    frameon=False,
)
persist(fig, "unhooked_and_set")
