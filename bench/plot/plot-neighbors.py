#!/usr/bin/env python3
"""plot-neighbors.py -- throughput loss of each victim under colocation with each workload, and the
response of the metrics (DECISIONS.md D63). One column per victim and workload: the loss on top,
and under it the change of every metric, so that a false positive is visible.

Usage:
  bench/plot/plot-neighbors.py TSV_DIR --env vm-guest --out fig_neighbors.pdf

TSV_DIR is what bench/analyze-neighbors.py --tsv writes (loss.tsv and response.tsv).
"""
from __future__ import annotations

import argparse
import importlib.util
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.colors import LinearSegmentedColormap

import jsa_style as style

_spec = importlib.util.spec_from_file_location("validity_figures", Path(__file__).resolve().parent / "plot-validity-figures.py")
P = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(P)

VICTIMS = {"app01_ml_llc": "cache", "app07_ordering": "memory", "app10_search": "CPU", "app11_sort_net": "network", "app13_query_scan": "disk"}
NEIGHBORS = {"cpu": "CPU", "membw1": "memory, 1 process", "membw3": "memory, 3 processes", "app05_membw": "memory, full"}
ROWS = [("original", P.ORIGINAL), ("complementary", P.COMPLEMENTARY), ("control", P.CONTROL)]      # in the VM, mbw and llcocc have no reading and no row
# One hue, light to dark: a loss has a size and no direction.
LOSS = LinearSegmentedColormap.from_list("loss", ["#f2f2f2", "#c9b3d9", "#5b2a86"])
GAP = 0.45                                  # between the victims, in columns


def draw(loss, response, env: str, out: Path) -> None:
    loss = {(r["variant"], r["victim"], r["neighbor"]): r for r in loss if r["environment"] == env}
    seen = {(r["variant"], r["victim"], r["neighbor"], r["metric"]): r for r in response if r["environment"] == env}
    variants = [v for v in P.VARIANTS if any(k[0] == v for k in loss)]
    metrics = [m for _, ms in ROWS for m in ms if any(k[3] == m for k in seen)]
    width, height = style.TEXT_WIDTH, 0.55 + 2.15 * len(variants)
    fig = plt.figure(figsize=(width, height))
    grid = fig.add_gridspec(len(variants), 1, left=0.140, right=0.925, top=1 - 0.30 / height, bottom=0.62 / height, hspace=0.13)
    column = {(v, n): i * (len(NEIGHBORS) + GAP) + j for i, v in enumerate(VICTIMS) for j, n in enumerate(NEIGHBORS)}
    for a, var in enumerate(variants):
        ax = fig.add_subplot(grid[a])
        y = P.matrix(ax, 1, metrics, ROWS, labels=True)
        ax.set_xlim(-0.55, max(column.values()) + 0.55)
        top = -2.0
        ax.set_ylim(ax.get_ylim()[0], top - 0.6)
        for (victim, nb), x in column.items():
            r = loss.get((var, victim, nb))
            if r:
                v = 100 * float(r["loss"])
                P.cell(ax, x, top, LOSS(min(max(v, 0), 60) / 60))
                ax.text(x, top + 0.03, f"({round(v) + 0:d})" if r["verdict"] == "inconclusive" else f"{round(v) + 0:d}", ha="center", va="center", fontsize=style.ANNOT, color="white" if v > 35 else P.INK,
                        fontweight="bold" if r["verdict"] == "degraded" else None)
            for m in metrics:
                c = seen.get((var, victim, nb, m))
                if c is None:
                    ax.text(x, y[m], "–", ha="center", va="center", fontsize=style.ANNOT, color=P.MUTED)
                    continue
                d = float(c["cliffs_delta"])
                P.cell(ax, x, y[m], P.DIVERGING((d + 1) / 2))
                if c["responds"] == "True":
                    change = float(c["change"])
                    ax.text(x, y[m] + 0.03, "▲" if change > 0 else "▼" if change < 0 else "•", ha="center", va="center", fontsize=5,
                            color="white" if abs(d) > 0.75 else P.INK)
        ax.set_yticks([top, *(y[m] for m in metrics)])
        ax.set_yticklabels(["throughput loss (%)", *metrics])
        ax.text(-0.13, 0.5, style.VARIANT_LABEL[var], transform=ax.transAxes, rotation=90, ha="center", va="center", fontsize=style.TITLE, fontweight="bold")
        if a == 0:
            for i, name in enumerate(VICTIMS.values()):
                ax.text(i * (len(NEIGHBORS) + GAP) + (len(NEIGHBORS) - 1) / 2, top - 0.75, name, ha="center", va="bottom", fontsize=style.TITLE, fontweight="bold")
        ax.set_xticks(list(column.values()) if a == len(variants) - 1 else [])
        if a == len(variants) - 1:
            ax.set_xticklabels([NEIGHBORS[n] for _v, n in column], rotation=60, ha="right", rotation_mode="anchor", fontsize=style.ANNOT)
    cax = fig.add_axes((0.945, 0.45, 0.011, 0.30))
    cb = fig.colorbar(plt.cm.ScalarMappable(plt.Normalize(-1, 1), P.DIVERGING), cax=cax, ticks=[-1, 0, 1])
    cb.outline.set_visible(False)
    cb.ax.set_yticklabels(["−1", "0", "1"])
    cb.ax.tick_params(length=0, labelsize=style.ANNOT)
    cax.set_title("Cliff's δ", fontsize=style.ANNOT, pad=5)
    w, h = style.save(fig, out, style.FigSpec(width, height, "fig:neighbors"))
    plt.close(fig)
    print(f"wrote {out} ({w:.2f} x {h:.2f} in)")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("tsv", type=Path)
    ap.add_argument("--env", default="vm-guest")
    ap.add_argument("--out", type=Path, required=True)
    args = ap.parse_args()
    style.apply()
    draw(P.rows(args.tsv / "loss.tsv"), P.rows(args.tsv / "response.tsv"), args.env, args.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
