#!/usr/bin/env python3
"""Figures on what a reading owes to the tool, to the system, and to the shared hardware.

    python3 plot-causes.py OUTDIR

It reads the two tables of this directory:

tool-vs-system.tsv  Pearson correlation per metric, and over all seven, between
                    two sets of means of the 17 synthetic workloads
victim-speed.tsv    operations per second of each victim next to the
                    memory-bandwidth aggressor over its rate alone, medians, on
                    bare metal

README.md, in this directory, says where the numbers come from.
"""
import csv
import os
import sys

import matplotlib
matplotlib.use("pdf")
import matplotlib.pyplot as plt  # noqa: E402

if len(sys.argv) != 2:
    sys.exit(__doc__)
OUT = sys.argv[1]
HERE = os.path.dirname(os.path.abspath(__file__))
INK, INK2, GRID, LINK = "#191919", "#666666", "#e2e2e2", "#c9c9c9"
BLUE, ORANGE, AQUA = "#257de0", "#f47230", "#00b894"
TICKS = [0, 0.25, 0.5, 0.75, 1.0], ["0", "0.25", "0.50", "0.75", "1.00"]
plt.rcParams.update({"font.size": 7.5, "axes.edgecolor": INK2, "axes.labelcolor": INK, "xtick.color": INK2,
                     "ytick.color": INK, "text.color": INK, "axes.linewidth": 0.6, "pdf.fonttype": 3})


def rows(name):
    with open(os.path.join(HERE, name)) as f:
        return list(csv.DictReader(f, delimiter="\t"))


def frame(ax, n):
    for side in ("top", "right", "left"):
        ax.spines[side].set_visible(False)
    ax.tick_params(axis="y", length=0)
    ax.tick_params(axis="x", length=2, width=0.6)
    ax.grid(axis="x", color=GRID, lw=0.6)
    ax.set_axisbelow(True)
    ax.set_ylim(n - 0.4, -0.6)


def mark(ax, x, y, size, marker, color):
    ax.scatter([x], [y], s=size, marker=marker, color=color, edgecolor="white", linewidth=0.9, zorder=3)


def finish(fig, ax, handles, labels, name, **margins):
    ax.set_xticks(TICKS[0])
    ax.set_xticklabels(TICKS[1])
    fig.legend(handles, labels, loc="upper center", ncol=len(labels), frameon=False, fontsize=7,
               handletextpad=0.2, columnspacing=1.6)
    fig.subplots_adjust(right=0.985, **margins)
    fig.savefig(os.path.join(OUT, name + ".pdf"))
    plt.close(fig)


def tool_vs_system():
    tool, system = rows("tool-vs-system.tsv")
    metrics = [k for k in tool if k != "comparison"]
    y = [i if m != "all" else i + 0.35 for i, m in enumerate(metrics)]
    fig, ax = plt.subplots(figsize=(5.2, 2.75))
    frame(ax, len(metrics) + 0.2)
    for yi, m in zip(y, metrics):
        a, b = float(tool[m]), float(system[m])
        ax.plot([a, b], [yi, yi], color=LINK, lw=1.4, zorder=1, solid_capstyle="round")
        mark(ax, a, yi, 34, "s", ORANGE)
        mark(ax, b, yi, 40, "o", BLUE)
        lo, hi = sorted((a, b))
        ax.text(lo - 0.028, yi, f"{lo:.2f}".replace("-", "\u2212"), ha="right", va="center", fontsize=6.5, color=INK2)
        ax.text(hi + 0.028, yi, f"{hi:.2f}", ha="left", va="center", fontsize=6.5, color=INK2)
    ax.axhline(len(metrics) - 1.32, color=INK2, lw=0.5)
    ax.set_yticks(y)
    ax.set_yticklabels([m if m != "all" else "all seven" for m in metrics])
    for tick, m in zip(ax.get_yticklabels(), metrics):
        tick.set_family("monospace" if m != "all" else "sans-serif")
    ax.set_xlim(-0.17, 1.12)
    ax.set_xlabel("Pearson correlation between the two sets of profiles (17 workloads)")
    handles = [ax.scatter([], [], s=34, marker="s", color=ORANGE), ax.scatter([], [], s=40, marker="o", color=BLUE)]
    finish(fig, ax, handles, ["only the profiler changes", "only the operating system changes"], "tool-vs-system",
           left=0.13, top=0.9, bottom=0.155)


def victim_speed():
    victims = rows("victim-speed.tsv")
    series = [("two_sockets_c", "^", AQUA, "second host, separate sockets", 40),
              ("one_socket_c", "s", ORANGE, "second host, one socket", 34),
              ("first_host_cgroup_c", "o", BLUE, "first host, one socket", 40)]
    fig, ax = plt.subplots(figsize=(5.2, 2.7))
    frame(ax, len(victims))
    ax.axvline(1, color=INK2, lw=1, ls=(0, (6, 4)), zorder=1)
    ax.text(1.012, -0.52, "alone", fontsize=6.5, color=INK2, va="center")
    for i, r in enumerate(victims):
        for (column, marker, color, _, size), d in zip(series, (0.2, 0, -0.2)):
            x = float(r[column])
            ax.plot([0, x], [i + d, i + d], color=LINK, lw=0.8, zorder=1.5)
            mark(ax, x, i + d, size, marker, color)
    ax.set_yticks(range(len(victims)))
    ax.set_yticklabels([r["victim"] for r in victims])
    ax.set_xlim(0, 1.12)
    ax.set_xlabel("operations per second next to the aggressor, relative to running alone")
    handles = [ax.scatter([], [], s=size, marker=marker, color=color) for _, marker, color, _, size in series[::-1]]
    finish(fig, ax, handles, [label for _, _, _, label, _ in series[::-1]], "victim-speed",
           left=0.115, top=0.895, bottom=0.16)


os.makedirs(OUT, exist_ok=True)
tool_vs_system()
victim_speed()
