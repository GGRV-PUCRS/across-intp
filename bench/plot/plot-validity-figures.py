#!/usr/bin/env python3
"""plot-validity-figures.py -- four figures of the JSA article that show each reading
where the earlier ones showed a summary (DECISIONS.md D62).

  fig_agreement.pdf  (a) `cpu` of each environment against bare metal, as before;
                     (b) `cpu` against the busy time of the host, and `llcmr` against the
                     miss ratio of the host, one point per load.
  fig_victims.pdf    change of every metric in every victim next to the aggressor. The
                     median over the five victims hid changes of opposite sign.
  fig_intervals.pdf  largest deviation over the sampling intervals, per environment. The
                     median over the environments hid the `cpu` of v3.3 in the VM.
  fig_levels.pdf     reliability level per metric and environment, and nothing else. The
                     earlier figure used one color for the level and for the significance.

Usage:
  bench/plot/plot-validity-figures.py <data_root> --cross cross-deployment.tsv
      --tagged cross-deployment-tagged.tsv --w5 w5-victim-delta-tagged.tsv
      --cadence cadence-by-env.tsv --out DIR
"""
from __future__ import annotations

import argparse
import csv
import importlib.util
from collections import defaultdict
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
import pandas as pd
from matplotlib.colors import LinearSegmentedColormap

import jsa_style as style

PLOT = Path(__file__).resolve().parent


def module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


V = module("validity", PLOT.parent / "analyze-validity.py")
F6 = module("fig6v2", PLOT / "plot-fig6-v2-jsa.py")

ORIGINAL = ["netp", "nets", "blk", "mbw", "llcmr", "llcocc", "cpu"]
COMPLEMENTARY = ["schedlat", "psi_mem", "psi_io", "membw_est", "psp", "idle_preempt"]
CONTROL = ["schedthr", "steal"]
GROUPS = [("original", ORIGINAL), ("complementary", COMPLEMENTARY), ("control", CONTROL)]
METRICS = [m for _, ms in GROUPS for m in ms]
VARIANTS = ["v2.1", "v3.3"]
INK, MUTED, FAINT = "#222222", "#666666", "#d9d9d9"
TAB = 0.34                                         # size of the corner that marks an estimate
CORNER = [(0, 1), (1, 1), (1, 0), (0, 1)]
# Two hues with a neutral middle: a change has a direction, and zero is no change.
DIVERGING = LinearSegmentedColormap.from_list("change", [style.BLUE, "#8fbfdc", "#f2f2f2", "#f0b48a", style.VERMILLION])
# One hue, dark to light: the levels are ordered by what they allow.
LEVEL = {"absolute": ("#0b4f7d", "white", "A"), "directional": ("#6fb1d8", INK, "R"), "descriptive": ("#dcebf5", INK, "D")}


def rows(path: Path) -> list[dict[str, str]]:
    with path.open() as fh:
        return list(csv.DictReader(fh, delimiter="\t"))


def matrix(ax, ncol: int, metrics: list[str], groups, labels: bool) -> dict[str, float]:
    """Empty grid with one row per metric and a gap between the groups; returns the y of each row."""
    y, pos = {}, 0.0
    for name, ms in groups:
        ms = [m for m in ms if m in metrics]
        if not ms:
            continue
        if labels:
            ax.text(-0.35, pos - 0.78, name, ha="right", va="center", fontsize=style.ANNOT, color=MUTED, style="italic")
        for m in ms:
            y[m] = pos
            pos += 1
        pos += 0.9
    ax.set_xlim(-0.5, ncol - 0.5)
    ax.set_ylim(pos - 1.35, -1.15)
    ax.set_yticks([y[m] for m in y])
    ax.set_yticklabels(list(y) if labels else [])
    ax.grid(False)
    ax.tick_params(length=0, pad=2)
    for s in ax.spines.values():
        s.set_visible(False)
    return y


def cell(ax, x, y, color, estimate=False):
    ax.add_patch(plt.Rectangle((x - 0.46, y - 0.44), 0.92, 0.88, fc=color, ec="none"))
    if estimate:                                   # a corner, so that it hides neither color nor number
        ax.add_patch(plt.Polygon([(x + 0.46, y - 0.44), (x + 0.46, y - 0.44 + TAB), (x + 0.46 - TAB, y - 0.44)], fc=INK, ec="none"))


def save(fig, out: Path, name: str, width: float, height: float, label: str) -> None:
    w, h = style.save(fig, out / name, style.FigSpec(width, height, label))
    plt.close(fig)
    print(f"wrote {out / name} ({w:.2f} x {h:.2f} in)")


# ------------------------------------------------------------------- agreement

def fig_agreement(root: Path, cross: Path, out: Path) -> None:
    df = pd.read_csv(cross, sep="\t")
    for c in ("ratio", "ci_lo", "ci_hi"):
        df[c] = pd.to_numeric(df[c], errors="coerce")
    width, height = style.TEXT_WIDTH, 4.6
    fig = plt.figure(figsize=(width, height))
    grid = fig.add_gridspec(2, 1, height_ratios=[1.0, 1.0], hspace=0.62, left=0.065, right=0.995, top=0.93, bottom=0.10)
    axs = F6.draw_ratio_row(fig, grid[0], df[df.metric == "cpu"])
    for ax in axs:
        for text in ax.texts:                      # above the interval, not on the readings
            text.set(y=1.29, va="bottom")
    handles, labels = axs[0].get_legend_handles_labels()
    fig.legend(handles, labels, loc="upper center", ncol=len(labels), fontsize=style.LEGEND, frameon=False,
               handlelength=1.2, bbox_to_anchor=(0.53, 0.535))

    sub = grid[1].subgridspec(1, 3, wspace=0.28)
    ax = fig.add_subplot(sub[0, 0])
    n = 0
    for name in ("cross-environment", "250 earlier runs"):
        for (env, var, _load), runs in V.cells(f"{root}/{V.SETS[name]}", envs=V.HOST).items():
            x, y = V.med(runs, "gt_cpu"), V.med(runs, "cpu")
            if x is not None and y is not None and x >= V.FLOOR:
                n += 1
                ax.plot(x, y, style.VARIANT_MARKER[var], ms=4, mfc="none", mec=style.VARIANT_COLOR[var], mew=0.8, alpha=0.8)
    top = 72
    ax.fill_between([0, top], [0, 0.8 * top], [0, 1.25 * top], color=style.BLUISH_GREEN, alpha=0.14, lw=0)
    ax.plot([0, top], [0, top], ls=":", lw=0.7, color=INK)
    ax.set(xlim=(0, top), ylim=(0, top), xlabel="busy CPUs counted by the host (%)", ylabel="cpu of the profiler (%)")
    ax.set_title("cpu, host environments", fontsize=style.TITLE)
    print(f"  cpu against the host: {n} combinations")

    cells = V.cells(f"{root}/{V.SETS['cross-environment']}")
    for i, (envs, title) in enumerate(((V.HOST, "llcmr, host environments"), (["vm-guest"], "llcmr, KVM guest")), 1):
        ax = fig.add_subplot(sub[0, i])
        for var in VARIANTS:
            r = V.by_load(cells, var, envs, "llcmr", "gt_llcmr")
            pts = []
            for load in sorted({k[2] for k in cells}):
                a = [(V.med(cells[(e, var, load)], "gt_llcmr"), V.med(cells[(e, var, load)], "llcmr")) for e in envs if cells.get((e, var, load))]
                pts.append((load, float(np.median([p[0] for p in a])), float(np.median([p[1] for p in a]))))
            ax.plot([p[1] for p in pts], [p[2] for p in pts], style.VARIANT_MARKER[var], ms=4.6, color=style.VARIANT_COLOR[var], alpha=0.85,
                    label=f"{style.VARIANT_LABEL[var]}: ρ = {r['rho_loads']:.2f}")
            if var == "v2.1":
                for load, x, y in pts:
                    ax.annotate(TOGETHER.get((i, load[3:5]), load[3:5]), (x, y), textcoords="offset points", xytext=LABELS.get((i, load[3:5]), (5, -2)),
                                fontsize=style.ANNOT, color=MUTED)
        ax.set(xlim=(0, 100), ylim=(0, 104), xlabel="miss ratio counted by the host (%)", ylabel="llcmr of the profiler (%)" if i == 1 else "")
        ax.set_title(title, fontsize=style.TITLE)
        ax.legend(loc="upper left" if i == 1 else "lower right", fontsize=style.LEGEND, handletextpad=0.1, borderaxespad=0.1)
    fig.text(0.02, 0.965, "(a)", fontsize=style.TITLE, fontweight="bold")
    fig.text(0.02, 0.462, "(b)", fontsize=style.TITLE, fontweight="bold")
    save(fig, out, "fig_agreement.pdf", width, height, "fig:cpu")


# (panel, load) -> offset of its label in points, where the default would hide another point
LABELS = {(1, "01"): (-7, 4), (1, "10"): (6, -5), (1, "11"): (13, 5), (1, "05"): (-14, -3), (1, "17"): (-13, -12),
          (2, "01"): (1, 6), (2, "17"): (-15, 0)}
TOGETHER = {(2, "01"): "01, 11", (2, "11"): ""}     # two loads at one point


# --------------------------------------------------------------------- victims

VICTIM = {"app01": "cache", "app07": "memory", "app10": "CPU", "app11": "network", "app13": "disk"}


def fig_victims(tsv: Path, out: Path) -> None:
    data = {(r["env"], r["variant"], r["pair"].split("_")[0], r["metric"]): r for r in rows(tsv)}
    envs = ["bare", "container", "vm-guest"]
    width, height = style.TEXT_WIDTH, 3.55
    fig = plt.figure(figsize=(width, height))
    grid = fig.add_gridspec(1, 3, left=0.115, right=0.93, top=0.90, bottom=0.215, wspace=0.07)
    for i, env in enumerate(envs):
        sub = grid[i].subgridspec(1, 2, wspace=0.06)
        for j, var in enumerate(VARIANTS):
            ax = fig.add_subplot(sub[0, j])
            y = matrix(ax, len(VICTIM), METRICS, GROUPS, labels=i == j == 0)
            for x, app in enumerate(VICTIM):
                for m in METRICS:
                    r = data.get((env, var, app, m))
                    if r is None or r.get("status") == "UNAVAILABLE":
                        ax.text(x, y[m], "–", ha="center", va="center", fontsize=style.ANNOT, color=MUTED)
                        continue
                    d = 0.0 if r["cliffs_delta"] in ("-", "--", "") else float(r["cliffs_delta"])
                    cell(ax, x, y[m], DIVERGING((d + 1) / 2), r.get("status") == "PROXY")
                    if r["signif"] not in ("n.s.", "n/a", "-", ""):
                        ax.text(x, y[m] + 0.03, "▲" if float(r["delta"]) > 0 else "▼" if float(r["delta"]) < 0 else "•", ha="center", va="center",
                                fontsize=4.6, color="white" if abs(d) > 0.75 else INK)
            ax.set_xticks(range(len(VICTIM)))
            ax.set_xticklabels(VICTIM.values(), rotation=60, ha="right", rotation_mode="anchor")
            ax.set_title(style.VARIANT_LABEL[var], fontsize=style.BODY, color=MUTED, pad=1)
        box = grid[i].get_position(fig)
        fig.text((box.x0 + box.x1) / 2, 0.963, style.env_label(env), ha="center", fontsize=style.TITLE, fontweight="bold")
    cax = fig.add_axes((0.95, 0.33, 0.011, 0.42))
    cb = fig.colorbar(plt.cm.ScalarMappable(plt.Normalize(-1, 1), DIVERGING), cax=cax, ticks=[-1, 0, 1])
    cb.outline.set_visible(False)
    cb.ax.set_yticklabels(["−1", "0", "1"])
    cb.ax.tick_params(length=0, labelsize=style.ANNOT)
    cax.set_title("Cliff's δ", fontsize=style.ANNOT, pad=5, loc="center")
    marks = [plt.Line2D([], [], ls="", marker="^", color=INK, ms=4, label="significant increase"),
             plt.Line2D([], [], ls="", marker="v", color=INK, ms=4, label="significant decrease"),
             plt.Line2D([], [], ls="", marker="o", color=INK, ms=1.8, label="significant, same median"),
             plt.Line2D([], [], ls="", marker=CORNER, color=INK, ms=5, label="reading from an estimate"),
             plt.Line2D([], [], ls="", marker="_", color=MUTED, ms=5, label="unavailable")]
    fig.legend(handles=marks, loc="lower center", ncol=5, fontsize=style.LEGEND, frameon=False, bbox_to_anchor=(0.52, 0.0))
    save(fig, out, "fig_victims.pdf", width, height, "fig:delta")


# ------------------------------------------------------------------- intervals

def deviations(tsv: Path, start: float = 0.0) -> dict[tuple[str, str, str, str], float]:
    """(load, environment, variant, metric) -> the largest deviation from the reading at the shortest
    interval of at least `start` seconds, in percent and with its sign, for the metrics that read at
    least 2 at the shortest interval of all."""
    series: dict = defaultdict(dict)
    for r in rows(tsv):
        if not r["metric"].startswith("_"):
            series[(r["workload"], r["env"], r["variant"], r["metric"])][float(r["interval_s"])] = float(r["median"])
    out = {}
    for k, s in series.items():
        if abs(s[min(s)]) < 2:
            continue
        kept = {i: v for i, v in s.items() if i >= start}
        first = kept[min(kept)]
        if first:
            out[k] = max(((v - first) / first * 100 for v in kept.values()), key=abs)
    return out


def fig_intervals(tsv: Path, out: Path) -> None:
    dev = deviations(tsv)
    loads, envs = ["app05_streaming", "app16_cpu_oversub"], ["bare", "container", "vm-guest"]
    metrics = [m for m in METRICS if any(k[3] == m for k in dev)]
    width, height = style.TEXT_WIDTH, 2.45
    fig = plt.figure(figsize=(width, height))
    grid = fig.add_gridspec(1, 2, left=0.115, right=0.995, top=0.79, bottom=0.01, wspace=0.05)
    for i, load in enumerate(loads):
        ax = fig.add_subplot(grid[i])
        y = matrix(ax, 6, metrics, GROUPS, labels=i == 0)
        for e, env in enumerate(envs):
            for j, var in enumerate(VARIANTS):
                x = 2 * e + j
                for m in metrics:
                    d = dev.get((load, env, var, m))
                    if d is None:
                        continue
                    cell(ax, x, y[m], DIVERGING((np.clip(d, -100, 100) / 100 + 1) / 2) if abs(d) > 10 else "#f2f2f2", m == "llcocc" and env == "vm-guest")
                    ax.text(x, y[m] + 0.03, f"{d:+.0f}" if round(d) else "0", ha="center", va="center", fontsize=style.ANNOT,
                            color="white" if abs(d) > 80 else INK, fontweight="bold" if abs(d) > 10 else None)
            if e:
                ax.axvline(2 * e - 0.5, color=FAINT, lw=0.8, ymin=0.02, ymax=0.98)
        ax.xaxis.tick_top()
        ax.set_xticks(range(6))
        ax.set_xticklabels([style.VARIANT_LABEL[v] for v in VARIANTS] * 3, color=MUTED)
        for e, env in enumerate(envs):
            ax.text(2 * e + 0.5, 1.09, style.env_label(env), transform=ax.get_xaxis_transform(), ha="center", fontsize=style.BODY)
        ax.set_title(style.wl_label(load), fontsize=style.TITLE, fontweight="bold", pad=27)
    save(fig, out, "fig_intervals.pdf", width, height, "fig:interval")
    inside = sum(abs(d) <= 10 for d in dev.values())
    print(f"  {inside} of {len(dev)} readings stay within 10 % of the reading at 0.1 s")
    late = deviations(tsv, 1.0)
    print(f"  {sum(abs(d) <= 10 for d in late.values())} of {len(late)} stay within 10 % of the reading at 1 s, from 1 to 5 s; the others:",
          ", ".join(sorted({f"{k[3]} ({k[0]}, {k[1]})" for k, d in late.items() if abs(d) > 10})))
    for k, d in sorted(dev.items(), key=lambda x: x[0][3]):
        if abs(d) > 10:
            print("   ", *k, f"{d:+.0f} %")


# ---------------------------------------------------------------------- levels

def fig_levels(tsv: Path, out: Path) -> None:
    seen = {(r["variant"], r["metric"], r["env"]): r.get("status", "OK") for r in rows(tsv)}
    envs = ["container", "container-podman", "container-lxc", "container-k8s", "vm-guest"]
    width, height = style.COLUMN_WIDTH, 3.35
    fig = plt.figure(figsize=(width, height))
    grid = fig.add_gridspec(1, 2, left=0.235, right=0.99, top=0.935, bottom=0.235, wspace=0.06)
    for j, var in enumerate(VARIANTS):
        ax = fig.add_subplot(grid[j])
        y = matrix(ax, len(envs), METRICS, GROUPS, labels=j == 0)
        for x, env in enumerate(envs):
            for m in METRICS:
                status = seen.get((var, m, env))
                if status in (None, "UNAVAILABLE"):
                    ax.text(x, y[m], "–", ha="center", va="center", fontsize=style.ANNOT, color=MUTED)
                    continue
                color, ink, letter = LEVEL[V.M.CLAIM_CLASS[m].split("(")[0]]
                cell(ax, x, y[m], color, status == "PROXY")
                ax.text(x, y[m] + 0.03, letter + ("*" if m == "cpu" and env == "vm-guest" else ""), ha="center", va="center", fontsize=5.8, color=ink)
        ax.set_xticks(range(len(envs)))
        ax.set_xticklabels([style.env_label(e) for e in envs], rotation=60, ha="right", rotation_mode="anchor")
        ax.set_title(style.VARIANT_LABEL[var], fontsize=style.TITLE, pad=1)
    marks = [plt.Rectangle((0, 0), 1, 1, fc=LEVEL[k][0], label=f"{LEVEL[k][2]}: {name}")
             for k, name in (("absolute", "absolute"), ("directional", "rank-based"), ("descriptive", "descriptive"))]
    fig.legend(handles=marks, loc="lower center", ncol=3, fontsize=style.LEGEND, frameon=False, bbox_to_anchor=(0.55, 0.0), handlelength=1.1)
    save(fig, out, "fig_levels.pdf", width, height, "fig:reliability")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("data_root", type=Path)
    for name in ("cross", "tagged", "w5", "cadence", "out"):
        ap.add_argument(f"--{name}", type=Path, required=True)
    args = ap.parse_args()
    style.apply()
    args.out.mkdir(parents=True, exist_ok=True)
    fig_agreement(args.data_root, args.cross, args.out)
    fig_victims(args.w5, args.out)
    fig_intervals(args.cadence, args.out)
    fig_levels(args.tagged, args.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
