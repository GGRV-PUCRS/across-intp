#!/usr/bin/env python3
"""analyze-neighbors.py -- the response of the metrics to colocated workloads of different types,
the throughput loss of the victim, and the overhead of the profilers. The questions and the
criteria were fixed before the runs (DECISIONS.md D63).

  runs      how many runs each cell has, and which were left out
  loss      throughput loss of each victim under colocation with each workload
  response  which metrics change under colocation, against the victim with the idle VM
  positives true positives (the case is degraded) and false positives (it is not) of each metric
  beyond    the complementary metrics in the cases in which `llcmr` does not match the loss, and
            whether the last check of the article's procedure identifies the degraded cases
  strict    the same count with a Bonferroni correction, and with other limits of degradation
  follow    whether the magnitude of the change follows the loss
  rdt       `membw_est` inside the VM against the traffic of the VM that RDT counts on the
            host, and the traffic of each colocated workload
  host      the clock frequency of the busy CPUs in each configuration, and the readings that are
            at the limit of their scale in the baseline
  attribution  whether `cpu` of the victim counts the colocated workload, outside a VM: its change
            against the change of the busy share of the host (DECISIONS.md D69)
  cost      throughput with a profiler against the same round without one
  release   the cost of another release of the profilers, measured in the same rounds
            (--overhead-release), against the cost of this one (D65)
  second    the cost next to a second active cgroup (--overhead-second), against the cost of
            the same load alone, which --cost has, and what the load of the second cgroup
            loses next to each profiler (D70); how long that load ran in each arm and what it
            completes per second of its own CPU time (D74); with --second-control, the cost
            of the load alone on the day of those runs, and what it says of them (D73)

Usage:
  bench/analyze-neighbors.py [--vm DIR] [--bare DIR] [--cost DIR] [--second-shared DIR]
                             [--second-apart DIR] [--second-control DIR] [--only loss,...]
                             [--tsv DIR]

DIR is an output directory of bench/run-intp-bench.sh (--stage neighbors, --stage overhead).
"""
import argparse
import collections
import functools
import glob
import importlib.util
import json
import os
import re
import sys

import numpy as np
from scipy.stats import PermutationMethod, mannwhitneyu, rankdata, spearmanr

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import intp_metrics as M  # noqa: E402

_spec = importlib.util.spec_from_file_location("validity", os.path.join(HERE, "analyze-validity.py"))
V = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(V)

VARIANTS = {"v2.1": "C", "v3.3": "eBPF"}
VICTIMS = {"app01_ml_llc": "cache", "app07_ordering": "memory", "app10_search": "CPU",
           "app11_sort_net": "network", "app13_query_scan": "disk"}
NEIGHBORS = {"none": "alone", "idle": "idle VM", "cpu": "CPU", "membw1": "memory, 1", "membw3": "memory, 3", "app05_membw": "memory, full"}
LOADED = ["cpu", "membw1", "membw3", "app05_membw"]
BY_NAME = {"app13_disk": "disk", "app11_net": "network"}       # D78: neighbors that a set has only when its runs name them
RATES = ("psp", "idle_preempt", "membw_est")      # events per second; D79 also reads them per completed operation
METRICS = M.METRICS_ALL
NOT_IN_VM = ("mbw", "llcocc")               # RDT does not reach a guest; the llcocc that v2.1 prints there repeats llcmr
WAITING = ("schedlat", "psi_mem", "psi_io", "schedthr", "steal")
PREEMPTED = ("psp", "idle_preempt")
LAST_CHECK = ("schedlat", "membw_est", "psi_io")       # of the procedure in the article: is one of them higher?
PERCENT = ("netp", "nets", "blk", "llcmr", "cpu", *WAITING)
DEGRADED = 0.05
HOST_CPUS = 64                              # hardware threads of the host of D63
MIN_SAMPLES = 55
MIN_ROUNDS = 6
SAME_COST = 1.0                             # points of throughput between two releases (D65)
PLACES = {"shared": "the CPUs of the load", "apart": "other cores"}       # of the second cgroup (D70)
OUT = {}
table, row = V.table, V.row


def neighbor_worked(d, neighbor):
    """The log of a colocated workload has its operations; without them the victim ran alone."""
    if neighbor in ("none", "idle"):
        return True
    for name in ("antagonist-guest.log", "antagonist.log"):
        try:
            with open(os.path.join(d, name), errors="replace") as fh:
                if M._STRESS_NG_METRIC.search(fh.read()):
                    return True
        except OSError:
            pass
    return False


def design(runs):
    """A set with a neighbor of D78 has the cells that it ran, and the tables show those. The sets of D63 keep their design."""
    seen = {k[3] for k in runs}
    if seen & set(BY_NAME):
        every = {**NEIGHBORS, **BY_NAME}
        NEIGHBORS.clear()
        NEIGHBORS.update({n: every[n] for n in every if n in seen})
        LOADED[:] = [n for n in NEIGHBORS if n not in ("none", "idle")]


def read(base, min_samples=MIN_SAMPLES):
    """(environment, variant, victim, neighbor) -> {round: summary with `ops`}, and the runs left out."""
    runs, out = collections.defaultdict(dict), []
    for f in sorted(glob.glob(f"{base}/*/v*/pairwise/*__vs__*/rep[0-9]*/run.json")):
        d = os.path.dirname(f)
        env, var, _stage, pair, rep = d.split("/")[-5:]
        if not rep[3:].isdigit():
            continue                                  # a run that failed and was repeated
        with open(f) as fh:
            info = json.load(fh)
        s, ops = M.rep_summary(d), M.ops_per_second(d)
        victim, neighbor = pair.split("__vs__")
        worked = neighbor_worked(d, neighbor)
        if not s or info["samples"] < min_samples or ops is None or not worked:
            out.append((env, var, pair, rep, info["samples"], ops, "" if worked else "the colocated workload did not run"))
            continue
        s.update(rdt(d), ops=ops, clock=clock(d), notes=info.get("notes", ""))
        if env == "vm-guest":
            for m in NOT_IN_VM:
                s.pop(m, None)
        cap = M.parse_capture(os.path.join(d, "portable.tsv"))
        have = {m: [r[m] for r in cap if r.get(m) is not None] for m in METRICS}
        s["values"] = {m: len(x) for m, x in have.items() if m not in NOT_IN_VM or env != "vm-guest"}
        s["membw_mean"] = float(np.mean(have["membw_est"])) if have["membw_est"] else None
        runs[(env, var, victim, neighbor)][int(rep[3:])] = s
    measured = collections.defaultdict(set)           # a metric without a value in one run, which other runs of the variant have
    for (env, var, _v, _n), cell in runs.items():
        measured[(env, var)] |= {m for s in cell.values() for m, n in s["values"].items() if n}
    for (env, var, _v, _n), cell in runs.items():
        for s in cell.values():
            s["few"] = {m: n for m, n in s.pop("values").items() if m in measured[(env, var)] and n < min_samples}
    return runs, out


def rdt(rundir):
    """Traffic (MB/s, over the whole run, because it can come in bursts) and cache (MB, median) of
    the VMs of a run, from host-rdt.tsv."""
    try:
        with open(os.path.join(rundir, "host-rdt.tsv")) as fh:
            lines = [x.rstrip("\n").split("\t") for x in fh]
    except OSError:
        return {}
    out, num = {}, lambda x: float(x) if x not in ("--", "") else np.nan
    rows = [[num(x) for x in r] for r in lines[1:] if len(r) == len(lines[0])]
    if len(rows) < 3:
        return {}
    a = np.array(rows)
    for i, name in enumerate(lines[0][1:], 1):
        vm, what = name.split("_", 1)
        if what == "llc_occupancy":
            out[f"rdt_{vm}_llc"] = float(np.nanmedian(a[:, i])) / 1e6
        elif what in ("mbm_total_bytes", "mbm_local_bytes"):
            x = a[~np.isnan(a[:, i])][:, [0, i]]
            step, dt = np.diff(x[:, 1]), np.diff(x[:, 0])
            ok = step >= 0                            # a counter that starts again
            if ok.any():
                out[f"rdt_{vm}_{'bw' if what == 'mbm_total_bytes' else 'local'}"] = float(step[ok].sum() / dt[ok].sum() / 1e6)
    return out


def clock(rundir):
    """GHz of the busy CPUs of the host: cycles of all CPUs by the time that they were busy, median of the samples.
    The kernel misses short times at work, so this reads too high where many CPUs sleep and wake often."""
    seconds, x = V.perf_interval(rundir), []
    try:
        with open(os.path.join(rundir, "groundtruth.tsv")) as fh:
            for r in [line.split("\t") for line in fh][2:]:
                if seconds and r[7] not in ("--", "") and float(r[1]) > 0:
                    x.append(float(r[7]) / seconds / (float(r[1]) / 100 * HOST_CPUS) / 1e9)
    except (OSError, IndexError):
        return None
    return float(np.median(x)) if x else None


def values(runs, key, metric):
    return [s[metric] for _r, s in sorted(runs.get(key, {}).items()) if s.get(metric) is not None]


def base_of(env):
    return "idle" if env == "vm-guest" else "none"


def loss_of(there, base, n=10000, seed=1):
    """1 - median(there) / median(base), with the 95 % interval that draws the runs of each side again."""
    rng = np.random.default_rng(seed)
    a, b = np.asarray(there, float), np.asarray(base, float)
    x = 1 - np.median(rng.choice(a, (n, len(a))), axis=1) / np.median(rng.choice(b, (n, len(b))), axis=1)
    lo, hi = np.percentile(x, [2.5, 97.5])
    return 1 - float(np.median(a) / np.median(b)), float(lo), float(hi)


@functools.lru_cache(maxsize=None)               # each count of the positives asks for the same tests
def _p_value(a, b):
    """Mann-Whitney, two-sided. Up to 8 runs per side it is exact, also with ties, which most
    metrics have, because they are whole numbers. None when all readings are the same."""
    different = len(set(a) | set(b))
    if different < 2:
        return None
    exact = max(len(a), len(b)) <= 8 and different < len(a) + len(b)
    return float(mannwhitneyu(a, b, alternative="two-sided", method=PermutationMethod(n_resamples=np.inf) if exact else "auto").pvalue)


def p_value(a, b):
    return _p_value(tuple(a), tuple(b))


def degradation(lo, hi, limit=DEGRADED):
    return "degraded" if lo > limit else "not degraded" if hi < limit else "inconclusive"


def losses(runs, limit=DEGRADED):
    out = {}
    for env, var, victim, nb in sorted(runs):
        if nb == base_of(env):
            continue
        a, b = values(runs, (env, var, victim, nb), "ops"), values(runs, (env, var, victim, base_of(env)), "ops")
        if min(len(a), len(b)) >= MIN_ROUNDS:
            x, lo, hi = loss_of(a, b)
            out[(env, var, victim, nb)] = (x, lo, hi, degradation(lo, hi, limit))
    return out


def per_operation(runs, rates=RATES):
    """The same runs, with each rate divided by the operations per second of its run (D79)."""
    out = collections.defaultdict(dict)
    for key, cell in runs.items():
        for r, s in cell.items():
            out[key][r] = {**s, **{m: s[m] / s["ops"] for m in rates if s.get(m) is not None and s["ops"]}}
    return out


def relative(runs, key, m):
    """The median next to the colocated workload over that of the baseline, minus 1; None without a baseline above zero."""
    a, b = values(runs, key, m), values(runs, (*key[:3], base_of(key[0])), m)
    return float(np.median(a) / np.median(b) - 1) if a and b and np.median(b) > 0 else None


def rate_readings(runs):
    """(environment, variant, victim, neighbor, rate) -> (verdict of the loss, change per second, q, change per operation, q,
    reading, Cliff's delta per second, Cliff's delta per operation), for every case with a verdict. The reading is None
    when the rate responds in neither form. A change is None when the median of the baseline is zero; the delta has its sign."""
    by_op = per_operation(runs)
    lost, per_s, per_op, out = losses(runs), responses(runs), responses(by_op), {}
    for (env, var, victim, nb, m), a in per_s.items():
        key = (env, var, victim, nb)
        if m not in RATES or nb not in LOADED or key not in lost:
            continue
        b = per_op.get((*key, m))
        s, o = responds(a), responds(b)
        kind = "beyond the throughput" if s and o else "follows the throughput" if s else "only per operation" if o else None
        out[(*key, m)] = (lost[key][3], relative(runs, key, m), a[2], relative(by_op, key, m), None if b is None else b[2], kind, a[1], None if b is None else b[1])
    return out


def direction(ds, qs, do, qo):      # ds, do: Cliff's delta per second and per operation, for their sign
    """Added after the table of D79 was read (D80). A count that is tied in part to the work and in part to the time
    falls per second, by less than the throughput, and rises per operation when nothing but the throughput changes: both
    forms respond, and D79 calls it beyond the throughput. What a loss of throughput alone does not give is a rate that
    rises per second or falls per operation."""
    s, o = qs is not None and qs < 0.05, qo is not None and qo < 0.05
    if s and ds is not None and ds > 0:
        return "more per second"
    if o and do is not None and do < 0:
        return "fewer per operation"
    return "as the throughput allows" if s or o else None


def part_per_operation(runs):
    seen = rate_readings(runs)
    def pct(x):
        return None if x is None else f"{100 * x:+.1f}"

    def q(x):
        return None if x is None else f"{x:.3f}"

    OUT["per_operation"] = [("environment", "variant", "victim", "neighbor", "metric", "loss", "change_per_second", "q_per_second", "change_per_operation", "q_per_operation", "reading")]
    table("Rates per second and per completed operation, where one of the two responds (D79)", "environment", "variant", "victim", "colocated workload", "metric",
          "loss", "per second, %", "q", "per operation, %", "q", "reading")
    for (env, var, victim, nb, m), (verdict, ds, qs, do, qo, kind, _es, _eo) in sorted(seen.items(), key=lambda x: (x[0][0], x[0][1], list(VICTIMS).index(x[0][2]), LOADED.index(x[0][3]), x[0][4])):
        OUT["per_operation"].append((env, var, victim, nb, m, verdict, ds, qs, do, qo, kind))
        if kind:
            row(V.NAME[env], VARIANTS[var], VICTIMS[victim], NEIGHBORS[nb], f"`{m}`", verdict, pct(ds), q(qs), pct(do), q(qo), kind)
    kinds = ("follows the throughput", "beyond the throughput", "only per operation")
    OUT["per_operation_counts"] = [("environment", "variant", "metric", "loss", "cases", "per_second", "per_operation", *(k.replace(" ", "_") for k in kinds))]
    table("The same, counted over the cases", "environment", "variant", "metric", "loss", "cases", "respond per second", "respond per operation", *kinds)
    n = collections.defaultdict(collections.Counter)
    for (env, var, _victim, _nb, m), (verdict, _ds, _qs, _do, _qo, kind, _es, _eo) in seen.items():
        c = n[(env, var, m, verdict)]
        c["cases"] += 1
        c[kind] += 1
    for (env, var, m, verdict), c in sorted(n.items(), key=lambda x: (x[0][0], x[0][1], RATES.index(x[0][2]), x[0][3])):
        cells = (c["cases"], c[kinds[0]] + c[kinds[1]], c[kinds[1]] + c[kinds[2]], *(c[k] for k in kinds))
        OUT["per_operation_counts"].append((env, var, m, verdict, *cells))
        row(V.NAME[env], VARIANTS[var], f"`{m}`", verdict, *cells)
    ways = ("more per second", "fewer per operation", "as the throughput allows")
    OUT["per_operation_direction"] = [("environment", "variant", "metric", "loss", "cases", *(w.replace(" ", "_") for w in ways), "no_response")]
    table("Direction of the change, read after the two tables above (D80)", "environment", "variant", "metric", "loss", "cases", *ways, "no response")
    n = collections.defaultdict(collections.Counter)
    for (env, var, _victim, _nb, m), (verdict, _ds, qs, _do, qo, _kind, es, eo) in seen.items():
        c = n[(env, var, m, verdict)]
        c["cases"] += 1
        c[direction(es, qs, eo, qo)] += 1
    for (env, var, m, verdict), c in sorted(n.items(), key=lambda x: (x[0][0], x[0][1], RATES.index(x[0][2]), x[0][3])):
        cells = (c["cases"], *(c[w] for w in ways), c[None])
        OUT["per_operation_direction"].append((env, var, m, verdict, *cells))
        row(V.NAME[env], VARIANTS[var], f"`{m}`", verdict, *cells)


def bonferroni(p):
    return [min(1.0, x * len(p)) for x in p]


def responses(runs, adjust=M.bh_adjust):
    """(environment, variant, victim, neighbor, metric) -> change of the median, Cliff's delta, q."""
    out = {}
    for env, var, victim, nb in sorted(runs):
        if nb == base_of(env):
            continue
        cell = {}
        for m in METRICS:
            a, b = values(runs, (env, var, victim, nb), m), values(runs, (env, var, victim, base_of(env)), m)
            if min(len(a), len(b)) >= MIN_ROUNDS:
                cell[m] = (float(np.median(a) - np.median(b)), M.cliffs_delta(a, b), p_value(a, b))
        tested = [m for m in cell if cell[m][2] is not None]
        q = dict(zip(tested, adjust([cell[m][2] for m in tested]))) if tested else {}
        for m, (d, delta, _p) in cell.items():
            out[(env, var, victim, nb, m)] = (d, delta, q.get(m))
    return out


def responds(r):
    return r is not None and r[2] is not None and r[2] < 0.05


def part_runs(runs, left_out, name, min_samples=MIN_SAMPLES):
    table(f"Runs of {name}", "environment", "variant", "victim", *NEIGHBORS.values())
    for env, var, victim in sorted({k[:3] for k in runs}):
        row(V.NAME[env], VARIANTS[var], VICTIMS[victim], *(len(runs.get((env, var, victim, nb), {})) or None for nb in NEIGHBORS))
    want = [(env, var, victim, nb) for env in {k[0] for k in runs} for var in VARIANTS for victim in VICTIMS for nb in NEIGHBORS if nb != "idle" or env == "vm-guest"]
    full = set.intersection(*(set(runs.get(k, {})) for k in want)) if runs else set()
    empty = [k for k in want if not runs.get(k)]
    print(f"\nRounds with every one of the {len(want)} cells: {len(full)}. Cells without any run: {len(empty)}. A pair with fewer than {MIN_ROUNDS} runs gets no verdict (D63).")
    print(f"\nLeft out: {len(left_out)}." + "".join(f"\n- {' '.join(map(str, x))}" for x in left_out))
    noted = [(k, r, s["notes"]) for k, v in sorted(runs.items()) for r, s in sorted(v.items()) if s.get("notes")]
    few = [(k, r, s["few"]) for k, v in sorted(runs.items()) for r, s in sorted(v.items()) if s.get("few")]
    for title, rows in (("Kept, with a note of the harness", noted), (f"Kept, with a metric that has fewer than {min_samples} values", few)):
        print(f"\n{title}: {len(rows)}." + "".join(f"\n- {' '.join(k)} rep{r}: {x}" for k, r, x in rows[:40]))


def part_loss(runs):
    x = losses(runs)
    table("Throughput loss of the victims: operations per second against the victim with the idle VM (on bare metal, alone)",
          "environment", "variant", "victim", "operations/s there", *(NEIGHBORS[n] for n in NEIGHBORS if n != "idle"))
    OUT["loss"] = [("environment", "variant", "victim", "neighbor", "loss", "low", "high", "verdict")]
    for env, var, victim in sorted({k[:3] for k in x}):
        cells = []
        for nb in NEIGHBORS:
            if nb == "idle":
                continue
            c = x.get((env, var, victim, nb))
            cells.append(None if c is None else f"{100 * c[0]:.1f} % [{100 * c[1]:.1f}, {100 * c[2]:.1f}] {c[3]}")
            if c:
                OUT["loss"].append((env, var, victim, nb, *c))
        row(V.NAME[env], VARIANTS[var], VICTIMS[victim], f"{np.median(values(runs, (env, var, victim, base_of(env)), 'ops')):,.0f}", *cells)


def change(x):
    return f"{x:+,.1f}" if abs(x) < 10 else f"{x:+,.0f}"


def part_response(runs):
    x = responses(runs)
    OUT["response"] = [("environment", "variant", "victim", "neighbor", "metric", "change", "cliffs_delta", "q", "responds")]
    for env in sorted({k[0] for k in x}):
        for var in VARIANTS:
            table(f"Change of each metric against the baseline ({NEIGHBORS[base_of(env)]}): {V.NAME[env]}, {VARIANTS[var]}",
                  "victim", "neighbor", *(f"`{m}`" for m in METRICS))
            for victim in VICTIMS:
                for nb in NEIGHBORS:
                    if (env, var, victim, nb, "cpu") not in x:
                        continue
                    cells = []
                    for m in METRICS:
                        r = x.get((env, var, victim, nb, m))
                        cells.append(None if r is None else "·" if not responds(r) else f"{change(r[0])} ({r[1]:+.2f})")
                        if r:
                            OUT["response"].append((env, var, victim, nb, m, *r, responds(r)))
                    row(VICTIMS[victim], NEIGHBORS[nb], *cells)
            print("\nChange of the median (Cliff's delta). `·`: does not respond, or always the same; `--`: not measured here.")


def positives(runs, adjust=M.bh_adjust, limit=DEGRADED):
    """(environment, variant, metric) -> true positives, degraded cases, false positives, cases that are
    not degraded. A case is a victim colocated with one workload under one variant."""
    lost, seen, n = losses(runs, limit), responses(runs, adjust), collections.defaultdict(lambda: [0, 0, 0, 0])
    for (env, var, victim, nb), (_x, _lo, _hi, verdict) in lost.items():
        if nb not in LOADED:
            continue
        for m in METRICS:
            r = seen.get((env, var, victim, nb, m))
            if r is None or verdict == "inconclusive":
                continue
            c = n[(env, var, m)]
            i = 0 if verdict == "degraded" else 2
            c[i] += responds(r)
            c[i + 1] += 1
    return dict(n)


def part_positives(runs):
    n, lost, seen = positives(runs), losses(runs), responses(runs)
    OUT["positives"] = [("environment", "variant", "metric", "true_positives", "degraded", "false_positives", "not_degraded")]
    for env in sorted({k[0] for k in lost}):
        names = VARIANTS.values()
        table(f"True and false positives over the cases (a victim colocated with one workload): {V.NAME[env]}", "metric",
              *(f"true positives / degraded cases, {v}" for v in names), *(f"false positives / cases not degraded, {v}" for v in names))
        for m in METRICS:
            c = [n.get((env, var, m)) for var in VARIANTS]
            if any(c):
                row(f"`{m}`", *(None if x is None else f"{x[0]} / {x[1]}" for x in c), *(None if x is None else f"{x[2]} / {x[3]}" for x in c))
            for var, x in zip(VARIANTS, c):
                if x:
                    OUT["positives"].append((env, var, m, *x))
        inconclusive = [k for k, v in lost.items() if k[0] == env and k[3] in LOADED and v[3] == "inconclusive"]
        print(f"\nInconclusive cases, in no column: {len(inconclusive)}." + "".join(f"\n- {VARIANTS[k[1]]}, {VICTIMS[k[2]]} with {NEIGHBORS[k[3]]}" for k in inconclusive))
        if env == "vm-guest":
            tested = [k for k, r in seen.items() if k[0] == env and k[3] == "none" and r[2] is not None]
            check = [k for k in tested if responds(seen[k])]
            print(f"\nCheck of the method, alone against the idle VM: {len(check)} of the {len(tested)} readings that vary respond"
                  + "".join(f"; {VARIANTS[k[1]]} {VICTIMS[k[2]]} {k[4]}" for k in check) + ". By chance alone, about one experiment in four has such a response.")


def beyond(runs):
    """(environment, variant, result of `llcmr`) -> cases, and in how many of them a waiting-time metric, a
    preemption metric and `membw_est` respond."""
    lost, seen, out = losses(runs), responses(runs), collections.defaultdict(lambda: [0, 0, 0, 0, 0])
    for (env, var, victim, nb), (*_x, verdict) in lost.items():
        one = seen.get((env, var, victim, nb, "llcmr"))
        if nb not in LOADED or verdict == "inconclusive" or one is None:
            continue
        any_of = [any(responds(seen.get((env, var, victim, nb, m))) for m in group) for group in (WAITING, PREEMPTED, ("membw_est",))]
        c = out[env, var, {("degraded", True): "true positive", ("not degraded", True): "false positive", ("degraded", False): "false negative"}.get((verdict, responds(one)), "true negative")]
        for i, x in enumerate((True, *any_of, any(any_of[:2]))):
            c[i] += x
    return dict(out)


def last_check(runs):
    """(environment, variant, verdict) -> cases, those in which a metric of LAST_CHECK increases, and those without `membw_est`."""
    lost, seen, out = losses(runs), responses(runs), collections.defaultdict(lambda: [0, 0, 0])
    for (env, var, victim, nb), (*_x, verdict) in lost.items():
        if nb in LOADED:
            higher = [m for m in LAST_CHECK if responds(r := seen.get((env, var, victim, nb, m))) and r[1] > 0]
            c = out[env, var, verdict]
            c[0] += 1
            c[1] += bool(higher)
            c[2] += any(m != "membw_est" for m in higher)
    return dict(out)


def part_beyond(runs):
    table("Complementary metrics by the result of `llcmr` in the same case", "environment", "variant",
          "`llcmr`", "cases", "a waiting-time metric responds", "a preemption metric responds", "`membw_est` responds", "a waiting-time or preemption metric responds")
    OUT["beyond"] = [("environment", "variant", "llcmr", "cases", "waiting", "preempted", "membw_est", "waiting_or_preempted")]
    x = beyond(runs)
    for env, var in sorted({k[:2] for k in x}):
        for what in ("true positive", "false positive", "false negative", "true negative"):
            if (env, var, what) in x:
                row(V.NAME[env], VARIANTS[var], what, *x[env, var, what])
                OUT["beyond"].append((env, var, what, *x[env, var, what]))
    table("The last check of the procedure: an increase of `schedlat`, `membw_est` or `psi_io`", "environment", "variant", "case", "cases", "one increases", "`schedlat` or `psi_io` increases")
    OUT["last_check"] = [("environment", "variant", "verdict", "cases", "higher", "higher_without_membw")]
    for (env, var, verdict), c in sorted(last_check(runs).items()):
        row(V.NAME[env], VARIANTS[var], verdict, *c)
        OUT["last_check"].append((env, var, verdict, *c))


def part_strict(runs):
    """Benjamini-Hochberg lets a metric respond more easily where others respond, and these are mostly the degraded cases."""
    ways = {"as in D63": {}, "Bonferroni": dict(adjust=bonferroni), "degraded from 3 %": dict(limit=0.03), "degraded from 10 %": dict(limit=0.10)}
    n = {name: positives(runs, **how) for name, how in ways.items()}
    OUT["strict"] = [("environment", "variant", "metric", "way", "true_positives", "degraded", "false_positives", "not_degraded")]
    for env in sorted({k[0] for x in n.values() for k in x}):
        table(f"True positives / degraded cases, false positives / cases not degraded, with other rules: {V.NAME[env]}", "variant", "metric", *ways)
        for var in VARIANTS:
            for m in METRICS:
                cells = [n[name].get((env, var, m)) for name in ways]
                if any(cells):
                    row(VARIANTS[var], f"`{m}`", *(None if c is None else f"{c[0]} / {c[1]}, {c[2]} / {c[3]}" for c in cells))
                    OUT["strict"] += [(env, var, m, name, *c) for name, c in zip(ways, cells) if c]


def part_host(runs):
    table("Clock frequency of the busy CPUs of the host, GHz, median of the runs of both variants", "environment", "victim", *NEIGHBORS.values())
    OUT["clock"] = [("environment", "victim", "neighbor", "ghz")]
    for env in sorted({k[0] for k in runs}):
        for victim in VICTIMS:
            x = {nb: [s for var in VARIANTS for s in values(runs, (env, var, victim, nb), "clock")] for nb in NEIGHBORS}
            if any(x.values()):
                row(V.NAME[env], VICTIMS[victim], *(f"{np.median(v):.2f}" if v else None for v in x.values()))
                OUT["clock"] += [(env, victim, nb, float(np.median(v))) for nb, v in x.items() if v]
    table("Readings at 99 % or more in the baseline: they cannot increase, and count as a false negative where the case is degraded", "environment", "variant", "victim", "metric", "median")
    OUT["at_the_end"] = [("environment", "variant", "victim", "metric", "median")]
    for env, var, victim, nb in sorted(runs):
        for m in PERCENT if nb == base_of(env) else ():
            x = values(runs, (env, var, victim, nb), m)
            if x and np.median(x) >= 99:
                row(V.NAME[env], VARIANTS[var], VICTIMS[victim], f"`{m}`", f"{np.median(x):g}")
                OUT["at_the_end"].append((env, var, victim, m, float(np.median(x))))


def rho_by_noise(runs, env, var, m, pairs, loss, n, seed):
    """The middle 95 % of rho when no reading changes: the losses stay as measured, and each side of a
    pair draws its runs again around one common value. Not around 0, because the victims that lose most
    can also be the ones whose readings vary most."""
    rng, drawn = np.random.default_rng(seed), {}
    for victim, nb in sorted({(v, x) for v, nb in pairs for x in (nb, base_of(env))}):      # in one order, or the seed gives other draws
        x = np.array(values(runs, (env, var, victim, nb), m))
        drawn[victim, nb] = np.median(rng.choice(x - np.median(x), (n, len(x))), axis=1)
    change = np.abs(np.column_stack([drawn[victim, nb] - drawn[victim, base_of(env)] for victim, nb in pairs]))
    a, b = rankdata(change, axis=1), rankdata(loss)
    a, b = a - a.mean(axis=1, keepdims=True), b - b.mean()
    size = np.sqrt((a ** 2).sum(axis=1) * (b ** 2).sum())
    rho = (a @ b)[size > 0] / size[size > 0]
    return tuple(map(float, np.percentile(rho, [2.5, 97.5]))) if len(rho) > n / 2 else (None, None)


def follow(runs, n=1000, seed=1):
    """(environment, variant, metric) -> rho of the size of the change with the loss over all pairs, the
    mean of rho within a victim, the pairs, the range of rho by noise alone, and the victims behind the mean."""
    lost, seen, out = losses(runs), responses(runs), {}
    for env, var in sorted({k[:2] for k in lost}):
        for m in METRICS:
            pts = [(k[2], v[0], abs(seen[(*k, m)][0]), k[3]) for k, v in lost.items() if k[:2] == (env, var) and k[3] in LOADED and (*k, m) in seen]
            if len(pts) < 4 or len({p[2] for p in pts}) < 2:
                continue
            by = {v: [p for p in pts if p[0] == v] for v in sorted({p[0] for p in pts})}
            within = [spearmanr([p[1] for p in q], [p[2] for p in q])[0] for q in by.values() if len(q) >= 3 and len({p[2] for p in q}) > 1]
            lo, hi = rho_by_noise(runs, env, var, m, [(p[0], p[3]) for p in pts], [p[1] for p in pts], n, seed)
            out[(env, var, m)] = (float(spearmanr([p[1] for p in pts], [p[2] for p in pts])[0]), float(np.mean(within)) if within else None,
                                  len(pts), lo, hi, len(within))
    return out


def part_follow(runs):
    x = follow(runs)
    table("Does the size of the change follow the loss? Spearman's rho", "environment", "variant", "metric", "over all pairs", "range if nothing changed", "pairs", "mean within a victim", "victims")
    OUT["follow"] = [("environment", "variant", "metric", "rho", "rho_within", "pairs", "noise_low", "noise_high", "victims")]
    for (env, var, m), (r, w, n, lo, hi, k) in x.items():
        row(V.NAME[env], VARIANTS[var], f"`{m}`", f"{r:.2f}", None if lo is None else f"{lo:.2f} to {hi:.2f}", n, None if w is None else f"{w:.2f}", k)
        OUT["follow"].append((env, var, m, r, w, n, lo, hi, k))


def part_rdt(runs):
    cells = {k: v for k, v in runs.items() if k[0] == "vm-guest"}
    table("Traffic of the victim's VM, MB/s, mean of the run: `membw_est` in the guest and RDT on the host", "victim", "neighbor", "variant", "`membw_est`", "RDT", "estimate / RDT", "neighbor's VM, RDT", "cache of the victim's VM, MB", "from the memory of its processor", "runs")
    OUT["rdt"] = [("variant", "victim", "neighbor", "membw_est", "rdt_victim_bw", "rdt_neighbor_bw", "rdt_victim_llc", "local_share")]
    pts = collections.defaultdict(list)
    for var in VARIANTS:
        for victim in VICTIMS:
            for nb in NEIGHBORS:
                k = ("vm-guest", var, victim, nb)
                if k not in cells:
                    continue
                e, b, o, c, near = (np.median(x) if x else None for x in (values(runs, k, m) for m in ("membw_mean", "rdt_victim_bw", "rdt_neighbor_bw", "rdt_victim_llc", "rdt_victim_local")))
                near = near / b if near is not None and b else None
                row(VICTIMS[victim], NEIGHBORS[nb], VARIANTS[var], None if e is None else f"{e:,.0f}", None if b is None else f"{b:,.0f}",
                    None if not e or not b else f"{e / b:.2f}", None if o is None else f"{o:,.0f}", None if c is None else f"{c:.1f}", None if near is None else f"{100 * near:.0f} %", len(cells[k]))
                OUT["rdt"].append((var, victim, nb, e, b, o, c, near))
                if e is not None and b is not None and len(cells[k]) >= MIN_ROUNDS:
                    pts[var].append((victim, e, b))
    table("Does `membw_est` in the guest order the traffic as RDT does? Spearman's rho", "variant", "victims", "over the victims, each the median of its situations", "95 % interval, victims drawn again",
          "within a victim, over its situations")
    OUT["rdt_rho"] = [("variant", "victims", "rho_victims", "low", "high", "victim", "rho_within")]
    for var, p in pts.items():
        by = {v: [(e, b) for w, e, b in p if w == v] for v in VICTIMS}
        by = {v: q for v, q in by.items() if q}
        mid = [tuple(np.median(q, axis=0)) for q in by.values()]
        if len(mid) < 4:
            continue
        rho, (lo, hi) = float(spearmanr(*zip(*mid))[0]), V.drawn_again(mid)
        within = {v: float(spearmanr(*zip(*q))[0]) for v, q in by.items() if len(q) >= 4 and len({e for e, _ in q}) > 1}
        row(VARIANTS[var], len(mid), f"{rho:.2f}", f"{lo:.2f} to {hi:.2f}", ", ".join(f"{VICTIMS[v]} {x:.2f}" for v, x in within.items()))
        OUT["rdt_rho"] += [(var, len(mid), rho, float(lo), float(hi), v, x) for v, x in within.items()]


def second_worked(rundir):
    """D70: the load of the second cgroup worked from before the start of the measured load until
    its end. The reason, if it did not."""
    try:
        with open(os.path.join(rundir, "second.tsv")) as fh:
            x = dict(line.rstrip("\n").split("\t", 1) for line in fh if "\t" in line)
    except OSError:
        return "no record of the second cgroup"
    if x.get("ran_before") != "yes":
        return "the second cgroup did not run before the load"
    return None if x.get("alive_at_end") == "yes" else "the second cgroup ended before the load"


def second_load(base, ops):
    """(environment, arm, load, round) -> what the load of the second cgroup completed per second,
    in the runs that count (D70). `second.tsv` of each run has it."""
    out = {}
    for (env, arm, load, rep), v in ops.items():
        if v is None:
            continue
        with open(f"{base}/overhead/{env}/{arm}/{load}/rep{rep}/second.tsv") as fh:
            x = dict(line.rstrip("\n").split("\t", 1) for line in fh if "\t" in line).get("bogo_ops_per_s_real", "")
        try:
            out[env, arm, load, rep] = float(x)
        except ValueError:
            pass                                      # the log of the second load has no throughput
    return out


SECOND_SUMMARY = re.compile(r"metrc:\s+\[\d+\]\s+\S+\s+(\d+)\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)\s")


def second_time(base, ops):
    """(environment, arm, load, round) -> (the seconds that the load of the second cgroup ran, what
    it completed per second of its own CPU time), in the runs that count. Both are of the summary line
    of stress-ng in the log of that load (`second/` of each run). D74: a reading that was defined after
    the runs of D70 were read, because that load does not run for the same time in every arm."""
    out = {}
    for (env, arm, load, rep), v in ops.items():
        if v is None:
            continue
        for name in sorted(glob.glob(f"{base}/overhead/{env}/{arm}/{load}/rep{rep}/second/*.log")):
            with open(name, errors="replace") as fh:
                found = [m for m in map(SECOND_SUMMARY.search, fh) if m]
            if found:
                done, real, user, system = map(float, found[-1].groups())
                if real > 0 and user + system > 0:
                    out[env, arm, load, rep] = (real, done / (user + system))
                break
    return out


def cost_runs(base, min_samples=MIN_SAMPLES, second=False):
    """(environment, arm, load, round) -> throughput, None for a run that does not count, and the
    reasons. With `second`, a run counts only next to a second cgroup that worked (D70)."""
    ops, why = {}, {}
    for f in sorted(glob.glob(f"{base}/overhead/*/*/*/rep*/throughput.tsv")):
        env, arm, load, rep = f.split("/")[-5:-1]
        if not rep[3:].isdigit():
            continue                                  # a run that failed and was repeated
        k = (env, arm, load, int(rep[3:]))
        with open(f) as fh:
            v = dict(x.rstrip("\n").split("\t") for x in fh).get("bogo_ops_per_s_real", "NA")
        ops[k] = None if v == "NA" else float(v)
        with open(os.path.join(os.path.dirname(f), "profiler.tsv.samples")) as fh:
            n = int(fh.read() or 0)
        if ops[k] is None:
            why[k] = "no throughput"
        elif arm != "_baseline" and n < min_samples:  # a load without its profiler would count as a cost of 0
            ops[k], why[k] = None, f"the profiler has {n} samples"
        elif second and second_worked(os.path.dirname(f)):
            ops[k], why[k] = None, second_worked(os.path.dirname(f))
    return ops, why


def costs(base, min_samples=MIN_SAMPLES, second=False):
    """(environment, variant, load) -> {round: throughput with the profiler / without it}, and the
    measurements left out, with the reason."""
    (ops, why), out = cost_runs(base, min_samples, second), collections.defaultdict(dict)
    releases = sorted({a for _e, a, _x, _r in ops if "@" in a})
    for env, load, rep in {(e, x, r) for e, _a, x, r in ops}:
        b = ops.get((env, "_baseline", load, rep))
        for arm in ("_baseline", *VARIANTS, *releases):
            k = (env, arm, load, rep)
            if k not in ops:
                why[k] = "never measured in this round"
            elif arm != "_baseline" and ops[k] is not None:
                if b:
                    out[(env, arm, load)][rep] = ops[k] / b
                else:
                    why[k] = "no run without a profiler in this round"
    return dict(out), [(*k, x) for k, x in sorted(why.items())]


def arm_name(arm):
    variant, _, release = arm.partition("@")
    return VARIANTS[variant] + (f" of {release}" if release else "")


def interval(x, rng):
    """The median and its 95 % bootstrap interval."""
    return np.median(x), *np.percentile(np.median(rng.choice(x, (10000, len(x))), axis=1), [2.5, 97.5])


def part_cost(base, min_samples=MIN_SAMPLES):
    ratios, left_out = costs(base, min_samples)
    table("Cost of the profilers: loss of throughput, median over the rounds and its 95 % interval", "environment", "load", "variant", "rounds", "loss", "95 % interval")
    OUT["cost"] = [("environment", "load", "variant", "rounds", "loss_pct", "low", "high")]
    rng = np.random.default_rng(1)
    for (env, arm, load), r in sorted(ratios.items()):
        x = 100 * (1 - np.array([r[i] for i in sorted(r)]))
        if len(x) < MIN_ROUNDS:
            row(V.NAME[env], load, arm_name(arm), len(x), None, None)
            continue
        mid, lo, hi = interval(x, rng)
        row(V.NAME[env], load, arm_name(arm), len(x), f"{mid:.1f} %", f"{lo:.1f} to {hi:.1f}")
        OUT["cost"].append((env, load, arm, len(x), float(mid), float(lo), float(hi)))
    print(f"\nLeft out: {len(left_out)}." + "".join(f"\n- {' '.join(map(str, x))}" for x in left_out))


def part_cpu_time(base):
    """What the host is busy with a profiler, less the same round without one, in % of one CPU. Not in the VM, whose
    profiler runs on the CPUs of the load. The time of a guest is in `user` already, so `busy` counts it twice."""
    used, out = {}, collections.defaultdict(list)
    for f in glob.glob(f"{base}/overhead/*/*/*/rep*/cpu_stat.tsv"):
        env, arm, load, rep = f.split("/")[-5:-1]
        if env != "vm-guest" and rep[3:].isdigit():
            with open(f) as fh:
                x = dict(line.rstrip("\n").split("\t") for line in fh)
            with open(os.path.join(os.path.dirname(f), "run.meta")) as fh:
                seconds = float(dict(line.rstrip("\n").split("=", 1) for line in fh)["window_s"])
            if "error" not in x:
                used[env, load, int(rep[3:]), arm] = sum(int(x[k]) for k in ("user", "nice", "system", "irq", "softirq", "steal")) / os.sysconf("SC_CLK_TCK") / seconds
    for (env, load, rep, arm), x in used.items():
        if arm != "_baseline" and (env, load, rep, "_baseline") in used:
            out[env, arm, load].append(100 * (x - used[env, load, rep, "_baseline"]))
    if not out:
        return
    table("CPU time of the host with the profiler, less the same round without it, in % of one CPU", "environment", "load", "variant", "rounds", "median", "lowest and highest")
    OUT["cpu_time"] = [("environment", "load", "variant", "rounds", "pct_of_one_cpu", "low", "high")]
    for (env, arm, load), x in sorted(out.items()):
        row(V.NAME[env], load, arm_name(arm), len(x), f"{np.median(x):+.1f}", f"{min(x):+.1f} to {max(x):+.1f}")
        OUT["cpu_time"].append((env, load, arm, len(x), float(np.median(x)), min(x), max(x)))


def release_verdict(lo, hi):
    """D65: the whole interval within a point of 0, or 0 outside of it; otherwise nothing is claimed."""
    if -SAME_COST <= lo and hi <= SAME_COST:
        return "the same cost"
    return "another cost" if lo > 0 or hi < 0 else "inconclusive"


def part_release(base, min_samples=MIN_SAMPLES):
    """The cost of this release minus that of the other one, in percentage points, round by round."""
    ratios, _left_out = costs(base, min_samples)
    if not any("@" in arm for _env, arm, _load in ratios):
        return
    table("Cost of this release minus the cost of another one, in points of throughput, median over the rounds and its 95 % interval (D65)",
          "environment", "load", "variant", "other release", "rounds", "difference", "95 % interval", "verdict")
    OUT["release"] = [("environment", "load", "variant", "release", "rounds", "difference_points", "low", "high", "verdict")]
    rng = np.random.default_rng(1)
    for (env, arm, load), then in sorted(ratios.items()):
        variant, _, release = arm.partition("@")
        now = ratios.get((env, variant, load), {})
        x = 100 * np.array([then[i] - now[i] for i in sorted(then.keys() & now.keys())])
        if not release:
            continue
        if len(x) < MIN_ROUNDS:
            row(V.NAME[env], load, VARIANTS[variant], release, len(x), None, None, None)
            continue
        mid, lo, hi = interval(x, rng)
        row(V.NAME[env], load, VARIANTS[variant], release, len(x), f"{mid:+.1f}", f"{lo:+.1f} to {hi:+.1f}", release_verdict(lo, hi))
        OUT["release"].append((env, load, variant, release, len(x), float(mid), float(lo), float(hi), release_verdict(lo, hi)))


def complete_rounds(ops):
    """The rounds in which every load of every environment has its three runs."""
    cells = {(env, load) for env, _arm, load, _rep in ops}
    return sorted(r for r in {k[3] for k in ops} if all(ops.get((e, a, x, r)) is not None for e, x in cells for a in ("_baseline", *VARIANTS)))


def difference(a, b, rng, n=10000):
    """median(a) - median(b) and its 95 % bootstrap interval. The two sets have no rounds in
    common, so each is resampled by itself (D70)."""
    d = np.median(rng.choice(a, (n, len(a))), axis=1) - np.median(rng.choice(b, (n, len(b))), axis=1)
    return (float(np.median(a) - np.median(b)), *map(float, np.percentile(d, [2.5, 97.5])))


def part_second(alone, places, min_samples=MIN_SAMPLES):
    """D70: the cost next to a second active cgroup against the cost of the same load alone. It
    differs when the interval of the difference of the two medians leaves out zero. Next to it, with
    no criterion: what the load of the second cgroup loses against the run of the same round without
    a profiler. That load runs from 3 s before the measured one until it is over, in every arm alike."""
    then, _ = costs(alone, min_samples)
    free, _ = cost_runs(alone, min_samples)
    rng, rng_second = np.random.default_rng(1), np.random.default_rng(2)       # one of its own, so the intervals above do not depend on it
    rng_time = np.random.default_rng(3)                                        # and one for the reading of D74
    OUT["second-time"] = [("place", "environment", "load", "variant", "rounds", "seconds_without", "seconds_with", "loss_per_cpu_second_pct", "low", "high")]
    OUT["second"] = [("place", "environment", "load", "variant", "rounds", "loss_pct", "low", "high", "alone_rounds", "alone_pct", "alone_low", "alone_high",
                      "difference_points", "d_low", "d_high", "verdict", "throughput_pct_of_alone", "second_rounds", "second_loss_pct", "second_low", "second_high")]
    for place, base in places.items():
        ops, _ = cost_runs(base, min_samples, second=True)
        ratios, left_out = costs(base, min_samples, second=True)
        whole, other = complete_rounds(ops), second_load(base, ops)
        table(f"Cost next to a second active cgroup on {PLACES[place]}, against the cost of the load alone: loss of throughput, median over the rounds and its "
              f"95 % interval; the difference in points (D70). Complete rounds: {len(whole)}",
              "environment", "load", "variant", "rounds", "loss", "95 % interval", "rounds alone", "loss alone", "95 % interval", "difference", "95 % interval", "verdict",
              "throughput without a profiler, of alone", "rounds with the second load", "loss of the second load", "95 % interval")
        for (env, arm, load), r in sorted(ratios.items()):
            a = 100 * (1 - np.array([r[i] for i in sorted(r)]))
            b = then.get((env, arm, load), {})
            b = 100 * (1 - np.array([b[i] for i in sorted(b)]))
            if len(whole) < MIN_ROUNDS or min(len(a), len(b)) < MIN_ROUNDS:
                row(V.NAME[env], load, arm_name(arm), len(a), None, None, len(b), None, None, None, None, None, None, None, None, None)
                continue
            (mid, lo, hi), (mid1, lo1, hi1), (d, dlo, dhi) = interval(a, rng), interval(b, rng), difference(a, b, rng)
            verdict = "differs" if dlo > 0 or dhi < 0 else "not shown to differ"
            with_second = [v for (e, m, x, _r), v in ops.items() if (e, m, x) == (env, "_baseline", load) and v]
            by_itself = [v for (e, m, x, _r), v in free.items() if (e, m, x) == (env, "_baseline", load) and v]
            share = 100 * float(np.median(with_second) / np.median(by_itself))
            s = 100 * (1 - np.array([other[env, arm, load, i] / other[env, "_baseline", load, i] for i in sorted(r)
                                     if other.get((env, arm, load, i)) and other.get((env, "_baseline", load, i))]))
            there = tuple(map(float, interval(s, rng_second))) if len(s) >= MIN_ROUNDS else (None, None, None)
            row(V.NAME[env], load, arm_name(arm), len(a), f"{mid:.1f} %", f"{lo:.1f} to {hi:.1f}", len(b), f"{mid1:.1f} %", f"{lo1:.1f} to {hi1:.1f}",
                f"{d:+.1f}", f"{dlo:+.1f} to {dhi:+.1f}", verdict, f"{share:.0f} %", len(s),
                *((f"{there[0]:.1f} %", f"{there[1]:.1f} to {there[2]:.1f}") if there[0] is not None else (None, None)))
            OUT["second"].append((place, env, load, arm, len(a), float(mid), float(lo), float(hi), len(b), float(mid1), float(lo1), float(hi1), d, dlo, dhi, verdict, share,
                                  len(s), *there))
        if len(whole) < MIN_ROUNDS:
            print(f"\nFewer than {MIN_ROUNDS} complete rounds: this place is not used.")
        print(f"\nLeft out: {len(left_out)}." + "".join(f"\n- {' '.join(map(str, x))}" for x in left_out))
        when = second_time(base, ops)
        table(f"The load of the second cgroup on {PLACES[place]}: the seconds that it ran without a profiler and with one, median over the rounds, and what it loses per "
              "second of its own CPU time against the run of the same round without a profiler, median and its 95 % interval (D74: defined after the runs were read)",
              "environment", "load", "variant", "rounds", "seconds without a profiler", "seconds with it", "loss per second of CPU time", "95 % interval")
        for (env, arm, load), r in sorted(ratios.items()):
            pairs = [(when[env, arm, load, i], when[env, "_baseline", load, i]) for i in sorted(r) if (env, arm, load, i) in when and (env, "_baseline", load, i) in when]
            if len(whole) < MIN_ROUNDS or len(pairs) < MIN_ROUNDS:
                row(V.NAME[env], load, arm_name(arm), len(pairs), None, None, None, None)
                continue
            with_it, without = float(np.median([a[0] for a, _ in pairs])), float(np.median([b[0] for _, b in pairs]))
            mid, lo, hi = map(float, interval(100 * (1 - np.array([a[1] / b[1] for a, b in pairs])), rng_time))
            row(V.NAME[env], load, arm_name(arm), len(pairs), f"{without:.1f}", f"{with_it:.1f}", f"{plain(mid)} %", f"{plain(lo)} to {plain(hi)}")
            OUT["second-time"].append((place, env, load, arm, len(pairs), without, with_it, mid, lo, hi))


CONTROL = {(True, False): "the day", (False, True): "the second cgroup"}


def plain(x):
    """One decimal, and no negative zero."""
    return f"{round(float(x), 1) + 0.0:.1f}"


def part_control(alone, control, places, min_samples=MIN_SAMPLES):
    """D73: the cost of the load alone on the day of the runs of D70, against its cost in D63 and
    against the cost next to the second cgroup. The day explains a comparison of D70 when the control
    differs from D63 and the cost next to the second cgroup does not differ from the control. The
    second cgroup explains it when the control does not differ from D63 and the cost next to the
    second cgroup differs from the control. Otherwise the two are not separated."""
    then, _ = costs(alone, min_samples)
    now, left_out = costs(control, min_samples)
    whole, rng = complete_rounds(cost_runs(control, min_samples)[0]), np.random.default_rng(4)
    OUT["second-control"] = [("environment", "load", "variant", "rounds", "control_pct", "low", "high", "alone_pct", "control_minus_alone_points", "a_low", "a_high",
                              "against_alone", "place", "second_pct", "second_minus_control_points", "c_low", "c_high", "against_control", "explains")]
    table("The control of D73: the cost of the load alone on the day of the runs of D70, median over the rounds and its 95 % interval, against its cost in D63 and "
          f"against the cost next to the second cgroup; the differences in points. Complete rounds: {len(whole)}",
          "environment", "load", "variant", "rounds", "cost alone on that day", "95 % interval", "cost alone in D63", "that day minus D63", "95 % interval", "verdict",
          "second cgroup on", "cost next to it", "minus the cost alone on that day", "95 % interval", "verdict", "what explains the difference of D70")
    for (env, arm, load), r in sorted(now.items()):
        a = 100 * (1 - np.array([r[i] for i in sorted(r)]))
        b = then.get((env, arm, load), {})
        b = 100 * (1 - np.array([b[i] for i in sorted(b)]))
        for place, base in places.items():
            c = costs(base, min_samples, second=True)[0].get((env, arm, load), {})
            c = 100 * (1 - np.array([c[i] for i in sorted(c)]))
            if len(whole) < MIN_ROUNDS or min(len(a), len(b), len(c)) < MIN_ROUNDS:
                row(V.NAME[env], load, arm_name(arm), len(a), *[None] * 6, PLACES[place], *[None] * 5)
                continue
            (mid, lo, hi), (d, dlo, dhi), (e, elo, ehi) = map(lambda x: tuple(map(float, x)), (interval(a, rng), difference(a, b, rng), difference(c, a, rng)))
            day, second = dlo > 0 or dhi < 0, elo > 0 or ehi < 0
            explains = CONTROL.get((day, second), "not separated")
            verdicts = ["differs" if x else "not shown to differ" for x in (day, second)]
            row(V.NAME[env], load, arm_name(arm), len(a), f"{plain(mid)} %", f"{plain(lo)} to {plain(hi)}", f"{plain(np.median(b))} %", f"{d:+.1f}", f"{dlo:+.1f} to {dhi:+.1f}",
                verdicts[0], PLACES[place], f"{plain(np.median(c))} %", f"{e:+.1f}", f"{elo:+.1f} to {ehi:+.1f}", verdicts[1], explains)
            OUT["second-control"].append((env, load, arm, len(a), mid, lo, hi, float(np.median(b)), d, dlo, dhi, verdicts[0], place, float(np.median(c)), e, elo, ehi,
                                          verdicts[1], explains))
    if len(whole) < MIN_ROUNDS:
        print(f"\nFewer than {MIN_ROUNDS} complete rounds: the control is not used.")
    print(f"\nLeft out: {len(left_out)}." + "".join(f"\n- {' '.join(map(str, x))}" for x in left_out))


def part_attribution(runs):
    """A guest does not see the host, so the question is asked outside a VM only. The rule is that of
    analyze-validity.py: `cpu` counts its own cgroup when it rises by less than half of what the host does."""
    keys = sorted((k for k in runs if k[0] != "vm-guest" and k[3] in LOADED), key=lambda k: (k[0], k[1], list(VICTIMS).index(k[2]), LOADED.index(k[3])))
    if not keys:
        return
    table("Does `cpu` count the colocated workload? Change against the victim alone, outside a VM (D69)", "environment", "variant", "victim",
          "colocated workload", "change of the host", "change of `cpu`", "`cpu` counts")
    OUT["attribution"] = [("environment", "variant", "victim", "neighbor", "host_alone", "host_there", "cpu_alone", "cpu_there", "counts")]
    seen = collections.defaultdict(list)
    for env, var, victim, nb in keys:
        base = (env, var, victim, base_of(env))
        x = [float(np.median(v)) if v else None for v in (values(runs, base, "gt_cpu"), values(runs, (env, var, victim, nb), "gt_cpu"),
                                                           values(runs, base, "cpu"), values(runs, (env, var, victim, nb), "cpu"))]
        if None in x:
            continue
        host, reading = x[1] - x[0], x[3] - x[2]
        kind = V.counts_of(host, reading)
        seen[kind].append((host, reading))
        row(V.NAME[env], VARIANTS[var], VICTIMS[victim], NEIGHBORS[nb], f"{host:+.1f}", f"{reading:+.1f}", kind or "not tested")
        OUT["attribution"].append((env, var, victim, nb, *x, kind))
    tested = seen["own cgroup"] + seen["whole system"]
    print(f"\n{len(seen['own cgroup'])} of {len(tested)} cases: the reading rises by less than half of what the host does."
          + (f" The busy share of the host changes by {min(h for h, _ in tested):+.1f} to {max(h for h, _ in tested):+.1f} points, "
             f"and `cpu` of the victim by {min(r for _, r in tested):+.1f} to {max(r for _, r in tested):+.1f}." if tested else "")
          + f" Not tested, because the host rises by less than {V.FLOOR:g} points: {len(seen[None])}.")


PARTS = dict(loss=part_loss, response=part_response, positives=part_positives, beyond=part_beyond, strict=part_strict, follow=part_follow, rdt=part_rdt, host=part_host,
             attribution=part_attribution, per_operation=part_per_operation)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("vm", "bare", "cost", "second-shared", "second-apart", "second-control"):
        ap.add_argument(f"--{name}")
    ap.add_argument("--only", default="runs,loss,response,positives,beyond,strict,follow,rdt,host,attribution,cost,release,second")
    ap.add_argument("--min-samples", type=int, default=MIN_SAMPLES)
    ap.add_argument("--tsv", help="directory for one file per part")
    args = ap.parse_args()
    for name in ("vm", "bare", "cost", "second_shared", "second_apart", "second_control"):      # or else a wrong path would give empty tables
        if getattr(args, name) and not os.path.isdir(getattr(args, name)):
            ap.error(f"--{name.replace('_', '-')}: not a directory: {getattr(args, name)}")
    want, runs = args.only.split(","), collections.defaultdict(dict)
    for name in ("vm", "bare"):
        if getattr(args, name):
            r, out = read(getattr(args, name).rstrip("/"), args.min_samples)
            runs.update(r)
            design(r)
            if "runs" in want:
                part_runs(r, out, name, args.min_samples)
    for name, part in PARTS.items():
        if name in want and runs:
            part(runs)
    if args.cost and "cost" in want:
        part_cost(args.cost.rstrip("/"), args.min_samples)
        part_cpu_time(args.cost.rstrip("/"))
    if args.cost and "release" in want:
        part_release(args.cost.rstrip("/"), args.min_samples)
    places = {p: getattr(args, f"second_{p}").rstrip("/") for p in PLACES if getattr(args, f"second_{p}")}
    if places and "second" in want:
        if not args.cost:
            ap.error("--second-shared and --second-apart need --cost, the runs of the load alone")
        part_second(args.cost.rstrip("/"), places, args.min_samples)
        if args.second_control:
            part_control(args.cost.rstrip("/"), args.second_control.rstrip("/"), places, args.min_samples)
    if args.tsv:
        os.makedirs(args.tsv, exist_ok=True)
        for name, rows in OUT.items():
            with open(os.path.join(args.tsv, f"{name}.tsv"), "w") as fh:
                fh.writelines("\t".join("--" if x is None else str(x) for x in r) + "\n" for r in rows)


if __name__ == "__main__":
    main()
