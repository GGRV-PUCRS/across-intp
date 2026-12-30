#!/usr/bin/env python3
"""plot-fig-pipeline.py -- the automation of the experiments, drawn from its own code.

The diagram takes every name from the repository: the scripts that start an experiment set are
those that call its driver, the stages are the ones that bench/run-intp-bench.sh lists and runs,
and the files of a run are looked up in that script. Only the words that explain them are here.
If a stage is added, renamed or removed, or a file no longer exists, the script ends with an
error instead of drawing something else than the code does.

usage: plot-fig-pipeline.py --out FILE.pdf [--repo CHECKOUT]
--repo draws the automation of another release, from a checkout of it.
"""
from __future__ import annotations

import argparse
import re
from pathlib import Path

import matplotlib.pyplot as plt
from matplotlib.patches import FancyArrowPatch, FancyBboxPatch

import jsa_style as style

WIDTH, HEIGHT = 6.30, 1.86            # inches, the text width of the supplement
GREY = "#444444"
DRIVER, CAMPAIGN, HARNESS = "run-big-batch.sh", "bench/run-os-campaign.sh", "bench/run-intp-bench.sh"
RUN_FILES = ("profiler.tsv", "groundtruth.tsv", "run.json")
STAGES = {                            # what each stage of the harness does, in two short lines
    "detect": "what the host\nprovides",
    "build": "the profilers",
    "solo": "one workload\nalone",
    "pairwise": "a victim and\nan aggressor",
    "neighbors": "a victim and\nother workloads",
    "overhead": "the cost of\na profiler",
    "timeseries": "one long run",
    "report": "one table\nof all runs",
}


def code(path: Path) -> str:
    """The script without its comment lines."""
    return "\n".join(line for line in path.read_text(encoding="utf-8").split("\n") if not line.lstrip().startswith("#"))


def read_automation(repo: Path) -> dict[str, list[str]]:
    """The names in the diagram, or SystemExit when the code and this script do not agree."""
    for name in (DRIVER, CAMPAIGN, HARNESS):
        if not (repo / name).is_file():
            raise SystemExit(f"{name} does not exist in {repo}")
    calls = re.compile("|".join(re.escape(Path(name).name) for name in (DRIVER, CAMPAIGN)))
    start = sorted((p.name for p in repo.glob("*.sh") if p.name != DRIVER and calls.search(code(p))), key=lambda n: (n[:2] != "ub", n))
    harness = (repo / HARNESS).read_text(encoding="utf-8")
    listed = re.search(r"^Stages \(--stage CSV.*\n\s+([a-z, ]+)$", harness, re.M)
    stages = [s.strip() for s in listed.group(1).split(",")] if listed else []
    ran = set(re.findall(r"^\s*(?:if )?stage_enabled (\w+)", harness, re.M))
    wrong = [s for s in stages if s not in STAGES or s not in ran] + sorted(ran - set(stages))
    if not stages or wrong:
        raise SystemExit(f"{HARNESS}: stages that this script does not know, or that are listed and not run: {wrong or 'none found'}")
    missing = [f for f in (*RUN_FILES, "index.tsv") if f not in harness]
    missing += [pattern for pattern in ("bench/analyze-*.py", "bench/plot/plot-*.py") if not any(repo.glob(pattern))]
    if missing or not start:
        raise SystemExit(f"not found in {repo}: {missing or 'a script that starts an experiment set'}")
    return {"start": start, "stages": stages}


def box(ax, x, y, w, h, *, fc="white", ec=style.BLACK, lw=0.8):
    ax.add_patch(FancyBboxPatch((x, y), w, h, boxstyle="round,pad=0,rounding_size=0.04", facecolor=fc, edgecolor=ec, linewidth=lw))


def arrow(ax, p0, p1, **kw):
    ax.add_patch(FancyArrowPatch(p0, p1, arrowstyle="-|>", mutation_scale=6, linewidth=0.8, color=style.BLACK, shrinkA=0, shrinkB=0, **kw))


def draw(ax, names: dict[str, list[str]]) -> None:
    mono = dict(family="DejaVu Sans Mono", fontsize=style.ANNOT, ha="center", va="center", linespacing=1.25)
    note = dict(fontsize=style.ANNOT, style="italic", color=GREY, ha="center", va="top", linespacing=1.15)
    tint = style.SKY_BLUE + "33"
    columns = [
        ("One command", names["start"], "one for each system"),
        ("Experiment set", [DRIVER], "environment × variant ×\nworkload × repetition"),
        ("Stages", [Path(HARNESS).name], None),
        ("Each run", list(RUN_FILES), "indexed in index.tsv"),
        ("Analysis", ["analyze-*.py", "plot-*.py"], "tables and figures"),
    ]
    left, gap, top, h = 0.02, 0.17, 1.68, 0.46
    w = (WIDTH - 2 * left - gap * (len(columns) - 1)) / len(columns)
    for i, (title, lines, words) in enumerate(columns):
        x = left + i * (w + gap)
        box(ax, x, top - h, w, h, fc=tint if title == "Stages" else "white", ec=style.SKY_BLUE if title == "Stages" else style.BLACK)
        ax.text(x + w / 2, top + 0.04, title, ha="center", va="bottom", fontsize=style.BODY, fontweight="bold")
        ax.text(x + w / 2, top - h / 2, "\n".join(lines), **mono)
        if words:
            ax.text(x + w / 2, top - h - 0.05, words, **note)
        if i:
            arrow(ax, (x - gap + 0.015, top - h / 2), (x - 0.015, top - h / 2))
        if title == "Stages":
            middle = x + w / 2
    # the stages, in the order in which the harness runs them
    band, y = 0.64, 0.02
    box(ax, left, y, WIDTH - 2 * left, band, fc=tint, ec=style.SKY_BLUE)
    arrow(ax, (middle, top - h - 0.015), (middle, y + band + 0.015))
    stages, inside, step = names["stages"], 0.09, 0.115
    c = (WIDTH - 2 * left - 2 * inside - step * (len(stages) - 1)) / len(stages)
    for i, stage in enumerate(stages):
        x = left + inside + i * (c + step)
        box(ax, x, y + band - 0.29, c, 0.21, lw=0.6)
        ax.text(x + c / 2, y + band - 0.213, stage, **{**mono, "va": "baseline"})
        ax.text(x + c / 2, y + band - 0.345, STAGES[stage], **note)
        if i:
            arrow(ax, (x - step + 0.01, y + band - 0.185), (x - 0.01, y + band - 0.185))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True)
    ap.add_argument("--repo", type=Path, default=Path(__file__).resolve().parents[2])
    args = ap.parse_args()
    names = read_automation(args.repo)
    style.apply()
    fig = plt.figure(figsize=(WIDTH, HEIGHT))
    ax = fig.add_axes((0, 0, 1, 1))
    ax.set(xlim=(0, WIDTH), ylim=(0, HEIGHT))
    ax.axis("off")
    draw(ax, names)
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(out, metadata={"CreationDate": None})
    plt.close(fig)
    print(f"wrote {out}: {len(names['stages'])} stages, started by {', '.join(names['start'])}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
