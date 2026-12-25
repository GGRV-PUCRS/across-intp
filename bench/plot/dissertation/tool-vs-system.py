#!/usr/bin/env python3
"""Compute tool-vs-system.tsv and print it.

    python3 tool-vs-system.py PUBLISHED

PUBLISHED is the directory where across-intp-sbac-results-v0.1.0.tar.gz
(release v0.1.0) was extracted, with sbac_results-publish/. The means of v2 on
kernel 5.15 are in exploratory/, in this directory. README.md says what the
table holds.
"""
import csv
import os
import sys

import numpy as np

if len(sys.argv) != 2:
    sys.exit(__doc__)
TABLE = os.path.join(sys.argv[1], "sbac_results-publish", "aggregate-means.tsv")
HERE = os.path.dirname(os.path.abspath(__file__))
METRICS = ["nets", "netp", "cpu", "llcmr", "mbw", "blk", "llcocc"]


def rows(path):
    with open(path) as f:
        yield from csv.DictReader(f, delimiter="\t")


def profile(table):
    """{workload: mean of each metric over its runs}, alone on bare metal."""
    runs = {}
    for r in table:
        runs.setdefault(r["workload"], []).append([float(r[m]) for m in METRICS])
    return {w: np.mean(runs[w], axis=0) for w in sorted(runs)}


def first_study(variant):
    return profile(r for r in rows(TABLE) if (r["env"], r["variant"], r["stage"]) == ("bare", variant, "solo"))


def compare(name, a, b):
    assert list(a) == list(b) and len(a) == 17
    a, b = np.array(list(a.values())), np.array(list(b.values()))
    each = [np.corrcoef(x, y)[0, 1] for x, y in zip(a.T, b.T)]
    print(name, *(f"{r:.2f}" for r in each), f"{np.corrcoef(a.ravel(), b.ravel())[0, 1]:.3f}", sep="\t")


legacy, newer = first_study("v0.2"), first_study("v2")
older = profile(rows(os.path.join(HERE, "exploratory", "v2-kernel-5.15.tsv")))
# v2 divided netp by the speed of a 10 Gbit/s interface on kernel 5.15, and of a
# 1 Gbit/s interface on kernel 6.8.
netp = METRICS.index("netp")
for means in older.values():
    means[netp] = min(10 * means[netp], 100)

print("comparison", *METRICS, "all", sep="\t")
compare("two versions, one system (SystemTap-legacy and C-PID, kernel 5.15)", legacy, older)
compare("one version, two systems (C-PID, kernels 5.15 and 6.8)", older, newer)
