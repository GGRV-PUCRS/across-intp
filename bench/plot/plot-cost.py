#!/usr/bin/env python3
"""plot-cost.py -- overhead of each profiler variant for four loads on bare metal, in Docker and in
the VM: throughput loss against the same round without a profiler, median over the rounds and
its 95 % interval (DECISIONS.md D63).

Usage:
  bench/plot/plot-cost.py TSV_DIR --out fig_cost.pdf

TSV_DIR is what bench/analyze-neighbors.py --cost DIR --tsv writes (cost.tsv).
"""
from __future__ import annotations

import argparse
import csv
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt

import jsa_style as style

ENVIRONMENTS = {"bare": "bare metal", "container": "Docker", "vm-guest": "VM"}
LOADS = {"ref_cpu": "CPU", "ref_stream": "memory streaming", "ref_disk": "disk", "ref_net": "network"}
OFFSET = 0.17                               # of the two variants from the line of their load


def draw(cost: list[dict[str, str]], out: Path) -> None:
    cost = {(r["environment"], r["load"], r["variant"]): r for r in cost}
    shown = [e for e in ENVIRONMENTS if any(k[0] == e for k in cost)]
    width, height = style.TEXT_WIDTH, 1.75
    fig, axes = plt.subplots(1, len(shown), figsize=(width, height), sharex=True, sharey=True, squeeze=False)
    fig.subplots_adjust(left=0.135, right=0.99, top=0.78, bottom=0.21, wspace=0.06)
    for ax, env in zip(axes[0], shown):
        ax.axvline(0, color=style.BLACK, lw=0.7, zorder=1)
        for i, load in enumerate(LOADS):
            for j, var in enumerate(style.VARIANT_LABEL):
                r = cost.get((env, load, var))
                if r is None:
                    continue
                y, color = i + (2 * j - 1) * OFFSET, style.VARIANT_COLOR[var]
                ax.plot([float(r["low"]), float(r["high"])], [y, y], color=color, lw=1.4, solid_capstyle="butt", zorder=2)
                ax.plot(float(r["loss_pct"]), y, style.VARIANT_MARKER[var], color=color, ms=5, mec="white", mew=0.6, zorder=3,
                        label=style.VARIANT_LABEL[var] if i == 0 else None)
        ax.set_title(ENVIRONMENTS[env], fontweight="bold")
        ax.set_yticks(range(len(LOADS)), LOADS.values())
        ax.set_ylim(len(LOADS) - 0.5, -0.5)
        ax.grid(axis="y", visible=False)
        ax.tick_params(axis="y", length=0)
        ax.spines["left"].set_visible(False)
    axes[0][len(shown) // 2].set_xlabel("throughput loss with the profiler (%)")
    handles, labels = axes[0][0].get_legend_handles_labels()
    fig.legend(handles, labels, loc="upper right", ncol=2, bbox_to_anchor=(0.995, 1.02), handletextpad=0.2, columnspacing=1.2)
    w, h = style.save(fig, out, style.FigSpec(width, height, "fig:cost"))
    plt.close(fig)
    print(f"wrote {out} ({w:.2f} x {h:.2f} in)")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("tsv", type=Path)
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()
    style.apply()
    with (args.tsv / "cost.tsv").open() as fh:
        draw(list(csv.DictReader(fh, delimiter="\t")), args.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
