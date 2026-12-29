#!/usr/bin/env python3
"""plot-graphical-abstract-jsa.py -- the JSA graphical abstract
(graphical-abstract-JSA.pdf / .png, 3984 x 1592 px, ratio 2.5).

Three deployments of the same server, from left to right: bare metal,
containers, and virtual machines. Each column shows where an application and
its noisy neighbor run, what they share, and where the profiler sits, over one
square per metric: filled when the metric still measures there what it measures
on bare metal, an empty outline when it does not (DECISIONS.md D61).

The squares come from the data. The script reads the same input as the
availability figure through the loaders of plot-fig2-3-4-6-8-jsa.py (scan_cells
and scan_backend_status, imported via importlib, since that filename is not a
module name), so the two cannot disagree. A column pools its environments and
both profiler variants, and is compared with bare metal:

  kept   the metric comes from the same kind of source as on bare metal, in
         every environment of the column;
  lost   it is unavailable there, or only an estimate takes its place, as the
         llcocc of the C variant does in the KVM guest.

A variant counts for the metrics that it reads on bare metal (idle_preempt is
from the eBPF variant alone). A metric that provenance/unmeasured-metrics.tsv
lists for a variant and an environment does not count there: the campaign did
not measure it, which says nothing about the environment (mbw and llcocc of
v2.1 in Incus, C38).

The page is drawn at the 13 cm at which the journal displays it, so a font size
here is a printed one.

    python3 bench/plot/plot-graphical-abstract-jsa.py \\
        results/p2-15metric-xdeploy-1of3 --out figs
"""
from __future__ import annotations

import argparse
import importlib.util
import sys
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib import font_manager
from matplotlib.patches import Circle, FancyArrowPatch, FancyBboxPatch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import jsa_style as style  # noqa: E402

_PLOT_DIR = Path(__file__).resolve().parent
_spec = importlib.util.spec_from_file_location(
    "plot_fig23468_jsa", _PLOT_DIR / "plot-fig2-3-4-6-8-jsa.py")
avail = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(avail)

TITLE = "Measuring interference between applications outside bare metal"

# name, subtitle, environments, the finding of the column, x and width (pt)
COLUMNS = [
    ("Bare metal", "", ["bare"], "the reference:\nall metrics measured", 53, 88),
    ("Containers", "Docker, Podman, Incus, k3s",
     ["container", "container-podman", "container-lxc", "container-k8s"],
     "the original measurements\nare preserved", 152, 94),
    ("Virtual machines", "", ["vm-guest"],
     "cache occupancy and memory\nbandwidth are lost; the new\n"
     "metrics register the neighbor", 257, 105),
]
# The article calls the new metrics "complementary".
FAMILIES = [
    ("original\nmetrics", style.BLUE,
     ["cpu", "llcmr", "netp", "nets", "blk", "llcocc", "mbw"]),
    ("new\nmetrics", style.BLUISH_GREEN,
     ["membw_est", "schedlat", "psi_io", "psi_mem", "psp", "idle_preempt",
      "schedthr", "steal"]),
]

AVAILABLE, PROXY, UNAVAILABLE = "available", "proxy", "unavailable"

WIDTH_PX, HEIGHT_PX = 3984, 1592
WIDTH_PT = 13 / 2.54 * 72                       # 13 cm
DPI = WIDTH_PX / (WIDTH_PT / 72)
HEIGHT_PT = HEIGHT_PX / DPI * 72                # 147 pt

INK, SOFT = "#222222", "#555555"
LAYER, PANEL = "#dfe3e8", "#f5f6f8"
APP, NEIGHBOR = "#444444", style.VERMILLION


def metric_state(cells, status, envs, variants, metric, unmeasured=()) -> str:
    """Pooled state of one metric over a column's environments and variants.
    unmeasured holds the (environment, variant, metric) that do not count."""
    reads = []
    for env in envs:
        for var in variants:
            reps = cells.get(env, {}).get(var, [])
            ok = any(metric in r for r in reps)
            if not ok and (env, var, metric) in unmeasured:
                continue
            st = status.get((env, var), {}).get(
                metric, "OK" if ok else "UNAVAILABLE")
            reads.append("PROXY" if ok and st == "PROXY"
                         else "OK" if ok else "UNAVAILABLE")
    if all(r == "UNAVAILABLE" for r in reads):
        return UNAVAILABLE
    if all(r == "OK" for r in reads):
        return AVAILABLE
    if "PROXY" in reads:
        return PROXY
    raise SystemExit(f"{metric} in {envs}: mixed native/absent readings "
                     f"{sorted(set(reads))}; no aggregation rule covers it")


def kept_metrics(cells, status, envs, variants, metrics, unmeasured=()) -> dict:
    """Which metrics a column still measures as bare metal does."""
    kept = {}
    for m in metrics:
        own = [v for v in variants
               if any(m in r for r in cells["bare"].get(v, []))]
        if not own:
            raise SystemExit(f"no variant reads {m} on bare metal")
        there = metric_state(cells, status, envs, own, m, unmeasured)
        here = metric_state(cells, status, ["bare"], own, m, unmeasured)
        kept[m] = there == here
    return kept


def box(ax, x, y, w, h, text="", fc="white", ec="none", color=INK, fs=7.0,
        lw=0.7, r=1.8, ls="-", weight="normal"):
    """A rounded box; x, y is its lower left corner."""
    ax.add_patch(FancyBboxPatch(
        (x + r, y + r), w - 2 * r, h - 2 * r, facecolor=fc, edgecolor=ec,
        linewidth=lw, linestyle=ls, boxstyle=f"round,pad={r},rounding_size={r}"))
    if text:
        ax.text(x + w / 2, y + h / 2 - 0.3, text, ha="center", va="center",
                fontsize=fs, color=color, fontweight=weight)


def lens(ax, x, y, r=4.6):
    """The profiler, as a magnifying glass."""
    ax.plot([x + 0.72 * r, x + 1.75 * r], [y - 0.72 * r, y - 1.75 * r],
            color=INK, linewidth=2.2, solid_capstyle="round", zorder=6)
    ax.add_patch(Circle((x, y), r, facecolor="white", edgecolor=INK,
                        linewidth=1.3, zorder=7))
    for k, h in enumerate((0.35, 0.75, 0.55)):  # three bars: a measurement
        ax.add_patch(plt.Rectangle((x + (k - 1.42) * 0.36 * r, y - 0.42 * r),
                                   0.27 * r, h * 1.15 * r, facecolor=INK,
                                   edgecolor="none", zorder=8))


def interference(ax, x0, x1, y):
    ax.add_patch(FancyArrowPatch(
        (x0, y), (x1, y), arrowstyle="-|>", mutation_scale=7.5, shrinkA=0,
        shrinkB=0, color=NEIGHBOR, linewidth=1.7, zorder=5))


def server(ax, x, w, y, kind):
    """One server: two applications, the layers under them, and the profiler."""
    hw, kern, gap, mid = 18.0, 10.0, 1.6, 6.0
    aw = (w - mid) / 2
    y_kern = y + hw + gap
    y_app = y_kern + kern + 2.4
    box(ax, x, y, w, hw, fc=LAYER)
    ax.text(x + w / 2, y + 12.6, "shared hardware", ha="center", va="center",
            fontsize=7, color=INK)
    box(ax, x, y_kern, w, kern,
        "KVM hypervisor" if kind == "vm" else "Linux kernel", fc=LAYER)
    for k, (name, color) in enumerate((("application", APP),
                                       ("neighbor", NEIGHBOR))):
        x0 = x + k * (aw + mid)
        if kind == "vm":
            box(ax, x0, y_app, aw, 24, fc="white", ec=SOFT, lw=0.9)
            box(ax, x0 + 2.2, y_app + 2.2, aw - 4.4, 9, "kernel", fc=LAYER)
            y_name, pad = y_app + 12.4, 2.2
        elif kind == "container":
            box(ax, x0, y_app, aw, 14, fc="white", ec=SOFT, lw=0.9,
                ls=(0, (2.4, 1.4)))
            y_name, pad = y_app + 2.2, 2.2
        else:
            y_name, pad = y_app, 0
        box(ax, x0 + pad, y_name, aw - 2 * pad, 9.6, name, fc=color,
            color="white", weight="bold", fs=6.9)
    # the neighbor reaches the application through what the two share
    interference(ax, x + aw + mid + aw / 2, x + aw / 2, y + 5)
    # the profiler sits in the kernel under the application
    lens(ax, x + 2.4, (y_app + 6.9) if kind == "vm" else (y_kern + 5.2))


def use_font() -> str:
    """The journal asks for Arial; Liberation Sans has the same widths."""
    have = {f.name for f in font_manager.fontManager.ttflist}
    font = next((f for f in ("Arial", "Liberation Sans") if f in have), "")
    if not font:
        print("neither Arial nor Liberation Sans is installed: the labels are "
              "wider in DejaVu Sans and may touch", file=sys.stderr)
    plt.rcParams["font.family"] = font or "DejaVu Sans"
    return font


def draw(fig, kept) -> None:
    ax = fig.add_axes([0, 0, 1, 1])
    ax.set_xlim(0, WIDTH_PT)
    ax.set_ylim(0, HEIGHT_PT)
    ax.axis("off")

    ax.text(WIDTH_PT / 2, HEIGHT_PT - 8.6, TITLE, ha="center", va="center",
            fontsize=10.8, fontweight="bold", color=INK)

    sq, gap = 8.0, 2.2
    y_head, y_server, rows, y_text, y_top = 121.5, 58.5, (46.0, 30.4), 26.3, 130.0
    for ci, (name, sub, _envs, finding, x, w) in enumerate(COLUMNS):
        box(ax, x - 3.5, 3, w + 7, y_top - 3, fc=PANEL, r=3)
        cx = x + w / 2
        ax.text(cx, y_head, name, ha="center", va="center", fontsize=9.4,
                fontweight="bold", color=INK)
        if sub:
            ax.text(cx, y_head - 9.4, sub, ha="center", va="center",
                    fontsize=7, color=SOFT)
        server(ax, x, w, y_server, ("bare", "container", "vm")[ci])
        for (_fam, color, metrics), y in zip(FAMILIES, rows):
            x0 = cx - (8 * sq + 7 * gap) / 2
            for k, m in enumerate(metrics):
                there = kept[ci][m]
                box(ax, x0 + k * (sq + gap), y, sq, sq,
                    fc=color if there else "white", ec=color if there else SOFT,
                    lw=0.8, r=1.0, ls="-" if there else (0, (1.7, 1.1)))
        ax.text(cx, y_text, finding, ha="center", va="top", fontsize=7,
                fontweight="bold", color=INK, linespacing=1.13)

    # the labels of the rows, in the color of what they name
    labels = [("IntP\nprofiler", INK, y_server + 25), ("interference", NEIGHBOR, y_server + 5)]
    labels += [(fam, color, y + sq / 2) for (fam, color, _m), y in zip(FAMILIES, rows)]
    for text, color, y in labels:
        ax.text(46, y, text, ha="right", va="center", fontsize=7,
                color=color, fontweight="bold", linespacing=0.98)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("campaign_dir", type=Path,
                    help="01-tier-a-cross-deployment (the input of the "
                         "availability figure)")
    ap.add_argument("--out", type=Path, required=True,
                    help="directory for graphical-abstract-JSA.{pdf,png}")
    args = ap.parse_args()

    style.apply()
    use_font()

    flat = avail.scan_cells(args.campaign_dir)
    status = avail.scan_backend_status(args.campaign_dir)
    cells: dict[str, dict[str, list]] = {}
    for (env, var, _wl), reps in flat.items():
        cells.setdefault(env, {}).setdefault(var, []).extend(reps)
    variants = sorted({var for (_e, var, _w) in flat})
    unmeasured = {(r["env"], r["variant"], m)
                  for r in avail.M.load_unmeasured_metrics() for m in r["metrics"]}
    metrics = [m for _f, _c, ms in FAMILIES for m in ms]

    kept = []
    for _name, _sub, envs, _finding, _x, _w in COLUMNS:
        missing = [e for e in ["bare", *envs] if e not in cells]
        if missing:
            sys.exit(f"no captures for {missing} under {args.campaign_dir}")
        kept.append(kept_metrics(cells, status, envs, variants, metrics,
                                 unmeasured))

    fig = plt.figure(figsize=(WIDTH_PT / 72, HEIGHT_PT / 72), dpi=DPI)
    draw(fig, kept)
    args.out.mkdir(parents=True, exist_ok=True)
    for ext in ("pdf", "png"):
        path = args.out / f"graphical-abstract-JSA.{ext}"
        fig.savefig(path, dpi=DPI)
        print(f"wrote {path}")
    plt.close(fig)
    for (name, *_rest), k in zip(COLUMNS, kept):
        lost = [m for m in metrics if not k[m]]
        print(f"  {name}: {sum(k.values())} of {len(k)} metrics kept"
              + (f", lost: {', '.join(lost)}" if lost else ""))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
