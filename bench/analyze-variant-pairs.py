#!/usr/bin/env python3
"""analyze-variant-pairs.py -- the same load under v2.1 and under v3.3, over the
host deployments of a campaign.

Usage:
  bench/analyze-variant-pairs.py <campaign_dir> [--stage solo] [--counted LOAD[,LOAD]]

The two variants measure the same loads in separate runs, so a difference
between them is not one of the load. Runs in provenance/excluded-runs.tsv are
left out unless INTP_ALL_RUNS=1. Prints:

  - throughput: the operations per second of the load itself (stress-ng bogo
    operations, real time, from workload.log) under each variant, with the
    range over the runs. Only the bare-metal logs carry it (DECISIONS.md D36);
  - cache events: what each variant reads of the LLC read references and
    misses of the load. v2.1 counts every event, and v3.3 takes one sample per
    1,000 events, of which the kernel drops those over its limit (DECISIONS.md
    D35). Misses come from membw_est (64 bytes each), and references from the
    mean misses and the mean llcmr of a run;
  - with --counted, Spearman's rho of llcmr and of membw_est against the
    host's own counters over all host cells, as archived and with the v2.1
    readings in place of the v3.3 ones for the loads named.

These are the variant comparisons of the JSA article (Section 6.4.1) and of
its supplement (Section S2, item xvi).
"""

import argparse
import glob
import os
import re
import statistics
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import intp_metrics as M  # noqa: E402

HOST_ENVS = ("bare", "container", "container-podman", "container-lxc", "container-k8s")
VARIANTS = ("v2.1", "v3.3")
LINE = 64          # bytes of a cache line
# stress-ng: metrc: [pid] stressor  ops  real  usr  sys  ops/s (real)  ops/s (cpu)
METRIC_LINE = re.compile(r"\]\s+[a-z][\w-]*\s+\d+\s+[\d.]+\s+[\d.]+\s+[\d.]+\s+([\d.]+)\s+[\d.]+")


def ops_per_second(rundir):
    """Sum over the stressors of the load, or None without a metrics line."""
    try:
        with open(os.path.join(rundir, "workload.log"), errors="replace") as fh:
            xs = [float(x) for x in METRIC_LINE.findall(fh.read())]
    except OSError:
        return None
    return sum(xs) if xs else None


def cache_events(rundir):
    """Misses per second of every sample, and the mean references per second."""
    cap = M.parse_capture(os.path.join(rundir, "portable.tsv"))
    misses = [r["membw_est"] * 1e6 / LINE for r in cap if r.get("membw_est") is not None]
    ratio = [r["llcmr"] for r in cap if r.get("llcmr") is not None]
    if not misses or not ratio:
        return None
    mr = statistics.fmean(ratio) / 100
    return misses, statistics.fmean(misses) / mr if mr else None


def rank(xs):
    order, out, i = sorted(range(len(xs)), key=lambda k: xs[k]), [0.0] * len(xs), 0
    while i < len(order):
        j = i
        while j + 1 < len(order) and xs[order[j + 1]] == xs[order[i]]:
            j += 1
        for k in order[i:j + 1]:
            out[k] = (i + j) / 2 + 1
        i = j + 1
    return out


def spearman(xs, ys):
    return statistics.correlation(rank(xs), rank(ys))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("campaign_dir")
    ap.add_argument("--stage", default="solo")
    ap.add_argument("--counted", default="", metavar="LOAD[,LOAD]",
                    help="loads whose v3.3 cache readings are replaced by those of v2.1 in the correlations")
    args = ap.parse_args()
    base = args.campaign_dir.rstrip("/")

    runs = {}
    for env in HOST_ENVS:
        for load in M.discover_workloads(base, HOST_ENVS, VARIANTS, args.stage):
            for var in VARIANTS:
                dirs = sorted(glob.glob(f"{base}/{env}/{var}/{args.stage}/{load}/rep*"))
                dirs = [d for d in dirs if not M.excluded_rule(d) and os.path.exists(f"{d}/portable.tsv")]
                if dirs:
                    runs[load, env, var] = dirs
    if not runs:
        sys.exit(f"no runs under {base}/<host env>/<variant>/{args.stage}/<load>/rep*")
    pairs = sorted({k[:2] for k in runs if all((*k[:2], v) in runs for v in VARIANTS)},
                   key=lambda k: (k[0], HOST_ENVS.index(k[1])))
    med = statistics.median

    print(f"# {base}, {args.stage}\n\n## Operations per second of the load, median [range] over the runs\n")
    print("| load | environment | v2.1 | v3.3 | v3.3 / v2.1 | Cliff's delta |\n| --- | --- | ---: | ---: | ---: | ---: |")
    for k in pairs:
        c, e = ([x for x in map(ops_per_second, runs[(*k, v)]) if x] for v in VARIANTS)
        if c and e:
            cell = lambda xs: f"{med(xs):.0f} [{min(xs):.0f}, {max(xs):.0f}], n={len(xs)}"
            print(f"| {k[0]} | {k[1]} | {cell(c)} | {cell(e)} | {med(e) / med(c):.3f} | {M.cliffs_delta(e, c):+.2f} |")

    print("\n## Cache events, v3.3 / v2.1\n")
    print("| load | environment | references, M/s | misses, M/s | highest sample, M/s | misses not counted | llcmr, % | membw_est, MB/s |")
    print("| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |")
    cells = {}
    for k in pairs:
        out = {}
        for v in VARIANTS:
            ev = [x for x in map(cache_events, runs[(*k, v)]) if x]
            reps = [r for r in map(M.rep_summary, runs[(*k, v)]) if r]
            pool = [m for x in ev for m in x[0]]
            refs = [x[1] for x in ev if x[1]]
            s = {q: med([r[q] for r in reps if r.get(q) is not None])
                 for q in ("llcmr", "membw_est", "gt_llcmr", "gt_llc_miss")}
            out[v] = (med(refs) if refs else 0.0, statistics.fmean(pool), max(pool), s)
            cells[(*k, v)] = s
        c, e = out["v2.1"], out["v3.3"]
        lost = 100 * (1 - e[1] / c[1]) if c[1] else 0.0
        print(f"| {k[0]} | {k[1]} | {e[0] / 1e6:.0f} / {c[0] / 1e6:.0f} | {e[1] / 1e6:.1f} / {c[1] / 1e6:.1f} "
              f"| {e[2] / 1e6:.0f} / {c[2] / 1e6:.0f} | {lost:.0f} % | {e[3]['llcmr']:g} / {c[3]['llcmr']:g} "
              f"| {e[3]['membw_est']:.0f} / {c[3]['membw_est']:.0f} |")

    named = [x for x in args.counted.split(",") if x]
    if named:
        unknown = sorted(set(named) - {k[0] for k in cells})
        if unknown:
            sys.exit(f"--counted: no such load: {', '.join(unknown)}")
        swapped = {k: cells[k[0], k[1], "v2.1"] if k[2] == "v3.3" and k[0] in named else s for k, s in cells.items()}
        print(f"\n## Spearman's rho against the host's counters, {len(cells)} cells\n")
        print("| | llcmr | membw_est |\n| --- | ---: | ---: |")
        for name, src in (("as archived", cells), (f"v2.1 readings for {', '.join(named)}", swapped)):
            keys = sorted(cells)
            print(f"| {name} | " + " | ".join(
                f"{spearman([src[k][q] for k in keys], [cells[k][g] for k in keys]):.3f}"
                for q, g in (("llcmr", "gt_llcmr"), ("membw_est", "gt_llc_miss"))) + " |")


if __name__ == "__main__":
    main()
