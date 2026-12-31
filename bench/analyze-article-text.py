#!/usr/bin/env python3
"""analyze-article-text.py -- numbers of the JSA article's text that come straight
from the archive: no figure, table or report of the repository has them.

Usage:
  bench/analyze-article-text.py <data_root>

<data_root> is the extracted archive, with final/ and superseded/. Each table
names the sections that quote it; those with an S are in the supplement. Runs
in provenance/excluded-runs.tsv are left out unless INTP_ALL_RUNS=1. A value is
the median over the runs of the median over the samples of a run, unless its
table says otherwise.
"""

import glob
import importlib.util
import os
import statistics
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import intp_metrics as M  # noqa: E402


def script(name):
    """Another script of this directory, as a module. The dashes in its name rule out a plain import."""
    spec = importlib.util.spec_from_file_location(name.replace("-", "_"), os.path.join(HERE, f"{name}.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


F, X = script("analyze-first-study"), script("analyze-cross-deployment")

HOST = {"bare": "bare metal", "container": "Docker", "container-podman": "Podman",
        "container-lxc": "Incus", "container-k8s": "k3s"}
VARIANTS = ("v2.1", "v3.3")
VICTIMS = ("app01_ml_llc", "app07_ordering", "app10_search", "app11_sort_net", "app13_query_scan")
NCPU = 48          # hardware threads of the testbed
LINE = 64          # bytes of a cache line
DISK = {"alone": ("solo", "app13_query_scan"), "next to app05": ("pairwise", "app13_query_scan__vs__app05_membw")}
SLOW = 1.8         # GB/s, between the two speeds of the disk (D55, item 5). Any limit from 1.6 to 1.9 gives the same counts on the host
# GB/s in 1 % of `mbw`. v2.1 divided by twelve channels instead of eight (Section S2, item iii-b)
MBW_GBS = {"v2.1": 1.5 * F.CEILING / 1e5, "v3.3": F.CEILING / 1e5}
med, mean = statistics.median, statistics.fmean


def runs(base, env, var, load, stage="solo"):
    return [d for d in sorted(glob.glob(f"{base}/{env}/{var}/{stage}/{load}/rep*")) if not M.excluded_rule(d)]


def values(dirs, metric):
    """The median of the samples of each run that has the metric."""
    return [s[metric] for s in map(M.rep_summary, dirs) if s.get(metric) is not None]


def value(base, env, var, load, metric):
    xs = values(runs(base, env, var, load), metric)
    return med(xs) if xs else None


def samples(rundir, metric):
    return [r[metric] for r in M.parse_capture(os.path.join(rundir, "portable.tsv")) if r.get(metric) is not None]


def capture_mean(rundir, metric):
    xs = samples(rundir, metric)
    return mean(xs) if xs else None


def busy_cpus(rundir):
    """How many CPUs are busy, and the cycles per second of one of them in GHz, from
    the host's counters, without the first ten samples and the last five."""
    with open(os.path.join(rundir, "groundtruth.tsv")) as fh:
        rows = [line.split("\t") for line in fh][1:]
    rows = [(float(r[1]), float(r[7])) for r in rows if "--" not in (r[1], r[7])][10:-5]
    busy = med(b for b, _ in rows) / 100 * NCPU
    return busy, med(c for _, c in rows) / 1e9 / busy


def clock_ghz(rundir):
    return busy_cpus(rundir)[1]


def table(title, *header):
    print(f"\n## {title}\n\n| {' | '.join(header)} |\n|{' --- |' * len(header)}")


def row(*cells):
    print("| " + " | ".join("--" if c is None else str(c) for c in cells) + " |")


def preemptions(base):
    envs = [*HOST, "vm-guest"]
    table("Preemptions against bare metal: difference per second and ratio (Section 6.2.4, Section S3)",
          "load", "variant", "metric", "bare metal", *(HOST.get(e, "VM") for e in envs[1:]))
    for load in M.discover_workloads(base, envs, VARIANTS):
        for var, metric in (("v2.1", "psp"), ("v3.3", "psp"), ("v3.3", "idle_preempt")):
            v = [value(base, e, var, load, metric) for e in envs]
            if v[0] is not None:
                row(load, var, metric, f"{v[0]:,.1f}",
                    *(None if x is None else f"{round(x - v[0]):+,}" + (f" ({x / v[0]:.2f}x)" if v[0] else "") for x in v[1:]))


def figure_2(xs, bare):
    """A mark of Figure 2 (a): the ratio of the medians, and its interval."""
    low, high = X._bootstrap_ratio_ci(xs, bare)
    return f"{med(xs) / med(bare):.2f} [{low:.2f}, {high:.2f}]" if med(bare) else None


def figure_4(xs, bare):
    """The difference of the medians, as Figure 4 writes it (plot/plot-fig2-3-4-6-8-jsa.py)."""
    d = med(xs) - med(bare)
    return f"{d / 1000:+.0f}k" if abs(d) >= 1e4 else f"{d / 1000:+.1f}k" if abs(d) >= 1e3 else f"{d:+.0f}"


def left_out(base):
    table("What the runs of provenance/excluded-runs.tsv change in Incus: `cpu` / bare metal in Figure 2 (a), and `psp` less bare metal in Figure 4 "
          "(Section S2 item x)", "variant", "load", "runs left out", "`cpu` with them", "without them", "`psp` with them", "without them")
    found = []
    for var in VARIANTS:
        for load in M.discover_workloads(base, ["container-lxc"], [var]):
            every, kept = sorted(glob.glob(f"{base}/container-lxc/{var}/solo/{load}/rep*")), runs(base, "container-lxc", var, load)
            if len(kept) == len(every):
                continue
            cells = []
            for metric, shown in (("cpu", figure_2), ("psp", figure_4)):
                with_them, without, bare = ([med(samples(d, metric)) for d in dirs] for dirs in (every, kept, runs(base, "bare", var, load)))
                cells += [shown(with_them, bare), shown(without, bare)]
            found.append((len(every) - len(kept), *cells))
            row(var, load, *found[-1])
    if found:
        n, cpu, cpu_kept, psp, psp_kept = zip(*found)
        row("both", f"{len(found)} cells", sum(n), None, f"{sum(a != b for a, b in zip(cpu, cpu_kept))} change",
            None, f"{sum(a != b for a, b in zip(psp, psp_kept))} change")


def network_load(base):
    table("app11, v3.3 / v2.1 (Section 6.2.3, Section S2 item xvii)", "environment", "`membw_est`", "LLC misses of the host")
    for env, name in HOST.items():
        if all(runs(base, env, v, "app11_sort_net") for v in VARIANTS):
            c, e = ([value(base, env, v, "app11_sort_net", m) for m in ("membw_est", "gt_llc_miss")] for v in VARIANTS)
            row(name, *(f"{y / x:.2f}" for x, y in zip(c, e)))


def network_rounds(base, earlier):
    """The runs of v2.1 were made twice, and the published ones are the second time."""
    table("app11 in each environment: `psp` / LLC misses of the host, M/s (Section 6.2.4, Section S3)",
          "environment", "v2.1, 10 and 11 June", "v2.1, 12 and 13 June", "v3.3, 10 to 12 June")
    for env, name in HOST.items():
        cells = []
        for root, var in ((earlier, "v2.1"), (base, "v2.1"), (base, "v3.3")):
            psp, misses = (value(root, env, var, "app11_sort_net", m) for m in ("psp", "gt_llc_miss"))
            cells.append(None if psp is None else f"{psp:,.0f} / {misses / 1e6:.0f}")
        if any(cells):
            row(name, *cells)


def disk_load(base):
    table("app13 alone: mean `membw_est` over the misses that the host counted (Section S2 item xvi)",
          "environment", *VARIANTS, "difference")
    for env, name in HOST.items():
        r = []
        for var in VARIANTS:
            dirs = runs(base, env, var, "app13_query_scan")
            if not dirs:
                break
            est = mean(capture_mean(d, "membw_est") for d in dirs)
            host = mean(mean(x["gt_llc_miss"] for x in M.parse_gt(f"{d}/groundtruth.tsv")
                             if x["gt_llc_miss"] is not None) for d in dirs)
            r.append(est * 1e6 / LINE / host)
        if len(r) == 2:
            row(name, *(f"{x:.3f}" for x in r), f"{100 * (r[1] / r[0] - 1):+.0f} %")


def disk_busy(base):
    table("app13 alone: `blk` of v3.3 on the host, mean of the samples, % (Section 7.4, Section S2 item xi)",
          "environment", "runs", "mean of the runs", "lowest and highest run")
    found = {name: [capture_mean(d, "blk") for d in runs(base, env, "v3.3", "app13_query_scan")] for env, name in HOST.items()}
    found["all of them"] = [x for xs in found.values() for x in xs]
    for name, xs in found.items():
        if xs:
            row(name, len(xs), f"{mean(xs):.1f}", f"{min(xs):.1f} to {max(xs):.1f}")


def throttling(quota, dedicated):
    table("`schedthr`, highest over both variants (Section 6.3.2)",
          "environment", "CPU quota, app16", "CPU quota, other loads", "dedicated CPUs, all loads")
    for env, name in HOST.items():
        v = {}
        for base in (quota, dedicated):
            for load in M.discover_workloads(base, [env], VARIANTS):
                xs = [x for var in VARIANTS if (x := value(base, env, var, load, "schedthr")) is not None]
                if xs:
                    v.setdefault((base, base == quota and load != "app16_cpu_oversub"), []).append(max(xs))
        row(name, *(f"{max(v[k]):.0f}" if k in v else None for k in ((quota, False), (quota, True), (dedicated, False))))


def clock(solo, pairs):
    table("Clock of the busy CPUs on bare metal, with both variants (Section S1)", "workload", "runs", "busy CPUs", "clock, GHz")
    found = []
    for base, stage, how in ((solo, "solo", "alone"), (pairs, "pairwise", "next to app05")):
        for load in {os.path.basename(p) for p in glob.glob(f"{base}/bare/*/{stage}/*")}:
            xs = [busy_cpus(d) for var in VARIANTS for d in runs(base, "bare", var, load, stage)]
            if xs:
                found.append((*(med(x) for x in zip(*xs)), f"{load.split('__')[0]}, {how}", len(xs)))
    for busy, ghz, name, n in sorted(found):
        row(name, n, f"{busy:.1f}", f"{ghz:.2f}")


def victims(base):
    table("Victims on bare metal, next to the aggressor / alone (Section 6.3.2, Section S4)",
          "victim", "variant", "operations/s", "clock of the busy CPUs, GHz", "operations per cycle")
    for load in VICTIMS:
        for var in VARIANTS:
            alone = runs(base, "bare", var, load)
            both = runs(base, "bare", var, f"{load}__vs__app05_membw", "pairwise")
            if not (alone and both):
                continue
            ops = [med(x for x in map(M.ops_per_second, d) if x) for d in (alone, both)]
            ghz = [med(map(clock_ghz, d)) for d in (alone, both)]
            speed, clock = ops[1] / ops[0], ghz[1] / ghz[0]
            row(load, var, f"{speed:.2f}", f"{ghz[1]:.2f} / {ghz[0]:.2f}", f"{speed / clock:.2f}")


def writes(rundir):
    """[(seconds, GB/s that the host writes to its disk)] for each interval, halved as in reads() (D51)."""
    with open(os.path.join(rundir, "groundtruth.tsv")) as fh:
        rows = [(float(r[0]), float(r[3]) * 2**20 / 2 / 1e9) for r in (line.split("\t") for line in list(fh)[1:])]
    return [(b - a, gb / (b - a)) for (a, _), (b, gb) in zip(rows, rows[1:])]


def over_time(intervals, what=float):
    """The mean of what(x) over the time of the intervals (seconds, x)."""
    return sum(s * what(x) for s, x in intervals) / sum(s for s, _ in intervals)


def slow_share(rundir):
    """The part of the time that the disk is at its lower speed."""
    return over_time(writes(rundir), lambda x: x < SLOW)


def disk_writes(base):
    table("app13: what the host writes to its disk, GB/s over the whole run (Section 6.3.2, Section S4)",
          "environment", "variant", "alone", "next to app05", "change")
    for env in ("bare", "container", "vm-guest"):
        for var in VARIANTS:
            rates = [[over_time(writes(d)) for d in runs(base, env, var, load, stage)] for stage, load in DISK.values()]
            if all(rates):
                alone, both = map(med, rates)
                row(HOST.get(env, "VM"), var, f"{alone:.2f}", f"{both:.2f}", f"{100 * (both / alone - 1):+.0f} %")


def disk_speeds(base):
    table(f"app13: the two speeds of the disk, the lower one below {SLOW} GB/s (Section S4)", "environment", "variant", "case", "runs",
          "at the lower speed for more than a tenth of the time", "for more than half", "changes of speed in the 120 s of a run",
          "median interval at the lower speed, GB/s", "at the higher speed", "`blk`, lowest and highest run")
    for env in ("bare", "container", "vm-guest"):
        for var in VARIANTS:
            for case, (stage, load) in DISK.items():
                dirs = runs(base, env, var, load, stage)
                if not dirs:
                    continue
                share, speeds, blk = [slow_share(d) for d in dirs], [[x for _, x in writes(d)] for d in dirs], values(dirs, "blk")
                changes = [sum((a < SLOW) != (b < SLOW) for a, b in zip(xs, xs[1:])) for xs in speeds]
                lower, higher = ([x for xs in speeds for x in xs if (x < SLOW) == slow] for slow in (True, False))
                row(HOST.get(env, "VM"), var, case, len(dirs), sum(x > .1 for x in share), sum(x > .5 for x in share), f"{med(changes):.0f}",
                    *(f"{med(xs):.1f}" if xs else None for xs in (lower, higher)), f"{min(blk):.0f} to {max(blk):.0f}")


def disk_faster_runs(base):
    """Seven of the runs alone are at the lower speed for most of the time, and none next to app05."""
    alone, both = (runs(base, "container", "v2.1", load, stage) for stage, load in DISK.values())
    faster = [d for d in alone if slow_share(d) <= .5]
    if both and faster:
        table("app13 in Docker under v2.1, next to app05 against alone: Cliff's delta (Section S4)", "metric",
              f"all {len(alone)} runs alone", f"the {len(faster)} at the higher speed for half of the time or more")
        for m in ("cpu", "blk", "mbw", "membw_est"):
            row(f"`{m}`", *(f"{M.cliffs_delta(values(both, m), values(dirs, m)):+.2f}" for dirs in (alone, faster)))


def interval(base):
    table("`psp` of app05 against the sampling interval (Section 6.4.2)", "environment", "variant", "interval, ms",
          "median of the samples", "mean of the samples", "mean less one per sample and busy CPU")
    for env, name in (("bare", "bare metal"), ("container", "Docker"), ("vm-guest", "VM")):
        for var in VARIANTS:
            for d in sorted(glob.glob(f"{base}/cadence-*ms")):
                ms, dirs = int(d[-6:-2]), runs(d, env, var, "app05_streaming")
                if not dirs:
                    continue
                m, busy = med(capture_mean(x, "psp") for x in dirs), value(d, env, var, "app05_streaming", "cpu")
                row(name, var, ms, f"{med(values(dirs, 'psp')):.0f}", f"{m:.0f}",
                    None if env == "vm-guest" else f"{m - busy / 100 * NCPU * 1000 / ms:.0f}")


def dsb(base):
    table("`psp` of DeathStarBench in each run (Section S5)", "environment", "variant", "runs, in order of `psp`")
    for env in ("bare", "container"):
        for var in VARIANTS:
            xs = sorted(values(runs(base, env, var, "app22_dsb_socialnet"), "psp"))
            if xs:
                row(HOST[env], var, ", ".join(f"{x:,.0f}" for x in xs))


def traffic(rundir):
    """Bytes per second on the interfaces of the host, without loopback."""
    with open(os.path.join(rundir, "groundtruth.tsv")) as fh:
        rows = [line.split("\t") for line in fh][1:]
    return med((float(b[4]) + float(b[5])) * 2**20 / (float(b[0]) - float(a[0])) for a, b in zip(rows, rows[1:]))


def network(*bases):
    table("Network metrics of the real applications (Section S5; Section S2, items (xiv) and (xv)). The `netp` of v2.1 is the "
          "traffic of the same interfaces as the host's; `nets` is that of the whole host in v2.1, and the cgroup's part in v3.3",
          "load", "environment", "variant", "traffic of the host, % of 10 Gbit/s", "`netp`, mean of the samples",
          "lowest and highest run", "`nets`")
    envs = ("bare", "container", "vm-guest")
    for base in bases:
        for load in M.discover_workloads(base, envs, VARIANTS):
            for env in envs:
                for var in VARIANTS:
                    dirs = runs(base, env, var, load)
                    if dirs:
                        netp = [capture_mean(d, "netp") for d in dirs]
                        host = None if env == "vm-guest" else f"{med(map(traffic, dirs)) / 1.25e9 * 100:.2f}"
                        row(load, HOST.get(env, "VM"), var, host, f"{med(netp):.2f}", f"{min(netp):.1f} to {max(netp):.1f}",
                            f"{med(values(dirs, 'nets')):.0f}")


def web_search(base):
    table("Web-search in the VM, app20: the metrics that would show contention for the CPU, % (Section S2, open findings)", "variant", "metric",
          "runs", "with a median of 0", "samples above 0", "highest sample")
    for var in VARIANTS:
        for metric in ("steal", "schedlat", "schedthr"):
            each = [samples(d, metric) for d in runs(base, "vm-guest", var, "app20_cs_websearch")]
            if each and all(each):
                row(var, metric, len(each), sum(med(xs) == 0 for xs in each),
                    f"{sum(x > 0 for xs in each for x in xs)} of {sum(map(len, each)):,}", f"{max(map(max, each)):.0f}")


def stream_rate(base):
    table("app05 alone on bare metal: `mbw` against the rate that stress-ng reports for its STREAM kernels (Section 7.4)", "variant", "runs",
          "STREAM kernels, GB/s", "lowest and highest run", "`mbw`, GB/s", "`mbw` / STREAM kernels")
    for var in VARIANTS:
        each = [(F.own_bandwidth(d) / 1000, M.rep_summary(d)["mbw"] * MBW_GBS[var]) for d in runs(base, "bare", var, "app05_streaming")]
        if each and all(own for own, _ in each):
            own, mbw = zip(*each)
            row(var, len(each), f"{med(own):.1f}", f"{min(own):.1f} to {max(own):.1f}", f"{med(mbw):.1f}", f"{med(b / a for a, b in each):.2f}")


def reads(rundir):
    """Bytes per second that the host reads from its disk and from its memory. Up to v0.3.0 the
    harness added up the disk and its partition, so the disk has half of what it wrote (D51).
    The misses of a line are those of one second of perf, and the lines are further apart."""
    with open(os.path.join(rundir, "groundtruth.tsv")) as fh:
        rows = [line.split("\t") for line in fh][1:]
    time = float(rows[-1][0]) - float(rows[0][0])
    return (sum(float(r[2]) for r in rows[1:]) * 2**20 / 2 / time,
            mean(float(r[9]) for r in rows[1:] if r[9] != "--") * LINE)


def disk_reads(*bases):
    table("Loads that read 0.1 MB/s or more from the disk in the median run (Section 7.4)", "load", "environment", "variant",
          "from the disk, MB/s", "from memory, GB/s", "memory / disk, lowest run")
    envs = [*HOST, "vm-guest"]
    for base in bases:
        for stage in ("solo", "pairwise"):
            for load in M.discover_workloads(base, envs, VARIANTS, stage):
                for env in envs:
                    for var in VARIANTS:
                        rates = [reads(d) for d in runs(base, env, var, load, stage)]
                        if rates and med(d for d, _ in rates) >= 1e5:
                            row(load, HOST.get(env, "VM"), var, *(f"{med(x) / u:.1f}" for x, u in zip(zip(*rates), (1e6, 1e9))),
                                f"{min(m / d for d, m in rates if d):,.0f}")


def main():
    if len(sys.argv) != 2 or not os.path.isdir(f"{sys.argv[1]}/final"):
        sys.exit(__doc__)
    root = sys.argv[1].rstrip("/")
    tier_a, pairs = f"{root}/final/01-tier-a-cross-deployment", f"{root}/final/02-w5-colocation"
    preemptions(tier_a)
    left_out(tier_a)
    network_load(tier_a)
    network_rounds(tier_a, f"{root}/superseded/p2-15metric-xdeploy-1of3-prerun-banked")
    disk_load(tier_a)
    disk_busy(tier_a)
    throttling(f"{root}/superseded/p2-15metric-xdeploy", tier_a)
    clock(tier_a, pairs)
    victims(pairs)
    disk_writes(pairs)
    disk_speeds(pairs)
    disk_faster_runs(pairs)
    interval(f"{root}/final/03-cadence-sweep")
    dsb(f"{root}/final/05-tier-c-dsb")
    network(f"{root}/final/04-tier-b-realapps", f"{root}/final/05-tier-c-dsb")
    web_search(f"{root}/final/04-tier-b-realapps")
    stream_rate(tier_a)
    disk_reads(tier_a, pairs, *(f"{root}/final/{t}" for t in ("04-tier-b-realapps", "05-tier-c-dsb")))


if __name__ == "__main__":
    main()
