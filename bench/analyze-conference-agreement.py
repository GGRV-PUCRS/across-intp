#!/usr/bin/env python3
"""analyze-conference-agreement.py -- agreement between the four releases of
the SBAC-PAD paper, as published and with the readings of the defects found
later corrected or left out.

Usage:
  bench/analyze-conference-agreement.py <sbac_results-publish>

Reads aggregate-means.tsv of the SBAC-PAD artifact (release v0.1.0). Each
release is one vector: the mean of every application and metric. Prints
Pearson's r between the vectors, over the stress-ng loads on bare metal:

  - modern: v2 and v3.2; modern (z): the same with each metric standardized
    over the four releases first; across: the mean of the four pairs of one
    SystemTap release (v0.2, v1.1) with one modern release; four: the mean of
    all six pairs;
  - HiBench: v2 and v3.2 over the HiBench cells (load and antagonist).

What changes from row to row (DECISIONS.md D36):

  mbw    v0.2 and v1.1 times 2, v2 times 3 (D25, D26);
  blk    the three disk loads left out, where v3.2 credited requests to the
         wrong task (D25, item 4);
  llcmr  v2 left out where it counted one thread (app11b; D34, item 2) and, in
         HiBench, where it counted one CPU (D27, item 1, corrected by D34);
  cpu    v3.2 left out where it lost CPU time of the target (app06, app10 and
         app12b; D27, item 5).

This is the table of Section S7 of the JSA article's supplement.
"""

import argparse
import csv
import os
import re
import statistics
import sys
from itertools import combinations

METRICS = ("netp", "nets", "blk", "mbw", "llcmr", "llcocc", "cpu")
RELEASES = ("v0.2", "v1.1", "v2", "v3.2")
MBW_FACTOR = {"v0.2": 2, "v1.1": 2, "v2": 3, "v3.2": 1}
DISK = ("app13_query_scan", "app14_query_join", "app15_query_merge")
ROWS = (("published", ()), ("mbw corrected", ("mbw",)), ("blk of the disk loads left out", ("blk",)),
        ("both", ("mbw", "blk")), ("both, llcmr left out", ("mbw", "blk", "llcmr")),
        ("both, llcmr and cpu left out", ("mbw", "blk", "llcmr", "cpu")))


def affected(release, app, metric):
    """The reading that the defect of `metric` reaches, to be left out."""
    if metric == "blk":
        return app in DISK
    if metric == "llcmr":
        return release == "v2" and (app == "app11b_tcp_veth" or "/" in app)
    if metric == "cpu":
        return release == "v3.2" and app in ("app06_ordering", "app10_search", "app12b_udp_veth")
    return False


def number(x):
    try:
        v = float(x)
    except ValueError:
        return None
    return None if v != v else v


def mean(xs):
    xs = [x for x in xs if x is not None]
    return statistics.fmean(xs) if xs else None


def cells_of(rows, stage):
    """{(release, cell): [mean per metric]} over the runs of the stages that match."""
    runs = {}
    for r in rows:
        if r["env"] == "bare" and r["variant"] in RELEASES and re.fullmatch(stage, r["stage"]):
            cell = r["workload"] if r["stage"] == "solo" else f"{r['stage']}/{r['workload']}"
            runs.setdefault((r["variant"], cell), []).append([number(r[m]) for m in METRICS])
    return {k: [mean(x[i] for x in xs) for i in range(len(METRICS))] for k, xs in runs.items()}


def vectors(cells, fixes, standardize=False):
    """{release: vector}, with None where a reading is missing or left out."""
    apps = sorted(set.intersection(*({a for r, a in cells if r == rel} for rel in {r for r, _ in cells})))
    out = {}
    for rel in {r for r, _ in cells}:
        for app in apps:
            for m, x in zip(METRICS, cells[rel, app]):
                if x is not None and m == "mbw" and m in fixes:
                    x *= MBW_FACTOR[rel]
                if m != "mbw" and m in fixes and affected(rel, app, m):
                    x = None
                out.setdefault(rel, []).append(x)
    if standardize:
        for i in range(len(METRICS)):
            xs = [v[j] for v in out.values() for j in range(i, len(v), len(METRICS)) if v[j] is not None]
            mu, sd = statistics.fmean(xs), statistics.pstdev(xs)
            for v in out.values():
                for j in range(i, len(v), len(METRICS)):
                    if v[j] is not None:
                        v[j] = (v[j] - mu) / sd if sd else 0.0
    return out


def pearson(a, b):
    pairs = [(x, y) for x, y in zip(a, b) if x is not None and y is not None]
    a, b = [x for x, _ in pairs], [y for _, y in pairs]
    if len(set(a)) < 2 or len(set(b)) < 2:
        return float("nan")
    return statistics.correlation(a, b)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("artifact", help="the extracted sbac_results-publish directory")
    args = ap.parse_args()
    base = args.artifact.rstrip("/")
    with open(os.path.join(base, "aggregate-means.tsv")) as fh:
        rows = list(csv.DictReader(fh, delimiter="\t"))
    cells, hb = cells_of(rows, "solo"), cells_of(rows, "hibench-.*")
    if {r for r, _ in cells} != set(RELEASES):
        sys.exit(f"{base}/aggregate-means.tsv: no solo rows of the four releases")
    print(f"# {base}\n\n{len({a for _, a in cells})} applications, {len({a for _, a in hb})} HiBench cells\n")
    print("| | modern | modern (z) | across | four | HiBench |\n| --- | ---: | ---: | ---: | ---: | ---: |")
    for name, fixes in ROWS:
        v, z = vectors(cells, fixes), vectors(cells, fixes, standardize=True)
        r = {p: pearson(v[p[0]], v[p[1]]) for p in combinations(RELEASES, 2)}
        across = statistics.fmean(x for p, x in r.items() if p[0] in RELEASES[:2] and p[1] in RELEASES[2:])
        h = vectors(hb, fixes) if hb else None
        print(f"| {name} | {r['v2', 'v3.2']:.3f} | {pearson(z['v2'], z['v3.2']):.3f} | {across:.3f} "
              f"| {statistics.fmean(r.values()):.3f} | {pearson(h['v2'], h['v3.2']) if h else float('nan'):.3f} |")
    print("\nEach metric alone, v2 and v3.2, as published and without the readings left out:\n")
    print("| | " + " | ".join(METRICS) + " |\n| --- |" + " ---: |" * len(METRICS))
    for name, fixes in (ROWS[0], ROWS[-1]):
        v = vectors(cells, fixes)
        rs = []
        for i in range(len(METRICS)):
            a, b = v["v2"][i::len(METRICS)], v["v3.2"][i::len(METRICS)]
            rs.append(f"{pearson(a, b):.3f}")
        print(f"| {name} | " + " | ".join(rs) + " |")


if __name__ == "__main__":
    main()
