# Tests for the causes of differences in the campaign

The campaign of the JSA article shows four differences that its own data do
not explain. The first five tests look for their causes. Each of them runs the
load of the campaign again and changes one thing at a time. The next two tests do
the same for two differences between the systems of the first study, the one of
the SBAC-PAD article. The last two are about what the metrics mean: `llcocc` next to
a program that reads files from a disk, and common events of the processor in the
place of RDT. D51 says which loads of the two studies read from the disk.

| Test | What the campaign shows | What the test changes | Answer |
| --- | --- | --- | --- |
| `incus-preemptions.sh` | in Incus, a load is preempted 60 to 1300 times per second more than on bare metal | the protection that Incus gives to each container | the protection is the cause |
| `reference-preemptions.sh` | at short intervals, a load that is hardly preempted reads more preemptions | the `perf stat` that the harness runs as its reference | the reference is the cause: it stops each busy CPU once per sample |
| `cache-misses.sh` | the network load has up to 1.5 times as many cache misses next to v3.3 as next to v2.1 | the profiler, parts of both variants, and the `perf stat` that the harness runs next to them | both variants: the cache counters that v2.1 opens for the cgroup of the load speed it up and lower its misses, and the samples that v3.3 took of the cache events up to v0.2.8 can add misses. How much each does depends on the state of the host |
| `memory-use.sh` | the same | what other programs did with the memory of the host before the load | it is part of that state: the load alone then has up to three times as many misses, probably because the kernel gives the network more memory that has left the cache |
| `network-preemptions.sh` | in k3s and Incus, the network load is preempted about twice as often as elsewhere | the network of the container, and a core-scheduling cookie elsewhere on the host | not found: a network stack of its own does not double the rate. One task with a cookie, anywhere on the host, divides it by three |
| `disk-busy-time.sh` | v2 reads `blk` at 99 % on the mixed disk load (app15) with kernel 5.15, and at 44 % with kernel 6.8 | the kernel | the kernel is the cause: 5.15 counts a whole clock tick as busy whenever a request starts in it |
| `socket-load.sh` | v2 reads `llcocc` at 96 % on the socket load (app11) with kernel 5.15, and at 38 % with kernel 6.8 | the kernel, and the version of stress-ng | both are causes: the load holds more of the cache on the older kernel, and also with the older stress-ng |
| `disk-reads.sh` | nothing. In use, `llcocc` of all programs together falls while one of them reads from a disk | whether the data come from the disk or from memory, with or without the page cache, and whether they are read, used or written | what a program reads from the disk and uses takes cache from the other programs, and the processor counts it for none. Through the page cache it takes most of it |
| `portable-counters.sh` | nothing. Without RDT, a profiler has only events that most processors count, such as the miss ratio of the cache | the load, alone and next to app05, with both kinds of counters at the same time | no event stands for the occupancy: when a neighbor takes cache, the occupancy falls and the miss ratio rises. All misses of the cache rank the loads as the bandwidth does |

[DECISIONS.md](../../DECISIONS.md) has the numbers and what follows from them:
D40 for the first tests, D46 for `memory-use.sh` and the second part of
`cache-misses.sh`, D43 for `disk-busy-time.sh`, D44 for `socket-load.sh`, D51 for
`disk-reads.sh`, and D53 for `portable-counters.sh`.

## The readings

`readings/` has one line per run, of 23, 24 and 26 December 2026. All but those of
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
a virtual machine. `disk-reads.sh` needs resctrl mounted, one NUMA node for each
socket, nothing else running on the host, and a directory with 6 GB free on the disk
to look at. `portable-counters.sh` needs the same, an Intel processor with the events that
it names, 16 cores in the first socket, and 40 GB free.
