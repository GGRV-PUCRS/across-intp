# Corrections of the profilers and their effect on the published readings

This document belongs to the article "Interference Profiling in Containers and Virtual Machines with
IntP" and its supplementary material, which has the summary (Section S2 and Table S1 there). It has
three parts:

1. [every correction and open finding that concerns the readings of the article](#1-corrections-and-open-findings);
2. [what the defects of the conference releases change in the results of the conference paper](#2-effect-on-the-results-of-the-conference-paper);
3. [what each release of this repository changed](#3-releases).

The article has two hosts. The *first host* is the one of the conference paper (decommissioned after
the experiments of June 2026), and the *second host* has two Intel Xeon Silver 4514Y processors. The
*C variant* is `variants/v2.1-c-abi-cgroup`, and the *eBPF variant* is
`variants/v3.3-ebpf-core-cgroup`. The releases of the conference paper are intp-baseline (`v0.2`),
stap-modern (`v1.1`), C-ABI (`v2`) and eBPF-CORE (`v3.2`). The names of the workloads and of the
sets of experiments are those of the article. The scripts that print the numbers are listed in the
[README](../README.md#figure-and-table-map).

## 1. Corrections and open findings

| Item | Variant | Affected | Disposition | Re-measured |
| --- | --- | --- | --- | --- |
| **Corrections during the experiments** |  |  |  |  |
| (i) socket-wide scope of `mbw` | C | `mbw`, all earlier rows | invalidated and replaced | yes (420 runs) |
| (ii) attribution fallback to root group | C | `llcocc` in Incus | removed; no valid reading in Incus, see (v) | yes |
| (iii) `mbw` normalization ceiling | eBPF | `mbw`, cross-environment runs; colocation changes | 0.151 correction before comparison | n/a |
| (iv) loopback `netp` not visible | C | `netp`, synthetic workloads | structural; reported | n/a |
| **Correction after the experiments (release v0.2.1)** |  |  |  |  |
| (v) thread and subtree enumeration | C | `schedlat`, `psp`, `mbw`, `llcocc`; app19 to app22; `mbw`, `llcocc` in Incus | fixed; cells masked | no |
| **Corrections after the publication of the conference paper (releases v0.2.3 to v0.4.0)** |  |  |  |  |
| (iii-b) auto-detected `mbw` ceiling 1.5 times too high | C | `mbw` scale | read as 1.5 times; figures not rescaled | no |
| (x) profiler attached to the init scope | both | 15 of 168 Incus single-workload runs | excluded; figures regenerated | no |
| (xviii) profiler without a target | C | 75 of the 250 runs of an earlier reference set | excluded; figure regenerated | no |
| (xi) block request attributed at completion | eBPF | `blk` | corrected; archived readings outside the VM near 100% | no |
| (xii) tasks joining a cgroup not enrolled | both | `mbw`, `llcocc` | corrected; no archived run affected | no |
| (xiii) `llcocc` estimate window | C | `llcocc` in the VM | reconstructed from `llcmr` | no |
| **Findings reported in the article** |  |  |  |  |
| (vi) CPU time recorded only when a task leaves the CPU | eBPF | `cpu` in the VM | reported; corrected in v0.2.4 | no |
| **Open findings** |  |  |  |  |
| (vii) aggressor counted in the victim (VM) | both | `membw_est` in the VM | excluded by configuration and data (article, Section 6.3.2) | n/a |
| (viii) insufficient load, web-search in VM | both | app20 in the VM | excluded from aggregate | n/a |
| (ix) host reference for the VM | both | correlations in the VM | indicative only | n/a |
| (xiv) `netp` relative to a 10 Gbit/s bridge on the host, and to a varying interface in the VM | both | `netp`; network class of web-search | bounded: one class at most | n/a |
| (xv) veth and bridge bytes counted more than once in the `nets` denominator, loopback bytes not at all; network time of the host limited to 100% | eBPF | `nets` | loopback and limit corrected in v0.3.0; no class count changes | n/a |
| (xvi) cache events lost at high rates | eBPF | `llcmr`, `membw_est` on the host; app11, app13, and app17 | reported; corrected in v0.3.0; no conclusion affected | no |
| (xvii) throughput and cache misses of the network workload differ between the variants | both | overhead, `membw_est`; app11 | reported; misses added by the eBPF variant corrected in v0.3.0; cost on this workload measured on the second host | n/a |

*Re-measured* says whether the affected runs were repeated after the correction.

The table lists every correction that concerns the readings of the article and every finding left
open, with the metrics and runs that it affects. The defects of the conference releases are in
Section 4.4 of the article, in Table S2 of the supplement, and in part 2. Longer descriptions of
other readings are in [ARTICLE-DETAILS.md](ARTICLE-DETAILS.md). The limit of `llcocc` for workloads that read from disk is
described in Section 7.4 of the article.

### Corrections during the experiments

Three corrections were applied while the experiment sets ran, and one structural limit was found.

#### (i) `mbw` of the C variant was that of the whole socket

The memory-controller counters used by the C variant for `mbw` count traffic for the whole socket,
so the per-cgroup `mbw` of the C variant was system-wide; all earlier `mbw` rows of the C variant
were discarded and replaced by a rerun of 420 runs, and both versions of the results are kept; the
84 of these runs that use Incus still have no valid reading (item (v)).

#### (ii) The C variant read the whole host when it found no tasks

When the C variant could not assign the tasks of a container to a monitoring group, it read the
whole host instead. This happened under Incus and was most visible in the cache occupancy of
`app10_search`. The substitution was removed before the rerun of item (i); its cause was corrected
only after the experiments (item (v) and Section S3 of the supplement).

#### (iii) `mbw` of the eBPF variant was relative to another ceiling

In the cross-environment experiment set, the eBPF variant's `mbw` values were normalized by 42,656
MB/s, a DDR4 default of the harness recorded when memory detection failed, whereas the audited
ceiling of this host is 281,600 MB/s (4400 MT/s, 64 bits, 8 channels); all later runs used the
audited ceiling. Every `mbw` value of the affected runs is multiplied by 42 656/281 600 ≈ 0.151
before any comparison. Within the cross-environment set a constant factor cancels in the ratios to
bare metal and in the normalization per metric, but the colocation set reuses those runs as its solo
reference for colocated runs measured on the audited ceiling, so without the factor every colocation
change of the eBPF variant's `mbw` came out negative. The archived data keep the raw values; the
analysis scripts of release v0.2.2 and later apply the factor from a provenance table, and the
colocation table archived with the data predates this step.

#### (iv) `netp` and traffic on loopback

The synthetic network workloads use loopback, which the C variant does not observe, so `netp` never
responds to them under the C variant; with traffic on a real interface, the C variant reports it,
for example 94, 94, and 99% for data-caching on bare metal, in Docker, and in the VM. The eBPF
variant counts loopback traffic too, once when it leaves and once when it arrives. From release
v0.3.0 on, it leaves this traffic out of `netp`, as the C variant does.

### Correction after the experiments

Two further defects of the C variant were found while analyzing the real-application and
microservice results, and were corrected in release v0.2.1 without repeating the affected runs.
First, `schedlat` and `psp` read the scheduler statistics of the main thread only, because
`/proc/<pid>/schedstat` and the context-switch counters of `/proc/<pid>/status` describe one task,
so the worker threads of multi-threaded servers were not counted; the same functions computed the
difference per interval over a sum of per-task counters, so a terminating task could reset an
interval to zero. Second, enrollment in the monitoring groups read only the process list of the
target cgroup, and the compose-based suites target a parent slice whose own process list is empty
under the rules of cgroup v2, so `mbw` and `llcocc` read zero on the host for app19 to app22. Incus
also places the workload below the cgroup that the profiler targets, so both metrics read zero there
for every workload (Section S3 of the supplement). The correction enumerates the threads of the
whole cgroup subtree with a baseline per thread, and enrolls the subtree recursively from the first
sample. In integration tests on a target with 8 threads on 2 CPUs of a 20-CPU host, the corrected
version reads `schedlat` at 30.0%, the expected value for six permanently waiting threads on 20
CPUs, and `psp` at about 700 events/s, where the earlier version reads 0 and 0. Threads that end
between two samples are still not seen. From release v0.3.0 on, a sample has no value when more than
5% of the CPU time of the target was spent in such threads, and the eBPF variant is the one to use
for a workload with many short threads. The corrected version adds one read per thread and sample,
about 0.7% of one core for a target with 501 threads in development tests, so the overhead results of
the article (Section 6.4.1) do not cover targets with many threads. The eBPF variant is not
affected and, outside Incus, neither are the synthetic workloads and the colocation victims, since
each stress-ng worker is a single-threaded process targeted through its own cgroup; no conclusion of
the article depends on the earlier readings.

### Corrections after the publication of the conference paper

An audit of the measurement code after the conference paper found further defects; none changes the
conclusions of this article.

#### (iii-b) The ceiling of the C variant was 1.5 times too high

The C variant normalized `mbw` by an auto-detected ceiling 1.5 times too high, because it counted
the four free-running units of the memory controllers as channels, twelve instead of eight. On the
same counter, it reads on average 0.61 to 0.72 of the eBPF variant's value in the colocation pairs
and in the streaming workload alone, on bare metal and in Docker; on the 2x Xeon Silver 4514Y host,
under a streaming load, the C variant of release v0.2.2 reads 13.0% with the ceiling it detects and
20.1% with the ceiling given to the eBPF variant, which reads 19.9%. Its `mbw` values and point
differences should therefore be read as 1.5 times those shown, while signs, effect sizes, and
rankings are unchanged; the figures are not rescaled, and the bytes per second it reads are correct.

#### (x) Runs under Incus whose profiler watched systemd

The harness read the cgroup of an Incus container from the container's init process. When that read
came after systemd had moved itself into the container's init scope, the profiler was attached to
that scope alone and measured only systemd, with every metric close to zero, except the `blk` of the
C variant, which then reads the whole disk. This affected 15 of the 168 single-workload Incus
repetitions of the cross-environment experiment set (one or two of 12 in each of 11 cells). These
repetitions are excluded from the analysis through a provenance table of release v0.2.4 that lists
them; v0.4.0 adds 2 of the earlier 250 runs, which moves their lowest CPU ratio from 0.90 to 0.93,
and 16 of the earlier 864, without an effect on the correlations. Each archived run on the host
records, in the first line of its output, the cgroup the profiler was attached to, so the list can
be checked against the data, and the figures can be regenerated with or without the exclusion. The
harness of the same release attaches the profiler to the top-level cgroup of the container. The
exclusion moves the lower end of the CPU agreement with the host reference from 0.92 to 0.91;
changes two Incus marks of the C variant in panel (a) of the CPU agreement figure of the article and
single points of its panel (b), six values in the Incus column of its preemption figure, and the
Kruskal-Wallis results of `fig_anomaly.pdf`, without changing any significance level.

#### (xviii) Runs of the C variant without a target

The earlier reference set of 250 runs was made on 3 June 2026 with a harness that gave the C variant
no target in Docker, Podman, and k3s. In these 75 runs, the variant measured the whole system: the
first line of the output says `scope=system-wide`, `cpu` comes from `/proc/stat`, and `llcmr` from
the cache events of CPU 0 alone. The comparison of such a `cpu` with the busy time of the whole host
compares one source with itself, so it does not test the attribution to a container. The runs are
excluded from release v0.4.0 on, by the same provenance table as those of item (x). In every other
set, including the one of the main results, all runs have a target. Without the 75 runs, the
agreement of `cpu` with the host rests on 28 combinations of this set instead of 40 (88 in total
instead of 100), with the same range of 0.93 to 1.02, and the rank correlation of the `llcmr` of the
C variant with the miss ratio of the host is 0.90 in this set instead of 0.70.

#### (xi) A block request was credited to the task that ran when it completed

In the release that ran on the first host, the eBPF variant credited a block request to the cgroup
of the task running when the request completed, often in interrupt context on behalf of another
task, so its `blk` was a lower bound. Release v0.2.3 credits each request to the cgroup that the IO
controller charges for it or, where that controller is not enabled for the cgroup, to the task that
submitted it. The archived readings of the disk workload outside the VM are already close to 100% (a
mean of 99.9% for `app13_query_scan` on bare metal), and the corrected release reads 100% for the
same workload on the host; the runs in the VM of the first host were not repeated. Two properties of
the metric remain by design. The reading per cgroup excludes the journal and metadata writes of the
file system, which belong to the root cgroup, and it includes the time a request waits in the device
behind the requests of a neighbor; this wait is the interference the metric is meant to show, not an
attribution error. The C variant's `blk` is not a service time: it divides the read and write
throughput of the cgroup by a ceiling estimated per disk class (NVMe, SSD, or HDD) for a disk chosen
by a heuristic, not by a measured ceiling; inside the VM, with the synthetic workloads, it is the
busy time of the guest's disks.

#### (xii) Tasks that join a cgroup from outside

A process that joins a cgroup from outside, such as a command executed in a running container, does
not inherit the monitoring group of the cgroup, and both variants enrolled such tasks only in the
first five samples and every fifth sample after that, so short-lived processes could escape `mbw`
and `llcocc`. Release v0.2.4 enrolls new tasks at every sample. The results are not affected: the
workloads are long-lived servers or stress-ng processes that start before the measurement window,
and children created inside the cgroup inherit its monitoring group. The exception is
in-memory-analytics, a batch job whose container starts again about every 15 s; single samples of
its `llcocc` are low, but not the medians used here.

#### (xiii) The estimate of `llcocc` in the VM used another interval than the sample

Where `resctrl` is unavailable, as inside the VM, the C variant estimates `llcocc` from the LLC miss
ratio. The estimate read the LLC counters a second time within the sample and used the difference
between the two reads, which covers a few microseconds, instead of the miss ratio of the interval.
Release v0.2.5 repeats the sample's `llcmr` value, capped at 99; since that value is in the same
archived row, the estimate is reconstructed from the data without a new run, and release v0.3.2
renders the figures from the reconstructed values. The reconstruction moves the guest's box in the
`llcocc` panel of the C variant in `fig_anomaly.pdf`, without changing its Kruskal-Wallis
result, and changes the largest deviation of this estimate on the oversubscription workload, in the
sampling-interval figure of the article, from 31 to 29%. Under colocation, the estimate rises with
and without the correction in four of the five victims. For the disk victim, the archived estimate
has a median of 0 alone and next to the aggressor, and the reconstructed one falls by 3 points.
Releases v0.3.0 to v0.3.2 also correct defects of both variants that do not affect the archived data
of this article; they are described in the repository.

#### (vi) CPU time was credited when a task left the CPU

The eBPF variant credited a task's runtime only when the task left the CPU; without contention for
the CPU, a task leaves it every few seconds, and a sample that receives several seconds at once is
clipped at 100 %. Inside the VM, `app05` met this condition, with a median of about 10 preemptions
per second (a mean of 15) against 140 on the host at the 0.1 s interval (Sections 6.1.2 and 6.4.2 of
the article); outside the VM, both variants read the same `cpu`, to within one point, in every
combination of the cross-environment experiment set. Release v0.2.4 credits runtime as the kernel
accounts it.

### Open findings

Four observations need new measurements or remain as caveats. The web-search combination in the VM
appears under-loaded: the medians of steal, run-queue latency, and throttling are zero in all 24 VM
runs, so the offered load did not reach the workload, and the client-side cause cannot be diagnosed
afterwards because the logs of the Faban clients are not kept with the results. The references for
the VM are measured on the host, so correlations computed for the VM are indicative only. Finally,
two scope notes concern the network metrics.

#### (xiv) What `netp` is relative to

The `netp` denominator is the speed of the first active interface, which the profilers did not
record. The traffic that the host counted in the same runs shows that it was the 10 Gbit/s bridge
listed in the campaign metadata, not the 1 GbE interface. In the VM it changed between repetitions
of the same workload, so `netp` cannot be compared between the two environments.

#### (xv) What `nets` divides by

The eBPF variant's `nets` divides the bytes of the cgroup by those of all devices except loopback. A
packet between two containers is counted several times there, so data-caching reads 25% where the
whole host reads 99%, and a workload that uses only loopback can read zero, as Redis does in the VM.
The network time of the host, of which the variant takes this share, is limited to 100%, although
several CPUs together can spend more, so data-caching and DeathStarBench read too low for this
reason as well. Release v0.3.0 and later count loopback too and apply the limit only to the result.
Both metrics are descriptive, and `nets` is not compared across variants. They enter the results in
the comparison of the containers with bare metal (Section S6 of the supplement) and in the class
counts of Section S5 of the supplement. There, the network class of Redis rests on `nets` (59 to
60%, while its `netp` is 8%), and web-search has no network class, although its `netp` would be near
the limit of 10% if it were relative to the 1 GbE interface.

#### (xvi) Cache events were sampled, and part of the samples was lost

On the host, the eBPF variant samples cache events, one in 1,000, and scales the result. The kernel
limits the rate of samples, so on workloads with very frequent cache events part of them is lost,
whereas the C variant counts every event. Comparing the two variants shows the loss in three
workloads. For the memory-pressure workload (`app17_mem_pressure`), the median `membw_est` is up to
34% lower than under the C variant. For the network workload (`app11_sort_net`), `llcmr` reads too
high, for example 54 against 39% under colocation on bare metal. For the disk workload running alone
(`app13_query_scan`), whose cache events come in short bursts, the mean `membw_est`, relative to the
misses that the host counted, is 17 to 24% lower than under the C variant in every host environment
except k3s. No conclusion of the article depends on these readings: with the values of the C variant
in their place, the rank correlation with the host reference rises from 0.82 to 0.89 for `llcmr` and
stays at 0.86 for `membw_est`, and the colocation effects keep their direction, except that of
`membw_est` for the disk victim on bare metal, which rises under the eBPF variant (55 to 82 MB/s)
and falls under the C variant (94 to 83 MB/s), because the aggressor slows these bursts down and
fewer of their events are lost. The loss was reproduced on the 2x Xeon Silver 4514Y host, where the
network workload reads 31% while a direct count gives 20%. Inside the VM, the variant samples one in
100,000 events, and both variants agree. Release v0.3.0 and later count every event instead of
sampling them; the runs of the first host were not repeated.

#### (xvii) The network workload runs differently under the two variants

The network workload itself behaves differently under the two variants. On bare metal,
`app11_sort_net` completes 14% fewer operations per second under the eBPF variant than under the C
variant, and 8% fewer under colocation. The host also counted up to 1.5 times as many cache misses
under the eBPF variant, and `membw_est` reads up to 1.6 times higher. The sets of the first host
contain no run of this workload without a profiler, so they do not show which variant changes it.
The comparison was therefore repeated with such runs on the 2x Xeon Silver 4514Y host, with the host
reference next to the profiler, as in the experiments (Section 6.4.2 of the article). Both
differences appear again, with 8% fewer operations and 1.2 to 1.4 times as many cache misses, and
each variant causes a part of them. The hardware counters that the C variant opens for the cgroup
make the workload 7 to 10% faster, even when no profiler runs, whereas the eBPF variant changes its
speed little.

The effect on the cache misses depends on the state of the host. After a restart, the eBPF variant
raises the misses by 30%, through the samples that it takes of the cache events. Before the restart,
after ten days of use, the workload alone had more than twice as many misses. The samples then added
none, and the C variant lowered them by 22%. What other programs did with the memory of the host is
part of this state. After a program had filled pipes with data, the workload alone had about three
times as many misses, and after a large file had been read, 1.3 times as many, probably because the
kernel then gives the network more memory that is no longer in the cache. The samples of the eBPF
variant raised these misses further by 0 to 31%. The programs that the eBPF variant runs for each
packet add no misses in either state. From release v0.3.0 on, this variant counts the cache events
instead of sampling them. It then lowers the misses, as the C variant does.

The difference between the variants is therefore not a measure of the cost of the eBPF variant, and
the throughput and the cache misses of a network workload should be compared only between runs under
the same profiler, on a host in the same state. The effect also depends on the other counters in use
on the host: without the host reference, the C variant raises the throughput by 6% instead of 9%, on
average over bare metal and Docker.

## 2. Effect on the results of the conference paper

The defects of the conference releases (Section 4.4 of the article) change the magnitudes reported
in the conference paper, not the agreement between variants. Their effect is derived from the
archived data of that paper, whose provenance is intact: its aggregate table has no value that
differs from the raw runs, and each cell has 12 contiguous repetitions, except the four long traces,
with one run each. As in the conference paper, the percentages of `blk`, `llcmr`, `cpu`, and `netp`
below are means over the samples of a run and then over the runs.

### Memory bandwidth

On the streaming workloads, stress-ng reports the bandwidth of its own workers, in units of 2^20
bytes, which serves as a reference for `mbw` (first table below). The intp-baseline and stap-modern
releases read about half of it, because of the event encoding; C-ABI reads a third, because of the
encoding and the ceiling 1.5 times too high, and multiplied by 1.5 it matches stap-modern (84.5
against 84.5 GB/s on `app04`). eBPF-CORE reads through `resctrl`; when a workload runs alone, it
reads 4% less than the reference on `app04` and 6% more on `app05`, whose other workers also use
memory. The conference paper states that C-ABI also read `mbw` through `resctrl`; its archived runs
read it from the memory-controller counters, for the whole system; consequently, both the encoding
and the ceiling affect its readings. A further defect, which opened the memory-controller events on
the first processor socket only, does not affect the conference results, because that host had one
socket; on the two-socket host, the uncorrected releases read 28.2 GB/s under a streaming load, 56.3
GB/s with the encoding alone corrected, and 112.7 to 114.0 GB/s with both corrected, against the
113.1 GB/s that the kernel's own event definitions read. The agreement of eBPF-CORE with C-ABI on
the pair of streaming workloads is a coincidence: a third of the traffic of the whole system is
close to the traffic of the target alone. In three of the 817 archived runs of intp-baseline, the
harness took the DDR4 default of item (iii) of part 1 for the bandwidth of the host, which makes
`mbw` 6.6 times too high. Correcting these runs changes no figure of the conference paper visibly.

Ratio of the `mbw` reading to the bandwidth that stress-ng reports for its own workers, on the
conference host (1.00 is correct):

| Case | intp-baseline | stap-modern | C-ABI | eBPF-CORE |
| --- | --- | --- | --- | --- |
| streaming pair | 0.48 | 0.48 | 0.33 | 0.34 (target only) |
| `app04` alone | 0.48 | 0.48 | 0.32 | 0.96 |
| `app05` alone | 0.54 | 0.54 | 0.36 | 1.06 |

### Block IO

eBPF-CORE reads 0% in all 12 repetitions of the mixed IO workload, where the other releases read 44
to 64%, and 56 to 62% on the two other disk workloads, against 96 to 99% for the others. The
correlation of 0.89 to 0.94 between eBPF-CORE and the other releases on `blk` therefore comes from
the attribution defect, not from a difference of model: without the mixed IO workload, it exceeds
0.99. The fall of 7 points in the disk discrimination index of eBPF-CORE (in the conference paper,
the mean change of the metrics of a resource from solo to colocated runs) has the same cause. On the
pair of disk workloads, reproduced on the 2x Xeon Silver 4514Y host, the victim read 3.9% alone and
1.6% with its neighbor before the correction, and 100% in both cases after it, while C-ABI reads
97.7 and 99.0%. The corrected release follows the other releases, and its disk discrimination index
no longer falls.

### Pair of network workloads

In the runs of intp-baseline, the two applications of the pair of socket workloads stop early: in
all 12 repetitions, the host is 86 to 90% busy at first and about 2% busy from then on, except for
bursts of a few seconds. The profiler is not the cause. The version of stress-ng on that system
opens a new connection for every round of messages, and the kernel keeps an entry for each closed
connection for two minutes, in a table of limited size. One of these workloads alone does not fill
the table, but the two together do, and the kernel then drops new connections. Its log reports the
full table in these 12 repetitions, in 11 of them before the profiler was loaded, and in no other
synthetic run of this release. On the 2x Xeon Silver 4514Y host, without a profiler, the pair also
stops when the table is full, and it runs to the end when the kernel does not keep the connections.
A virtual machine with the kernel and the stress-ng of that system gives the same result. The other
releases ran on a system whose stress-ng reuses each connection. The low readings of intp-baseline
on the pair, such as 5% for `netp` against 99% when the workload runs alone, therefore describe an
almost idle host. They also lower its discrimination index: without this pair, the index is +6.2
points for cache and +0.6 for CPU instead of -1.5 and -3.0, whereas the same two indices of C-ABI
and eBPF-CORE keep their sign. The stop also hides a part of the sample loss of this release, which
is largest at high packet rates: it misses 4% of the samples of the pair, and 55 and 65% in two sets
of earlier runs in which the pair did not stop (doi:10.5281/zenodo.25722566).

### Cache-miss ratio

C-ABI counted the cache events of only part of the target in two cases. In the network workload
based on iperf3 and in its colocated pair, where one process runs several threads, it counted the
main thread alone and reads 0% in all 24 runs, against 36 and 40% for eBPF-CORE. In the HiBench
runs, it counted the events of a single CPU and reads 14% on average, against 25% for intp-baseline
and eBPF-CORE. The other workloads run one process per worker and are not affected.

### CPU utilization

eBPF-CORE lost part of the CPU time of the target in three workloads. In `app06` and `app10`, it
reads 28 and 29%, where C-ABI reads 33 and 50%, the share of the CPUs that stress-ng reports for its
own workers. In the second workload based on iperf3, it counted the first thread alone and reads 0%,
against 34% for C-ABI. On the other stress-ng workloads, eBPF-CORE agrees with that reference to
within 2 points, and HiBench is not affected.

### HiBench runs

The conference paper states that all three releases attach to the driver process of HiBench. The
harness gave them no target, so they measured the whole system, except the `llcocc` of intp-baseline,
which is that of the processes named java, and the `llcmr` of C-ABI, which counts CPU 0 alone. For
HiBench without another load, the difference is small: 12 runs on the idle host, with the services of
HiBench started and no job (`extra/` of the v0.1.0 artifact), read 0 for `netp`, `nets`, `blk`, and
`cpu` and 1% for `llcmr` under eBPF-CORE. Only `llcocc` says nothing about the jobs, because the
memory of the services already fills the cache (99.5%).

The paper also describes these readings as those of a steady state of 90 s. The harness starts the
profiler 15 s before each job, and the means include these seconds, which are 35 to 37% of the
samples. The host is almost idle in them, so the readings of HiBench are lower than those of its jobs:
`cpu` without another load is 19.2% under C-ABI, and 32.9% after the start of the job. The agreement
between C-ABI and eBPF-CORE does not depend on it (r of 0.98 with these samples and 0.97 without).

With another load next to HiBench, the change of a reading is mostly the use of that load itself and
not its effect on HiBench. Under eBPF-CORE, `cpu` increases by 15.8 points with eight CPU-bound
processes, which use 16.7% of the 48 CPUs, by 8.3 points with four cache-bound processes (8.3%), and
by 4.1 points with two memory-bound ones (4.2%). The effect on HiBench appears in the duration of its
jobs, which the artifact records and the paper does not use: in five of the six jobs, the median is
33 to 42% longer next to the socket load, 13 to 18% next to the cache load, 9 to 15% next to the CPU
load, and at most 9% next to the others. The duration is recorded in whole seconds for jobs of 11 to
48 s, and the loads ran one after the other in a fixed order. The sixth job, `dfsioe`, writes to a
disk whose rate changes between two values, and takes longer alone than next to most loads.

### Agreement between variants

The table recomputes the correlation on the mean vector per workload and metric, as in the
conference paper. The modern pair moves from 0.909 to 0.922 with `mbw` corrected and to 0.934 with
both corrections, and on HiBench from 0.976 to 0.974. When the affected `llcmr` readings of C-ABI
and `cpu` readings of eBPF-CORE are also treated as missing, it reaches 0.946, and 0.985 on HiBench.
The correlations per metric for `mbw` reported in the conference paper do not change, because the
Pearson coefficient does not depend on scale. The conclusion of the conference paper, that the
modern releases agree with each other and with the legacy fingerprint, holds. Besides the source of
the `mbw` of C-ABI and the target and the window of the HiBench runs, three other descriptions in that
paper need a correction. It says that `vmstat` on the overhead runs confirms the rate of context
switches under eBPF-CORE. These runs have no such file; the auxiliary runs do, with other loads, and in
the overhead runs the event `context-switches` of `perf stat` gives 4 to 30% more switches than without
a profiler, about as many as under C-ABI. It describes the `cpu` of intp-baseline as the context-switch wait
of each task, attributed per cgroup, whereas the code samples the time on a CPU of the processes
selected by name. And it states that the dominant metric matches the stressed resource for all 17
workloads in every release, which its own Fig. 2 does not support: under eBPF-CORE, `llcocc`, not
`blk`, is the largest value of the three disk workloads, and in every release `llcocc` is also the
largest value of the two memory workloads, `app06` and `app07`.

Pearson correlation between releases on the stress-ng workloads, as published and after each
correction, over the vectors of mean values per workload and metric. The modern pair is C-ABI and
eBPF-CORE; in the (z) column each metric is first standardized over all four releases; "across
families" averages the four pairs of one SystemTap release with one modern release, and "four
releases" averages all six pairs:

| Scenario | Modern pair | Modern pair (z) | Across families | Four releases |
| --- | --- | --- | --- | --- |
| published data | 0.909 | 0.815 | 0.714 | 0.775 |
| `mbw` corrected | 0.922 | 0.911 | 0.719 | 0.780 |
| `blk` of the disk workloads treated as missing | 0.921 | 0.810 | 0.705 | 0.768 |
| both corrections | 0.934 | 0.884 | 0.711 | 0.774 |
| both, and the affected `llcmr` and `cpu` treated as missing | 0.946 | 0.906 | 0.716 | 0.780 |

## 3. Releases

What the releases after the experiments of June 2026 change for the readings of the article. None
repeats a run of the first host, and the data files of these runs are those of v0.2.1.

| Release | Change |
| --- | --- |
| v0.2.0 | the code of the sets of experiments of the first host |
| v0.2.1 | the C variant counts every thread and every level of a cgroup (item v); archive of the data of the first host |
| v0.2.2 | the analysis applies the bandwidth ceiling of the host (item iii); option to divide `cpu` by the CPUs of the cgroup |
| v0.2.3 | bandwidth ceiling of the C variant no longer 1.5 times too high (item iii-b); block requests credited to the task that issued them (item xi); defects of the conference releases (part 2) |
| v0.2.4 | CPU time credited as the kernel accounts it (item vi); Incus containers measured from their top cgroup, and 15 runs left out (item x); new tasks enrolled at every sample (item xii) |
| v0.2.5, v0.2.7 | `llcocc` inside the VM estimated from the miss ratio of the interval, and the archived estimates reconstructed (item xiii) |
| v0.2.8 | `mbw` and `llcocc` of the C variant under Incus treated as not measured (item v) |
| v0.3.0 | cache events counted instead of sampled (item xvi); loopback traffic in `nets` (item xv) and no longer in the `netp` of the eBPF variant (item iv); tests that explain unexpected readings |
| v0.3.2 | `membw_est` corrected, which could read too high in v0.3.0 and v0.3.1 but not in the runs of the article; the profilers that ran on the second host |
| v0.4.0 | the sets of experiments of the second host, with their automation, criteria and data; the scripts that print every number of the article; 18 more runs of the earlier sets left out (item x) |
