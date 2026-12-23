#!/usr/bin/env python3
"""helper.py -- what the tests of this directory need and a shell lacks.

  cpus                        shell variables with the CPUs of the test: one
                              thread of each of the first 16 cores of the
                              first socket for the load, its siblings, and the
                              last four cores of the last socket for the
                              profiler. Set a variable to choose others
  cookies CGROUP [--clear]    core-scheduling cookies below a cgroup: tasks,
                              tasks with a cookie, distinct cookies. --clear
                              removes them
  hold-cookie SECONDS         has a cookie of its own for this time, and sleeps
  median RUN.jsonl A B METRIC...
  mean RUN.jsonl A B METRIC...
                              each metric over the samples of a profiler,
                              without the first A and the last B
  ops RUN.log                 operations per second that stress-ng reports,
                              all stressors together
  rates L3 SECONDS            bytes per second that the socket with this L3
                              cache moves from and to the memory, by resctrl,
                              and context switches per second of the host,
                              over this time
  counts RUN.perf SOCKET A B EVENT...
                              counts per second of a socket, by perf stat -I
                              --per-socket, over the intervals that lie in
                              the seconds A to B, and the smallest share of
                              the time that a counter ran, in percent
"""

import ctypes
import json
import os
import re
import statistics
import subprocess
import sys
import time

# stress-ng: metrc: [pid] stressor  ops  real  usr  sys  ops/s (real)  ops/s (cpu)
METRIC_LINE = re.compile(r"\]\s+[a-z][\w-]*\s+\d+\s+[\d.]+\s+[\d.]+\s+[\d.]+\s+([\d.]+)\s+[\d.]+")
PR_SCHED_CORE, GET, CREATE, SHARE_TO, THREAD, THREAD_GROUP = 62, 0, 1, 2, 0, 1


def cpus(env=os.environ, table=None):
    """KEY=value lines for the shell, from lscpu -p=SOCKET,CORE,CPU,NODE."""
    if table is None:
        table = subprocess.run(["lscpu", "-p=SOCKET,CORE,CPU,NODE"], check=True, capture_output=True, text=True).stdout
    cores = {}
    for line in table.splitlines():
        if line and not line.startswith("#"):
            socket, core, cpu, node = (int(x or 0) for x in line.split(","))
            cores.setdefault((socket, core), []).append((cpu, node))
    cores = sorted((s, sorted(t)) for (s, _), t in cores.items())
    first, last = cores[0][0], cores[-1][0]
    load = [t for s, t in cores if s == first][:16]
    profiler = [t for s, t in cores if s == last][-4:]
    enough = len(load) == 16 and len(profiler) == 4 and not any(t in load for t in profiler)
    if not enough and not {"LOAD_CPUS", "SIBLINGS", "PROFILER_CPUS"} <= set(env):
        sys.exit("needs 16 cores for the load and four others for the profiler; "
                 "or set LOAD_CPUS, SIBLINGS and PROFILER_CPUS")
    chosen = {
        "LOAD_CPUS": ",".join(str(t[0][0]) for t in load),
        "SIBLINGS": " ".join(str(c) for t in load for c, _ in t[1:]),
        "PROFILER_CPUS": ",".join(map(str, sorted(c for t in profiler for c, _ in t))),
        "NODE": str(load[0][0][1]),
    }
    return "\n".join(f"{k}='{env.get(k, v)}'" for k, v in chosen.items())


def sched_core(*args):
    libc = ctypes.CDLL(None, use_errno=True)
    libc.prctl.argtypes = [ctypes.c_int] + [ctypes.c_ulong] * 4
    return libc.prctl(PR_SCHED_CORE, *args) == 0


def cookies(cgroup, clear=False):
    def cookie(pid):
        c = ctypes.c_uint64(0)
        return c.value if sched_core(GET, pid, THREAD, ctypes.addressof(c)) else None

    tasks = []
    for path, _, _ in os.walk(cgroup):
        try:
            with open(os.path.join(path, "cgroup.procs")) as fh:
                tasks += [int(x) for x in fh if int(x)]
        except OSError:
            pass
    if clear:
        if cookie(os.getpid()) != 0:
            sys.exit("this process has a cookie of its own, or the kernel has no core scheduling")
        for pid in tasks:
            sched_core(SHARE_TO, pid, THREAD_GROUP, 0)
    found = [c for c in map(cookie, tasks) if c is not None]
    return [len(found), sum(c != 0 for c in found), len({c for c in found if c})]


def hold_cookie(seconds):
    if not sched_core(CREATE, 0, THREAD_GROUP, 0):
        sys.exit("the kernel has no core scheduling")
    time.sleep(float(seconds))


def samples(path):
    """v3.3 writes "psp":12.5, and v2.1 "psp":{"v":12.5,"status":"ok"}."""
    out = []
    with open(path) as fh:
        for line in fh:
            if line.startswith("{"):
                d = json.loads(re.sub(r"(?<=:)\s*-?nan\b", "null", line))
                out.append({k: v.get("v") if isinstance(v, dict) else v for k, v in d.items()})
    return out


def summary(how, path, first, last, *metrics):
    s = samples(path)
    s = s[int(first):len(s) - int(last)]
    values = [[x[m] for x in s if x.get(m) is not None] for m in metrics]
    return [f"{how(v):.2f}" if v else "--" for v in values]


def ops(path):
    with open(path, errors="replace") as fh:
        found = [float(x) for x in METRIC_LINE.findall(fh.read())]
    return [f"{sum(found):.2f}" if found else "--"]


def memory_bytes(l3):
    """The root group of resctrl also counts for the monitoring groups below it."""
    try:
        with open(f"/sys/fs/resctrl/mon_data/mon_L3_{int(l3):02d}/mbm_total_bytes") as fh:
            return int(fh.read())
    except (OSError, ValueError):       # not mounted, or no such counter
        return None


def context_switches():
    with open("/proc/stat") as fh:
        return next(int(line.split()[1]) for line in fh if line.startswith("ctxt"))


def rates(l3, seconds):
    begin, before = time.monotonic(), (memory_bytes(l3), context_switches())
    time.sleep(float(seconds))
    after, length = (memory_bytes(l3), context_switches()), time.monotonic() - begin
    return ["--" if None in (x, y) else f"{(y - x) / length:.0f}" for x, y in zip(before, after)]


def counts(path, socket, first, last, *events):
    """1.000972946;S0;32;44626660;;cache-misses;4007807515;100.00;;"""
    total, running, times = dict.fromkeys(events, 0), [], [0.0]
    with open(path) as fh:
        for line in fh:
            c = line.strip().split(";")
            if len(c) < 8 or c[1] != socket or c[5] not in total:
                continue
            if float(c[0]) != times[-1]:
                times.append(float(c[0]))
            if times[-2] >= float(first) and times[-1] <= float(last) and c[3].isdigit():
                total[c[5]] += int(c[3])
                running.append(float(c[7]))
    inside = [y - x for x, y in zip(times, times[1:]) if x >= float(first) and y <= float(last)]
    if not running or len(running) != len(inside) * len(events):        # not all of them counted
        return ["--"] * (len(events) + 1)
    return [f"{total[e] / sum(inside):.0f}" for e in events] + [f"{min(running):.0f}"]


def main():
    what, *args = sys.argv[1:] or ["help"]
    if what == "cpus":
        print(cpus())
    elif what == "cookies" and args:
        print(*cookies(args[0], "--clear" in args), sep="\t")
    elif what == "hold-cookie" and args:
        hold_cookie(args[0])
    elif what in ("median", "mean") and len(args) > 3:
        print(*summary(statistics.median if what == "median" else statistics.fmean, *args), sep="\t")
    elif what in ("ops", "rates", "counts") and args:
        print(*{"ops": ops, "rates": rates, "counts": counts}[what](*args), sep="\t")
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
