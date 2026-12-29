# Details of the tests and readings of the article

This document belongs to the article "Interference Profiling in Containers and Virtual Machines with
IntP". It has the longer version of four sections of its supplementary material: the preemptions
under Incus and k3s (Section S3 there), the colocation results (S4), the real applications (S5), and
the dates of the runs (S7). The corrections of the profilers are in
[ARTICLE-CORRECTIONS.md](ARTICLE-CORRECTIONS.md). The *first host* is the one of the experiments of
June 2026, and the workloads have the names of the article.

## Preemptions under Incus and k3s

Outside the network workload, every workload is preempted 60 to 1300 times per second more under
Incus than on bare metal, under both variants. Incus asks the kernel to run on the two hardware
threads of a core, at the same time, only tasks of the same container, as a protection against
attacks between them. When the profiler or a service of the host wakes up on the second thread, the
kernel therefore stops the task of the container on the first one. The readings show this pattern:
for the streaming workload, about 1090 additional preemptions per second come with about 1080
additional dispatches onto an idle CPU (`idle_preempt`). The archive does not record this setting,
so the cause was tested on the 2x Xeon Silver 4514Y host, with 12 CPU-bound processes, each on one
thread of its own core, and 100 wake-ups per second on the other thread of each of these cores. A
container is preempted about 1230 times per second as Incus creates it, and 14 to 20 times with the
protection removed; the same processes outside a container are preempted 12 to 23 times. The
throughput is the same in the three cases. The preemption rate under Incus should therefore be
compared only with other readings under Incus.

The network workload shows a second difference: under both variants, it is preempted about twice as
often in k3s and Incus as in the other host environments. Its cause was not identified. In these two
environments, the container has a network stack of its own, whereas Docker and Podman ran on the
network of the host. On the 2x Xeon Silver 4514Y host, however, such a network stack changes the
rate of this workload by less than 15% on average. The same test shows how much the rate depends on
the state of the host: it decreases to about a third when a single process elsewhere on the host,
even an idle one, has the protection described above. The preemption rate of a network workload
should therefore be compared only between runs in the same environment, on a host in the same state.

## Colocation results

### Metrics that decrease

Some metrics decrease under colocation. On the host, the victim's `llcocc` decreases in 16 of 17
significant combinations and `psp` in 16 of 19, as expected when the aggressor occupies part of the
shared cache and the victim, which progresses more slowly, is preempted less often. The exceptions
are combinations with a baseline close to zero, where a decrease is difficult to measure: the
occupancy of `app10_search` is only about 6%, and the background preemption rate of
`app13_query_scan` is only 5 to 6.5 events/s. Other decreases are the following: `app07_ordering`
shows `membw_est` changes of −6 460 and −6 188 MB/s in the VM, and, under both variants on bare
metal and in Docker, `psi_io` decreases by 9 to 13.5 points for `app13_query_scan` and `psi_mem` by
3 to 4.5 points for `app07_ordering`. The `cpu` of `app01_ml_llc` decreases by 5 to 7.5 points in
every environment, about as much as its `schedlat` increases, because it does not run while it waits
for a CPU. On bare metal, the `membw_est` of `app13_query_scan` decreases under the C variant only
(Section S2 of the supplement, item (xvi)). Inside the VM, `psp` decreases for `app01_ml_llc` and
`app11_sort_net`. The remaining significant decreases are of one to three points: `cpu` for
`app07_ordering` in the VM and for `app11_sort_net` on the host, `llcmr` for `app13_query_scan` in
the VM, together with the `llcocc` that the C variant estimates from it, and `schedthr` for
`app10_search`, from 1 to 0%. The `idle_preempt` of the eBPF variant decreases in all seven
significant combinations. In the VM, the `blk` of `app13_query_scan` increases by 12 (C) and 5.5
points (eBPF). The victim's `mbw` decreases by 2 to 3 points for `app07_ordering` under both
variants (δ of −0.83 to −1.0), consistent with its `psi_mem`, while it increases for `app01_ml_llc`
and `app11_sort_net` (δ of 0.66 to 1.0; Section 6.3.2 of the article) and does not change
significantly for `app13_query_scan` on bare metal.

### Throughput of the victims

On bare metal, the workload logs record the operations that each victim completes. Relative to
running alone, the victims complete 0.38 (cache), 0.56 (network), 0.63 (CPU), 0.75 (memory), and
1.01 (disk) of the operations per second when colocated, under the C variant, and 0.37, 0.60, 0.63,
0.74, and 1.18 under the eBPF variant (medians of 12 repetitions). One minus each of these values is
the throughput loss in Table 9 of the article. Victim and aggressor have separate CPUs and share
cores: if CPUs i and i + 24 are the two threads of one core, as is usual (the archive does not
record it), eight of the 16 CPUs of the aggressor are on the cores of the victim. The counters are
consistent with this: per clock cycle, the CPU victim completes 20% fewer operations under
colocation, although it makes little use of the cache or the memory. The rest of its loss results
from the clock frequency, which decreases by 17 to 21% for all victims, from 3.0 to 2.4 GHz for the
CPU victim, because the aggressor keeps more CPUs busy.

### Victims on a second host

On the 2x Xeon Silver 4514Y host of Section 4.4 of the article, the same victims ran on bare metal
with the same aggressor in two placements, with three repetitions of 60 s each. On one processor,
where the two share the cache and the memory but no core, the victims complete 0.18 (cache), 0.59
(network), 0.99 (CPU), 0.56 (memory), and 0.96 (disk) of their operations per second alone under the
C variant, and 0.14, 0.59, 0.99, 0.56, and 0.95 under the eBPF variant. With the aggressor on the
other processor, all of them complete about 0.95 or more. The clock frequency of the CPUs of the
four CPU-active victims did not decrease in these runs. The cache victim loses more here than on the
first host, probably because stress-ng multiplies the size of its buffer by the number of processors
whose memory it may use: the buffer has 60 MB, twice the cache of one processor, so this victim
depends on the memory even when it runs alone. The loss of the CPU victim on the first host
therefore results from the shared cores and the clock frequency. Contention for the shared cache and
memory alone is sufficient to degrade the cache, memory, and network victims; on the first host, the
shared cores and the lower clock frequency increase this degradation. The values of the 120 runs are
in the code repository.

### Memory limit of the memory victim

The memory victim runs eight processes, and each keeps up to 65 536 allocations at a time, of random
sizes up to 2 GiB. The processes use only a small part of what they allocate, but this part grows
until it fills the 83 GiB of the guest. The kernel of the guest then terminates one of the
processes, and stress-ng restarts it. The console of the guest shows a median of 20 such events per
run when the victim is alone, under both variants, and 12.5 (C) and 13 (eBPF) under colocation, most
likely because the processes then need longer to fill the memory. These events do not explain the
decrease of `membw_est` by about 6 GB/s: the only colocated run without any of them reads 16.7 GB/s,
the median of its group, and the two runs of the victim alone with only five or six of them read
22.4 and 22.3 GB/s, against a median of 23.4. No process of any other workload was terminated.
Outside the VM, the same limit applies, with 8 GiB of additional swap, so the kernel most likely
terminated processes of this victim there as well; the archive does not record it. On the second
host, whose kernel log was kept, it did, on bare metal a median of 13 times per run alone, 7 times
with the aggressor on the same processor, and 14 times with it on the other. The throughput of the
victim is not reduced in the last case, so these events do not explain its loss in the second.

### Two throughput levels of the disk workload

The value of 1.18 does not indicate that colocation increases the throughput of the disk victim.
When it runs alone, this workload writes at one of two rates, about 1.3 or 2.7 GB/s, and can change
between them during a run. On bare metal, it spends more than a tenth of the time at the lower rate
in eight of the 12 solo runs under the eBPF variant, and in none under the C variant or under
colocation. In Docker, the lower rate appears in nearly all solo runs of both variants, and in seven
of the 12 of the C variant it takes more than half of the time, which is why the median `cpu` of
this workload reads 1% there and 3% on bare metal (Section 6.1.1 of the article). In that group, the
increases of `cpu`, `blk`, `mbw`, and `membw_est` under colocation also result in part from the
write rate of the disk: when only the runs at the higher rate are compared, `blk` does not change (δ
of 0.00 instead of 0.58) and the other three changes keep their sign. The cause of the two rates was
not identified. The `blk` of the eBPF variant reads 100% at both, so requests are pending all the
time, which points to the storage and not to the workload. Inside the VM, the rate varies from
second to second instead. There, the host counts 12 to 13% fewer bytes written per second under
colocation, so the increase of `psi_io` corresponds to a measured loss of throughput.

### Waiting time of the cache victim

Although victim and aggressor have separate CPUs, the cache victim waits for a CPU, also when it
runs alone. The cause is the workload: each of its 24 processes migrates to the next CPU in every
iteration, which is the default of this stress-ng stressor, and all of them go through the CPUs in
the same order. Several processes are therefore assigned to one CPU while other CPUs are idle. Under
colocation, this waiting time increases, and the CPU time decreases by the same amount.

### Baseline of the cache victim

The estimate of this victim when it runs alone differs between host and VM (Section 6.3.2 of the
article). Alone in the VM, `app01_ml_llc` reads a `membw_est` of 12 to 13 MB/s, against 107 to 135
MB/s on bare metal, and the host reference confirms that it generates few LLC misses there: about
0.16 GB/s host-wide, against 7.7 to 11.2 GB/s on bare metal. The most likely cause is that the VM
reports a 16 MiB L3 cache and stress-ng sizes its cache buffer to the reported cache. Under
colocation, the `membw_est` of the same victim increases by 2 787 to 3 266 MB/s in the VM and by 94
to 110 MB/s on the host, and `app11_sort_net` by 4 899 to 5 664 MB/s in the VM and by 908 to 3 204
MB/s on the host.

## Real applications and microservices

Using the real-application and microservice experiment sets, we count the resource classes (CPU,
memory, cache, disk, and network) in which an application shows non-negligible readings: at least 5%
for the CPU and cache metrics, 10% for the network metrics, 1% for the disk metrics, `mbw`, and
`psi_mem`, and 50 MB/s for `membw_est`. In containers, Redis affects two classes (cache and
network), data-caching four, web-search three, and in-memory-analytics three; DeathStarBench affects
four classes on the host. In the VM, the scripted count does not apply, because it requires the RDT
metrics; there, the profiles were inspected directly, and DeathStarBench also shows four classes.
Counts are taken from the eBPF variant, because the C variant's readings of these suites predate a
correction of its thread enumeration (Section S2 of the supplement); since the eBPF variant's `blk`
was a lower bound of the cgroup's IO service time (corrected in v0.2.3; the archived readings
predate it), the disk class may be undercounted. The count of web-search is close to a limit.
Relative to the 1 GbE interface instead of the 10 Gbit/s bridge (Section S2 of the supplement, item
(xiv)), its `netp` would be about 8% under the eBPF variant and 11% under the C variant, and from
10% on, the network counts as a fourth class. No other count changes, and every application still
affects at least two classes. The preemption rate also differs between the real applications, from
about 7 events/s for Redis and data-caching to about 850 for in-memory-analytics, 7 400 for
web-search, and 9 900 for DeathStarBench on bare metal. The last value combines two states: with a
single configuration, all repetitions of DeathStarBench on the host under the eBPF variant but one
stabilize at one of two load levels, with about 300 or 10 000 preemptions per second. The four
classes are present at both, and the cause was not identified.

The default loads of web-search and DeathStarBench left the 16-CPU share of the host almost idle.
Redis starts empty and runs under redis-benchmark (50 connections; `GET`, `SET`, and `INCR` on one
key each), data-caching and web-search under the clients of CloudSuite, and in-memory-analytics as a
batch job that runs in a loop; web-search was re-run with 128 Faban workers and a cycle time of 20
to 50 ms per worker, and DeathStarBench, which is profiled as one workload through a systemd slice
generated for each repetition, with wrk2 at a fixed rate of 4000 requests per second instead of 500.
Even so, the web-search profile in the VM shows only two classes, which we attribute to insufficient
load rather than to the loss of RDT: the workload reads 3% CPU against 33% on the host, no network
traffic, and almost no preemptions (4 against 7 425 events/s). This combination is excluded from the
class counts.

## Dates of the runs

Day of June 2026 and local time of the first host. Solo: the seven workloads of the cross-environment
set, each alone.

| Environment | Variant | Solo | Memory victim alone | Under colocation |
| --- | --- | --- | --- | --- |
| bare metal | C | 12, 19:46 to 23:08 | 13, 13:29 to 13:56 | 13, 16:31 to 19:01 |
| bare metal | eBPF | 10, 19:57 to 23:19 | 13, 13:59 to 14:26 | 13, 19:03 to 21:33 |
| Docker | C | 12, 23:11 to 13, 02:46 | 13, 14:28 to 14:55 | 13, 21:36 to 14, 00:04 |
| Docker | eBPF | 11, 02:59 to 06:34 | 13, 14:58 to 15:25 | 14, 00:06 to 02:34 |
| Podman | C | 13, 02:48 to 06:10 | -- | -- |
| Podman | eBPF | 11, 10:01 to 13:24 | -- | -- |
| Incus | C | 13, 06:13 to 09:38 | -- | -- |
| Incus | eBPF | 11, 16:54 to 20:20 | -- | -- |
| k3s | C | 13, 09:41 to 13:05 | -- | -- |
| k3s | eBPF | 11, 23:49 to 12, 03:14 | -- | -- |
| VM | C | 12, 03:16 to 06:58 | 13, 15:27 to 15:56 | 14, 02:37 to 05:27 |
| VM | eBPF | 12, 07:01 to 10:43 | 13, 15:59 to 16:28 | 14, 05:30 to 08:20 |
