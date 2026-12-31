# Tests for the causes of differences in the campaign

The campaign of the JSA article shows four differences that its own data do
not explain. The first five tests look for their causes. Each of them runs the
load of the campaign again and changes one thing at a time. The next five do the
same for the first study, the one of the SBAC-PAD article: two differences between
its systems, and three between its variants. `busy-cores.sh` is about the processor of a
host, and the next two are about what the metrics mean: `llcocc` next to a program that
reads files from a disk, and common events of the processor in the place of RDT. D51
says which loads of the two studies read from the disk. The last one, `guest-disk-pauses.sh`,
is about a load of the experiments of the second host (D63).

| Test | What the campaign shows | What the test changes | Answer |
| --- | --- | --- | --- |
| `incus-preemptions.sh` | in Incus, a load is preempted 60 to 1300 times per second more than on bare metal | the protection that Incus gives to each container | the protection is the cause |
| `reference-preemptions.sh` | at short intervals, a load that is hardly preempted reads more preemptions | the `perf stat` that the harness runs as its reference | the reference is the cause: it stops each busy CPU once per sample |
| `cache-misses.sh` | the network load has up to 1.5 times as many cache misses next to v3.3 as next to v2.1 | the profiler, parts of both variants, and the `perf stat` that the harness runs next to them | both variants: the cache counters that v2.1 opens for the cgroup of the load speed it up and lower its misses, and the samples that v3.3 took of the cache events up to v0.2.8 can add misses. How much each does depends on the state of the host |
| `memory-use.sh` | the same | what other programs did with the memory of the host before the load | it is part of that state: the load alone then has up to three times as many misses, probably because the kernel gives the network more memory that has left the cache |
| `network-preemptions.sh` | in k3s and Incus, the network load is preempted about twice as often as elsewhere | the network of the container, and a core-scheduling cookie elsewhere on the host | not found: a network stack of its own does not double the rate. One task with a cookie, anywhere on the host, divides it by three |
| `disk-busy-time.sh` | v2 reads `blk` at 99 % on the mixed disk load (app15) with kernel 5.15, and at 44 % with kernel 6.8 | the kernel | the kernel is the cause: 5.15 counts a whole clock tick as busy whenever a request starts in it |
| `socket-load.sh` | v2 reads `llcocc` at 96 % on the socket load (app11) with kernel 5.15, and at 38 % with kernel 6.8 | the kernel, and the version of stress-ng | both are causes: the load holds more of the cache on the older kernel, and also with the older stress-ng |
| `stall-monitor.sh` | next to v0.2, the CPU reference is 4.3 % slower, and the host is busy for 88 s of CPU time more and has more than a million context switches more | the script that the harness runs next to v0.2 only, as it was in the study and as it is now. No profiler runs | the script of the study takes about one CPU, and slows the load by about 3 % while it works. That of now takes 2 to 5 s of CPU time in a run of 50 s, instead of 42 to 48 s |
| `link-speed.sh` | on a stream between two network namespaces (app11b), v3.2 reads `netp` at 19 % and v2 at 96 % | the speed that v3.2 divides by | the speed is the cause: with the 10 Gbit/s that the interfaces of the pair report, v3.2 reads 19 %, and with the 1 Gbit/s that limits them, 100 % |
| `connection-table.sh` | the two loads of the network pair (`net_v_net`) stand still in every run of v0.2, and in none of the other variants | whether the kernel keeps the connections of the loads, the number of ports, and the version of stress-ng. No profiler runs | v0.2 is not the cause. The older stress-ng opens a connection for every round of messages, and the kernel keeps each one for two minutes after its end. The two loads together fill the table, and then the kernel drops new connections |
| `busy-cores.sh` | next to an aggressor, the clock of every victim falls by 17 to 21 % on bare metal | the number of busy cores in a socket, and a limit of the clock, on any host | it depends on the deep idle states. The host of the readings has them off, and the same 2.6 GHz with one busy core and with all of them. With them on, the clock falls from 3.4 to 2.6 GHz, and a limit at the base clock holds it |
| `disk-reads.sh` | nothing. In use, `llcocc` of all programs together falls while one of them reads from a disk | whether the data come from the disk or from memory, with or without the page cache, and whether they are read, used or written | what a program reads from the disk and uses takes cache from the other programs, and the processor counts it for none. Through the page cache it takes most of it |
| `portable-counters.sh` | nothing. Without RDT, a profiler has only events that most processors count, such as the miss ratio of the cache | the load, alone and next to app05, with both kinds of counters at the same time | no event stands for the occupancy: when a neighbor takes cache, the occupancy falls and the miss ratio rises. All misses of the cache rank the loads as the bandwidth does |
| `guest-disk-pauses.sh` | in a guest, v3.3 reads `blk` of the disk load (app13) at 0 in about half of the samples and at 100 % in the others, and v2.1 at 99 % in all | whether the journal of the guest asks its disk for flushes, and whether the cgroup of the load has the io controller; next to each run, what the disk of the guest, the tasks of the load and the process of the guest do in each second | not found by the rule of D71, because its counter of the requests on their way reads 0 in every second. The other readings point to the flushes of the journal: without them the load never stands still, and every pause ends when a flush ends (D75) |

[DECISIONS.md](../../DECISIONS.md) has the numbers and what follows from them:
D40 for the first tests, D46 for `memory-use.sh` and the second part of
`cache-misses.sh`, D43 for `disk-busy-time.sh`, D44 for `socket-load.sh`, D55 for
`stall-monitor.sh` and `link-speed.sh`, D57 and D58 for `connection-table.sh`, D56 for
`busy-cores.sh`, D51 for `disk-reads.sh`, D53 for `portable-counters.sh`, and D71 and D75
for `guest-disk-pauses.sh`. The checks
of the profilers, at the end of the next section, are in D25, D26 and D34 to D36, and in
C38 of [DECISIONS-container.md](../../docs/DECISIONS-container.md).

## The readings

`readings/` has one line per run, of 12, 23, 24, 26 and 28 December 2026. All but those
of `disk-busy-time.tsv` and `connection-table-kernels.tsv` come from a host with two Xeon
Silver 4514Y processors and kernel 7.3.8. The profilers are those of v0.2.8, and stress-ng is 0.17.06, as in
the campaign, but for the tests of 28 December and the checks of the profilers (below).
This prints the numbers that the texts quote:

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

The host had been running for ten days then. `cache-misses-after-restart.tsv` has
the test again after a restart, where the load alone has less than half of the
misses: on bare metal, with the reference, 8 s of warm-up and 20 s of counts.
Rounds 1 to 3 have the parts of the profilers. Rounds 4 to 7 have only the load
alone and v3.3, with the services of Docker and libvirt active in rounds 4 and 5,
and stopped in all others.

`cache-misses-after-memory-use.tsv` has eight rounds of `memory-use.sh`, some hours
after the restart, with the corrections of D45 in the profilers. Rounds 1 to 6 also
have v3.3 of v0.2.8. Rounds 13 and 14 have only the load alone and v3.3.
`memory-use.tsv` has the free memory of the kernel at the start of every round, and
where the misses of the load alone are in rounds 7 to 14. Rounds 7 to 12 have only
that run, right after the other program. In rounds 13 and 14 it is the last one.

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

`stall-monitor.tsv` has three runs of 50 s of each case, with stress-ng 0.20.01. The load
has 24 cores, as many as the host of the study had, with one worker on each of them at
most, and the script can use both threads of these cores. The kernel log has 8500 lines
that the test makes up. `works_pct` is the share of the time in which the script starts
processes. In the four runs of each load in `stall-monitor-turns.tsv`, the script of the
study is stopped and let go on every 3 s, without its own pauses. The table has the
instructions of the load, in 1e9 per second, while it works and without it, and compares
each time without it with the work just before and just after. Twice, something else held
back one of the 24 workers of the CPU load: for 13 s in run 1 next to the script of now,
and for 2 s in the last stop of the fourth run in turns.

`link-speed.tsv` has three runs of 10 s of each stream, with iperf 3.20 and the v3.2 of
v0.1.0. Three copies of it read the stream at the same time, and divide by three speeds.
`found` is the one that the profiler finds by itself, here that of a network card that
the stream does not use. `pair_mb_per_s` is what the counters of the two interfaces say.

`connection-table.tsv` has three runs of 60 s of each case, on all CPUs of the host, whose
table has the usual size (`table_size`). `most_connections` is how many the kernel kept at
most. `full_after_s` is the time from the start of the loads to its first message about a
full table. `busy_pct` and `busy_when_full_pct` say how busy the loads kept the host before
and after that, and `still_pct` in how many of the seconds after it they used less than
10 % of its CPU time. `connection-table-kernels.tsv` has the same test in two virtual
machines with 32 CPUs and Ubuntu 22.04, one with each kernel of the first study (`kernel`),
without the last case.

`busy-cores.tsv` has one run of 3 s for each number of cores, with stress-ng 0.20.01 and
turbo on: with the limit that the host has, 3.4 GHz, and with its base clock as the limit.
The test ran twice, with the idle states of the host as they are, and with its deep one
(C6) switched on for that time (`deepest_idle`). To switch it, write 0 or 1 to `disable`
of the state in `/sys/devices/system/cpu/cpu*/cpuidle/`.

`disk-reads.tsv` has ten runs of each case on each socket (`node`), in two series of
five on the same day. `read-and-use` was added for the second one (runs 6 to 10).
`counted_mb` is what the groups of resctrl have in the cache of that socket, all
together: the median of ten counts next to the case, with the lowest and the highest
one. `access_ns` is the time of one access of a neighbor that went through its data
again after a rest of 0.4 s: the median of five rests, with the shortest and the
longest one. `not_in_cache_ns` is the same time after a rest before which the
neighbor removed its data from the cache. Where the two are equal, nothing of its
data was left. In runs 2 and 7 of `read` on socket 0, right after a `write`, the disk
gave less than 1300 MB, and 6480 MB or more in the others. No profiler ran.

`portable-counters.tsv` has every load three times alone, and five loads three times
next to app05. Its runs counted for 10 s after 6 s of warm-up, and the script now does
so for 12 s after 8 s. The present names of the columns, and the column `seconds`, were
put in after the runs. The events are counts of the whole run, for the cgroup of the load.

`guest-disk-pauses.tsv` has one run of 60 s of each of the three cases, taken on 31 December
2026 after the runs of D70: how many samples of `blk` v3.3 wrote, and how many of them are at
90 % or more and at 5 % or less. `guest-disk-pauses-seconds.tsv` has one line for each of the
83 seconds of each run. In the guest: the CPU time and the I/O pressure of the cgroup of the
load, the counters of its disk (writes that ended, requests on their way, flushes that ended
and their time), how many tasks of the load ran or had the journal in their kernel stack, the
function in which most of the others slept, and the stack of the thread of the journal. On
the host: how many threads of the process of the guest were in a sync call or in a write, and
what the host wrote to its disk. The load stands still in a second in which its cgroup uses
less than 5 % of one CPU (D71). The counter of the requests on their way reads 0 in every
second, so the rule of D71 could not give a reason; the last table of the script, which D75
added after the runs, has the flushes and the pauses.

The readings of 23 to 26 December were taken with the default CPU frequency governor of
that host, `schedutil`. The harness sets it to `performance`, and the tests that depend on
the speed of a load do so since 28 December (`clock.sh`). `cache-misses-performance-governor.tsv`
has three rounds of the network load with it. They agree with the earlier ones, because the
default keeps busy CPUs at the same clock (D56).

### Checks of the profilers

The JSA article also quotes three checks from the same host that have no script here. Where
their load is stress-ng, it is 0.20.01. `release` names the code of the profiler. A column of
samples has one for each second, with a space between them.

`conference-defects.tsv` has the defects of Table S2 of the supplement, before and after their corrections, of
12 and 23 December. `reference` is what the kernel counted in the same run: the traffic of
the memory controllers by its own definition of the events, the busy time of the disk, the
cache events of the process, or the CPU time of the cgroup. The article quotes the means of
all samples, and for the ceiling and the CPU time those without the first one; the script
prints both.

The bandwidths in it are whole percents of 140.8 GB/s, the ceiling of that host. In the case
`encoding alone`, the events are right, but still those of the first socket only. v1.1 ran
before its correction with an option of v0.2.3, which names the memory controllers of this
host. The traffic that the kernel counted is divided by the 15 s of the test; the counters
ran for 15.01 s, so it is 0.1 % too high. In `blk`, v2 reads the whole disk, and v3.2 and
v3.3 only the requests of the target. ad34169 is a commit between v0.2.7 and v0.2.8.

`incus-rdt.tsv` has `mbw` and `llcocc` of six threads that read memory in one container of
Incus, on 23 December, for one release and variant after the other. v0.2.0 is the release of
the campaign. `llcocc` rises from sample to sample, because it counts only what the load has
brought into the cache since the profiler started.

`sampled-cache-events.tsv` has `llcmr` of three loads of the campaign, with its commands, on
23 December: 7 s next to v2.1, and then 7 s next to v3.3 and to a `perf stat` that counts
the same events of the cgroup, all of the time. The direct count is the ratio of the totals of
these 7 s, and the other columns are medians of the samples, which are lower for a load that comes
in bursts: the mean of the v3.3 samples of app11 is 32.7 %, against 19.9 %. An earlier run, in which
both profilers and `perf stat` shared the counters of the processor, is left out. It gave 31.7 %
against 19.2 %.

The victims of the campaign also ran on this host. Their 120 runs are in
[bench/plot/dissertation/](../plot/dissertation/README.md#the-two-tables), and the script
prints their speed, the clock, and how many workers of app07 the kernel ended.

## Running a test

Each test takes a new directory for its results, and all but `disk-busy-time.sh`
need root:

```bash
sudo bench/cause-tests/cache-misses.sh /var/tmp/cache-misses
python3 bench/analyze-cause-tests.py /var/tmp/cache-misses
```

The first five need 20 cores, or the CPUs chosen by hand (see `common.sh`), and
nothing else running, not even an idle container of Incus: its protection changes
how often the network load is preempted anywhere on the host. `cache-misses.sh` also
uses Docker, and `incus-preemptions.sh` needs Incus, both with the images of
[bench/setup](../setup/README.md). The profilers are built from the tag of v0.2.8
and not from the tree, so that a later change of the code does not change the
test. Only `memory-use.sh` takes those of the last commit, next to v0.2.8. `REF`
names another version. For a later one, leave out the case that needs a patch for
v0.2.8:

```bash
sudo REF=HEAD PLACES=bare CASES="none v2.1 v3.3" bench/cause-tests/cache-misses.sh /var/tmp/later
```

`disk-busy-time.sh` needs only stress-ng and a directory on the disk to look at.
It shows how the running kernel counts, so a comparison takes one run on each
kernel. `socket-load.sh` takes the kernels to compare as files, and boots them in
a virtual machine. `stall-monitor.sh` needs `perf`, version 2 of the cgroups, and the
`date` of GNU. `link-speed.sh` needs iperf3 and what the build of v3.2 needs, and makes
the network namespace of the harness for the time that it runs. Both take the code of
the first study from the tag of v0.1.0. `connection-table.sh` needs iptables and, as a file,
the stress-ng of Ubuntu 22.04. With that of Ubuntu 24.04, it also runs the last case, but
not on a system as old as Ubuntu 22.04, which lacks the C library for it. The
loads have a network of their own, and no setting of the host changes. `busy-cores.sh`
needs only `perf` and stress-ng, and runs on any host whose kernel shows the clock.
`disk-reads.sh` needs resctrl mounted, one NUMA node for each socket, nothing else
running on the host, and a directory with 6 GB free on the disk to look at.
`portable-counters.sh` needs the same, an Intel processor with the events that it names,
16 cores in the first socket, and 40 GB free.
