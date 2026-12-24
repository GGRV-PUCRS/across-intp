# Tests for the causes of differences in the campaign

The campaign of the JSA article shows four differences that its own data do
not explain. Each of the first four tests looks for the cause of one of them. It
runs the load of the campaign again and changes one thing at a time. The last
two tests do the same for two differences between the systems of the first
study, the one of the SBAC-PAD article.

| Test | What the campaign shows | What the test changes | Answer |
| --- | --- | --- | --- |
| `incus-preemptions.sh` | in Incus, a load is preempted 60 to 1300 times per second more than on bare metal | the protection that Incus gives to each container | the protection is the cause |
| `reference-preemptions.sh` | at short intervals, a load that is hardly preempted reads more preemptions | the `perf stat` that the harness runs as its reference | the reference is the cause: it stops each busy CPU once per sample |
| `cache-misses.sh` | the network load has up to 1.5 times as many cache misses next to v3.3 as next to v2.1 | the profiler, parts of both variants, and the `perf stat` that the harness runs next to them | the cache counters that v2.1 opens for the cgroup of the load lower its misses |
| `network-preemptions.sh` | in k3s and Incus, the network load is preempted about twice as often as elsewhere | the network of the container, and a core-scheduling cookie elsewhere on the host | not found: a network stack of its own does not double the rate. One task with a cookie, anywhere on the host, divides it by three |
| `disk-busy-time.sh` | v2 reads `blk` at 99 % on the mixed disk load (app15) with kernel 5.15, and at 44 % with kernel 6.8 | the kernel | the kernel is the cause: 5.15 counts a whole clock tick as busy whenever a request starts in it |
| `socket-load.sh` | v2 reads `llcocc` at 96 % on the socket load (app11) with kernel 5.15, and at 38 % with kernel 6.8 | the kernel, and the version of stress-ng | both are causes: the load holds more of the cache on the older kernel, and also with the older stress-ng |

[DECISIONS.md](../../DECISIONS.md) has the numbers and what follows from them:
D40 for the first four tests, D43 and D44 for the last two.

## The readings

`readings/` has one line per run, of 23 and 24 December 2026. All but those of
`disk-busy-time.tsv` come from a host with two Xeon Silver 4514Y processors and
kernel 7.3.8. The profilers are those of v0.2.8, and stress-ng is 0.17.06, as in
the campaign. This prints the numbers that the texts quote:

```bash
python3 bench/analyze-cause-tests.py
```

A `--` stands for a value that the run does not have. `psp`, `idle_preempt`,
`cpu`, `membw_est` and `llcmr` are what the profiler reads, and the median of
the samples of the run unless the name says otherwise. The other columns come
from stress-ng, `perf stat`, resctrl and `/proc/stat`.

`cache-misses.tsv` has all cases of its test, three times on bare metal and three
in Docker. `cache-misses-32-cpus.tsv` has the load with one CPU for each of its 32
processes, without a profiler and next to each variant. The column `reference`
says if the `perf stat` of the harness ran too. The cache misses are known only
with it.

In every run of `incus-preemptions.tsv`, containers of Incus are on the host. On
the network of the host, app11 is therefore preempted much less often there than
in `network-preemptions.tsv`, and about as often as in its runs with a cookie.

`reference-preemptions.tsv` comes from an earlier version of its script. The
present one ran on the same day and gave the same answer. In the earlier one, the
load could use swap, and now it cannot: the `vm` workers of stress-ng in app05 at
times ask the kernel to page their memory out, which can stop the load for some
seconds. No median here shows it, but one mean does: `psp_mean` of the first run.

`disk-busy-time.tsv` comes from a virtual machine on a laptop, with 6 CPUs, 3 GB
of memory and a disk image in the memory of the laptop. The kernels are those of
Ubuntu 22.04 and 24.04, and nothing else changes between them. They took turns,
three times each. `busy_pct` is the time that the kernel counts as busy, and
`request_time_pct` the time that all requests took together.

`socket-load.tsv` has the same two kernels, each with the stress-ng of its
Ubuntu and with that of the other. Each kernel ran in a virtual machine on one
socket of the host, and both sockets ran at the same time (`node`).
`llc_occupancy_pct` is the share of the cache that the virtual machine held. In
the runs with a `sysctl`, that setting of the kernel was changed.

## Running a test

Each test takes a new directory for its results, and all but `disk-busy-time.sh`
need root:

```bash
sudo bench/cause-tests/cache-misses.sh /var/tmp/cache-misses
python3 bench/analyze-cause-tests.py /var/tmp/cache-misses
```

The first four need 20 cores, or the CPUs chosen by hand (see `common.sh`), and
nothing else running, not even an idle container of Incus: its protection changes
how often the network load is preempted anywhere on the host. `cache-misses.sh` also
uses Docker, and `incus-preemptions.sh` needs Incus, both with the images of
[bench/setup](../setup/README.md). The profilers are built from the tag of v0.2.8
and not from the tree, so that a later change of the code does not change the
test.

`disk-busy-time.sh` needs only stress-ng and a directory on the disk to look at.
It shows how the running kernel counts, so a comparison takes one run on each
kernel. `socket-load.sh` takes the kernels to compare as files, and boots them in
a virtual machine.
