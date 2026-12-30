#!/usr/bin/env python3
"""analyze-validity.py -- what the archive says about the claims of the JSA article
that a reader may doubt (DECISIONS.md D62). It measures nothing again.

  sets         the runs of each experiment set, when they were made and in what order.
  equivalence  do containers read what bare metal reads? The reading of every original
               metric, load, container and variant against bare metal. Where bare metal
               reads 5 points or more: the 90 % interval of the ratio of the medians has to
               lie within 0.8 to 1.25 (two one-sided tests at 5 %). Below: the difference
               in points. Then `cpu` in the VM, also divided by the CPU counts of host and guest.
  rank         do the metrics order the loads as their reference does? Spearman's rho with
               the load as the unit, since the same seven loads come back in every
               environment, and an interval that draws the loads again.
  bandwidth    `membw_est` against `mbw`, from the same runs, and against the LLC misses that
               the host counted; the same in the VM; and `mbw` of v2.1 against that of v3.3.
  overview     one load alone on bare metal, in Docker and in the VM, and in the VM next to
               the aggressor: the medians that open the results of the article.
  guest        what each metric of each victim does in the VM next to the aggressor, also in
               an earlier set of the same victims.
  kills        workers of the memory victim that the kernel of the guest killed, and what
               `psi_mem` and `membw_est` read in these runs.
  order        when the runs were made, and how far a victim alone is from its pair.
  drift        the loads that v2.1 ran twice, a day and a half apart.
  tests        how many tests the article makes, and how many are significant.
  reference    did the counters of the host reference have to take turns?
  attribution  does `cpu` of a cgroup count a second active cgroup? Next to the aggressor the
               busy share of the host rises by what the aggressor uses; a reading of the
               whole system would rise as much (DECISIONS.md D69).

Usage:
  bench/analyze-validity.py <data_root> [--only equivalence,rank,...] [--tsv DIR]

<data_root> is the extracted archive, with final/ and superseded/.
"""
import argparse
import collections
import csv
import datetime as dt
import glob
import importlib.util
import itertools
import json
import math
import os
import re
import statistics
import sys

import numpy as np
from scipy.stats import rankdata, spearmanr

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import intp_metrics as M  # noqa: E402

_spec = importlib.util.spec_from_file_location("cross_deployment", os.path.join(HERE, "analyze-cross-deployment.py"))
X = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(X)

NAME = {"bare": "bare metal", "container": "Docker", "container-podman": "Podman",
        "container-lxc": "Incus", "container-k8s": "k3s", "vm-guest": "VM"}
CONTAINERS = ["container", "container-podman", "container-lxc", "container-k8s"]
HOST = ["bare", *CONTAINERS]
VARIANTS = {"v2.1": "C", "v3.3": "eBPF"}
VICTIMS = ["app01_ml_llc", "app07_ordering", "app10_search", "app11_sort_net", "app13_query_scan"]
MEMORY = "app07_ordering"         # the only victim that is not in the cross-environment set
ONE = "app01_ml_llc"              # the load that opens the results
SITUATIONS = {"bare metal": ("bare", "solo"), "Docker": ("container", "solo"), "VM": ("vm-guest", "solo"), "VM, next to the aggressor": ("vm-guest", "pair")}
LOW, HIGH = M.RATIO_LO, M.RATIO_HI
FLOOR = 5.0                       # points; below it a ratio of whole numbers says little
CPUS, GUEST_CPUS = 48, 16         # hardware threads of the host, virtual CPUs of a guest
LINE = 64                         # bytes of a cache line
MANY_GBS = 1.4                    # LLC misses of the host above which Section S6 compares the estimate in the VM with them
CEILING_GBS = 281.6               # eight DDR5-4400 channels
# v2.1 divided by twelve channels instead of eight (item iii-b of Section S2).
MBW_GBS = {"v2.1": 1.5 * CEILING_GBS / 100, "v3.3": CEILING_GBS / 100}
OUT = {}


def table(title, *header):
    print(f"\n## {title}\n\n| {' | '.join(header)} |\n|{' --- |' * len(header)}")


def row(*cells):
    print("| " + " | ".join("--" if c is None else str(c) for c in cells) + " |")


def cells(base, stage="solo", envs=None):
    """(environment, variant, load) -> the summaries of its runs."""
    out = collections.defaultdict(list)
    for d in sorted(glob.glob(f"{base}/*/v*/{stage}/*/rep*")):
        env, var, _stage, load = d.split("/")[-5:-1]
        if (envs is None or env in envs) and var in VARIANTS:
            s = M.rep_summary(d)
            if s:
                s["dir"] = d
                out[(env, var, load)].append(s)
    return out


def vals(runs, metric):
    return [s[metric] for s in runs if s.get(metric) is not None]


def med(runs, metric):
    v = vals(runs, metric)
    return float(np.median(v)) if v else None


def ratio(a, b):
    return a / b if a is not None and b else None


def show(x, spec=".2f"):
    return None if x is None else format(x, spec)


def ratio_interval(a, b, n=10000, seed=1):
    """90 % percentile interval of median(a) / median(b), drawing the runs of each side again."""
    rng = np.random.default_rng(seed)
    a, b = np.asarray(a, float), np.asarray(b, float)
    x = np.median(rng.choice(a, (n, len(a))), axis=1)
    y = np.median(rng.choice(b, (n, len(b))), axis=1)
    ok = (x > 0) & (y > 0)
    if not ok.any():
        return None
    # Most readings are whole numbers, so the interval takes ratios that occur.
    lo, hi = np.percentile(x[ok] / y[ok], [5, 95], method="inverted_cdf")
    return float(lo), float(hi)


def verdict(there, bare):
    """How a reading in a container stands to that of bare metal."""
    if not there or not bare:
        return "not measured", None, None
    m, b = float(np.median(there)), float(np.median(bare))
    if b < FLOOR:
        return "below 5 points", m - b, None
    ci = ratio_interval(there, bare)
    if ci and ci[0] >= LOW and ci[1] <= HIGH:
        return "equivalent", m / b, ci
    if not ci or ci[1] < LOW or ci[0] > HIGH:
        return "different", m / b, ci
    return "inconclusive", m / b, ci


def equivalence(root):
    c = cells(f"{root}/final/01-tier-a-cross-deployment", envs=[*HOST, "vm-guest"])
    loads = sorted({k[2] for k in c})
    kinds = ["equivalent", "inconclusive", "different", "below 5 points", "not measured"]
    n, diffs, listed = collections.Counter(), [], []
    high, limit = collections.defaultdict(set), collections.Counter()
    OUT["equivalence"] = [("variant", "load", "environment", "metric", "bare_metal", "there", "verdict", "ratio_or_points", "low", "high", "host_miss_ratio")]
    for var in VARIANTS:
        for load in loads:
            for env in CONTAINERS:
                host = ratio(*(med(c[(e, var, load)], "gt_llcmr") for e in (env, "bare")))
                for m in M.METRICS_CANON:
                    there, bare = vals(c[(env, var, load)], m), vals(c[("bare", var, load)], m)
                    k, x, ci = verdict(there, bare)
                    n[(m, k)] += 1
                    if k == "below 5 points":
                        diffs.append(abs(x))
                    if k in kinds[:3]:
                        high[m].add(load)
                    if k == "equivalent" and min(np.median(there), np.median(bare)) >= 99:
                        limit[m] += 1
                    if k in ("different", "inconclusive"):
                        listed.append((VARIANTS[var], load, NAME[env], m, k, f"{x:.2f}", "--" if not ci else f"{ci[0]:.2f} to {ci[1]:.2f}",
                                       f"{np.median(bare):.3g}", f"{np.median(there):.3g}", show(host)))
                    OUT["equivalence"].append((var, load, env, m, med(c[("bare", var, load)], m), med(c[(env, var, load)], m), k, x, *(ci or (None, None)), host))
    table("Original metrics in the containers against bare metal (Section 6.1.1, Section S6)", "metric", *kinds, "all", "loads that reach 5 points (Table S2)")
    for m in M.METRICS_CANON:
        row(f"`{m}`", *(n[(m, k)] for k in kinds), sum(n[(m, k)] for k in kinds), len(high[m]))
    tot = [sum(n[(m, k)] for m in M.METRICS_CANON) for k in kinds]
    row("all", *tot, sum(tot), None)
    print(f"\n{sum(tot[:4])} readings; {sum(tot[:3])} of them read 5 points or more on bare metal. Below 5 points, "
          f"{sum(d <= 1 for d in diffs)} of {len(diffs)} differ by at most 1 point, and none by more than {max(diffs):g}.")
    print(f"Of the equivalent ones, {sum(limit.values())} read 99 or more on both sides, the limit of their scale: "
          + (", ".join(f"`{m}` {limit[m]}" for m in M.METRICS_CANON if limit[m]) or "none") + ".")
    table("The readings that are not equivalent", "variant", "load", "environment", "metric", "verdict", "ratio", "90 % interval",
          "bare metal", "there", "miss ratio that the host counted, there / bare metal (Section 6.1.1, Section S6)")
    for x in listed:
        row(*x)
    fell = [float(x[-1]) for x in listed if x[4] == "different" and x[-1] is not None]
    if fell:
        print(f"\nIn the {len(fell)} readings that differ, the miss ratio that the host counted is {min(fell):.2f} to {max(fell):.2f} of that on bare metal.")
    cpu_in_the_vm(c, loads)


def cpu_in_the_vm(c, loads):
    """Both variants divide `cpu` by the CPUs of the system that they run on, which is the guest in a VM."""
    table("`cpu` in the VM against bare metal (Section 6.1.2, Table 7)", "load", "variant", "bare metal", "VM", "VM / bare metal",
          f"divided by {CPUS} / {GUEST_CPUS} CPUs")
    active, scaled = [], []
    for var in VARIANTS:
        for load in loads:
            b, v = (med(c[(e, var, load)], "cpu") for e in ("bare", "vm-guest"))
            r = ratio(v, b)
            if r is None:
                continue
            scaled.append(r * GUEST_CPUS / CPUS)
            if b >= FLOOR:
                active.append(r)
            row(load, VARIANTS[var], f"{b:g}", f"{v:g}", f"{r:.2f}", f"{scaled[-1]:.2f}")
    if active:
        print(f"\nWhere bare metal reads 5 points or more, the VM reads {min(active):.2f} to {max(active):.2f} times as much. "
              f"Divided by {CPUS} / {GUEST_CPUS}, {sum(LOW <= x <= HIGH for x in scaled)} of {len(scaled)} lie within {LOW} to {HIGH}.")


def exact_p(x, y):
    """Two-sided p of Spearman's rho from all orders of the loads: with seven of them
    the usual approximation gives a p that is too small."""
    x, y = rankdata(x), rankdata(y)
    x, y = x - x.mean(), y - y.mean()
    r = abs(x @ y)
    orders = y[np.array(list(itertools.permutations(range(len(y)))))]
    return float(np.mean(np.abs(orders @ x) >= r - 1e-9))


def drawn_again(one):
    """95 % interval of rho over the loads when the loads are drawn again. A few loads can be drawn
    in so few ways that all of them are counted, each as often as it would come up."""
    k, rhos = len(one), []
    for pick in itertools.combinations_with_replacement(range(k), k):
        q = [one[i] for i in pick]
        if len({x for x, _ in q}) > 1 and len({y for _, y in q}) > 1:
            ways = math.factorial(k) / math.prod(math.factorial(pick.count(i)) for i in set(pick))
            rhos.append((float(spearmanr([x for x, _ in q], [y for _, y in q])[0]), ways))
    rhos.sort()
    total, seen, out = sum(w for _, w in rhos), 0.0, []
    for r, w in rhos:
        while len(out) < 2 and seen + w >= (0.025, 0.975)[len(out)] * total:
            out.append(r)
        seen += w
    return out


def by_load(c, var, envs, a, b):
    """Spearman's rho of metric a against b: over all cells, and over the loads, each with the
    median of its environments, with the exact p and the 95 % interval of the second."""
    pts = [(load, med(c[(e, var, load)], a), med(c[(e, var, load)], b))
           for e in envs for load in sorted({k[2] for k in c}) if c.get((e, var, load))]
    pts = [p for p in pts if p[1] is not None and p[2] is not None]
    loads = sorted({p[0] for p in pts})
    rho = spearmanr([p[1] for p in pts], [p[2] for p in pts])[0]
    one = [(float(np.median([p[1] for p in pts if p[0] == w])), float(np.median([p[2] for p in pts if p[0] == w]))) for w in loads]
    r = spearmanr([x for x, _ in one], [y for _, y in one])[0]
    p = exact_p([x for x, _ in one], [y for _, y in one])
    lo, hi = drawn_again(one)
    return dict(n=len(pts), rho=rho, loads=len(loads), rho_loads=r, p=p, low=lo, high=hi)


SETS = {"cross-environment": "final/01-tier-a-cross-deployment",      # 1008 runs, 7 loads
        "864 earlier runs": "superseded/intp-bench-20260605_130235",  # 6 environments, 6 loads, 12 repetitions
        "250 earlier runs": "dev-runs/container-solo-5cls-r2",        # bare metal and containers, 5 loads, 5 repetitions
        "real applications": "final/0[45]-tier-*"}                    # bare metal, Docker and the VM, 5 applications
EARLIER_GUEST = "superseded/vmg-w5-96g"                               # the five victims in the VM, 6 repetitions
PAIRS = [("llcmr", "gt_llcmr", "miss ratio of the host"), ("membw_est", "gt_llc_miss", "misses of the host"),
         ("membw_est", "mbw", "`mbw`, from RDT")]
# `mbw` is lost in the VM. v2.1 read it for the whole host in the earlier runs, and read 0 in four of the applications (C38, F2).
MBW_IN = {"cross-environment": ["v2.1", "v3.3"], "real applications": ["v3.3"]}
SAMPLED = ["app11_sort_net", "app13_query_scan", "app17_mem_pressure"]      # v3.3 lost a part of their cache events


def counted(c, a, b):
    """The cells of v3.3, but in the loads of SAMPLED with metric a as v2.1 read it, because v2.1 counts
    every event. The reference b stays that of the runs of v3.3."""
    return {(e, v, w): [{a: med(c[(e, "v2.1", w)], a), b: med(r, b)}] if w in SAMPLED else r
            for (e, v, w), r in list(c.items()) if v == "v3.3"}


def rank(root):
    table("Order of the loads (Sections 5.4, 6.1.1, 6.1.2, 6.2.3, Table S3)", "metric against", "set", "environments", "variant", "cells", "rho",
          "loads", "rho over the loads", "exact p", "95 % interval, loads drawn again")
    OUT["rank"] = [("metric", "reference", "set", "environments", "variant", "cells", "rho", "loads", "rho_loads", "p", "low", "high")]
    data = {name: cells(f"{root}/{path}") for name, path in SETS.items()}
    for a, b, what in PAIRS:
        for name, c in data.items():
            for envs, where in ((HOST, "host"), (["vm-guest"], "VM")):
                for var in VARIANTS:
                    if not any(k[0] in envs for k in c) or (b == "mbw" and (envs != HOST or var not in MBW_IN.get(name, []))):
                        continue
                    if a == "membw_est" and not any(s.get(a) is not None for v in c.values() for s in v):
                        continue
                    r = by_load(c, var, envs, a, b)
                    row(f"`{a}`, {what}", name, where, VARIANTS[var], r["n"], f"{r['rho']:.2f}", r["loads"], f"{r['rho_loads']:.2f}", f"{r['p']:.3f}", f"{r['low']:.2f} to {r['high']:.2f}")
                    OUT["rank"].append((a, b, name, where, var, r["n"], r["rho"], r["loads"], r["rho_loads"], r["p"], r["low"], r["high"]))
    table("The cross-environment set, host, eBPF, with the cache events that v2.1 counted for app11, app13 and app17 (Section S2, item xvi)",
          "rho over the loads", "as archived", "with those of v2.1")
    c = data["cross-environment"]
    for a, b, what in PAIRS[:2]:
        row(f"`{a}`, {what}", *(f"{by_load(x, 'v3.3', HOST, a, b)['rho_loads']:.2f}" for x in (c, counted(c, a, b))))


def perf_interval(rundir):
    """Seconds between two readings of the host's counters: 1.003 to 1.006, and not 1."""
    try:
        with open(f"{rundir}/perf-stat.txt") as fh:
            at = sorted({float(x.split(";")[0]) for x in fh if x[:1].isdigit()})
    except OSError:
        return None
    return float(np.median(np.diff([0, *at]))) if at else None      # the last one is shorter


def host_misses(runs):
    """GB/s of the LLC misses that the host counted during these runs."""
    x = [s["gt_llc_miss"] * LINE / 1e9 / t for s in runs if s.get("gt_llc_miss") is not None and (t := perf_interval(s["dir"]))]
    return float(np.median(x)) if x else None


def bandwidth(root):
    c = cells(f"{root}/final/01-tier-a-cross-deployment", envs=["bare"])
    table("`membw_est` against `mbw` on bare metal, GB/s (Section 6.2.3)", "load", "variant", "`mbw`", "`membw_est`", "estimate / `mbw`",
          "LLC misses of the host (Section S6)", "estimate / misses")
    OUT["bandwidth"] = [("load", "variant", "mbw_gbs", "membw_est_gbs", "ratio", "host_misses_gbs", "share_of_misses")]
    for var in VARIANTS:
        for load in sorted({k[2] for k in c}):
            runs = c[("bare", var, load)]
            b, e, h = med(runs, "mbw") * MBW_GBS[var], med(runs, "membw_est") / 1000, host_misses(runs)
            r, share = ratio(e, b), ratio(e, h)
            row(load, VARIANTS[var], f"{b:.1f}", f"{e:.2f}", None if r is None else f"{100 * r:.0f} %", show(h, ".1f"), None if share is None else f"{100 * share:.1f} %")
            OUT["bandwidth"].append((load, var, b, e, r, h, share))
    bandwidth_in_the_vm(root)
    bandwidth_of_applications(root)
    mbw_of_the_variants(root)


def bandwidth_in_the_vm(root):
    c = cells(f"{root}/final/02-w5-colocation", envs=["bare", "vm-guest"])      # the loads alone, app07 among them
    loads = sorted({k[2] for k in c})
    table("`membw_est` in the VM against bare metal, and against the LLC misses that the host counted (Sections 6.2.3 and 7.2, Section S6)",
          "load", "variant", "bare metal, MB/s", "VM, MB/s", "VM / bare metal", "misses of the host, VM, GB/s", "estimate / misses, VM")
    out = OUT["bandwidth_vm"] = [("load", "variant", "bare_metal_mbs", "vm_mbs", "vm_over_bare_metal", "host_misses_gbs", "share_of_misses")]
    for var in VARIANTS:
        for load in loads:
            b, v = (med(c[(e, var, load)], "membw_est") for e in ("bare", "vm-guest"))
            h = host_misses(c[("vm-guest", var, load)])
            out.append((load, var, b, v, ratio(v, b), h, ratio(v, h and 1000 * h)))
            row(load, VARIANTS[var], show(b, ",g"), show(v, ",g"), show(out[-1][4]), show(h, ".3f"), show(out[-1][6]))
    times = [r[4] for r in out[1:] if r[0] != M.CPU_WL and r[4] is not None]
    # Without the network and disk loads: a part of their work runs in the hypervisor, where the profiler of the guest does not see it.
    many = [r for r in out[1:] if r[0] not in (M.NET_WL, M.DISK_WL) and r[5] is not None and r[5] > MANY_GBS]
    if times and many:
        print(f"\nVM / bare metal, without app10, which hardly misses the cache: {min(times):.2f} to {max(times):.2f}.\n"
              f"Estimate / misses in the VM, for the loads with more than {MANY_GBS} GB/s of misses and no IO ({', '.join(sorted({r[0].split('_')[0] for r in many}))}): "
              f"{min(r[6] for r in many):.2f} to {max(r[6] for r in many):.2f}.")
    table("Order of the loads by `membw_est`, bare metal against the VM: Spearman's rho (Section 6.2.3)", "loads", *VARIANTS.values())
    for name, some in (("of the cross-environment set", [w for w in loads if w != MEMORY]), ("with app07_ordering", loads)):
        x = {(e, var): [med(c[(e, var, w)], "membw_est") for w in some] for e in ("bare", "vm-guest") for var in VARIANTS}
        row(f"{len(some)}, {name}", *(show(spearmanr(x["bare", var], x["vm-guest", var])[0]) for var in VARIANTS))


def bandwidth_of_applications(root):
    c = cells(f"{root}/{SETS['real applications']}", envs=HOST)
    table("`mbw` and `membw_est` of the real applications under the eBPF variant, GB/s (Section 6.2.3)", "load", "environment", "`mbw`", "`membw_est`")
    for env, var, load in sorted(c, key=lambda k: (k[2], k[0])):
        if var in MBW_IN["real applications"]:
            b, e = (med(c[(env, var, load)], m) for m in ("mbw", "membw_est"))
            row(load, NAME[env], f"{b * MBW_GBS[var]:.1f}", f"{e / 1000:.1f}")


def mean_mbw(base):
    """Mean over the runs of the mean `mbw` of a run."""
    x = []
    for d in glob.glob(f"{base}/rep*"):
        s = [r["mbw"] for r in M.parse_capture(f"{d}/portable.tsv") if r.get("mbw") is not None]
        if s and not M.excluded_rule(d):
            x.append(statistics.fmean(s) * M.mbw_scale(d))
    return statistics.fmean(x) if x else None


def mbw_of_the_variants(root):
    """v2.1 divided by twelve channels and v3.3 by the eight that exist, so 8 / 12 = 0.67 is expected. Means of
    means, because `mbw` is a whole percentage and most of these loads read less than 10."""
    table("`mbw` of the C variant over that of the eBPF variant, as archived, by the means of the runs; 0.67 is expected (Sections 4.4 and 6.3.2, Section S2 item iii-b)",
          "load", "stage", "bare metal", "Docker")
    for stage, load in [("solo", "app05_streaming"), *(("pairwise", f"{w}__vs__app05_membw") for w in VICTIMS)]:
        r = [ratio(*(mean_mbw(f"{root}/final/02-w5-colocation/{env}/{var}/{stage}/{load}") for var in VARIANTS)) for env in ("bare", "container")]
        row(load.split("__vs__")[0], stage, *map(show, r))


def pairs(root, path="final/02-w5-colocation"):
    """(variant, environment, victim, metric) -> the row of the colocation test."""
    _, rows = X.w5_report(f"{root}/{path}", list(VARIANTS))
    return {(r[0], r[1], r[2].split("__vs__")[0], r[3]): dict(zip(rows[0], r)) for r in rows[1:]}


def change(r, all_sizes=False):
    """One cell of guest(): the difference of the medians, with a decimal when it is not whole, and Cliff's
    delta. A metric that read the same in every run of both sides was not tested and has a 0."""
    if not r or r["signif"] == "n/a":
        return "0" if r and r["solo_median"] not in ("--", "-", "") else None
    d = float(r["delta"])
    size = f"{d:+,.{0 if d % 1 == 0 else 1}f} ({float(r['cliffs_delta']):+.2f})"
    if r["signif"] != "n.s.":
        return size
    return f"n.s., {size}" if all_sizes and d else "n.s."


def overview(root):
    """One load in four situations. A metric that the VM does not have stays empty, and so does the occupancy of the
    C variant there, which is only an estimate made from the miss ratio."""
    t = pairs(root)
    table("One load in four situations: medians of the runs (opening of Section 6)", "variant", "metric", *SITUATIONS)
    OUT["overview"] = [("variant", "metric", *(f"{env}_{stage}" for env, stage in SITUATIONS.values()))]
    for var in VARIANTS:
        for m in ("mbw", "llcocc", "cpu", "llcmr", "membw_est", "schedlat"):
            x = []
            for env, stage in SITUATIONS.values():
                v = (t.get((var, env, ONE, m)) or {}).get(f"{stage}_median", "--")
                gone = v in ("--", "-", "") or env == "vm-guest" and m in ("mbw", "llcocc")
                x.append(None if gone else float(v) * (MBW_GBS[var] / MBW_GBS["v3.3"] if m == "mbw" else 1))
            row(VARIANTS[var], f"`{m}`", *(v if v is None else f"{v:g}" for v in x))
            OUT["overview"].append((var, m, *x))


def guest(root):
    metrics = ["llcmr", "cpu", "blk", "membw_est", "schedlat", "psi_io", "psi_mem", "psp", "idle_preempt", "schedthr", "steal"]
    # Fewer changes are significant with six repetitions than with twelve, so the earlier set shows the size of the others too.
    for name, path, title in (("guest", "final/02-w5-colocation", "Each victim in the VM: change next to the aggressor (Section 6.3.2)"),
                              ("guest_earlier", EARLIER_GUEST, "The same in an earlier set of these victims, with six repetitions (Section 7.4, Section S7)")):
        t = pairs(root, path)
        if not t:
            continue
        table(title, "victim", "variant", *(f"`{m}`" for m in metrics))
        OUT[name] = [("victim", "variant", "metric", "solo", "pair", "delta", "cliffs_delta", "significant")]
        for w in VICTIMS:
            for var in VARIANTS:
                rows = {m: t.get((var, "vm-guest", w, m)) for m in metrics}
                row(w, VARIANTS[var], *(change(r, name != "guest") for r in rows.values()))
                OUT[name] += [(w, var, m, r["solo_median"], r["pair_median"], float(r["delta"]), r["cliffs_delta"], r["signif"] != "n.s.")
                              for m, r in rows.items() if r and r["signif"] != "n/a"]


KILL = re.compile(rb"Out of memory: Killed process \d+ \(stress-ng")


def zeros(dirs, metric):
    """How many samples of these runs read 0 for the metric, and how many there are."""
    x = [r[metric] for d in dirs for r in M.parse_capture(f"{d}/portable.tsv") if r.get(metric) is not None]
    return sum(v == 0 for v in x), len(x)


def kills(root):
    n, dirs = collections.defaultdict(list), collections.defaultdict(list)
    for f in sorted(glob.glob(f"{root}/final/02-w5-colocation/vm-guest/v*/*/*/rep*/workload.log")):
        var, stage, load = f.split("/")[-5:-2]
        k = (load.split("__vs__")[0], stage, var)
        with open(f, "rb") as fh:
            n[k].append(len(KILL.findall(fh.read())))
        dirs[k].append(os.path.dirname(f))
    table("Workers that the kernel of the guest killed for lack of memory, per run (Section 6.3.2, Section S4)",
          "load", "stage", "variant", "runs", "median", "range", "samples with `psi_mem` = 0 (Section 7.3)")
    OUT["kills"] = [("load", "stage", "variant", "runs", "median", "min", "max")]
    hit = {k: zeros(dirs[k], "psi_mem") for k, v in sorted(n.items()) if any(v)}
    for k, v in sorted(n.items()):
        OUT["kills"].append((*k, len(v), statistics.median(v), min(v), max(v)))
        if k in hit:
            zero, samples = hit[k]
            row(k[0], k[1], VARIANTS[k[2]], len(v), f"{statistics.median(v):g}", f"{min(v)} to {max(v)}", f"{100 * zero / samples:.0f} % of {samples:,}")
    print("\nNo other load of the guest lost a worker:", ", ".join(sorted({k[0] for k, v in n.items() if not any(v)})) + ".")
    if not hit:
        return
    zero, samples = map(sum, zip(*hit.values()))
    print(f"In all runs of the table, `psi_mem` read 0 in {100 * zero / samples:.0f} % of {samples:,} samples.")
    table("`membw_est` of these runs, GB/s (Section S4)", "load", "stage", "variant", "median of the runs", "workers lost: `membw_est`, for each run")
    for k in hit:
        r = sorted((x, M.rep_summary(d)["membw_est"] / 1000) for x, d in zip(n[k], dirs[k]))
        row(k[0], k[1], VARIANTS[k[2]], f"{statistics.median(e for _, e in r):.1f}", ", ".join(f"{x}: {e:.1f}" for x, e in r))


def starts(base):
    out = collections.defaultdict(list)
    for f in glob.glob(f"{base}/*/v*/*/*/rep*/run.json"):
        with open(f) as fh:
            d = json.load(fh)
        out[(d["env"], d["variant"], d["stage"], d["workload"])].append(dt.datetime.fromisoformat(d["start_iso"]))
    return {k: sorted(v) for k, v in out.items()}


CAMPAIGNS = {"cross-environment": SETS["cross-environment"], "colocation": "final/02-w5-colocation", "real applications": "final/04-tier-b-realapps",
             "microservices": "final/05-tier-c-dsb", "sampling interval": "final/03-cadence-sweep", "overhead": "final/06-cadence-overhead-F9"}


def run_starts(base):
    """(start, combination, left out of the analyses or not) of every run of a set, in the order of the
    starts. The overhead set has no run.json, only an index per interval."""
    out = []
    for f in glob.glob(f"{base}/**/run.json", recursive=True):
        d = os.path.dirname(f)
        with open(f) as fh:
            out.append((json.load(fh)["start_iso"], os.path.relpath(os.path.dirname(d), base), bool(M.excluded_rule(d))))
    for f in glob.glob(f"{base}/cadence-*/index.tsv") if not out else []:
        with open(f) as fh:
            out += [(r["start_iso"], f"{f.split('/')[-2]}/{r['variant']}/{r['workload']}", False) for r in csv.DictReader(fh, delimiter="\t")]
    return sorted((dt.datetime.fromisoformat(t), *rest) for t, *rest in out)


def sets(root):
    table("Experiment sets (Table 5, Section 5.3, 'Data availability', Section S2 item x, Section S7)", "set", "runs", "new", "combinations", "repetitions", "first run", "last run",
          "combinations whose repetitions follow each other", "minutes from one repetition to the next", "runs left out")
    OUT["sets"] = [("set", "runs", "new", "combinations", "repetitions", "first", "last", "in_one_piece", "minutes", "left_out")]
    seen = set()
    for name, path in {**CAMPAIGNS, **{k: v for k, v in SETS.items() if "earlier" in k}}.items():
        runs = run_starts(f"{root}/{path}")
        if name not in CAMPAIGNS:                                      # the directory of the 864 also has 160 pairs
            runs = [r for r in runs if "/solo/" in r[1]]
        if not runs:
            continue
        at = collections.defaultdict(list)
        for i, r in enumerate(runs):
            at[r[1]].append(i)
        gap = [(runs[b][0] - runs[a][0]).total_seconds() / 60 for v in at.values() for a, b in zip(v, v[1:])]
        whole = sum(v[-1] - v[0] == len(v) - 1 for v in at.values())
        reps = " or ".join(map(str, sorted({len(v) for v in at.values()})))
        gap = statistics.median(gap) if gap else None
        first, last = runs[0][0], runs[-1][0]
        new, out = len(set(runs) - seen), sum(r[2] for r in runs)
        row(name, len(runs), new, len(at), reps, *(f"{t.day} {t:%B %Y, %H:%M}" for t in (first, last)), f"{whole} of {len(at)}", show(gap, ".1f"), out)
        OUT["sets"].append((name, len(runs), new, len(at), reps, first.isoformat(), last.isoformat(), whole, gap, out))
        if name in CAMPAIGNS:
            seen |= set(runs)
    print(f"\nThe sets of Table 5 hold {len(seen)} distinct runs; the two earlier ones are not in it. "
          "The runs left out are in provenance/excluded-runs.tsv.")


def mid(v):
    return v[0] + (v[-1] - v[0]) / 2


def hours_to_pair(s):
    """(environment, variant, victim) -> hours from the middle of its runs alone to the middle of those of its pair."""
    out = {}
    for (env, var, stage, load), v in sorted(s.items()):
        if stage == "pairwise":
            w = load.split("__vs__")[0]
            out[(env, var, w)] = (mid(v) - mid(s[(env, var, "solo", w)])).total_seconds() / 3600
    return out


def period(v):
    """The first and the last start as Table S4 has them: "12, 19:46 to 23:08", and the day again when it is another."""
    a, b = min(v), max(v)
    return f"{a.day}, {a:%H:%M} to {'' if a.date() == b.date() else f'{b.day}, '}{b:%H:%M}"


def order(root):
    s = starts(f"{root}/final/02-w5-colocation")
    table("When the runs were made (June 2026; Section S7)", "stage", "environment", "variant", "runs", "from", "to")
    for stage in ("solo", "pairwise"):
        for env in ["bare", *CONTAINERS, "vm-guest"]:
            for var in VARIANTS:
                v = [t for k, x in s.items() if k[:3] == (env, var, stage) for t in x]
                if v:
                    row(stage, NAME[env], VARIANTS[var], len(v), f"{min(v):%d %H:%M}", f"{max(v):%d %H:%M}")
    block = [(v[-1] - v[0]).total_seconds() / 60 / max(1, len(v) - 1) for v in s.values()]
    gap = hours_to_pair(s)
    OUT["order"] = [("environment", "variant", "victim", "hours_from_alone_to_pair"), *((*k, round(h, 1)) for k, h in gap.items())]
    print(f"\nThe repetitions of a cell follow each other ({statistics.median(block):.1f} minutes from one start to the next). "
          f"From a victim alone to its pair: median {statistics.median(gap.values()):.0f} h, from {min(gap.values()):.0f} to {max(gap.values()):.0f} h.")
    when = collections.defaultdict(list)
    for (env, var, stage, load), v in s.items():
        when[(env, var, "memory" if (stage, load) == ("solo", MEMORY) else stage)] += v
    table("The same for each group of runs, as day of June 2026 and time (Table S4)", "environment", "variant",
          "the seven loads alone", "the memory victim alone", "next to the aggressor")
    for env in [*HOST, "vm-guest"]:
        for var in VARIANTS:
            v = [when.get((env, var, g)) for g in ("solo", "memory", "pairwise")]
            if any(v):
                row(NAME[env], VARIANTS[var], *(period(x) if x else None for x in v))
    s = starts(f"{root}/{EARLIER_GUEST}")
    if s:
        gap, t = hours_to_pair(s).values(), sorted(t for v in s.values() for t in v)
        print(f"\nThe earlier set of the victims in the VM (Section S7): {t[0].day} {t[0]:%B}, {t[0]:%H:%M} to {t[-1]:%H:%M}, {max(map(len, s.values()))} repetitions. "
              f"From a victim alone to its pair: median {statistics.median(gap):.1f} h, from {min(gap):.1f} to {max(gap):.1f} h.")


def drift(root):
    a = cells(f"{root}/superseded/p2-15metric-xdeploy-1of3-prerun-banked", envs=[*HOST, "vm-guest"])
    b = cells(f"{root}/final/01-tier-a-cross-deployment", envs=[*HOST, "vm-guest"])
    t = starts(f"{root}/superseded/p2-15metric-xdeploy-1of3-prerun-banked"), starts(f"{root}/final/01-tier-a-cross-deployment")
    keys = [k for k in sorted(b) if k[1] == "v2.1" and k in a and t[0][(k[0], k[1], "solo", k[2])][0] != t[1][(k[0], k[1], "solo", k[2])][0]]
    hours = sorted((t[1][(k[0], k[1], "solo", k[2])][0] - t[0][(k[0], k[1], "solo", k[2])][0]).total_seconds() / 3600 for k in keys)
    metrics = [*(m for m in M.METRICS_ALL if m != "mbw"), "gt_cpu", "gt_llc_miss"]      # v2.1 read `mbw` for the whole host on the first date
    table(f"The same loads under v2.1, {hours[0]:.0f} to {hours[-1]:.0f} h later: later / earlier (Section S7)", "metric", "readings", "median", "range", "outside 0.8 to 1.25")
    OUT["drift"] = [("environment", "load", "metric", "earlier", "later", "ratio")]
    inside, outside = [], []
    for m in metrics:
        r = []
        for k in keys:
            x, y = med(a[k], m), med(b[k], m)
            if x is not None and y is not None and x >= FLOOR:
                r.append((y / x, NAME[k[0]], k[2]))
                OUT["drift"].append((k[0], k[2], m, x, y, y / x))
        if not r:
            continue
        r.sort()
        o = [x for x in r if not LOW <= x[0] <= HIGH]
        if not m.startswith("gt_"):
            inside, outside = inside + [x for x in r if x not in o], outside + o
        row(f"`{m}`" if not m.startswith("gt_") else {"gt_cpu": "busy CPUs of the host", "gt_llc_miss": "LLC misses of the host"}[m],
            len(r), f"{statistics.median(x[0] for x in r):.2f}", f"{r[0][0]:.2f} to {r[-1][0]:.2f}",
            "; ".join(f"{w.split('_')[0]} {e} {x:.2f}" for x, e, w in o) or "none")
    print(f"\n{len(inside)} of {len(inside + outside)} readings of the profiler of at least 5 lie within 0.8 to 1.25.")
    print(f"The median ratio of all of them is {statistics.median(x[0] for x in inside + outside):.2f}. The others: "
          + (", ".join(f"{k} of {w}" for w, k in collections.Counter(x[2] for x in outside).most_common()) or "none") + " (Section 7.4).")
    again = collections.Counter(k[0] for k, v in t[1].items() if k[1] == "v2.1" for _ in set(v) - set(t[0].get(k, [])))
    print(f"{sum(again.values())} runs of v2.1 were made twice: {', '.join(f'{NAME[e]} {again[e]}' for e in NAME if again[e])} (Section 7.4, Section S2 item i).")
    # Is a change next to the aggressor larger than the change between the two dates?
    # Without `mbw`, which v2.1 read for the whole host on the first date.
    larger, rest = [], []
    for (var, env, victim, m), r in pairs(root).items():
        k = (env, var, victim)
        if var != "v2.1" or m == "mbw" or r["signif"] in ("n/a", "n.s.") or k not in keys or None in (med(a[k], m), med(b[k], m)):
            continue
        date, pair = abs(med(b[k], m) - med(a[k], m)), abs(float(r["delta"]))
        (larger if pair > date else rest).append((ratio(pair, date) or math.inf, f"{victim.split('_')[0]} {NAME[env]} {m} ({pair:g} against {date:g})"))
    print(f"Of {len(larger) + len(rest)} significant changes next to the aggressor with both dates, {len(larger)} are larger than "
          f"the change between the dates. The others: {'; '.join(x for _, x in rest) or 'none'}."
          + (f" The closest of the larger ones: {min(larger)[1]}." if larger else ""))


def tests(root):
    """Significant after Benjamini-Hochberg, and after Bonferroni in the same groups:
    the environments of a load, metric and variant; the metrics of a victim."""
    c, groups = cells(f"{root}/final/01-tier-a-cross-deployment"), []
    for var in VARIANTS:
        for load in sorted({k[2] for k in c}):
            for m in M.METRICS_ALL:
                bare = vals(c[("bare", var, load)], m)
                groups.append(("environments", [X._mw_p(vals(c[(e, var, load)], m), bare) for e in [*CONTAINERS, "vm-guest"]]))
    victims = collections.defaultdict(list)
    for (var, env, victim, _m), r in pairs(root).items():
        victims[(var, env, victim)].append(None if r["mw_p"] == "-" else float(r["mw_p"]))
    groups += [("colocation", v) for v in victims.values()]
    n = collections.Counter()
    for kind, ps in groups:
        ps = [p for p in ps if p is not None]
        n[(kind, "tests")] += len(ps)
        n[(kind, "bh")] += sum(q < 0.05 for q in M.bh_adjust(ps)) if ps else 0
        n[(kind, "bonferroni")] += sum(p * len(ps) < 0.05 for p in ps)
    table("Tests of the article (Section 5.4)", "comparison", "tests", "significant", "significant after Bonferroni")
    OUT["tests"] = [("comparison", "tests", "bh", "bonferroni")]
    for kind, name in (("environments", "environment against bare metal"), ("colocation", "victim next to the aggressor against alone")):
        x = [n[(kind, k)] for k in ("tests", "bh", "bonferroni")]
        row(name, *x)
        OUT["tests"].append((kind, *x))
    row("both", *(sum(r[k] for r in OUT["tests"][1:]) for k in (1, 2, 3)))


def reference(root):
    n = low = 0
    for f in glob.glob(f"{root}/final/0[123]-*/**/perf-stat.txt", recursive=True):
        with open(f) as fh:
            for line in fh:
                p = line.split(";")
                if len(p) > 6:
                    n += 1
                    low += float(p[5]) < 99.5
    table("Counters of the host reference (Section 6.2.3)", "readings", "that counted for less than 99.5 % of the time")
    row(f"{n:,}", low)
    OUT["reference"] = [("readings", "not_all_the_time"), (n, low)]


def counts_of(host, reading):
    """What a reading counts, from its change and that of the busy share of the host between a load alone
    and next to a neighbor in another cgroup. The host rises by what the neighbor uses; a reading of the
    whole system rises as much, and one of its own cgroup does not. 'own cgroup' when the reading rises by
    less than half of the rise of the host, 'whole system' otherwise, and None when the host rises by less
    than 5 points, because such a neighbor uses too little CPU time to tell the two apart."""
    if host is None or reading is None or host < FLOOR:
        return None
    return "own cgroup" if reading < host / 2 else "whole system"


def attribution(root, path="final/02-w5-colocation", envs=("bare", "container")):
    base = f"{root}/{path}"
    alone, paired = cells(base, "solo", envs), cells(base, "pairwise", envs)
    table("Does `cpu` count a second active cgroup? Each victim alone and next to the aggressor (Section 6.1.1)", "victim", "environment", "variant",
          "host, alone", "host, pair", "`cpu`, alone", "`cpu`, pair", "change of the host", "change of `cpu`", "`cpu` counts")
    OUT["attribution"] = [("victim", "env", "variant", "host_alone", "host_pair", "cpu_alone", "cpu_pair", "host_change", "cpu_change", "counts")]
    seen = collections.defaultdict(list)
    for (env, var, load), runs in sorted(paired.items(), key=lambda kv: (kv[0][2], envs.index(kv[0][0]), kv[0][1])):
        w = load.split("__vs__")[0]
        x = [med(alone.get((env, var, w), []), "gt_cpu"), med(runs, "gt_cpu"), med(alone.get((env, var, w), []), "cpu"), med(runs, "cpu")]
        if None in x:
            continue
        host, reading = x[1] - x[0], x[3] - x[2]
        kind = counts_of(host, reading)
        seen[kind].append((host, reading))
        row(w, NAME[env], VARIANTS[var], *(f"{v:.1f}" for v in x), f"{host:+.1f}", f"{reading:+.1f}", kind or "not tested")
        OUT["attribution"].append((w, env, var, *x, host, reading, kind))
    tested = seen["own cgroup"] + seen["whole system"]
    if tested:
        print(f"\n{len(seen['own cgroup'])} of {len(tested)} combinations: the reading rises by less than half of what the host does. "
              f"The busy share of the host changes by {min(h for h, _ in tested):+.1f} to {max(h for h, _ in tested):+.1f} points, "
              f"and `cpu` of the victim by {min(r for _, r in tested):+.1f} to {max(r for _, r in tested):+.1f}."
              + (f" Not tested, because the host rises by less than {FLOOR:g} points: {len(seen[None])}." if seen[None] else ""))


PARTS = dict(sets=sets, equivalence=equivalence, rank=rank, bandwidth=bandwidth, overview=overview, guest=guest, kills=kills, order=order, drift=drift, tests=tests,
             reference=reference, attribution=attribution)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("data_root")
    ap.add_argument("--only", default=",".join(PARTS), help="parts to print, separated by commas")
    ap.add_argument("--tsv", help="directory for the values of the main tables of each part, one file per table")
    args = ap.parse_args()
    for name in args.only.split(","):
        PARTS[name](args.data_root.rstrip("/"))
    if args.tsv:
        os.makedirs(args.tsv, exist_ok=True)
        for name, rows in OUT.items():
            with open(os.path.join(args.tsv, f"{name}.tsv"), "w") as fh:
                fh.writelines("\t".join("--" if x is None else str(x) for x in r) + "\n" for r in rows)


if __name__ == "__main__":
    main()
