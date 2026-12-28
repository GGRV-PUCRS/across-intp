#!/usr/bin/env python3
"""analyze-first-study.py -- numbers of DECISIONS.md D55 and D57 on the campaign of the
SBAC-PAD paper: what ran next to v0.2, the samples that are missing, the pair of
network loads, the correlations with the reference, the speeds of the disk, and the runs
with a wrong memory bandwidth.

Usage:
  bench/analyze-first-study.py <payload> [<raw>]

<payload> is sbac_results-publish/, from across-intp-sbac-results-v0.1.0.tar.gz of
release v0.1.0, and <raw> is consolidation/, from consolidation-raw.tar.gz of the same
release. Only <raw> has the files of bench/v0-stall-monitor.sh, the script that ran
next to v0.2, so without it the columns of that script are empty, and the kernel log of
the network pair is missing. The title of each table has its item in D55, or in D57.
"""

import csv
import glob
import os
import re
import statistics
import sys
from datetime import datetime

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import intp_metrics as M  # noqa: E402

VARIANTS = ("v0.2", "v1.1", "v2", "v3.2")
MEASURED = ("v0.2", "v2", "v3.2")     # those of the paper's comparison
WINDOW = 90                           # samples of a run, one per second
RAW_RUNS = "fusion/ub22-and-24-full/bench-full"
RAW_NAMES = {"app15_query_merge": "app15_query_inerge"}     # the harness misspelled it
med, mean = statistics.median, statistics.fmean


def table(title, *header):
    print(f"\n## {title}\n\n| {' | '.join(header)} |\n|{' --- |' * len(header)}")


def row(*cells):
    print("| " + " | ".join("--" if c is None else str(c) for c in cells) + " |")


def span(xs, digits=0):
    """The lowest and the highest value."""
    if not xs:
        return None
    low, high = f"{min(xs):,.{digits}f}", f"{max(xs):,.{digits}f}"
    return low if low == high else f"{low} to {high}"


def runs(*parts):
    """The directories of the repetitions, in their order."""
    return sorted(glob.glob(os.path.join(*parts, "rep[0-9]*")), key=lambda d: int(d.rsplit("rep", 1)[1]))


def samples(rundir):
    """profiler.tsv: [(time, {metric: value})]"""
    names, found = [], []
    with open(os.path.join(rundir, "profiler.tsv"), errors="replace") as fh:
        for line in fh:
            c = line.split()
            if "netp" in c:
                names = c[c.index("netp"):]
            elif names and len(c) > len(names) and re.fullmatch(r"[\d.]+", c[0]):
                found.append((float(c[0]), {k: float(x) for k, x in zip(names, c[-len(names):]) if re.fullmatch(r"-?[\d.]+", x)}))
    return found


def reference(rundir):
    """groundtruth.tsv: [(time, {column: value})], the counts of the host. The first row
    has its totals and not those of an interval."""
    with open(os.path.join(rundir, "groundtruth.tsv")) as fh:
        rows = list(csv.DictReader(fh, delimiter="\t"))
    return [(float(r["ts"]), {k: float(x) for k, x in r.items() if x and re.fullmatch(r"-?[\d.]+", x)}) for r in rows[1:]]


# -------------------------------------------------------- the script next to v0.2

def of_the_script(raw, name, *run):
    """What the script left in one run, or in the runs that match."""
    if not raw:
        return []
    return glob.glob(os.path.join(raw, RAW_RUNS, *(RAW_NAMES.get(x, x) for x in run), "stall-monitor", name))


def rounds(raw, *run):
    """When each round of the script started, in one run."""
    return sorted(int(re.search(r"heartbeat-(\d+)", f).group(1)) for f in of_the_script(raw, "heartbeat-*.txt", *run))


def at_work(starts):
    """The share of the time in which the script works: it sleeps for 5 s in each round."""
    if len(starts) < 2:
        return None
    length = med(b - a for a, b in zip(starts, starts[1:]))
    return max(0.0, 100 * (length - 5) / length)


def host_counts(rundir):
    """CPU time in use (s) and context switches of the whole host in an overhead run."""
    with open(os.path.join(rundir, "cpu_stat.tsv")) as fh:
        busy = next(int(line.split()[1]) for line in fh if line.startswith("busy\t")) / 100
    with open(os.path.join(rundir, "perf_stat.csv")) as fh:
        return busy, next(int(c[0]) for c in csv.reader(fh) if len(c) > 2 and c[2] == "context-switches")


def overhead(payload, raw):
    table("Overhead runs against the load without a profiler (item 1)", "variant", "load", "runs", "operations/s lost, %",
          "CPU time of the host, s more", "context switches, thousands more", "time in which the script works, %")
    base = os.path.join(payload, "overhead/bare")
    for var in VARIANTS:
        none = f"_baseline.{var}" if os.path.isdir(f"{base}/_baseline.{var}") else "_baseline"
        for ref in ("ref_cpu", "ref_stream"):
            with_it, without = runs(base, var, ref), runs(base, none, ref)
            if not (with_it and without):
                continue
            speed, speed0 = (mean(filter(None, map(M.ops_per_second, d))) for d in (with_it, without))
            (busy, switches), (busy0, switches0) = ([mean(x) for x in zip(*map(host_counts, d))] for d in (with_it, without))
            work = [w for d in with_it for w in [at_work(rounds(raw, "overhead/bare", var, ref, os.path.basename(d)))] if w is not None]
            row(var, ref, len(with_it), f"{100 * (1 - speed / speed0):.2f}", f"{busy - busy0:+.0f}",
                f"{(switches - switches0) / 1000:+,.0f}", f"{mean(work):.0f}" if work else None)


def alone(payload, raw):
    table("The same loads alone under v0.2, against the load without a profiler (item 1)", "load", "runs", "operations/s lost, %",
          "time in which the script works, %", "host busy while it sleeps, %", "host busy while it works, %")
    for load, ref in (("app10_search", "ref_cpu"), ("app04_streaming", "ref_stream")):
        dirs = runs(payload, "bare/v0.2/solo", load)
        without = runs(payload, "overhead/bare/_baseline.v0.2", ref)
        if not (dirs and without):
            continue
        lost = 100 * (1 - mean(filter(None, map(M.ops_per_second, dirs))) / mean(filter(None, map(M.ops_per_second, without))))
        work, asleep, awake = [], [], []
        for d in dirs:
            starts = rounds(raw, "bare/v0.2/solo", load, os.path.basename(d))
            if len(starts) < 2:
                continue
            work.append(at_work(starts))
            for t, r in reference(d):
                for a, b in zip(starts[1:], starts[2:]):
                    if b - 3.5 <= t <= b - 0.5:         # the last seconds before the next round
                        asleep.append(r["cpu_busy_pct"])
                    elif a + 1.2 <= t <= b - 6.2:
                        awake.append(r["cpu_busy_pct"])
        row(load, len(dirs), f"{lost:.2f}", *(f"{mean(x):.{n}f}" if x else None for x, n in ((work, 0), (asleep, 1), (awake, 1))))


# ------------------------------------------------------- samples that are missing

def skipped_probes(rundir):
    try:
        with open(os.path.join(rundir, "profiler.stap.log"), errors="replace") as fh:
            found = re.findall(r"skipped probes: (\d+)", fh.read())
    except OSError:
        return 0
    return int(found[-1]) if found else 0


def missing(payload, raw):
    table(f"Samples that are missing of the {WINDOW} of a run, in loads that lose more than 5 % or have an alarm of the script (item 2)",
          "variant", "load", "runs", "missing", "skipped probes", "share of all missing ones, %", "alarms of the script")
    for var in ("v0.2", "v1.1"):
        loads = {}
        for stage in ("solo", "pairwise"):
            for path in glob.glob(os.path.join(payload, "bare", var, stage, "*")):
                dirs, load = runs(path), os.path.basename(path)
                alarms = len(of_the_script(raw, "stall-dump-*", "bare", var, stage, load, "rep*")) if raw and var == "v0.2" else None
                loads[load] = ([max(0, WINDOW - len(samples(d))) for d in dirs], [skipped_probes(d) for d in dirs], alarms)
        every = sum(sum(m) for m, _, _ in loads.values())
        for load, (lost, skipped, alarms) in sorted(loads.items(), key=lambda x: -sum(x[1][0])):
            if lost and (mean(lost) > 0.05 * WINDOW or alarms):
                row(var, load, len(lost), span(lost), span(skipped), f"{100 * sum(lost) / every:.0f}", alarms)


# ------------------------------------------------------------ the pair of network loads

def network_pair(payload):
    table("The pair net_v_net: how busy the host is, netp, and the samples that are missing (item 3)", "variant", "runs",
          "host busy before the profiler, %", "host busy with it, %", "netp, %", f"missing, of {WINDOW}")
    for var in VARIANTS:
        before, after, netp, lost = [], [], [], []
        for d in runs(payload, "bare", var, "pairwise/net_v_net"):
            own, host = samples(d), reference(d)
            if len(own) < 2:
                continue
            first = own[0][0]
            early = [r["cpu_busy_pct"] for t, r in host if t < first - 1.5]
            before.append(med(early) if early else None)
            after.append(med(r["cpu_busy_pct"] for t, r in host if first + 2 < t < own[-1][0]))
            netp.append(mean(s["netp"] for _, s in own if "netp" in s))
            lost.append(max(0, WINDOW - len(own)))
        if after:
            row(var, len(after), span([x for x in before if x is not None]), span(after), f"{mean(netp):.0f}", span(lost))
    table("Discrimination index: mean change of the metrics from the loads alone to the pairs, in points (item 3)", "variant",
          "cache", "CPU", "cache, without net_v_net", "CPU, without net_v_net")
    means = {}
    with open(os.path.join(payload, "aggregate-means.tsv")) as fh:
        for r in csv.DictReader(fh, delimiter="\t"):
            if r["env"] == "bare" and r["stage"] in ("solo", "pairwise") and r["cpu"] not in ("--", ""):
                means.setdefault((r["variant"], r["stage"], r["workload"]), []).append(r)
    for var in MEASURED:
        cells = []
        for leave_out in ("", "net_v_net"):
            for metrics in (("llcmr", "llcocc"), ("cpu",)):
                level = {stage: mean(mean(mean(float(r[m]) for r in rs if r[m] != "--") for m in metrics)
                                     for (v, s, load), rs in means.items() if (v, s) == (var, stage) and load != leave_out)
                         for stage in ("solo", "pairwise") if any(k[:2] == (var, stage) for k in means)}
                cells.append(f"{level['pairwise'] - level['solo']:+.1f}" if len(level) == 2 else None)
        row(var, *cells)


def kernel_log(raw, *run):
    """The lines of the kernel log that the script next to v0.2 kept in one run: [(time, text)]"""
    found = set()
    for path in of_the_script(raw, "heartbeat-*.txt", *run):
        with open(path, errors="replace") as fh:
            for line in fh:
                if m := re.match(r"(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d),(\d+)([+-]\d\d:\d\d) (.*)", line):
                    found.add((datetime.fromisoformat(m[1] + m[3]).timestamp() + float(f"0.{m[2]}"), m[4]))
    return sorted(found)


def full_table(raw):
    """Times from the start of the measured load. In the pair, the other one started 3 s earlier."""
    if not raw:
        return
    table("v0.2: when the kernel says that its table of connections is full, in s from the start of the load (D57, item 2)",
          "load", "runs", "with a kernel log", "with the message", "first message", "median", "SystemTap loads its module", "median",
          "message before the module")
    loads = {}
    for path in glob.glob(os.path.join(raw, RAW_RUNS, "bare/v0.2/*/*/rep*")) + glob.glob(os.path.join(raw, RAW_RUNS, "overhead/bare/v0.2/*/rep*")):
        run = os.path.relpath(path, os.path.join(raw, RAW_RUNS)).split("/")
        load = run[-2]
        try:
            with open(os.path.join(path, "run.json")) as fh:
                start = datetime.fromisoformat(re.search(r'"start_iso": *"([^"]+)"', fh.read())[1]).timestamp()
        except FileNotFoundError:           # an overhead run: when the script started
            start = min(rounds(raw, *run), default=0)
        first = {}
        for t, text in kernel_log(raw, *run):
            for what in ("nf_conntrack: table full", "systemtap: "):
                if t >= start and what in text:
                    first.setdefault(what, t - start)
        loads.setdefault("net_v_net" if load == "net_v_net" else "all others", []).append(first)
    for load, found in sorted(loads.items(), reverse=True):
        both = [(f["nf_conntrack: table full"], f["systemtap: "]) for f in found if len(f) == 2]
        full, module = zip(*both) if both else ((), ())
        # SystemTap writes its line in every run, so a log without it would not cover the run
        row(load, len(found), sum("systemtap: " in f for f in found), sum("nf_conntrack: table full" in f for f in found),
            span(full, 1), f"{med(full):.1f}" if full else None, span(module, 1), f"{med(module):.1f}" if module else None,
            sum(a < b for a, b in both) if both else None)


# ------------------------------------------ the memory bandwidth that mbw is a percentage of

PLACEHOLDER = 42656                   # MB/s, what intp-detect.sh answers when it finds nothing


def wrong_ceiling(payload):
    """The helper of v0.2 and v1.1 writes into its log the bandwidth that it divides by."""
    ceiling = {}
    for path, _, names in os.walk(payload):
        if "profiler.helper.log" in names:
            with open(os.path.join(path, "profiler.helper.log"), errors="replace") as fh:
                ceiling[path] = int(re.search(r"dram_bw=(\d+)", fh.read())[1])
    counts = {var: [c for path, c in ceiling.items() if f"/{var}/" in path] for var in ("v0.2", "v1.1")}
    table(f"Runs that divide mbw by the placeholder of intp-detect.sh, {PLACEHOLDER:,} MB/s (D57, item 1)", "variant", "runs",
          "with the placeholder", "bandwidth of the others, MB/s")
    for var, found in counts.items():
        row(var, len(found), found.count(PLACEHOLDER), span([c for c in found if c != PLACEHOLDER]))
    table("mbw of these runs, in % (D57, item 1)", "variant", "load", "repetition", "mbw", "with the bandwidth of the others",
          "other repetitions", "mean of all", "with the corrected run")
    for path in sorted(path for path, c in ceiling.items() if c == PLACEHOLDER):
        level = {d: mean(s["mbw"] for _, s in samples(d)) for d in runs(os.path.dirname(path))}
        others = [x for d, x in level.items() if d != path]
        right = level[path] * PLACEHOLDER / med(ceiling[d] for d in level if d != path)
        where = os.path.relpath(path, payload).split("/")
        row(next(v for v in counts if v in where), "/".join(x for x in (where[0], where[-2]) if x != "bare"), where[-1][3:],
            f"{level[path]:.2f}", f"{right:.2f}", span(others, 2), f"{mean(level.values()):.2f}", f"{mean([*others, right]):.2f}")


# ------------------------------------------------------ correlations with the reference

HOST = {"cpu": lambda r: r["cpu_busy_pct"], "blk": lambda r: r["disk_read_mb"] + r["disk_write_mb"],
        "netp": lambda r: r["net_rx_mb"] + r["net_tx_mb"]}


def pearson(a, b):
    """None if one of the two does not change."""
    if len(a) < 5 or min(a) == max(a) or min(b) == max(b):
        return None
    return statistics.correlation(a, b)


def next_to_the_host(rundir, metric):
    """The samples of a run and those of the host as the paper pairs them: each one with
    the nearest of the host, at most 0.75 s away, without the first three of the host."""
    own, host = samples(rundir), reference(rundir)[2:]
    pairs = []
    for t, s in own:
        near = min(host, key=lambda h: abs(h[0] - t), default=None)
        if near and abs(near[0] - t) <= 0.75 and metric in s:
            pairs.append((s[metric], HOST[metric](near[1])))
    return tuple(zip(*pairs)) if len(pairs) >= 5 else ((), ())


def average(rs):
    """The mean r of some runs, and how many they are."""
    return f"{mean(rs):.2f} ({len(rs)})" if rs else None


def blocks(xs, size):
    """The mean of each group of so many samples."""
    return [mean(xs[i:i + size]) for i in range(0, len(xs) - size + 1, size)]


def correlations(payload):
    for metric, unit in (("cpu", "points"), ("blk", "MB"), ("netp", "MB")):
        table(f"Mean r of `{metric}` with the host within a run, and how many runs have one (item 4)", "load", *MEASURED,
              f"standard deviation of the host next to v0.2 and to v2, {unit}")
        found, spread = {}, {}
        for var in MEASURED:
            for path in glob.glob(os.path.join(payload, "bare", var, "solo", "*")):
                pairs = [next_to_the_host(d, metric) for d in runs(path)]
                found[var, os.path.basename(path)] = [r for r in (pearson(*p) for p in pairs) if r is not None]
                spread[var, os.path.basename(path)] = [statistics.pstdev(host) for _, host in pairs if host]
        for load in sorted({load for _, load in found}):
            rs, sds = ([d.get((var, load), []) for var in names] for d, names in ((found, MEASURED), (spread, ("v0.2", "v2"))))
            if any(rs):
                row(load, *map(average, rs), " and ".join(f"{mean(sd):.1f}" if sd else "--" for sd in sds))
        row("every run", *(average([r for (v, _), rs in found.items() if v == var for r in rs]) for var in MEASURED), None)
    table("Mean r of `cpu` with the host in app02, with means of more samples (item 4)", "samples", *MEASURED)
    pairs = {var: [next_to_the_host(d, "cpu") for d in runs(payload, "bare", var, "solo/app02_ml_llc")] for var in MEASURED}
    for size in (1, 2, 4, 8):
        rs = [[pearson(blocks(a, size), blocks(b, size)) for a, b in pairs[var]] for var in MEASURED]
        row(size, *(average([r for r in x if r is not None]) for x in rs))


# -------------------------------------------------------------- the speeds of the disk

def write_speed(rundir):
    """Median MB/s that the disk writes. The file counts the disk and its partition, so
    half of what it has, for each interval, in MiB."""
    host = reference(rundir)
    rates = [r["disk_write_mb"] / 2 * 1.048576 / (t - before) for (before, _), (t, r) in zip(host, host[1:])]
    return med(rates[3:-2])


def disk(payload):
    table("Speed of the disk in each run (item 5)", "load", "variant", "runs", "above 2 GB/s", "MB/s", "`cpu`, %")
    for load in ("app13_query_scan", "app14_query_join"):
        for var in VARIANTS:
            dirs = runs(payload, "bare", var, "solo", load)
            if dirs:
                speeds = [write_speed(d) for d in dirs]
                row(load, var, len(dirs), sum(s > 2000 for s in speeds), span(speeds),
                    span([mean(s["cpu"] for _, s in samples(d)) for d in dirs], 1))
    table("Reference of the disk in the overhead runs (item 5)", "case", "runs", "operations/s, median", "lowest to highest")
    for path in sorted(glob.glob(os.path.join(payload, "overhead/bare/*/ref_disk"))):
        ops = [x for x in map(M.ops_per_second, runs(path)) if x]
        if ops:
            row(os.path.basename(os.path.dirname(path)), len(ops), f"{med(ops):,.0f}", span(ops))


def main():
    if len(sys.argv) not in (2, 3) or not all(map(os.path.isdir, sys.argv[1:])) or not os.path.isdir(f"{sys.argv[1]}/overhead"):
        sys.exit(__doc__)
    payload, raw = sys.argv[1], (sys.argv[2:] or [None])[0]
    overhead(payload, raw)
    alone(payload, raw)
    missing(payload, raw)
    network_pair(payload)
    full_table(raw)
    correlations(payload)
    disk(payload)
    wrong_ceiling(payload)


if __name__ == "__main__":
    main()
