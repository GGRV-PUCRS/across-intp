#!/usr/bin/env python3
"""Put the names of the dissertation into a copy of the plotting scripts.

    python3 labels.py TREE

TREE is a copy of this repository, for example the output of `git archive`. The
script edits files under TREE/bench/plot and nothing else. Only printed text
and the layout of one legend change: the data, the axes and the colors stay as
they are. Each text to replace must be in its file exactly once; otherwise
nothing is written.

README.md, in this directory, gives the commands that draw the figures.
"""
import sys
from pathlib import Path

LEGACY, CPID, EPID = "SystemTap-legacy", "C-PID", "eBPF-PID"


def names(sep):
    """The variants of the first study, as `plot-*.py` lists them."""
    return [
        ('"v0.2": "intp-baseline"', f'"v0.2": "{LEGACY}{sep}(v0.2)"'),
        ('"v2":   "C-ABI"', f'"v2":   "{CPID}{sep}(v2)"'),
        ('"v3.2": "eBPF-CORE"', f'"v3.2": "{EPID}{sep}(v3.2)"'),
    ]


CHANGES = {
    # First study
    "plot-intp-bench.py": names(" ") + [
        # The longer names need two lines above the narrow panels of the
        # pairwise figure, and two rows in the legend of the overhead figure.
        ('ax.set_title(f"{_variant_label(variant)}" if CAMERA_READY\n'
         '                         else f"variant={_variant_label(variant)}",',
         'ax.set_title(_variant_label(variant).replace(" (", "\\n(") if CAMERA_READY\n'
         '                         else f"variant={_variant_label(variant)}",'),
        ('loc="outside upper center",\n'
         '                       ncol=max(1, len(all_variants)),',
         'loc="outside upper center",\n'
         '                       ncol=2,'),
    ],
    "plot_pca_dendro.py": names(" "),
    "plot-hibench.py": names("\\n"),
    # Second study
    "jsa_style.py": [
        ('VARIANT_LABEL = {"v2.1": "C", "v3.3": "eBPF"}',
         'VARIANT_LABEL = {"v2.1": "C-cgroup (v2.1)", "v3.3": "eBPF-cgroup (v3.3)"}'),
    ],
    # The columns are too narrow: no version number in the figure of the victims, and C and eBPF alone in that of the intervals.
    "plot-validity-figures.py": [
        ('ax.set_title(style.VARIANT_LABEL[var], fontsize=style.BODY, color=MUTED, pad=1)',
         'ax.set_title(style.VARIANT_LABEL[var].split(" (")[0], fontsize=style.BODY, color=MUTED, pad=1)'),
        ('ax.set_xticklabels([style.VARIANT_LABEL[v] for v in VARIANTS] * 3, color=MUTED)',
         'ax.set_xticklabels([style.VARIANT_LABEL[v].split("-")[0] for v in VARIANTS] * 3, color=MUTED)'),
    ],
    # Scheduling analysis (Chapter 9)
    "plot-iada-sim.py": [
        ('"Canonical 7-metric\\n(RDT — IADA baseline)"', '"original 7 metrics"'),
        ('"Proxy-swap\\n(portable mem proxy)"', '"original 7, mbw replaced\\nby membw_est"'),
        ('"Full 15-metric\\n(+ regime class)"', '"all 15 metrics\\n(+ oversubscription class)"'),
        ('    fig.suptitle("Closed-loop scheduling outcome per classifier tier, inside a KVM guest\\n"\n'
         '                 "each configuration scored by its own classifier",\n'
         '                 fontsize=12, fontweight="bold")\n', ''),
    ],
    "plot-fig-truthscore-jsa.py": [
        ('{"T1": "canonical-7", "A": "proxy-swap", "B": "full-fingerprint"}',
         '{"T1": "original 7", "A": "mbw replaced by membw_est", "B": "all 15"}'),
        ('"five-class yardstick (Y5)"', '"five known classes"'),
        ('"six-class yardstick (Y6)"', '"six known classes"'),
        ('"known-class yardstick score\\n', '"score against known classes\\n'),
    ],
}


# In every place of these scripts: the profiler gives readings, and the dissertation keeps "interference" for the
# degradation of an application.
WORDS = {
    "plot-intp-bench.py": [('"interference (%)"', '"reading (%)"'), ('"mean interference (%)"', '"mean reading (%)"'),
                           ('"Δ interference (pairwise − solo, %)"', '"index (mean in pairs − mean alone, points)"')],
    "plot-hibench.py": [('"interference (%)"', '"reading (%)"'), ('"mean interference (%)"', '"mean reading (%)"')],
}


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    plot = Path(sys.argv[1]) / "bench" / "plot"
    done, wrong = {}, []
    for name, pairs in CHANGES.items():
        text = (plot / name).read_text(encoding="utf-8")
        for old, new in pairs:
            if text.count(old) != 1:
                wrong.append(f"{name}: found {text.count(old)} times: {old[:60]!r}")
            text = text.replace(old, new)
        for old, new in WORDS.get(name, []):
            if old not in text:
                wrong.append(f"{name}: not found: {old!r}")
            text = text.replace(old, new)
        done[name] = text
    if wrong:
        sys.exit("nothing written:\n  " + "\n  ".join(wrong))
    for name, text in done.items():
        (plot / name).write_text(text, encoding="utf-8")
        print(f"{name}: {len(CHANGES[name])} changes")


if __name__ == "__main__":
    main()
