#!/usr/bin/env python3
"""watch-host.py -- samples the load of the host without touching the loads that are measured.

  watch-host.py --once SECONDS DIR       one window: prints it, and exits with 0 if the host is idle
                                         (up to 0.2 busy cores, and up to 2 % of use of the disk of DIR)
  watch-host.py OUT.tsv SECONDS DIR      one line per window, until it is stopped

Columns: UTC time, busy cores in all, those of the measurement (stress-ng, iperf3, profilers, qemu)
and those of the rest, load of 1 min, available memory (GiB), swap in use (MiB), /tmp in use (MiB),
use of the disk (%), and the three busiest processes of the rest."""
import os
import sys
import time

BENCH = ("stress-ng", "iperf3", "intp-", "qemu-system", "redis-server", "memtier", "vhost-", "kvm")
HZ = os.sysconf("SC_CLK_TCK")

def cpu():
    v = list(map(int, open("/proc/stat").readline().split()[1:9]))
    return sum(v), v[3] + v[4]

def procs():
    out = {}
    for p in os.listdir("/proc"):
        if not p.isdigit():
            continue
        try:
            s = open("/proc/%s/stat" % p).read()
            f = s[s.rindex(")") + 2:].split()
            out[p] = (s[s.index("(") + 1:s.rindex(")")], int(f[11]) + int(f[12]))
        except (OSError, ValueError):
            pass
    return out

_dev = os.stat(sys.argv[3]).st_dev
_mm = (os.major(_dev), os.minor(_dev))
def disk():
    for l in open("/proc/diskstats"):
        f = l.split()
        if (int(f[0]), int(f[1])) == _mm:
            return int(f[12])
    return 0

def mem():
    m = {}
    for l in open("/proc/meminfo"):
        k, v = l.split(":")
        m[k] = int(v.split()[0])
    return m["MemAvailable"] / 2**20, (m["SwapTotal"] - m["SwapFree"]) / 2**10

def tmp_mib():
    s = os.statvfs("/tmp")
    return (s.f_blocks - s.f_bfree) * s.f_frsize / 2**20

class Window:
    def __init__(self):
        self.t, self.i = cpu(); self.p = procs(); self.d = disk(); self.w = time.time()
    def close(self):
        t, i = cpu(); p = procs(); d = disk(); w = time.time(); dt = w - self.w
        total = ((t - self.t) - (i - self.i)) / HZ / dt
        bench = rest = 0.0; others = []
        me = str(os.getpid())
        for pid, (nm, tk) in p.items():
            if pid not in self.p or pid == me:
                continue
            c = (tk - self.p[pid][1]) / HZ / dt
            if c <= 0:
                continue
            if nm.startswith(BENCH):
                bench += c
            else:
                rest += c; others.append((c, nm, pid))
        util = (d - self.d) / (dt * 1000) * 100
        top = ",".join("%s[%s]=%.2f" % (nm, pid, c) for c, nm, pid in sorted(others, reverse=True)[:3])
        self.__init__()
        return total, bench, rest, util, top

if sys.argv[1] == "--once":
    j = Window(); time.sleep(float(sys.argv[2]))
    total, bench, rest, util, top = j.close()
    av, sw = mem()
    print("busy %.2f of %d cores | disk %.1f %% | swap %.0f MiB | /tmp %.0f MiB | busiest: %s"
          % (total, os.cpu_count(), util, sw, tmp_mib(), top or "none"))
    sys.exit(0 if total <= 0.2 and util <= 2 else 1)

out, period = sys.argv[1], float(sys.argv[2])
with open(out, "a", buffering=1) as f:
    if f.tell() == 0:
        f.write("utc\tbusy\tmeasurement\trest\tload1\tmem_available_gib\tswap_mib\ttmp_mib\tdisk_pct\ttop_rest\n")
    j = Window()
    while True:
        time.sleep(period)
        total, bench, rest, util, top = j.close()
        av, sw = mem()
        f.write("%s\t%.2f\t%.2f\t%.2f\t%s\t%.1f\t%.0f\t%.0f\t%.1f\t%s\n" % (
            time.strftime("%FT%TZ", time.gmtime()), total, bench, rest,
            open("/proc/loadavg").read().split()[0], av, sw, tmp_mib(), util, top))
