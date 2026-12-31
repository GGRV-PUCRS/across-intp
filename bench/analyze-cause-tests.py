#!/usr/bin/env python3
"""analyze-cause-tests.py -- the numbers of the tests in bench/cause-tests/.

Usage:
  bench/analyze-cause-tests.py [DIR]

DIR has the tables that the tests write, one or more of them. Without it, the
script reads bench/cause-tests/readings/, the runs behind DECISIONS.md D40 and
the supplement of the JSA article (Section S2, item xvii, and Section S3), those
behind D46 (cache-misses-after-restart, cache-misses-after-memory-use and
memory-use), those behind D43, D44 and Section 5.7 of the dissertation
(disk-busy-time and socket-load), those behind D51 (disk-reads), those behind D53
(portable-counters), those behind D55 and Chapter 5 of the dissertation
(link-speed and stall-monitor), those behind D56 (busy-cores and
cache-misses-performance-governor), those behind D57 (connection-table), those
behind D58 (connection-table-kernels), and those behind D71 (guest-disk-pauses and
guest-disk-pauses-seconds, with the rule that D71 fixed before the runs, and a table that D75 added
after them). Three tables have checks of corrections that the
JSA article quotes: conference-defects (Table S2, Section S2, items iii-b and xi, and
docs/ARTICLE-CORRECTIONS.md; D25, D26, D34 and D36), incus-rdt (Section S3; C38) and
sampled-cache-events (Section S2, item xvi; D35). Without DIR, the script also reads the
runs of the victims on the same host (Sections 6.3.2 and S4; D56 and D63), which are in
bench/plot/dissertation/second-host-runs.tsv.

The cache misses have several rounds, on bare metal and in Docker, and each round
has one run of every case. Two cases are compared within the round, because the
speed of the load changes a little over the hours. The difference is the
geometric mean of the ratios of the rounds, and the interval is that of the
t distribution for their logs.
"""

import argparse
import csv
import math
import os
import random
import statistics
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
READINGS = os.path.join(HERE, "cause-tests", "readings")
VICTIMS = os.path.join(HERE, "plot", "dissertation")          # where second-host-runs.tsv is, next to its figure
# 97.5 % quantile of the t distribution, by the number of rounds, from 2 to 13
T = (12.706, 4.303, 3.182, 2.776, 2.571, 2.447, 2.365, 2.306, 2.262, 2.228, 2.201, 2.179)
CASES = ("none", "v2", "v2.1", "v3.3", "v3.3-v0.2.8", "v3.3-no-sampling", "v3.3-no-network", "v2.1-no-counters",
         "counters-only", "counters-empty-cgroup", "counters-whole-cpu")
# (what is measured, its column, the unit in the first table, and its size)
OUTCOMES = (
    ("cache misses", "cache_misses_per_s", "M/s", 1e6),
    ("cache references", "cache_references_per_s", "M/s", 1e6),
    ("memory traffic", "memory_bytes_per_s", "GB/s", 1e9),
    ("context switches", "context_switches_per_s", "k/s", 1e3),
    ("operations", "ops_per_s", "k/s", 1e3),
)
# (what is compared, the cases of one side, the cases of the other)
COMPARISONS = (
    ("v2, against no profiler", ("v2",), ("none",)),
    ("v2.1, against no profiler", ("v2.1",), ("none",)),
    ("v3.3, against no profiler", ("v3.3",), ("none",)),
    ("v3.3 of v0.2.8, against no profiler", ("v3.3-v0.2.8",), ("none",)),
    ("v3.3, against that of v0.2.8", ("v3.3",), ("v3.3-v0.2.8",)),
    ("v3.3 without sampling, against no profiler", ("v3.3-no-sampling",), ("none",)),
    ("v3.3 without network programs, against no profiler", ("v3.3-no-network",), ("none",)),
    ("sampled cache events, on against off", ("v3.3", "v3.3-no-network"), ("none", "v3.3-no-sampling")),
    ("network programs, on against off", ("v3.3", "v3.3-no-sampling"), ("v3.3-no-network", "none")),
    ("v3.3, against v2.1", ("v3.3",), ("v2.1",)),
    ("v2.1 without its cache counters, against no profiler", ("v2.1-no-counters",), ("none",)),
    ("cache counters of v2.1 alone, against no profiler", ("counters-only",), ("none",)),
    ("the same counters for an empty cgroup, against no profiler", ("counters-empty-cgroup",), ("none",)),
    ("the same counters for whole CPUs, against no profiler", ("counters-whole-cpu",), ("none",)),
)
# what comes from the events of portable-counters, in % or GB/s: iprof takes the first and the third
PORTABLE = {
    "miss ratio": lambda r: 100 * r["cache_misses"] / r["cache_references"],
    "llcmr": lambda r: 100 * r["cache_read_misses"] / r["cache_reads"],
    "stalled cycles": lambda r: 100 * r["stall_cycles"] / r["cycles"],
    "cycles stalled on the memory": lambda r: 100 * r["memory_stall_cycles"] / r["cycles"],
    "read misses x 64 B": lambda r: 64e-9 * r["cache_read_misses"] / r["seconds"],
    "all misses x 64 B": lambda r: 64e-9 * r["cache_misses"] / r["seconds"],
}
RDT = {"occupancy": lambda r: r["occupancy_pct"], "bandwidth": lambda r: r["bandwidth_gb_per_s"]}
NETWORKS = (("netns", "host"), ("netns-conntrack", "host"), ("netns-rules", "host"),
            ("host-cookie", "host"), ("netns-cookie", "netns"), ("netns-cookie", "host-cookie"))
PLACES = {"one": "the same processor", "two": "the other processor"}      # the sockets that victim and app05 use


def table(directory, name):
    path = os.path.join(directory, name + ".tsv")
    if not os.path.exists(path):
        return []
    with open(path) as fh:
        return list(csv.DictReader(fh, delimiter="\t"))


def groups(rows, *keys):
    """Rows by the values of keys, in the order of the file."""
    out = {}
    for r in rows:
        out.setdefault(tuple(r[k] for k in keys), []).append(r)
    return out


def values(rows, key):
    return [float(r[key]) for r in rows if r[key] != "--"]


def each(rows, key, digits=0):
    return ", ".join(f"{x:,.{digits}f}" for x in values(rows, key)) or "--"


def series(cell):
    """The samples of one run. A cell holds them with a space between them."""
    return [float(x) for x in cell.split()]


def percent(x):
    x = round(100 * x)
    return f"{x:+d} %" if x else "0 %"


def header(title, *columns):
    print(f"\n## {title}\n\n| {' | '.join(columns)} |\n|{' --- |' * len(columns)}")


def incus(rows):
    header("Incus: preemptions per second, one value per run", "load", "place", "psp", "idle_preempt",
           "operations/s", "tasks with a cookie")
    for (load, place), rs in groups(rows, "load", "place").items():
        cookies = ", ".join(f"{r['tasks_with_cookie']} of {r['tasks']}" for r in rs if r["tasks"] != "--") or "--"
        print(f"| {load} | {place} | {each(rs, 'psp')} | {each(rs, 'idle_preempt')} | {each(rs, 'ops_per_s')} | {cookies} |")


def network(rows):
    header("Network of the container: preemptions per second of app11, one value per run",
           "case", "psp", "idle_preempt", "membw_est, MB/s", "operations/s")
    cases = {case: rs for (case,), rs in groups(rows, "network").items()}
    for case, rs in cases.items():
        print(f"| {case} | {each(rs, 'psp')} | {each(rs, 'idle_preempt')} | {each(rs, 'membw_est')} | {each(rs, 'ops_per_s')} |")
    header("Network of the container: means of one case against another", "comparison", "psp", "idle_preempt", "membw_est", "operations/s")
    mean = lambda rs, key: statistics.fmean(values(rs, key))
    for one, other in NETWORKS:
        if one in cases and other in cases:
            differences = (mean(cases[one], k) / mean(cases[other], k) - 1 for k in ("psp", "idle_preempt", "membw_est", "ops_per_s"))
            print(f"| {one}, against {other} | {' | '.join(map(percent, differences))} |")


def reference(rows):
    header("Reference perf stat: one value per run", "load", "variant", "interval", "reference",
           "psp, median of the samples", "psp, mean", "membw_est, MB/s")
    for (load, variant, ms, ref), rs in sorted(groups(rows, "load", "variant", "interval_ms", "reference").items(),
                                               key=lambda k: (k[0][0], k[0][1], int(k[0][2]), k[0][3] == "with")):
        print(f"| {load} | {variant} | {ms} ms | {ref} | {each(rs, 'psp')} | {each(rs, 'psp_mean')} | {each(rs, 'membw_est')} |")


def disk(rows):
    header("Busy time of the disk, in % of the time, one value per run", "load", "kernel", "busy, as the kernel counts it",
           "all requests together", "requests/s")
    for (load, kernel), rs in sorted(groups(rows, "load", "kernel").items()):
        print(f"| {load} | {kernel} | {each(rs, 'busy_pct', 1)} | {each(rs, 'request_time_pct', 1)} | {each(rs, 'requests_per_s')} |")


def sockets(rows):
    header("Socket load alone in a virtual machine, one value per run", "stress-ng", "kernel", "setting",
           "share of the last-level cache, %", "operations/s")
    for (program, kernel, setting), rs in sorted(groups(rows, "stress_ng", "kernel", "sysctl").items()):
        print(f"| {program} | {kernel} | {setting} | {each(rs, 'llc_occupancy_pct', 1)} | {each(rs, 'ops_per_s')} |")


def disk_reads(rows):
    header("Cache of a socket while one program uses the disk, one value per run", "case", "socket",
           "what all groups have before it, MB", "and next to it, MB", "lowest and highest of these counts, MB",
           "one access of the neighbor after its rest, median of five, ns", "the same with its data removed from the cache, ns",
           "read from the disk, MB", "written to the disk, MB")
    cases = list(dict.fromkeys(r["case"] for r in rows))
    for (case, node), rs in sorted(groups(rows, "case", "node").items(), key=lambda k: (cases.index(k[0][0]), int(k[0][1]))):
        counts = f"{min(values(rs, 'counted_mb_min')):.1f} to {max(values(rs, 'counted_mb_max')):.1f}"
        print(f"| {case} | {node} | {each(rs, 'counted_before_mb', 1)} | {each(rs, 'counted_mb', 1)} | {counts} | {each(rs, 'access_ns')} "
              f"| {each(rs, 'not_in_cache_ns')} | {each(rs, 'disk_read_mb')} | {each(rs, 'disk_written_mb')} |")


def ranks(x):
    """The rank of each value, and the mean of their ranks for equal ones."""
    return [sum(b < a for b in x) + (sum(b == a for b in x) + 1) / 2 for a in x]


def spearman(x, y):
    a, b = ranks(x), ranks(y)
    ma, mb = statistics.fmean(a), statistics.fmean(b)
    spread = math.sqrt(sum((i - ma) ** 2 for i in a) * sum((j - mb) ** 2 for j in b))
    return sum((i - ma) * (j - mb) for i, j in zip(a, b)) / spread if spread else math.nan


def portable(rows):
    measures = {**RDT, **PORTABLE}
    runs = {key: [{k: v if k in ("load", "place") else float(v) for k, v in r.items()} for r in rs]
            for key, rs in groups(rows, "load", "place").items()}
    each_run = {key: {m: [f(r) for r in rs] for m, f in measures.items()} for key, rs in runs.items()}
    title = "Common events against RDT"
    header(f"{title}: medians of the runs, bandwidth and misses in GB/s, and the others in %", "load", "place", "runs", *measures)
    for (load, place), of in sorted(each_run.items(), key=lambda k: (k[0][1], k[0][0])):
        print(f"| {load} | {place} | {len(of['occupancy'])} | {' | '.join(f'{statistics.median(x):.2f}' for x in of.values())} |")

    alone = [{m: statistics.median(x) for m, x in of.items()} for (_, place), of in sorted(each_run.items()) if place == "alone"]
    header(f"{title}: rank correlation over the {len(alone)} loads alone", "event", "RDT", "Spearman's rho", "95 % interval")
    for event in PORTABLE:
        for rdt in RDT:
            rng, x, y = random.Random(1), [m[event] for m in alone], [m[rdt] for m in alone]
            samples = [[rng.randrange(len(alone)) for _ in alone] for _ in range(2000)]
            rho = sorted(v for i in samples if not math.isnan(v := spearman([x[j] for j in i], [y[j] for j in i])))
            low, high = (rho[round(q * (len(rho) - 1))] for q in (0.025, 0.975))
            print(f"| {event} | {rdt} | {spearman(x, y):.2f} | {low:.2f} to {high:.2f} |")

    # a change counts if no run beside the neighbor lies among the runs alone
    header(f"{title}: the change next to app05", "load", *measures)
    for load in sorted(load for load, place in each_run if place == "beside"):
        before, after = each_run[load, "alone"], each_run[load, "beside"]
        print(f"| {load} | {' | '.join('rises' if min(after[m]) > max(before[m]) else 'falls' if max(after[m]) < min(before[m]) else 'none' for m in measures)} |")


def link_speed(rows):
    header("Stream between two network namespaces: netp of v3.2, one value per run", "load", "speed that it divides by",
           "in Mbit/s", "netp, %", "bytes on the two interfaces, in % of that speed", "the same, MB/s", "speed of the stream, Mbit/s")
    for (load, case, speed), rs in groups(rows, "load", "case", "speed_mbit_per_s").items():
        share = ", ".join(f"{800 * x / float(speed):.2f}" for x in values(rs, "pair_mb_per_s"))
        print(f"| {load} | {case} | {speed} | {each(rs, 'netp', 2)} | {share} | {each(rs, 'pair_mb_per_s', 1)} | {each(rs, 'stream_mbit_per_s')} |")


def stall_monitor(rows):
    header("Script that ran next to v0.2: the whole host, one value per run", "load", "script", "operations/s",
           "CPU time in use, s", "context switches", "new processes", "time in which the script works, %")
    for (load, case), rs in sorted(groups(rows, "load", "case").items(), key=lambda k: (k[0][0], ("none", "published", "present").index(k[0][1]))):
        print(f"| {load} | {case} | {each(rs, 'ops_per_s')} | {each(rs, 'busy_cpu_s')} | {each(rs, 'context_switches')} | {each(rs, 'new_processes')} "
              f"| {each(rs, 'works_pct') if case != 'none' else '--'} |")


def stall_monitor_turns(rows):
    header("Script that ran next to v0.2, working and standing still in turns: the load while it works, one value per run", "load",
           "times without it", "instructions of the load while it works, 1e9/s", "without it, 1e9/s", "difference, %", "mean")
    for (load,), rs in groups(rows, "load").items():
        slower = values(rs, "difference_pct")
        print(f"| {load} | {each(rs, 'times_without_it')} | {each(rs, 'load_while_it_works', 1)} | {each(rs, 'load_without_it', 1)} "
              f"| {', '.join(f'{x:+.1f}' for x in slower) or '--'} | {f'{statistics.fmean(slower):+.1f}' if slower else '--'} |")


def guest_disk_runs(rows):
    header("Disk load in a guest under v3.3: what the profiler read, one run per case", "case", "flushes of the journal",
           "io controller", "samples of `blk`", "at 90 % or more", "at 5 % or less")
    for r in rows:
        print(f"| {r['case']} | {r['barrier']} | {r['io_controller']} | {r['blk_samples']} | {r['blk_at_90_or_more']} | {r['blk_at_5_or_less']} |")


STILL = 5          # the load stands still in a second in which its cgroup uses less CPU time than this, in % of one CPU


def still(rows, case):
    """The seconds of a case in which the load stands still, and those in which it works."""
    rs = [r for r in rows if r["case"] == case]
    return [r for r in rs if float(r["cgroup_cpu_pct"]) < STILL], [r for r in rs if float(r["cgroup_cpu_pct"]) >= STILL]


def share(rows, key, of=None):
    """Of the rows that have the value: the percentage in which it is above 0, or its sum in percent of that of another column."""
    have = [r for r in rows if r[key] != "--"]
    if not have:
        return None
    if of is None:
        return 100 * sum(float(r[key]) > 0 for r in have) / len(have)
    total = sum(float(r[of]) for r in have)
    return 100 * sum(float(r[key]) for r in have) / total if total else None


def guest_disk_seconds(rows):
    """The seconds of each run, and the rule of D71 on them."""
    show = lambda x, digits=0: "--" if x is None else f"{x:.{digits}f}"
    middle = lambda rs, key: statistics.median(values(rs, key)) if values(rs, key) else None
    header("Disk load in a guest under v3.3, second by second: medians over the seconds of each kind", "case", "the load", "seconds",
           "I/O pressure of the cgroup, %", "disk of the guest busy, %", "writes that ended", "requests on their way",
           "seconds in which a flush ended, %", "tasks of the load with the journal in their stack, %",
           "seconds with a thread of the guest's process in a sync call, %", "in a write call, %", "the disk of the host writes, MB/s")
    cases = list(groups(rows, "case"))
    for (case,) in cases:
        for name, rs in zip(("stands still", "works"), still(rows, case)):
            print(f"| {case} | {name} | {len(rs)} | {show(middle(rs, 'io_wait_pct'))} | {show(middle(rs, 'disk_busy_pct'))} | {show(middle(rs, 'writes_ended'))} "
                  f"| {show(middle(rs, 'on_the_way'))} | {show(share(rs, 'flushes_ended'))} | {show(share(rs, 'load_in_journal', 'load_tasks'))} "
                  f"| {show(share(rs, 'guest_threads_in_sync'))} | {show(share(rs, 'guest_threads_in_write'))} | {show(middle(rs, 'host_write_mb_per_s'))} |")
    header("Disk load in a guest: where the tasks of the load sleep while it stands still, task samples", "case", "function", "samples")
    for (case,) in cases:
        places = {}
        for r in still(rows, case)[0]:
            for item in r["load_sleeps_in"].split(","):
                name, _, n = item.rpartition(":")
                if name:
                    places[name] = places.get(name, 0) + int(n)
        for name, n in sorted(places.items(), key=lambda x: (-x[1], x[0]))[:4]:
            print(f"| {case} | {name} | {n} |")
    if ("as-run",) not in cases:
        return
    # The rule of D71, fixed before the runs
    stopped, _ = still(rows, "as-run")
    held = bool(stopped) and middle(stopped, "writes_ended") == 0 and (middle(stopped, "on_the_way") or 0) > 0
    journal, sync = share(stopped, "load_in_journal", "load_tasks"), share(stopped, "guest_threads_in_sync")
    part = lambda case: 100 * len(still(rows, case)[0]) / max(1, sum(len(x) for x in still(rows, case)))
    without = part("no-flush") if ("no-flush",) in cases else None
    flush = held and (journal or 0) > 50 and (sync or 0) > 50 and without is not None and without < part("as-run") / 3
    header("Disk load in a guest: the rule of D71", "question", "answer", "from")
    print(f"| requests held below the guest | {'yes' if held else 'no'} | while the load stands still as the campaign ran it, {len(stopped)} seconds: "
          f"writes that ended {show(middle(stopped, 'writes_ended'))}, requests on their way {show(middle(stopped, 'on_the_way'))} (medians) |")
    print(f"| held by the flush of the journal | {'yes' if flush else 'no'} | tasks of the load with the journal in their stack {show(journal)} %, "
          f"seconds with a thread of the guest's process in a sync call {show(sync)} %, seconds in which the load stands still "
          f"{show(part('as-run'))} % with flushes and {show(without)} % without |")
    # D75: what the rule did not foresee. This table was added after the runs were read, and the rule above is as D71 fixed it.
    header("Disk load in a guest: the counter of the requests on their way, the flushes of the disk of the guest and the pauses (D75, added after the runs were read)",
           "case", "seconds", "seconds with a request on its way", "most writes that ended in a second", "flushes that ended",
           "time of the flushes, s", "seconds in which the load stands still", "pauses", "longest pause, s", "pauses that end within the run",
           "of them, a flush ends in their last second or in the next one")
    for (case,) in cases:
        rs = [r for r in rows if r["case"] == case]
        stands = [float(r["cgroup_cpu_pct"]) < STILL for r in rs]
        flush = [r["flushes_ended"] != "--" and float(r["flushes_ended"]) > 0 for r in rs]
        starts = [i for i, x in enumerate(stands) if x and not (i and stands[i - 1])]
        pauses = [(i, next((j for j in range(i, len(rs)) if not stands[j]), len(rs))) for i in starts]          # first second, and the first one after it
        within = [(i, j) for i, j in pauses if j < len(rs)]
        print(f"| {case} | {len(rs)} | {sum(x > 0 for x in values(rs, 'on_the_way'))} | {max(values(rs, 'writes_ended'), default=0):.0f} "
              f"| {sum(values(rs, 'flushes_ended')):.0f} | {sum(values(rs, 'flush_ms')) / 1000:.1f} | {sum(stands)} | {len(pauses)} "
              f"| {max((j - i for i, j in pauses), default=0)} | {len(within)} | {sum(flush[j] or flush[j - 1] for i, j in within)} |")


def connection_table(rows, title="Network pair without a profiler, one value per run"):
    header(title, "case", "stress-ng", "size of the table",
           "connections that the kernel keeps, at most", "s until the table is full", "host busy, %",
           "host busy when the table is full, %", "time with less than 10 %, when the table is full, %")
    for (case, version, size), rs in groups(rows, "case", "stress_ng", "table_size").items():
        print(f"| {case} | {version} | {int(size):,} | {each(rs, 'most_connections')} | {each(rs, 'full_after_s')} "
              f"| {each(rs, 'busy_pct', 1)} | {each(rs, 'busy_when_full_pct', 1)} | {each(rs, 'still_pct')} |")


def connection_table_kernels(rows):
    for (kernel,), rs in groups(rows, "kernel").items():
        connection_table(rs, f"Network pair without a profiler, in a virtual machine with Linux {kernel}, one value per run")


def busy_cores(rows):
    counts = sorted({int(r["busy_cores"]) for r in rows})
    header("Clock of the processor against the number of busy cores of one socket, GHz", "limit, GHz",
           "deepest idle state", "load", *("1 core" if n == 1 else f"{n} cores" for n in counts))
    for (limit, idle, load), rs in groups(rows, "limit_khz", "deepest_idle", "load").items():
        clock = {int(r["busy_cores"]): r["clock_ghz"] for r in rs}
        print(f"| {int(limit) / 1e6:.2f} | {idle} | {load} | {' | '.join(clock.get(n, '--') for n in counts)} |")


def conference_defects(rows):
    header("Defects of the conference releases, one value per run (JSA article: Table S2, Section S2, items iii-b and xi; docs/ARTICLE-CORRECTIONS.md)",
           "defect", "load", "case", "variant", "release", "unit", "mean of the samples", "the same without the first one", "reference")
    names = lambda rs, key: ", ".join(dict.fromkeys(r[key] for r in rs))
    for (defect, load, case, unit), rs in groups(rows, "defect", "load", "case", "unit").items():
        digits = 1 if unit == "GB/s" else 2
        means = (", ".join(f"{statistics.fmean(series(r['samples'])[n:]):.{digits}f}" for r in rs) for n in (0, 1))
        print(f"| {defect} | {load} | {case} | {names(rs, 'variant')} | {names(rs, 'release')} | {unit} | {' | '.join(means)} "
              f"| {each(rs, 'reference', digits)} |")


def incus_rdt(rows):
    header("RDT for a load in an Incus container, median of the samples after the first (JSA article: Section S3)",
           "release", "variant", "mbw, %", "llcocc, %")
    for r in rows:
        print(f"| {r['release']} | {r['variant']} | {' | '.join(f'{statistics.median(series(r[k])[1:]):.1f}' for k in ('mbw_samples', 'llcocc_samples'))} |")


def sampled_events(rows):
    header("Cache events that v3.3 samples, up to v0.2.8: llcmr against a count of all of them in the same run (JSA article: Section S2, item xvi)",
           "load", "perf stat, %", "v3.3, median of the samples after the first, %", "lowest and highest of them, %",
           "v2.1, which counts all events, in the run before, %")
    for (load,), rs in groups(rows, "load").items():
        read = {r["variant"]: series(r["llcmr_samples"])[1:] for r in rs}
        counted = 100 * sum(values(rs, "cache_read_misses")) / sum(values(rs, "cache_reads"))        # of the one run that has it
        print(f"| {load} | {counted:.1f} | {statistics.median(read['v3.3']):.1f} | {min(read['v3.3']):.0f} to {max(read['v3.3']):.0f} "
              f"| {statistics.median(read['v2.1']):.1f} |")


def victims(rows):
    header("Victims on the second host, bare metal, next to app05 / alone, medians of the runs (JSA article: Sections 6.3.2 and S4)",
           "app05 on", "victim", "variant", "operations/s", "clock of the busy CPUs, GHz", "change of the clock", "busy CPUs")
    for (sockets, load, variant), rs in groups(rows, "sockets", "workload", "variant").items():
        beside, alone = ([statistics.median(values(x, k)) for k in ("operations_per_s", "clock_ghz", "busy_cpus")] for x in
                         ([r for r in rs if r["next_to"] != "none"], [r for r in rs if r["next_to"] == "none"]))
        print(f"| {PLACES[sockets]} | {load} | {variant} | {beside[0] / alone[0]:.2f} | {beside[1]:.2f} / {alone[1]:.2f} "
              f"| {percent(beside[1] / alone[1] - 1)} | {beside[2]:.1f} / {alone[2]:.1f} |")

    header("Workers of app07 that the kernel ended for lack of memory in these runs, per run, both variants (JSA article: Section S4)",
           "app05", "runs", "median", "lowest and highest")
    killed = {}
    for r in rows:
        if r["killed_workers"] != "--":
            killed.setdefault("none" if r["next_to"] == "none" else f"on {PLACES[r['sockets']]}", []).append(int(r["killed_workers"]))
    for place, n in killed.items():
        print(f"| {place} | {len(n)} | {statistics.median(n):g} | {min(n)} to {max(n)} |")


def memory(rows):
    header("Memory of the host used by another program before the network load, one line per round", "round", "used by",
           "free blocks of the kernel, GB", "cache misses, M/s", "blocks allocated, k/s", "misses to clear a block",
           "misses to clear blocks and to copy to the receiver, %")
    for r in rows:
        cells = ["--"] * 4
        if r["cache_misses_per_s"] != "--":
            misses, blocks, clear, copy = (float(r[k]) for k in ("cache_misses_per_s", "blocks_allocated_per_s", "clearing_blocks_pct",
                                                                 "copying_to_receiver_pct"))
            cells = [f"{misses / 1e6:.0f}", f"{blocks / 1e3:,.0f}", f"{misses * clear / 100 / blocks:.0f}", f"{clear + copy:.0f}"]
        print(f"| {r['round']} | {r['memory_used_by']} | {float(r['free_mb']) / 1024:.1f} | {' | '.join(cells)} |")


def states(misses, used):
    """The network load alone in each state of the host. used is memory-use.tsv, for the rounds
    that ran no profiler; in the others, its run of the load comes after those of the profilers."""
    after, found = "cache-misses-after-memory-use", {}
    alone = [(name, r) for name, rows in misses.items() if name != "cache-misses-32-cpus" for r in rows
             if (r["environment"], r["reference"], r["profiler"]) == ("bare", "with", "none")]
    rounds = {r["rep"] for name, r in alone if name == after}
    for name, r in alone + [(after, r) for r in used if r["round"] not in rounds]:
        if r["cache_misses_per_s"] != "--":
            state = "before the restart" if name == "cache-misses" else name.removeprefix("cache-misses-").replace("-", " ")
            by = f", {r['memory_used_by']}" if "memory_used_by" in r else ""
            found.setdefault(state + by, []).append(float(r["cache_misses_per_s"]) / 1e6)
    if "after restart" not in found:
        return
    header("Network load alone on bare metal, with the reference: its cache misses in each state of the host (JSA article: Section S2, item xvii)",
           "state", "runs", "median, M/s", "lowest and highest, M/s", "median / after the restart")
    for state, xs in found.items():
        print(f"| {state} | {len(xs)} | {statistics.median(xs):.0f} | {min(xs):.0f} to {max(xs):.0f} "
              f"| {statistics.median(xs) / statistics.median(found['after restart']):.1f} |")


def compare(rounds, key, one, other):
    """Environment -> the log of the ratio of two groups of runs, in each round that has them all."""
    logs = {}
    for (env, _), runs in rounds.items():
        sides = [[float(runs[x][key]) for x in side if x in runs and runs[x][key] != "--"] for side in (one, other)]
        if [len(x) for x in sides] == [len(one), len(other)]:
            a, b = (statistics.fmean(map(math.log, x)) for x in sides)
            logs.setdefault(env, []).append(a - b)
    return logs


def cache_misses(rows, name):
    if len({r["resctrl"] for r in rows}) > 1:
        sys.exit(f"{name}.tsv has runs with and without resctrl mounted: analyze them apart")
    title = "Network load" if name == "cache-misses" else f"Network load, {name.removeprefix('cache-misses-').replace('-', ' ')}"
    references = sorted({r["reference"] for r in rows})                                 # with, without
    environments = list(dict.fromkeys(r["environment"] for r in rows))
    rounds = {}                                         # (environment, repetition) -> (case, reference) -> run
    for r in rows:
        rounds.setdefault((r["environment"], r["rep"]), {})[r["profiler"], r["reference"]] = r

    header(f"{title}: median [range] over the runs, resctrl mounted: {rows[0]['resctrl']}", "reference", "environment",
           "profiler", "runs", *(f"{what}, {unit}" for what, _, unit, _ in OUTCOMES), "membw_est, GB/s", "llcmr, %")
    span = lambda xs: f"{statistics.median(xs):,.1f} [{min(xs):,.1f}, {max(xs):,.1f}]" if xs else "--"
    for (ref, env, case), rs in sorted(groups(rows, "reference", "environment", "profiler").items(),
                                       key=lambda k: (references.index(k[0][0]), environments.index(k[0][1]), CASES.index(k[0][2]))):
        cols = [span([x / scale for x in values(rs, key)]) for key, scale in
                (*((key, scale) for _, key, _, scale in OUTCOMES), ("profiler_membw_est", 1e3), ("profiler_llcmr", 1))]
        print(f"| {ref} | {env} | {case} | {len(rs)} | {' | '.join(cols)} |")

    cases = [c for c in CASES[1:] if any((c, "with") in runs for runs in rounds.values())]
    if any(r["cache_misses_per_s"] != "--" for r in rows if r["reference"] == "with"):
        header(f"{title}, each round: cache misses of the load alone, and the change in the other cases", "environment", "round",
               "alone, M/s", *cases)
        for (env, rep), runs in rounds.items():
            misses = {case: float(r["cache_misses_per_s"]) for (case, ref), r in runs.items() if ref == "with"}
            cells = (percent(misses[c] / misses["none"] - 1) if c in misses else "--" for c in cases)
            print(f"| {env} | {rep} | {misses['none'] / 1e6:,.0f} | {' | '.join(cells)} |")

    if max(sum(e == env for e, _ in rounds) for env in environments) < 2:
        print("\nOne round: too few to compare the cases.")
        return

    def line(what, key, one, other):
        logs = compare(rounds, key, one, other)
        every = sum(logs.values(), [])
        if len(every) < 2:
            return
        mean, half = statistics.fmean(every), T[min(len(every), len(T) + 1) - 2] * statistics.stdev(every) / math.sqrt(len(every))
        by_env = [percent(math.expm1(statistics.fmean(logs[e]))) if e in logs else "--" for e in environments]
        print(f"| {what} | {len(every)} | {percent(math.expm1(mean))} "
              f"| {percent(math.expm1(mean - half))} to {percent(math.expm1(mean + half))} | {' | '.join(by_env)} |")

    columns = ("rounds", "difference", "95 % interval", *(f"in {e}" for e in environments))
    for ref in references:
        for what, key, _, _ in OUTCOMES:
            if any(r[key] != "--" for r in rows if r["reference"] == ref):             # the misses are not known without it
                header(f"{title}, {ref} the reference: {what}", "comparison", *columns)
                for comparison, *sides in COMPARISONS:
                    line(comparison, key, *([(case, ref) for case in side] for side in sides))
    if len(references) == 2:
        header(f"{title}, no profiler: with the reference against without it", "measure", *columns)
        for what, key, _, _ in OUTCOMES:
            line(what, key, [("none", "with")], [("none", "without")])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("dir", nargs="?", default=READINGS)
    args = ap.parse_args()
    shows = {"incus-preemptions": incus, "network-preemptions": network, "reference-preemptions": reference,
             "disk-busy-time": disk, "socket-load": sockets, "memory-use": memory, "disk-reads": disk_reads,
             "portable-counters": portable, "link-speed": link_speed, "stall-monitor": stall_monitor,
             "stall-monitor-turns": stall_monitor_turns, "busy-cores": busy_cores, "connection-table": connection_table,
             "connection-table-kernels": connection_table_kernels, "conference-defects": conference_defects,
             "incus-rdt": incus_rdt, "sampled-cache-events": sampled_events, "second-host-runs": victims,
             "guest-disk-pauses": guest_disk_runs, "guest-disk-pauses-seconds": guest_disk_seconds}
    elsewhere = {"second-host-runs": VICTIMS} if os.path.realpath(args.dir) == os.path.realpath(READINGS) else {}
    tables = {name: rows for name in shows if (rows := table(elsewhere.get(name, args.dir), name))}
    misses = {name: rows for name in sorted(x[:-4] for x in os.listdir(args.dir) if x.startswith("cache-misses") and x.endswith(".tsv"))
              if (rows := table(args.dir, name))}
    if not tables and not misses:
        sys.exit(f"no table of the tests in {args.dir}")
    for name, rows in tables.items():
        shows[name](rows)
    states(misses, tables.get("memory-use", []))
    for name, rows in misses.items():
        cache_misses(rows, name)


if __name__ == "__main__":
    main()
