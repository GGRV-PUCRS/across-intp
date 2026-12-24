#!/usr/bin/env python3
"""Figures on what the first study measured and its article leaves out.

    python3 plot-first-study.py PUBLISHED EXPLORATORY RERUNS OUTDIR

PUBLISHED    the extracted across-intp-sbac-results-v0.1.0.tar.gz (release
             v0.1.0), with sbac_results-publish/ and extra/
EXPLORATORY  the exploratory generation of May 8 to 12, 2026, merged: the
             folder with bench-full/ and hibench-merged/
RERUNS       the auxiliary reruns of May 17 and 18, 2026: the folder with
             intp-aux-rerun-v3-20260518-000631/ and
             intp-aux-rerun-v3.2-20260517-231817/

No release holds the last two, so the script shows how the figures were
computed, but public data are not enough to draw them again. README.md, in this
directory, says what each figure shows.
"""
import csv
import glob
import os
import sys

import matplotlib
matplotlib.use("pdf")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402

if len(sys.argv) != 5:
    sys.exit(__doc__)
PUBLISHED, EXPLORATORY, RERUNS, OUT = sys.argv[1:]
ARTICLE, EXTRA = os.path.join(PUBLISHED, "sbac_results-publish"), os.path.join(PUBLISHED, "extra")

METRICS = ["netp", "nets", "blk", "mbw", "llcmr", "llcocc", "cpu"]
NAME = {"v0.2": "SystemTap-legacy (v0.2)", "v1.1": "SystemTap-modern (v1.1)", "v2": "C-PID (v2)",
        "v3": "eBPF-ring (v3)", "v3.1": "bpftrace (v3.1)", "v3.2": "eBPF-PID (v3.2)"}
FIRST = ["v0.2", "v1.1", "v2", "v3.2"]    # variants of the first study
EARLIER = ["v1.1", "v2", "v3", "v3.1"]    # variants of the exploratory generation
FAMILY = {"cache": ["llcmr", "llcocc"], "cpu": ["cpu"], "disk": ["blk"], "memory": ["mbw"],
          "network": ["netp", "nets"]}
PROFILES = ["standard", "cpu-extreme", "mem-extreme", "cache-extreme", "disk-extreme",
            "netp-extreme", "nets-extreme"]
RED, SALMON, BLUE, SKY = "#b2182b", "#ef8a62", "#2166ac", "#67a9cf"
plt.rcParams.update({"font.size": 7.5})


def rows(path):
    with open(path) as f:
        yield from csv.DictReader(f, delimiter="\t")


def values(fields):
    return [np.nan if x == "--" else float(x) for x in fields]


def means(path, stage=None):
    """{(variant, stage, workload): one row of the seven metrics per repetition}, bare metal."""
    d = {}
    for r in rows(path):
        if r["env"] == "bare":
            # The exploratory generation misspells one workload.
            workload = r["workload"].replace("query_inerge", "query_merge")
            key = r["variant"], stage or r["stage"], workload
            d.setdefault(key, []).append(values(r[m] for m in METRICS))
    return {k: np.array(v) for k, v in d.items()}


# The HiBench runs of the exploratory generation remain only as one row of
# means per repetition, in one table per antagonist profile.
first = means(f"{ARTICLE}/aggregate-means.tsv")
earlier = means(f"{EXPLORATORY}/bench-full/aggregate-means.tsv")
for p in PROFILES:
    earlier.update(means(f"{EXPLORATORY}/hibench-merged/{p}-large-merged/aggregate-means.tsv", f"hibench-{p}"))
SOLO = sorted({w for v, s, w in first if s == "solo"})
HIBENCH = sorted({w for v, s, w in first if s.startswith("hibench-")})


def save(fig, name):
    fig.savefig(os.path.join(OUT, name + ".pdf"))
    plt.close(fig)


def boxes(ax, data, labels):
    ax.boxplot(data, widths=0.55, flierprops=dict(marker="o", markersize=2, alpha=0.5),
               medianprops=dict(color="black"))
    ax.axvline(len(FIRST) + 0.5, color="gray", lw=0.8, ls="--")
    ax.grid(axis="y", alpha=0.3)
    ax.set_xticks(range(1, len(labels) + 1))
    ax.set_xticklabels(labels, rotation=35, ha="right", fontsize=6.5)


def sample_loss():
    def loss(path, variants):
        d = {v: [float(r["sample_loss_pct"]) for r in rows(path) if r["env"] == "bare" and r["variant"] == v]
             for v in variants}
        assert all(len(x) == 277 for x in d.values())
        return list(d.values())

    data = loss(f"{ARTICLE}/fragility-summary.tsv", FIRST)
    data += loss(f"{EXPLORATORY}/bench-full/fragility-summary.tsv", EARLIER)
    fig, ax = plt.subplots(figsize=(5.4, 2.8))
    boxes(ax, data, [NAME[v] for v in FIRST + EARLIER])
    for i, x in enumerate(data, 1):
        ax.scatter(i, np.mean(x), marker="D", s=12, color=RED, zorder=3)
    ax.set_ylabel("sample loss per run (%)")
    ax.set_ylim(-3, 112)
    ax.text(2.5, 103, "first study (May 18 to 24)", ha="center", fontsize=7)
    ax.text(6.5, 103, "exploratory (May 8 to 12)", ha="center", fontsize=7)
    fig.tight_layout()
    save(fig, "sample-loss-all-variants")


def context_switches():
    def switches(path):
        """Mean of the cs column of vmstat, without its first line, the average since boot."""
        lines = [p for p in map(str.split, open(path)) if len(p) > 12 and p[0].isdigit()]
        return np.mean([int(p[11]) for p in lines][1:])

    def rate(tree, reference, arm):
        reps = glob.glob(f"{tree}/ringbuf_pidstat/{reference}/{arm}/rep*/vmstat.txt")
        assert len(reps) == 3
        return np.mean([switches(f) for f in reps])

    references = ["ref_cpu", "ref_disk", "ref_stream"]
    runs = [("eBPF-ring (v3), May 24", f"{EXTRA}/intp-aux-rerun-v3-20260524-164742", RED),
            ("eBPF-ring (v3), May 18", f"{RERUNS}/intp-aux-rerun-v3-20260518-000631", SALMON),
            ("eBPF-PID (v3.2), May 24", f"{EXTRA}/intp-aux-rerun-v3.2-20260524-173601", BLUE),
            ("eBPF-PID (v3.2), May 17", f"{RERUNS}/intp-aux-rerun-v3.2-20260517-231817", SKY)]
    fig, ax = plt.subplots(figsize=(5.2, 2.6))
    x = np.arange(len(references))
    for i, (label, tree, color) in enumerate(runs):
        ratio = [round(rate(tree, r, "with_profiler") / rate(tree, r, "baseline"), 1) for r in references]
        bars = ax.bar(x + (i - 1.5) * 0.2, ratio, 0.2, label=label, color=color)
        for b, v in zip(bars, ratio):
            ax.text(b.get_x() + b.get_width() / 2, v * 1.08, f"{v:.0f}x" if v > 10 else f"{v:.1f}x",
                    ha="center", va="bottom", fontsize=6)
    ax.set_yscale("log")
    ax.set_ylim(0.5, 30000)
    ax.set_xticks(x)
    ax.set_xticklabels(references)
    ax.set_ylabel("context switches / baseline\n(vmstat, log scale)")
    ax.grid(axis="y", alpha=0.3)
    ax.legend(fontsize=6, ncol=2, loc="upper center", frameon=False)
    fig.tight_layout()
    save(fig, "ctxsw-amplification")


def correlation():
    def profile(d, v):
        return np.concatenate([np.nanmean(d[v, "solo", w], axis=0) for w in SOLO])

    R = np.corrcoef([profile(first, v) for v in FIRST] + [profile(earlier, v) for v in EARLIER])
    labels = [NAME[v] for v in FIRST] + [NAME[v] + " *" for v in EARLIER]
    n = len(labels)
    fig, ax = plt.subplots(figsize=(5.8, 4.6))
    im = ax.imshow(R, cmap="Blues", vmin=0, vmax=1)
    for i in range(n):
        for j in range(n):
            ax.text(j, i, f"{R[i, j]:.2f}", ha="center", va="center", fontsize=6.5,
                    color="white" if R[i, j] > 0.7 else "black")
    ax.axhline(len(FIRST) - 0.5, color="black", lw=0.8)
    ax.axvline(len(FIRST) - 0.5, color="black", lw=0.8)
    ax.set_xticks(range(n))
    ax.set_xticklabels(labels, rotation=40, ha="right")
    ax.set_yticks(range(n))
    ax.set_yticklabels(labels)
    fig.colorbar(im, ax=ax, label="Pearson r", fraction=0.046, pad=0.04)
    fig.tight_layout()
    save(fig, "variant-correlation")


def hibench_occupancy():
    col = METRICS.index("llcocc")
    cells = [("hibench-" + p, w) for p in sorted(PROFILES) for w in HIBENCH]
    data = [np.concatenate([first[v, s, w][:, col] for s, w in cells]) for v in FIRST]
    data += [np.array([earlier[v, s, w][:, col].mean() for s, w in cells]) for v in EARLIER]
    assert [len(x) for x in data] == [504] * 4 + [42] * 4
    fig, ax = plt.subplots(figsize=(5.6, 2.7))
    ax.axhspan(96, 100, color="orange", alpha=0.15)
    boxes(ax, data, [NAME[v] for v in FIRST] + [NAME[v] + " *" for v in EARLIER])
    ax.set_ylabel("llcocc (%)")
    ax.set_ylim(-3, 105)
    fig.tight_layout()
    save(fig, "hibench-llcocc")


def heat(ax, Z, title, xlabels, ylabels, shown, size, number, xtick, ytick, rotation):
    """One panel of a heat map; `shown` is the smallest value written in its cell."""
    ax.imshow(Z, cmap="Blues", vmin=0, vmax=100, aspect="auto")
    for i, j in np.ndindex(Z.shape):
        if Z[i, j] >= shown:
            ax.text(j, i, f"{Z[i, j]:.0f}", ha="center", va="center", fontsize=number,
                    color="white" if Z[i, j] > 60 else "black")
    ax.set_xticks(range(len(xlabels)))
    ax.set_xticklabels(xlabels, rotation=rotation, fontsize=xtick)
    ax.set_yticks(range(len(ylabels)))
    ax.set_yticklabels(ylabels, fontsize=ytick)
    ax.set_title(title, fontsize=size)


def profiles_not_measured():
    panels = [(first, "v1.1", "May 18 to 24"), (earlier, "v3", "May 8"), (earlier, "v3.1", "May 8")]
    fig, axes = plt.subplots(1, 3, figsize=(6.6, 3.6), sharey=True)
    for ax, (d, v, when) in zip(axes, panels):
        Z = np.array([np.nanmean(d[v, "solo", w], axis=0) for w in SOLO])
        heat(ax, Z, f"{NAME[v]}\n({when})", METRICS, SOLO,
             shown=1, size=7, number=5, xtick=6, ytick=6, rotation=60)
    fig.tight_layout()
    save(fig, "profiles-nonmeasured")


def hibench_not_measured():
    def families(a):
        return [a[:, [METRICS.index(m) for m in ms]].mean() for ms in FAMILY.values()]

    panels = [(first, "v1.1", "first study"), (earlier, "v3", "exploratory"),
              (earlier, "v3.1", "exploratory"), (earlier, "v2", "exploratory, reference")]
    fig, axes = plt.subplots(1, 4, figsize=(6.8, 2.9), sharey=True)
    for ax, (d, v, which) in zip(axes, panels):
        Z = np.array([np.mean([families(d[v, "hibench-" + p, w]) for w in HIBENCH], axis=0) for p in PROFILES])
        heat(ax, Z, f"{NAME[v]}\n({which})", list(FAMILY), PROFILES,
             shown=0, size=6.5, number=6, xtick=6.5, ytick=7.5, rotation=50)
    fig.tight_layout()
    save(fig, "hibench-nonmeasured")


def traces_not_measured():
    panels = [(ARTICLE, "v0.2", "May 18 to 24"), (ARTICLE, "v1.1", "May 18 to 24"),
              (EXPLORATORY + "/bench-full", "v3", "May 9"), (EXPLORATORY + "/bench-full", "v3.1", "May 9")]
    color = {"cache": "#e66101", "memory": "#5e3c99", "disk": "#1b9e77", "network": "#d01c8b", "cpu": "#333333"}
    half = 15  # of the moving average, in samples
    fig, axes = plt.subplots(2, 2, figsize=(6.6, 4.0), sharex=True, sharey=True)
    for ax, (tree, v, when) in zip(axes.flat, panels):
        with open(f"{tree}/bare/{v}/timeseries/mixed_long/rep1/profiler.tsv") as f:
            # One or two time columns, then the seven metrics.
            T = np.array([values(line.split()[-7:]) for line in f if line[0].isdigit()])
        for family, c in color.items():
            y = T[:, [METRICS.index(m) for m in FAMILY[family]]].mean(axis=1)
            ax.plot([y[max(0, i - half):i + half].mean() for i in range(len(y))], color=c, lw=1, label=family)
        for x in (150, 300, 450):
            ax.axvline(x, color="gray", lw=0.5, ls="--")
        ax.set_title(f"{NAME[v]}, {when}\n({len(T)} of 600 samples)", fontsize=6.5)
        ax.set_ylim(0, 105)
        ax.grid(alpha=0.3)
    for ax in axes[:, 0]:
        ax.set_ylabel("interference (%)")
    for ax in axes[1]:
        ax.set_xlabel("sample")
    fig.legend(*axes[0, 0].get_legend_handles_labels(), loc="upper center", ncol=5, fontsize=6.5, frameon=False)
    fig.tight_layout(rect=(0, 0, 1, 0.95))
    save(fig, "traces-nonmeasured")


os.makedirs(OUT, exist_ok=True)
for draw in (sample_loss, context_switches, correlation, hibench_occupancy, profiles_not_measured,
             hibench_not_measured, traces_not_measured):
    draw()
