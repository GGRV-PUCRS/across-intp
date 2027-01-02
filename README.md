# Across-IntP: Multi-Variant Interference Profiler

[![DOI](https://zenodo.org/badge/DOI/10.5281/zenodo.21959350.svg)](https://doi.org/10.5281/zenodo.21959350)

## JSA artifact (release v0.5.0)

This repository is the artifact of the JSA article *Interference Profiling in
Containers and Virtual Machines with IntP*. Everything a reader needs to check
the article's figures is below; the rest of this README describes the
repository as a whole.

### What to cite

| You are citing | Identifier |
| --- | --- |
| The JSA article's code | **Version DOI [10.5281/zenodo.25898713](https://doi.org/10.5281/zenodo.25898713)**, the record of release [`v0.5.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.5.0). The release has the experiments of the second host with their criteria, automation and analysis ([DECISIONS.md](DECISIONS.md) D63 to D75, and D78 to D81) and the tests that the supplement quotes ([bench/cause-tests/](bench/cause-tests/README.md)) and renders the figures as the article has them: without the 15 excluded Incus runs (C42), without the two metrics that v2.1 did not measure in Incus (C38) and with the guest `llcocc` rebuilt from the archived `llcmr` (D31). `render-jsa-paper-figures.sh --all-runs --raw-llcocc --raw-unmeasured` takes the data as they were before the three, except the two `netp` panels of `fig_anomaly.pdf` (D32) |
| The JSA article's data | The sets of the first host: **version DOI [10.5281/zenodo.23071202](https://doi.org/10.5281/zenodo.23071202)**, the record of release [`v0.2.1`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.1), which holds the data files; no later release changes them. The sets of the second host: `across-intp-second-host-runs-20261231.tar.xz`, a file of release [`v0.4.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.4.0) and of its Zenodo record, and `across-intp-second-host-runs-20270102.tar.xz`, a file of release [`v0.5.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.5.0) and of its Zenodo record, which holds both files (see [Where the measurement data lives](#where-the-measurement-data-lives)) |
| Earlier code releases | v0.2.2 ([10.5281/zenodo.24507470](https://doi.org/10.5281/zenodo.24507470)) is the code of the figures before the [defects found after publication](#defects-found-after-publication) were corrected; v0.2.3 ([10.5281/zenodo.25133106](https://doi.org/10.5281/zenodo.25133106)), v0.2.4 ([10.5281/zenodo.25195982](https://doi.org/10.5281/zenodo.25195982)), v0.2.5 ([10.5281/zenodo.25199861](https://doi.org/10.5281/zenodo.25199861)), v0.2.6 ([10.5281/zenodo.25205568](https://doi.org/10.5281/zenodo.25205568)), v0.2.7 ([10.5281/zenodo.25218281](https://doi.org/10.5281/zenodo.25218281)), v0.2.8 ([10.5281/zenodo.25579627](https://doi.org/10.5281/zenodo.25579627)), v0.3.0 ([10.5281/zenodo.25617184](https://doi.org/10.5281/zenodo.25617184)), v0.3.1 ([10.5281/zenodo.25686492](https://doi.org/10.5281/zenodo.25686492)) and v0.3.2 ([10.5281/zenodo.25733183](https://doi.org/10.5281/zenodo.25733183)) carry those corrections in steps (see [Releases](#releases)) |
| The latest release, whatever it is | Concept DOI [10.5281/zenodo.21959350](https://doi.org/10.5281/zenodo.21959350) (the badge above); it moves with every release, so do not use it to cite the JSA results |
| The SBAC-PAD 2026 paper and its artifact | Paper: **DOI [10.1109/SBAC-PAD70266.2026.00014](https://doi.org/10.1109/SBAC-PAD70266.2026.00014)** (full citation in [SBAC-PAD 2026 paper](#sbac-pad-2026-paper)). Artifact: release [`v0.1.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.1.0). It predates the Zenodo integration and has no version DOI; cite it by its tag, never by the concept DOI. Its data archives are also a Zenodo record of their own, **DOI [10.5281/zenodo.25854139](https://doi.org/10.5281/zenodo.25854139)** (D77) |

The campaigns ran with release v0.2.0. Release v0.2.1 adds a post-campaign fix
to the v2.1 profiler (thread and subtree enumeration, DECISIONS.md D16) and
does not re-measure anything: its data files are the v0.2.0 ones, unchanged.
Release v0.2.2 does not re-measure anything either. It rescales the banked
v3.3 `mbw` cells onto the audited memory-bandwidth ceiling in the analysis
(docs/DECISIONS-container.md C39), which corrects the v3.3 victim `mbw` of
Figure 4; renders every figure in the revised manuscript's vocabulary
(DECISIONS.md D22); and adds the opt-in `--cpu-norm cgroup` to v2.1 and v3.3
(C40), which no figure uses. Releases v0.2.3 to v0.3.2 re-measure nothing
either: they correct the defects below in the code and in the analysis.
v0.3.1 corrected the marks of significance next to the aggressor (Figure 4, D52) and
drew Figures 3 and S4 in a clearer way (D54), and v0.3.2 draws the same figures.

v0.4.0 changes no profiler: v2.1 and v3.3 are those
of v0.3.2. It adds the experiments of a second host, a 2x Xeon Silver 4514Y, which
ran from 29 to 31 December 2026 with the profilers of v0.3.2 (D63, D65, D70, D71 and
D73; their results are in D72, D74 and D75). Their runs are a data file of the
release. It draws the nine figures of the revised article, of which six are new.
Figures 2, 4, 7 and 8 show each reading where the earlier ones showed a summary
(D62), and Figures 5 and 6 show the experiments of the second host. Nothing is
re-measured on the first host.

v0.5.0, the release the article cites, changes no profiler either. It adds one
experiment on the second host, of 2 January 2027: neighbors bound to the disk and to
the network next to the five victims in a VM (D78; results in D81), with its runs as
a second data file. It also adds the rates per completed operation on the runs of
December (D79; results in D80). The figures are those of v0.4.0.

### Defects found after publication

Gating the production profiler `intp` on a second host, a 2x Xeon Silver
4514Y (Emerald Rapids, same uncore driver as Sapphire Rapids), found three
defects that touch the published results. Nothing was re-measured on the
Xeon Gold 5412U testbed of both articles: the effects below are derived
from the archived data, and the second host reproduces each mechanism.
Release v0.2.3 fixes the code; no analyzer applies the factors and no
figure changes.

| Defect | Rows affected | Effect | Record |
| --- | --- | --- | --- |
| IMC `CAS_COUNT` encoding of Skylake-SP used on Sapphire Rapids | `mbw` from `perf_uncore_imc`: v2 and the v0.2/v1.1 helpers in the SBAC-PAD tree; no JSA row | reads half: multiply by 2 (SBAC-PAD v2: by 3, with the ceiling below) | DECISIONS.md D25, item 1 |
| `blk` gated on the task current at request completion (interrupt context) | v3.2 per-PID `blk` (SBAC-PAD) and v3.3 per-cgroup `blk` (JSA) | lower bound; v3.2 reads 0 where the submitter is not current | D25, items 3 and 4 |
| v2/v2.1 ceiling counted the free-running IMC PMUs as channels | variants left to detect their own ceiling: v2 `mbw` of the SBAC-PAD campaign, v2.1 `mbw` of the JSA campaign (`resctrl_mbm`) | ceiling 1.5x too high: multiply by 1.5 | D26 |
| `netp` denominator from an unrecorded interface, and the `nets` proxy counting bridge traffic more than once | JSA real-application class counts (`max(netp, nets) >= 10`) | worst case: web-search in containers activates 4 classes instead of 3; no other count changes | D27, items 3, 4 and 6 |
| eBPF `cpu` credited at switch-out, the lump capped at 100 % | v3.2 `cpu` of the SBAC-PAD solo runs, where workers did not share CPUs; no JSA row | rep means of app06 and app10 read 27.6 and 28.9 where v2 reads 33 and 50; others within 1.1 points; per-second values come in bursts | D27, item 5 |
| eBPF `cpu` filtered by the ID of the thread, not of the process | v3.2 `cpu` of `app12b_udp_veth` (SBAC-PAD), where iperf3 runs one thread per stream; no JSA row | reads 0 where v2 reads 33.9; with v2's value there, the r of `cpu` between v2 and v3.2 is 0.97 instead of 0.90 | D27, item 5, corrected by D35 |
| SystemTap on-CPU start keyed by process, not thread | v1.1 `cpu` of the SBAC-PAD HiBench runs (multithreaded JVMs; v1.1 is not one of the paper's measured versions); no JSA row | reads 14.8 on average where v2 reads 30.4; the stress-ng rows are unaffected | D27, item 5 |
| System-wide LL-cache events opened on CPU 0 only | v2 `llcmr` of the SBAC-PAD HiBench runs, the only published metric rows of v2 without a target; no JSA row | reads 14.1 on average where v0.2 and v3.2 read 24.6; the r with v3.2 is 0.43, and 0.87 between v0.2 and v3.2 | D27, item 1, corrected by D34 |
| v2 counted the cache events of the main thread of each process | v2 `llcmr` of `app11b_tcp_veth` and of the pair `tcp_v_tcp_veth` (SBAC-PAD), where iperf3 runs one thread per stream; no JSA row | reads 0 where v3.2 reads 36 and 40; the r of `llcmr` between v2 and v3.2 is 0.995 instead of 0.96 without that application | D34, item 2 |
| `netp` of v2 and v2.1 subtracted the sum over all interfaces | v2.1 `netp` of `app21_cs_imanalytics` in the KVM guest (JSA) | reads 99 for one sample each time the job's container restarts, eight per run; the median of a run, which the article uses, stays 0 | D34, item 3 |
| `mbw` of the first sample always 0 in v3.x | v3.2 `mbw` means of the SBAC-PAD campaign; the JSA analysis drops the first sample | low by 1.1 % of its value in the solo runs and 2.4 % in HiBench | D34, item 8 |
| The cache counters of v3.x take one sample per 1,000 events, and the kernel drops the samples over its limit | v3.3 `llcmr` of app11, `membw_est` of app17 and both of app13 on the host (JSA) | app11 reads up to 2.1 times what v2.1 reads, in part because the load has more misses under v3.3 than under v2.1 (D40, D46); the median `membw_est` of app17 is up to 34 % lower than that of v2.1; that of app13 is up to 41 % lower, in part from the load itself, and next to app05 on bare metal it rises in v3.3 and falls in v2.1; the other loads, the KVM guest and the conclusions are unaffected | D35, corrected by D38; fixed by D45 |
| v2.1 put no task of an Incus container in its monitoring group | v2.1 `mbw` and `llcocc` of the 84 Incus runs of the JSA campaign: 14 rows of `cross-deployment.tsv` and the Incus cells of the C variant in Figures 8, S2 and S4 | reads 0 instead of the target; not a measurement, and not an effect of Incus: v3.3 reads `llcocc` in Incus within 7 points of bare metal. The analysis leaves both metrics out (`provenance/unmeasured-metrics.tsv`) | docs/DECISIONS-container.md C38, F2 in Incus |
| The harness ran a script of its own next to v0.2 only (`bench/v0-stall-monitor.sh`), and it kept about one CPU busy | the overhead of v0.2 in the SBAC-PAD campaign; no JSA row | nearly all of the extra CPU time and context switches are the script, and more than half of the 4.3 % of throughput on the CPU reference; v2 and v3.2 ran without it | D55, item 1 |
| The two loads of the pair `net_v_net` stand still next to v0.2. The cause is not v0.2: the table in which the kernel keeps its connections was full | the rows of v0.2 for that pair, and its discrimination index and lost samples (SBAC-PAD); no JSA row | `netp` reads 5 instead of 99; without the pair, the index is +6.2 points for the cache and +0.6 for the CPU instead of -1.5 and -3.0; v0.2 loses 4 % of the samples of the pair, and 55 and 65 % in runs of May 2026 in which the pair did not stop | D55, item 3, corrected by D57, item 2 |
| In some runs, `intp-detect.sh` lost the memory bandwidth that it had found and answered with a placeholder (releases v0.1.0 to v0.2.2) | `mbw` of 3 of the 817 runs of v0.2 in the SBAC-PAD campaign. In the JSA campaign, `mbw` of all v3.3 runs until 12 June 2026, probably for the same reason; the analysis corrects those (C39) | reads 6.6 times too high: 0.63 instead of 0.10 % in app15, run 3, and 5.41 instead of 0.82 % in one HiBench run. No figure changes visibly. `dram_bw=42656` in `profiler.helper.log` marks such a run | D57, item 1 |
| The disk of the testbed writes at one of two speeds, and no analysis looked at which | app13 and app14 between the variants of the SBAC-PAD campaign; app13 alone in the JSA campaign | v2 had 2.8 GB/s and v3.2 1.2 GB/s, so a part of the difference in `cpu` (3.4 and 4.0 against 1.5 and 1.6) is the disk; in the JSA, the rise of `blk` next to app05 under v2.1 in Docker (effect size 0.58) is 0.00 among the faster runs | D55, item 5 |
| `netp` of v3.2 as a percentage of the speed of another interface | v3.2 `netp` of app11b, app12b and `tcp_v_tcp_veth` (SBAC-PAD); no JSA row | reads 19 where v2 reads 96 to 97 | D27, item 3, and D55, item 6 |

The `mbw` factors scale magnitudes and point differences. A per-metric
correlation and the sign of each delta do not change; a correlation over
fingerprints that mix metrics does, and needs recomputing.

A later audit on the same host (D27) fixed two more defects that leave the
published rows unchanged: the v3.x `llcocc` denominator on multi-socket
hosts (the testbed has one socket) and the `netp` interface choice (row
above). It also records
that the eBPF `cpu` of v3.x credited a task's time only when it was
switched out (row above, now fixed; the JSA rows read as v2.1 because
their workers shared CPUs), and v3.1, which has no published row, lost
concurrent updates to its counters (D27 item 10). The harness also passed the memory limit to
Kubernetes pods as written ("83G"), which Kubernetes reads in decimal
units, so the Kubernetes pods of the JSA campaigns had 77.3 GiB instead of
83 GiB. No Tier-A workload comes near either limit (the largest, app05,
holds 64 GiB), and the limit is now passed in bytes (C43).

Running `intp` inside a KVM guest (D29) found that the `llcocc` proxy of
v2 and v2.1, which stands in for resctrl, measured only the microseconds
between two reads instead of repeating `llcmr`. No SBAC-PAD row uses it.
In the JSA campaign it is the v2.1 `llcocc` of the KVM guest; the
corrected value is the `llcmr` of the same row, and the analysis rebuilds
it from the archived data (D31, `llcocc-proxy` in the figure map below).
D29 also records two guest effects that bear on
in-guest LLC readings: v3.3 counts the guest's cache events in steps of
100 000 per CPU, and the bench's LLC workloads size their buffer from the
16 MiB L3 that QEMU advertises to the guest.

The fixes of intp 0.11.0 are in v2, v2.1, v3, v3.2 and v3.3 (D34). Three of
those defects reach published rows (those with D34 as their record in the
table), and for one, the profiler in its own monitoring group, it is not
known. The others need a host or a target that the campaigns did not have,
such as several sockets, a CPU that is offline or a target that does not
exist. D34 also records that the published `llcocc` of app10, 5 to 6 % in
the JSA and 2 % in the SBAC-PAD campaign, is a lower bound: the L3 charges
a line to the group that brought it in, and the harness starts the profiler
after the load. Five more defects of the same five variants, found on the
way, change no published row (D35). D35 also describes a limit of the eBPF
cache counters that reaches three loads of the JSA (table).

v0.2.8 has twenty more wrong readings, which D38 lists by variant. They need
something that the campaigns did not have, such as a target that is created
again or missing, KVM guests on the host that is measured, another program on
the same hardware counters, a volume or a loop device, a control group or a
second profiler, so no published row changes. v0.3.0 has none of them: D39 and
D42 fixed a part, and D45 the rest, with the corrections of intp 0.12.0. D45
also corrects v3.1.

All releases up to v0.3.0 have three more, and v0.3.1 has none of them. While another program counts a cgroup,
`mbw` of the whole host can read too low in v2 and v2.1 on Linux 6.2 to 6.6.1, and
0 where the hardware watchdog of the kernel is off (D48). After all processes of a
target have ended, v2, v2.1, v3, v3.1 and v3.2 go on with its metrics, as 0 or,
for `llcocc`, as what it left in the cache (D49). On Linux 7.0 and later, v3 and
v3.2 miss some of the processes that a target starts, so `cpu` and `blk` can read
too low (D50). The campaigns had no other program that counts a cgroup and no such
kernel, and no profile shows a target that ended, so no published row changes.

v0.3.0 and v0.3.1 have one more. `membw_est` of a cgroup can read too high in v2.1 and
v3.3: by a sixth in many samples, and 3 to 19 times as high in others, most of all while
another program counts the same cgroup (D59). v0.3.2 corrects it. No other release has it, the published rows
come from v0.2.0, and none of the readings in `bench/cause-tests/` shows it.

Two more things about the archives are in D51. `disk_read_mb` and `disk_write_mb` of
`groundtruth.tsv` are twice what the host read and wrote, because the harness added up a
disk and its partitions. `llcocc` does not count what a program reads from a disk, so it
is a lower bound for app07 of the JSA campaign on bare metal and in Docker, where the
effect is small, and for app15 of the SBAC-PAD campaign, where its size is not known. No
published row changes.

Some explanations of the SBAC-PAD paper do not hold, although its values do (D55). v0.2
does not lose samples because of the polling of its helper or of a full buffer: SystemTap
skips the probe that answers the read. The 148 stall heartbeats are alarms of the script
in the table, on the disk loads. And most of the correlations with the reference
measurements are low because the load hardly changes within a run, not because of what a
variant can see.

The host of both campaigns ran with turbo, and its clock falls as more CPUs become busy
(D56). When app05 starts next to a victim of the JSA campaign, the clock falls by 17 to
21 %, which is a part of what the victim loses on bare metal. No metric of the profilers
counts it.

D57 also says what to look at when you repeat the first study: the releases whose `mbw`
can be wrong, and the kernel setting that keeps the network pair running.

### SBAC-PAD 2026 paper

DOI: [10.1109/SBAC-PAD70266.2026.00014](https://doi.org/10.1109/SBAC-PAD70266.2026.00014).
Its artifact is release
[`v0.1.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.1.0),
cited by its tag (see the table above).

> A. Sacilotto, M. G. Xavier, S. Becker, C. A. F. De Rose, and O. Kao,
> "Cross-Application Interference Profiling in Consolidated Cloud Servers:
> Improving Portability, Overhead and Fidelity in IntP," in 2026 IEEE/SBC
> 38th International Symposium on Computer Architecture and High Performance
> Computing (SBAC-PAD), Madrid, Spain, 2026, pp. 55-65, doi:
> [10.1109/SBAC-PAD70266.2026.00014](https://doi.org/10.1109/SBAC-PAD70266.2026.00014).

```bibtex
@inproceedings{Sacilotto2026IntP,
  author    = {Sacilotto, A. and Xavier, Miguel G. and Becker, S{\"o}ren and De Rose, Cesar A. F. and Kao, Odej},
  title     = {Cross-Application Interference Profiling in Consolidated Cloud Servers: Improving Portability, Overhead and Fidelity in {IntP}},
  booktitle = {2026 IEEE/SBC 38th International Symposium on Computer Architecture and High Performance Computing (SBAC-PAD)},
  address   = {Madrid, Spain},
  publisher = {IEEE},
  year      = {2026},
  month     = oct,
  pages     = {55--65},
  doi       = {10.1109/SBAC-PAD70266.2026.00014}
}
```

### Where the data are

Zenodo record [23071202](https://zenodo.org/records/23071202) holds the source
snapshot of v0.2.1 and the three data files below; Zenodo record
[24507470](https://zenodo.org/records/24507470) (v0.2.2) holds its source
snapshot only. The same three files are
attached to the GitHub releases
[`v0.2.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.0) and
[`v0.2.1`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.1).

| File | Size | What it holds |
| --- | ---: | --- |
| `IntP-JSA-complete-data-20260918.tar.xz` | 121 MB | The frozen campaign archive `IntP-JSA-consolidated-data/`: `final/` holds the six campaigns behind every figure (2394 cells, `final/MANIFEST.md`); `superseded/`, `superseded-prerun-originals/` and `dev-runs/` keep the audit trail; `derived/` holds the IADA train sets. `00-README.md` explains the layout |
| `across-intp-jsa-results-v0.2.0.tar.gz` | 88 MB | The v0.2.0 results payload: campaigns 01 to 05 with their reports and rendered figures. The figure sequence below uses the complete archive, which also carries campaign 06 (overhead) |
| `SHA256SUMS` | | Checksums of both tarballs |

The data tarballs are released under CC BY 4.0; the code is under MIT (see
[LICENSE](LICENSE)).

### Figure and table map

Scripts live under `bench/`; inputs are paths inside
`IntP-JSA-complete-data-20260918.tar.xz`, relative to
`IntP-JSA-consolidated-data/final/`. "Output" names the file the script
writes when it differs from the manuscript's file name. Figure numbers are those of
the revised article, which has nine figures; [PAPER-SYNC.md](PAPER-SYNC.md) has the
numbers that they had before.

| Manuscript | File | Script | Input | Output | Corrections |
| --- | --- | --- | --- | --- | --- |
| Figure 1, attribution path | `fig_arch.pdf` | `plot/plot-fig-arch.py --attribution-only` | none (schematic) | | none |
| Figure 2, agreement with bare metal and with the host | `fig_agreement.pdf` | `plot/plot-validity-figures.py` | (a) `cross-deployment.tsv` (regenerated, see below); (b) the runs of `01-tier-a-cross-deployment/` and, for `cpu`, of `../dev-runs/container-solo-5cls-r2/` | | excluded-runs |
| Figure 3, `membw_est` | `fig_membwproxy.pdf` | `plot/plot-fig2-3-4-6-8-jsa.py --tag-status` | `01-tier-a-cross-deployment/` | `Figure_4.pdf` | excluded-runs |
| Figure 4, each victim under colocation with the aggressor | `fig_victims.pdf` | `plot/plot-validity-figures.py` | `02-w5-colocation/w5-victim-delta-tagged.tsv` (regenerated, see below; C39) | | excluded-runs, mbw-ceiling, llcocc-proxy |
| Figure 5, throughput loss and response of the metrics | `fig_neighbors.pdf` | `plot/plot-neighbors.py` | `loss.tsv` and `response.tsv` from `analyze-neighbors.py --tsv` on the runs of the second host (D63) | | none |
| Figure 6, overhead on the second host | `fig_cost.pdf` | `plot/plot-cost.py` | `cost.tsv` from `analyze-neighbors.py --cost --tsv` on the runs of the second host (D63) | | none |
| Figure 7, sampling interval | `fig_intervals.pdf` | `plot/plot-validity-figures.py` | `cadence-by-env.tsv` from `analyze-cadence.py 03-cadence-sweep/ --by-env` | | llcocc-proxy |
| Figure 8, reliability levels | `fig_levels.pdf` | `plot/plot-validity-figures.py` | `cross-deployment-tagged.tsv` (regenerated, see below) and `CLAIM_CLASS` in `intp_metrics.py` | | unmeasured-metrics |
| Figure 9, decision procedure | | `plot/fig-procedure.tex` (TikZ, with `pdflatex`) | none | | none |
| Figure S1, automation | `fig_pipeline.pdf` | `plot/plot-fig-pipeline.py` | the scripts of the automation in this repository, from which it takes the stages and the file names | | none |
| Figure S2, preemption | `fig_preempt.pdf` | `plot/plot-fig2-3-4-6-8-jsa.py --tag-status` | `01-tier-a-cross-deployment/` | `Figure_14.pdf` | excluded-runs, mbw-ceiling |
| Figure S3, real applications | `fig_fingerprint_v33.pdf` | `plot/plot-tierb-fingerprint.py --variants v3.3` | `04-tier-b-realapps/` and `05-tier-c-dsb/` via `analyze-tierb.py --tag-status` | | none |
| Figure S4, availability | `fig_availability.pdf` | `plot/plot-fig2-3-4-6-8-jsa.py --tag-status` | `01-tier-a-cross-deployment/` | `Figure_2.pdf` | excluded-runs, unmeasured-metrics |
| Figure S5, overhead on the first host | `fig_overhead.pdf` | `analyze-cadence-overhead.py --jsa-style` | `06-cadence-overhead-F9/` | | none |

"Corrections" names what the analysis applies to the archived data on the way
to the figure; the archive itself is never modified. `llcocc-proxy` is read
from each capture's own header, and the others are tables under
[provenance/](provenance/). `bench/intp_metrics.py` applies all four in the
code every analysis shares, and the scripts that read captures directly follow
the same rules:

- `mbw-ceiling.tsv` rescales the banked v3.3 `mbw` cells measured against a
  placeholder ceiling (C39). `INTP_MBW_RAW=1` undoes it.
- `excluded-runs.tsv` drops runs whose profiler watched the wrong target. In 33 of them it was the
  `init.scope` of an Incus container: 15 solo runs of `01-tier-a-cross-deployment`
  (and their copies in `02-w5-colocation`; C42), and 18 of the two earlier
  reference sets, 2 of 250 and 16 of 864 (D64). In 75 of the 250, it was the whole system,
  because the harness gave the C variant no target in Docker, Podman and k3s (D66).
  `bench/check-excluded-runs.py` checks the list against the data, and
  `INTP_ALL_RUNS=1` keeps the runs. It changes Figure 2 (two Incus marks of the
  C variant in (a), and 12 of the 100 points in (b)), Figure S2
  (six values in the Incus column) and `fig_anomaly.pdf` (the panel titles' p-values),
  the lowest ratios of `cpu` in Table S5 (0.90 and 0.92 instead of 0.93 and 0.91,
  from `bench/analyze-host-agreement.py`), the correlation of `llcmr` of the C variant in the
  250 runs (0.70 instead of 0.90, from `bench/analyze-validity.py --only rank`) and the number of
  tests of Section 5.4 (642 instead of 626); the other figures are pixel-identical.
- `llcocc-proxy`: where a capture's header declares the miss-ratio proxy as
  its `llcocc` backend (v2.1 in the KVM guest, 372 captures), `llcocc` is
  rebuilt as the `llcmr` of the same row, clamped at 99 (D31). That is what
  the proxy returns since its fix; the archived readings came from a window
  of microseconds (D29). `INTP_LLCOCC_RAW=1` keeps the archived readings. It
  changes the `llcocc` of the C variant in the KVM guest in Figure 4 (the disk
  victim, no change instead of a fall), in Figure 7 (app16, 31 % instead of 29 %)
  and in `fig_anomaly.pdf` (from below bare metal to above it); the other figures are
  pixel-identical.
- `unmeasured-metrics.tsv` lists metrics that a set of runs printed as a number
  without measuring them: `mbw` and `llcocc` of v2.1 in Incus, which read 0
  because the profiler had no task in its monitoring group (C38, F2 in Incus).
  They count as unavailable. `bench/check-excluded-runs.py` checks this list
  too, and `INTP_UNMEASURED_RAW=1` keeps the zeros. Without the zeros, Figure 8
  and Figure S4 have the two cells of the C variant in Incus as unavailable,
  `fig_anomaly.pdf` has no Incus box in the `mbw` and `llcocc` panels of the C variant
  (the title of the second goes from p = 1.77e-09 to 1.46e-06, still `***`), and
  Table S4 has 14 readings as not measured, instead of nine more that differ and
  five more below 5 points; the other figures are pixel-identical.
  `cross-deployment.tsv` goes from 994 to 980 rows.

`fig_anomaly.pdf`, with `figA_anomaly_v33.pdf`, was a figure of the supplement until v0.3.2, and
the render below still draws it. It also differs from the renders up to v0.2.6 in its two `netp` panels,
which lacked the KVM guest: `make-aggregate-means.py` dropped that column of
the guest's captures (D32). The title of the C variant's panel reads p = 0.437
where it read 0.429.

Figure 3 has a line at 64 bytes per miss instead of one at equal numbers, and
Figure S4 all fifteen metrics instead of eleven (D54). Since D62, Figure 3 gives no
rho: its points are single runs, and the correlation over the loads is in the text.
Figure S3 has larger numbers; its content is the same. The names in Figure S1
were typed in its script until v0.3.2. Now they come from the code of the automation, and the script
stops when a stage or a file has another name.

`fig_faithfulness.pdf`, `fig_victim.pdf`, `fig_vmproxy.pdf`, `fig_cadence.pdf` and
`fig_claimclass.pdf` were Figures 2, 5, 6, 8 and 9 until v0.3.2. The one-command
render below still draws them, for the texts of that release, and also
`fig_psi.pdf`, `fig_fingerprint.pdf` and `fig_fingerprint_v21_prefix.pdf`.

| Manuscript | Source |
| --- | --- |
| Table 3, environments | `final/*/metadata.txt`, `capabilities.env`, `variants.manifest` in the archive; host build in [bench/setup/REPRODUCTION.md](bench/setup/REPRODUCTION.md). The table names the environments Docker, Podman, Incus, k3s and KVM guest, as the figures do; the archive keeps the ids `container`, `container-podman`, `container-lxc`, `container-k8s` and `vm-guest` (DECISIONS.md D21) |
| Table 4, workloads | `bench/run-intp-bench.sh` (synthetic layer), `bench/workloads/compose/` and `bench/setup/stage-next-campaigns.sh` (real applications and DeathStarBench) |
| Table 5, experiment sets | `bench/analyze-validity.py --only sets` on the whole archive; `final/MANIFEST.md` in the archive has the cell counts per experiment set |
| Table 6, one workload in four situations | `bench/analyze-validity.py --only overview` on the whole archive |
| Table 7, reliability level of the original metrics | [docs/reports/p2-cross-deployment-15metric.md](docs/reports/p2-cross-deployment-15metric.md), [docs/reports/W4-faithfulness-r2.md](docs/reports/W4-faithfulness-r2.md) and the claim classes in `bench/intp_metrics.py`; the notes on `cpu`, `bench/analyze-validity.py --only equivalence` |
| Table 8, original and complementary metrics in the VM | [docs/reports/portable-faithfulness.md](docs/reports/portable-faithfulness.md), [docs/reports/w5-victim-delta.md](docs/reports/w5-victim-delta.md) |
| Table 9, each victim in the VM | `bench/analyze-validity.py --only guest` on the whole archive (DECISIONS.md D62); the last column, the throughput loss on bare metal, from `bench/analyze-article-text.py` |
| Table 10, and Tables S7 to S12: the experiments of the second host | `bench/analyze-neighbors.py` on their runs (D63, D65, D70 and D73; the results are in D72 and D74) |
| Section S8, `blk` of the disk load inside the VM | `bench/analyze-cause-tests.py` on `bench/cause-tests/readings/guest-disk-pauses.tsv` and `guest-disk-pauses-seconds.tsv` (D71 and D75) |
| Table S1, corrections and open findings | [docs/ARTICLE-CORRECTIONS.md](docs/ARTICLE-CORRECTIONS.md) describes each item; [docs/DECISIONS-container.md](docs/DECISIONS-container.md) (C-entries, including C39) and [DECISIONS.md](DECISIONS.md) D16 to D18 (the v0.2.1 fix) |
| Table S2, defects of the conference releases | `bench/analyze-cause-tests.py` on `bench/cause-tests/readings/conference-defects.tsv` ([DECISIONS.md](DECISIONS.md) D25 to D27, D34 and D36) |
| Table S3, unit and source of the metrics | the source of the two variants, `variants/v2.1-c-abi-cgroup` and `variants/v3.3-ebpf-core-cgroup` |
| Table S4, equivalence of the containers to bare metal | `bench/analyze-validity.py --only equivalence` on the whole archive (D62) |
| Table S5, evidence for the reliability levels | `bench/analyze-validity.py --only rank` on the whole archive (D62), and `bench/analyze-host-agreement.py` for `cpu` |
| [docs/ARTICLE-CORRECTIONS.md](docs/ARTICLE-CORRECTIONS.md), part 2: `mbw` of the conference releases against the bandwidth that stress-ng reports | `bench/analyze-first-study.py` on the v0.1.0 artifact (D25, D26) |
| The same, correlation between the conference releases | `bench/analyze-conference-agreement.py` on `aggregate-means.tsv` of the v0.1.0 artifact (DECISIONS.md D36) |
| The same, numbers of the text | `bench/analyze-first-study.py` on the v0.1.0 artifact, with `consolidation-raw` as the second argument, and on the two earlier sets of May 2026 (Zenodo 25722566) for the 55 and 65 % of lost samples; `bench/analyze-conference-agreement.py` on the v0.1.0 artifact; `bench/analyze-cause-tests.py` for the second host |
| [docs/ARTICLE-DETAILS.md](docs/ARTICLE-DETAILS.md), when the runs were made | `bench/analyze-validity.py --only order` on the whole archive (D62) |
| Table S6, the same loads on two dates | `bench/analyze-validity.py --only drift` on the whole archive (D62) |
| Section S2, item (xvii): one load under both variants | `bench/analyze-variant-pairs.py` on `01-tier-a-cross-deployment/` (DECISIONS.md D35 and D36) |
| Section 6.4.1: how far the runs without a profiler lie from their median | `bench/analyze-cadence-overhead.py` ([docs/reports/p2-cadence-overhead.md](docs/reports/p2-cadence-overhead.md)) |
| Section S2, items (vi) and (x), and Section S6: noise of `cpu`, agreement of the variants, cells of the excluded runs | `bench/analyze-host-agreement.py` on `01-tier-a-cross-deployment/` and on `dev-runs/container-solo-5cls-r2`, and `bench/check-excluded-runs.py` |
| Sections 6.2.3, 6.2.4, 6.3.2, 6.4.2, 7.4 and S1 to S5: numbers of the text that come straight from the archive | `bench/analyze-article-text.py` on the whole archive |
| Sections 4.4, 5.4, 6.1.1, 6.1.2, 6.2.3, 6.3.2, 7.2 to 7.4, S2 (items i, iii-b and xvi), S4, S6 and S7: equivalence of the containers, rank over the loads, the estimate of the memory bandwidth, each victim in the VM, order and stability of the runs | `bench/analyze-validity.py` on the whole archive (DECISIONS.md D62) |
| Section S2, items (iii-b), (xi), (xvi) and (xvii), and Section S3: tests on the second host | `bench/analyze-cause-tests.py` on `bench/cause-tests/readings/` (DECISIONS.md D40 and D46) |
| Sections 6.3.2 and S4: the victims on the second host | the 120 runs of [bench/plot/dissertation/second-host-runs.tsv](bench/plot/dissertation/second-host-runs.tsv), and `victim-speed.py` next to it; `bench/analyze-cause-tests.py` for the clock and the killed workers |

Table 1 (the original IntP, the releases of the conference paper and the variants of the article)
comes from the source of each release and from the two papers, and Table 2 (comparison with prior
systems) from the literature; neither has a data source here. [PAPER-SYNC.md](PAPER-SYNC.md) records how each figure and
number reached the manuscript.

The figures of the Master's dissertation, which reports both studies, come from
one command, [`bench/render-dissertation-figures.sh`](bench/render-dissertation-figures.sh).
[bench/plot/dissertation/](bench/plot/dissertation/README.md) says how to run it
and what each file shows.

### Regenerate the figures without a testbed

Needs Python 3 with `pip install -r bench/plot/requirements.txt`; no root, no
RDT hardware. From an empty directory:

```bash
git clone --branch v0.5.0 https://github.com/GGRV-PUCRS/across-intp.git
mkdir jsa-data && cd jsa-data
for f in IntP-JSA-complete-data-20260918.tar.xz SHA256SUMS; do
  curl -LO "https://zenodo.org/records/23071202/files/$f"
done
grep IntP-JSA-complete SHA256SUMS | sha256sum -c -
tar xJf IntP-JSA-complete-data-20260918.tar.xz
mkdir ../runs && cd ../runs    # the runs on the second host, for Figures 5 and 6
for f in across-intp-second-host-runs-20261231.tar.xz across-intp-second-host-runs-20270102.tar.xz SHA256SUMS; do
  curl -LO "https://github.com/GGRV-PUCRS/across-intp/releases/download/v0.5.0/$f"
done
sha256sum -c SHA256SUMS
for f in across-intp-second-host-runs-*.tar.xz; do tar xJf "$f"; done
cd ../across-intp
D=../jsa-data/IntP-JSA-consolidated-data/final
R=../runs/across-intp-second-host-runs-20261231
OUT=../jsa-figs; mkdir -p "$OUT"

# Excluded runs (provenance/excluded-runs.tsv) against the data; prefix every
# command below with INTP_ALL_RUNS=1 to keep them, and with INTP_LLCOCC_RAW=1
# to keep the archived llcocc proxy readings (pre-correction figures).
python3 bench/check-excluded-runs.py $D/01-tier-a-cross-deployment $D/02-w5-colocation \
    $D/../dev-runs/container-solo-5cls-r2 $D/../superseded/intp-bench-20260605_130235

# Derived tables. The first call rewrites the archive's cross-deployment.tsv,
# which predates the app16/app17 rows (710 rows; regenerated: 980).
python3 bench/analyze-cross-deployment.py $D/01-tier-a-cross-deployment --out $OUT/xdeploy.md
python3 bench/analyze-cross-deployment.py $D/01-tier-a-cross-deployment --tag-status --out $OUT/xdeploy-tagged.md
python3 bench/analyze-cross-deployment.py $D/02-w5-colocation --w5 --tag-status --out $OUT/w5.md
python3 bench/analyze-host-agreement.py $D/01-tier-a-cross-deployment   # Section 6.1.1 cpu range and llcmr rho
python3 bench/plot/make-aggregate-means.py $D/01-tier-a-cross-deployment \
    --out $D/01-tier-a-cross-deployment/aggregate-means.tsv
python3 bench/analyze-tierb.py $D/04-tier-b-realapps --tag-status --tsv $OUT/fp-tierb.tsv --out $OUT/tierb.md
python3 bench/analyze-tierb.py $D/05-tier-c-dsb --tag-status --tsv $OUT/fp-tierc.tsv --out $OUT/tierc.md
{ cat $OUT/fp-tierb.tsv; tail -n +2 $OUT/fp-tierc.tsv; } > $OUT/fingerprints-tagged.tsv
python3 bench/analyze-cadence.py $D/03-cadence-sweep --by-env --tsv $OUT/cadence-by-env.tsv --out $OUT/cadence.md

# Figures (file names per the map above)
python3 bench/plot/plot-validity-figures.py $D/.. --cross $D/01-tier-a-cross-deployment/cross-deployment.tsv \
    --tagged $D/01-tier-a-cross-deployment/cross-deployment-tagged.tsv \
    --w5 $D/02-w5-colocation/w5-victim-delta-tagged.tsv --cadence $OUT/cadence-by-env.tsv --out $OUT   # 2, 4, 7 and 8
python3 bench/plot/plot-fig2-3-4-6-8-jsa.py $D/01-tier-a-cross-deployment --tag-status --out $OUT/set1
python3 bench/plot/plot-fig-arch.py --attribution-only --out $OUT/fig_arch.pdf
python3 bench/analyze-cadence-overhead.py $D/06-cadence-overhead-F9 --tsv $OUT/overhead.tsv \
    --out $OUT/overhead.md --fig $OUT/overhead --jsa-style $OUT/fig_overhead.pdf
python3 bench/plot/plot-fig-pipeline.py --out $OUT/fig_pipeline.pdf
python3 bench/plot/plot-fig9-a3-jsa.py $D/01-tier-a-cross-deployment --out $OUT/anomaly
python3 bench/plot/plot-tierb-fingerprint.py $OUT/fingerprints-tagged.tsv \
    --variants v3.3 --pdf $OUT/fig_fingerprint_v33.pdf
python3 bench/plot/plot-graphical-abstract-jsa.py $D/01-tier-a-cross-deployment --out $OUT
python3 bench/analyze-neighbors.py --vm $R/d63/vm --bare $R/d63/bare --cost $R/d63/cost \
    --only loss,response,cost --tsv $OUT/runs > $OUT/runs.md
python3 bench/plot/plot-neighbors.py $OUT/runs --out $OUT/fig_neighbors.pdf   # 5
python3 bench/plot/plot-cost.py $OUT/runs --out $OUT/fig_cost.pdf             # 6
```

`00-README.md` in the data file of the second host has the command for each of its tables
(Table 10 and Tables S7 to S12 of the article).

Checked on 2026-12-31 with the files of the archive and the data file of the second
host (Python 3.12): Figures 1 to 8 of the article and the five of its supplement come
out pixel-identical to those in the text at 600 dpi, Figures 1 to 3 with Matplotlib
3.10.9 and the others with 3.11.1. Between the two versions the content is the same,
and labels and legends move by up to a few points. Matplotlib writes the date into
every PDF, so no file is byte-identical. Figure 9 is the picture of
`bench/plot/fig-procedure.tex`, which the article inputs.

**In one command.**
`bench/render-jsa-paper-figures.sh [--all-runs] [--raw-llcocc] DATA_ROOT OUT_DIR`
runs the same steps against the extracted archive without writing into it
(symlink farms and a staging directory under `/tmp`, or under `JSASTAGE`); it
regenerates `cross-deployment.tsv` in the farm. It also draws the earlier figures
(see above), but not Figures 5 and 6, which need the runs of the second host: the
three commands above draw them, and so does `bench/render-dissertation-figures.sh`
with its fourth argument. With both options it renders the figures without C42 and
D31, except the `netp` panels of `fig_anomaly.pdf` (D32). Its simulation figures
(`fig_truthscore`, `fig_idi_decomp`, the oracle figures) read the IADA results
under `bench/iada/results/`. It ends by checking values printed in the
figures, through `pymupdf` or, without it, `pdftotext`.

### Requirements to re-run the campaigns

Re-measuring, as opposed to re-plotting, needs:

- an Intel CPU with RDT exposed through `resctrl` (the testbed is a Xeon Gold
  5412U, Sapphire Rapids);
- cgroup v2;
- root;
- the kernel the campaigns ran on, 6.17.0-35-generic (Ubuntu 24.04.4 LTS);
- an ext4 filesystem for the work directory, where the archived campaigns
  wrote (see below).

The VM leg also needs KVM with PMU pass-through. Host provisioning, calibration
and the step-by-step checklist are in
[bench/setup/REPRODUCTION.md](bench/setup/REPRODUCTION.md).

The experiments of the second host (D63, D65, D70 and D73) ran on a 2x Xeon Silver
4514Y (Emerald Rapids) with Ubuntu 26.04.1 and Linux 7.3.8. Each set ran unattended from one of the queues of `bench/second-host/`, which are the
scripts that ran there with the paths of the host as variables
([bench/README.md](bench/README.md)). A queue fixes where the victim, the other
workload and the profiler run, stops the timers and the engines of the host before
the first run, tries each path before the first round, and logs how busy the host
is. The runs in a VM need the guest image of `bench/setup/build-bench-vm.sh`. The
test of the disk load in a guest (D71) is `bench/cause-tests/guest-disk-pauses.sh`.

### Work directory, filesystem and swap

Two settings that each engine would otherwise choose change what the
profilers read, so the harness fixes them in every environment and records
them in each run's `run.json` (decision C43 in
[docs/DECISIONS-container.md](docs/DECISIONS-container.md)):

- **Where the workload writes.** stress-ng writes its files in one host
  directory, `<output-dir>/.workdir` unless `INTP_BENCH_WORKDIR` names
  another, bind-mounted into every container. Left to the engine, a
  container writes into its own storage (overlayfs over the filesystem that
  holds `/var/lib/docker`, or the Incus storage pool), and the filesystem
  decides the reading: app13's `--hdd` stressor truncates and rewrites
  unlinked files, which ext4 flushes to disk at close and btrfs keeps in
  memory. On one host, the same stressor read `blk` 100 % on ext4 and 0 on
  btrfs, and moved from disk-bound to memory-bound. The preflight requires
  ext4. To measure another filesystem, point `INTP_BENCH_WORKDIR` at it and
  set `INTP_BENCH_WORKDIR_FS` to its type (or `any`); `INTP_BENCH_WORKDIR=engine`
  keeps each engine's storage, to study the storage drivers.
- **Swap.** Docker and podman give a container as much swap as memory; Incus
  gives none, and the kubelet none by default. At its memory limit a tenant
  without swap evicts and re-reads its own file pages, which the profilers
  see as disk and memory-bandwidth load. The harness gives bare metal,
  docker, podman, Incus and Kubernetes the same swap limit as `--bench-mem`
  (`INTP_BENCH_SWAP_PARITY=0` to leave each engine's default). A pod gets
  it, and `memory.oom.group` = 0 like the other engines, written into its
  container's cgroup after it starts (C44): with the kubelet's defaults the
  pod has no swap and its first OOM kill takes the whole pod. Parity
  holds while the host's swap device has room, and the preflight warns
  when the device is smaller than the limit. Past memory plus swap, an
  Incus tenant's own init and daemons re-read their executables from disk,
  while a docker tenant loses workers to the OOM killer.

Each run records `workdir`, `workdir_fstype`, `workdir_source` (the device),
`memory_max`, `memory_swap_max` and `memory_oom_group`. The same two checks apply to any
measurement with intp: compare tenants whose scratch files sit on the same
filesystem, and read each tenant's `memory.swap.max` before reading its disk
or memory-bandwidth metrics.

<img src="docs/images/across-intp.png" alt="Across-IntP: Linux interference profiler with multi-variant comparison of SystemTap, procfs, bpftrace, and eBPF/CO-RE instrumentation." width="720">

This repository contains eleven implementation variants of IntP, an interference
profiler that collects 7 metrics from the Linux kernel. The variants are
organized for systematic comparison as part of a Master's dissertation on
kernel instrumentation for interference profiling (PPGCC/PUCRS, advisor
Prof. Cesar De Rose). It is the companion artifact of the SBAC-PAD 2026 paper
that reports the comparison.

**Three of the eleven are the measured versions** the paper evaluates:
**V0.2 (intp-baseline)**, the legacy-faithful reference, which keeps the 2022
SystemTap probe set verbatim and isolates the two RCU-unsafe operations in a
userspace helper; **V2 (C-ABI)**, a portable C implementation on stable
userspace ABIs; and **V3.2 (eBPF-CORE)**, eBPF/CO-RE with in-kernel
aggregation. Six more (stap-2022, stap-nollc, stap-nohelper, stap-modern,
ebpf-ring, bpftrace) are structural evidence: they document the portability and
reliability cliffs, prove out an architecture, or corroborate the measured
results. The remaining two per-cgroup variants, **V2.1 (c-abi-cgroup)** (pure
C, per-cgroup attribution) and **V3.3 (ebpf-core-cgroup)** (eBPF/CO-RE,
per-cgroup, in-kernel aggregation), are the active profilers for the
cross-deployment work of the JSA article. The comparison axes are **portability,
overhead, and fidelity**.

## About

**Author:** André Sacilotto (PPGCC/PUCRS)
**Advisor:** Prof. Cesar De Rose
**Program:** Post-Graduate Program in Computer Science -- PPGCC, PUCRS
**Research Area:** Cloud computing performance, kernel instrumentation, interference profiling

### Background

IntP (Interference Profiler) is a SystemTap-based tool for measuring resource
interference between co-located workloads in cloud environments. It was introduced in
the doctoral thesis of Miguel G. Xavier (PUCRS, 2019) and was in use inside the research
group for years before Xavier et al. published it as an article in 2022, with its source
code in [projectintp/intp](https://github.com/projectintp/intp). V0 in this repository
is an identical copy of that script, kept only as the reference for what existed before.
IntP collects seven low-level metrics (network physical, network stack, block I/O,
memory bandwidth, LLC miss ratio, LLC occupancy, CPU) to characterize how one tenant's
resource usage affects another's performance.

This work extends and refactors IntP to support modern Linux kernels (6.8+) and
modern instrumentation frameworks (bpftrace, eBPF/CO-RE), addressing the fragility of
the original SystemTap approach across kernel versions and hardware architectures.

### Research Goals

1. Reproduce the original IntP baseline (stap-2022) and document breakage on kernel 6.8+.
2. Develop minimal patches to restore functionality on current kernels (stap-nollc, stap-nohelper) and stap+helper hybrids that recover full metric coverage without RCU-unsafe operations: legacy-intp-baseline on kernel 5.15 GA (Ubuntu 22.04, paper-faithful stap-2022 semantics) and stap-modern on kernel 6.8+.
3. Implement kernel-module-free alternatives using procfs/perf_event (C-ABI), bpftrace, and eBPF/CO-RE (ebpf-ring).
4. Compare all eleven variants across the paper's three axes (portability, overhead, and fidelity) plus deployment complexity and safety.

### Status

Role names follow the paper's Table I. **Measured** marks the three versions the
paper's results are computed from; the rest are structural evidence, except the
two per-cgroup variants, which are the cross-deployment profilers of the JSA article.

| Variant | Role (paper Table I) | Status |
| --------- | -------- | -------- |
| V0 (stap-2022) -- Original (SystemTap, needs `intel_cqm` driver; mainline removed it in 4.14) | Cliff (portability) | Reference only; in practice runs only on a pre-4.14 mainline kernel, an enterprise kernel still carrying the `intel_cqm` backport, or a custom build with the driver restored |
| V0.1 (stap-nollc) -- Updated (SystemTap, LLC disabled) | Cliff (portability, partial) | Complete; recovers compilation at the cost of `llcocc` (6/7 metrics) |
| V0.2 (legacy-intp-baseline) -- Stap + userspace helper (SystemTap, 5.15 GA, stap-2022-faithful, RCU-safe) | **Measured** (`intp-baseline`) | Complete; the campaign's UB22 leg (kernel 5.15.0-177) |
| V1 (stap-nohelper) -- Stap-native (SystemTap, 6.8+, mbw/llcocc disabled) | Cliff (reliability) | Complete; emits `mbw`/`llcocc` as zeros and destabilizes `systemd-logind`; that is the result it exists to show |
| V1.1 (stap-modern) -- Stap + userspace helper (SystemTap, 6.8+, full metrics, RCU-safe) | Arch. proof (kernel 6.8) | Complete; carries the V0.2 helper design to 6.8 to prove SystemTap needs it there. Not a measured endpoint. HiBench distributed-mode limitation documented in METRICS-ALIGNMENT.md |
| V2 (C-ABI) -- C / procfs / perf_event / resctrl | **Measured** | Complete; the campaign's UB24 leg (kernel 6.8.0-111) |
| V2.1 (c-abi-cgroup) -- C, per-cgroup attribution (cgroup v2 + perf cgroup mode, no eBPF) | JSA profiler | Active; validated on Hetzner Sapphire Rapids |
| V3.1 (bpftrace) -- bpftrace + Python orchestrator | Companion (corroboration) | Complete; mirrors V3's attachment points |
| V3 (ebpf-ring) -- eBPF/CO-RE (libbpf, ring-buffer-streaming) | Predecessor (mechanism) | Complete; retained to contrast overhead profiles with V3.2; it is the variant that shows the ~194-416x context-switch amplification |
| V3.2 (eBPF-CORE) -- eBPF/CO-RE (libbpf, in-kernel-aggregating, paper §III-A) | **Measured** | Complete; the campaign's UB24 leg (kernel 6.8.0-111) |
| V3.3 (ebpf-core-cgroup) -- eBPF/CO-RE (libbpf, per-cgroup, in-kernel-aggregating) | JSA profiler | Active; validated on Hetzner Sapphire Rapids |

All measurements were collected on a single-socket Intel Xeon Gold 5412U
(Sapphire Rapids, 24 physical / 48 logical cores, 256 GB DDR5), dual-booted
across the two kernel series.

### Citation

If you use this software in your research, please cite it using the metadata in
[CITATION.cff](CITATION.cff). A full thesis citation will be added upon defense
(expected until March 2027).

### Where the measurement data lives

**The campaign data and the rendered figures are not files in this repository.**
Cloning the repository will not produce them; download them instead.

- **JSA article, first host (v0.2.0 campaigns; code cited as v0.5.0, data as v0.2.1)**: Zenodo record
  [23071202](https://zenodo.org/records/23071202) (version DOI
  10.5281/zenodo.23071202) holds `across-intp-jsa-results-v0.2.0.tar.gz`,
  `IntP-JSA-complete-data-20260918.tar.xz` and `SHA256SUMS`. The same files are
  attached to the GitHub releases
  [`v0.2.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.0) and
  [`v0.2.1`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.1). See
  [JSA artifact](#jsa-artifact-release-v050) for what each file holds.
- **JSA article, second host (runs of 29 to 31 December 2026)**:
  `across-intp-second-host-runs-20261231.tar.xz` (13 MB, 236 MB when extracted) and
  its `SHA256SUMS`, attached to release
  [`v0.4.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.4.0) and archived in its
  Zenodo record ([10.5281/zenodo.25852726](https://doi.org/10.5281/zenodo.25852726)). It holds
  the output of the 2,129 runs of D63, D65, D70, D71 and D73 as the harness wrote it,
  what the queues logged, and a guide, `00-README.md`, with the command for each table
  of the article. The name of the host is `second-host` in it; nothing else in any file
  was changed ([DECISIONS.md](DECISIONS.md) D76).
- **JSA article, second host (runs of 2 January 2027)**:
  `across-intp-second-host-runs-20270102.tar.xz` (3.6 MB, 54 MB when extracted), attached to
  release [`v0.5.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.5.0) and archived in its
  Zenodo record ([10.5281/zenodo.25898713](https://doi.org/10.5281/zenodo.25898713)), both with the file
  of December; `SHA256SUMS` has the checksums of both. It holds the output of
  the 240 runs of D78 as the harness wrote it, what the queue logged, and a guide,
  `00-README.md` ([DECISIONS.md](DECISIONS.md) D82).
- **SBAC-PAD paper**: release assets of
  [`v0.1.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.1.0), about 350 MB of
  measurement output that would swamp a source tree. The same three files are a Zenodo
  record of their own, [25854139](https://zenodo.org/records/25854139) (DOI 10.5281/zenodo.25854139, D77);
  the release itself has no version DOI:

| v0.1.0 release asset | What it holds |
| --- | --- |
| `across-intp-sbac-results-v0.1.0.tar.gz` | The anonymized campaign payload: the fusion tree of `run.json` records and profiler traces, `aggregate-means.tsv`, the fragility tables, the §V backing tables under `paper-tables/`, and `published/` with the 33 figure PDFs (13 of them camera-ready renders) plus `QA-FIGS.md`, the typography gate report |
| `consolidation-raw.tar.gz` | The pre-anonymization raw sources: the five measurement sessions, on the two systems of one host (D41), the auxiliary reruns behind the §V-B amplification result, and the fusion trees with their PROVENANCE records |
| `SHA256SUMS` | Integrity reference covering both tarballs |

- **The runs of May 2026 before the SBAC-PAD campaign**: Zenodo record
  [25722566](https://zenodo.org/records/25722566) (DOI 10.5281/zenodo.25722566), 93 MB.
  Eight figures of the dissertation compare the first study with them
  ([bench/plot/dissertation](bench/plot/dissertation/README.md)). Their variants were not
  final. For results, use the v0.1.0 assets.

What this repository *does* carry is everything that **produced** those assets:
the eleven variants under `variants/`, the campaign drivers and complete plotting
pipeline under `bench/`, and
[sbac-results/PROVENANCE.md](sbac-results/PROVENANCE.md), the chain from the
SBAC-PAD measurement sessions to the published tarballs (the JSA counterpart is
[provenance/v0.2.0/](provenance/v0.2.0/README.md)). Note that `sbac-results/` holds
that provenance record and its README **only**; the results themselves are in
the release assets, not in that directory.

In [docs/READER-MAP.md](docs/READER-MAP.md) every row is tagged **repo:** or
**artifact:** precisely so this stays unambiguous.

### Releases

| Release | What it is |
| --- | --- |
| [`v0.1.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.1.0) | The SBAC-PAD 2026 artifact, with the data assets above. The `release/v0.1.0` branch holds the same tree for browsing without downloading. |
| [`v0.2.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.0) | Superseded by v0.2.1 (code fix; same data). The JSA campaigns ran with this release: the container-based interference work (v2.1 and v3.3 per-cgroup profilers, the cross-deployment suite, the IADA simulator campaigns). Campaign results and the frozen campaign archive are attached as release assets. See `docs/DECISIONS-container.md` and DECISIONS.md D15. |
| [`v0.2.1`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.1) | The JSA article's data record (Zenodo 23071202); its code is superseded by v0.2.2. Fixes v2.1 per-thread scheduler metrics (`schedlat`, `psp`) and recursive RDT enrollment (C38); the affected cells are not re-measured. The data assets are the v0.2.0 ones, unchanged; see [provenance/v0.2.0/](provenance/v0.2.0/README.md) and DECISIONS.md D16 to D18. |
| [`v0.2.2`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.2) | Version DOI 10.5281/zenodo.24507470; the JSA article's code until v0.2.7. Rescales the banked v3.3 `mbw` cells in the analysis (C39), renders the figures in the revised manuscript's vocabulary (D22) and adds the opt-in `--cpu-norm cgroup` (C40); nothing re-measured, data in the v0.2.1 record. See DECISIONS.md D23. |
| [`v0.2.3`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.3) | Version DOI 10.5281/zenodo.25133106. Code fixes for the [defects found after publication](#defects-found-after-publication): IMC encoding, uncore reads on every socket, request-owner `blk` (D25) and the populated-channel `mbw` ceiling of v2/v2.1 (D26), ported from intp 0.10.0; built binaries removed from the repository (D26). Nothing re-measured; the JSA results stay those of v0.2.2 and the v0.2.1 data record. |
| [`v0.2.4`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.4) | Version DOI 10.5281/zenodo.25195982. Code and analysis fixes from the audit on the two-socket host (D27, C42 to C45): LL-cache events on every CPU, `llcocc` over every socket, the default-route `netp` interface, the resctrl rescan, eBPF `cpu` from `sched_stat_runtime`, per-CPU sums in v3.1, thread-keyed intervals in v1/v1.1; harness fixes for containers, LXC, Kubernetes, VM overlays, one ext4 work directory and equal swap; the 15 Incus init.scope runs excluded by a checked table, and the JSA figures rendered with or without them. The JSA data and its code citation (v0.2.2) do not change. |
| [`v0.2.5`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.5) | Version DOI 10.5281/zenodo.25199861. The v2/v2.1 `llcocc` proxy repeats `llcmr` instead of reading a window of microseconds, ported from intp 0.10.1; records two guest effects on LLC readings (D29). Nothing re-measured; data in the v0.2.1 record. |
| [`v0.2.6`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.6) | Version DOI 10.5281/zenodo.25205568. The ctxsw amplification test of v3.2 and v3.3 compares medians of 1 s samples under a stress-ng switch pair, with the baseline split around the profiler, ported from intp (D30). No profiler code changes; nothing re-measured; data in the v0.2.1 record. |
| [`v0.2.7`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.7) | Version DOI 10.5281/zenodo.25218281; the JSA article's code until v0.2.8. The analysis rebuilds the v2.1 guest `llcocc`, recorded with the proxy D29 fixed, from the archived `llcmr` of the same rows (D31; `INTP_LLCOCC_RAW=1` keeps the archived readings), and `make-aggregate-means.py` keeps the guest's `netp` column (D32). No profiler code changes; nothing re-measured; data in the v0.2.1 record. |
| [`v0.2.8`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.2.8) | Version DOI 10.5281/zenodo.25579627; the JSA article's code until v0.3.0. Readings of v2, v2.1, v3, v3.2 and v3.3 that were wrong without a warning, ported from intp 0.11.0 or found on the way (D34, D35); `mbw` and `llcocc` of v2.1 in Incus, which the campaigns did not measure, left out of the analysis (C38; `INTP_UNMEASURED_RAW=1` keeps them), which changes Figures 9, S2 and S4; the scripts behind two comparisons of the article (D36). Nothing re-measured; data in the v0.2.1 record. |
| [`v0.3.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.3.0) | Version DOI 10.5281/zenodo.25617184; the JSA article's code until v0.3.1. The corrections of intp 0.12.0 in v2, v2.1, v3, v3.1, v3.2 and v3.3 (D39, D42, D45), which leave none of the wrong readings that D38 lists; tests for the causes of unexpected readings of both studies, with their readings (D40, D43, D44, D46); the scripts and tables of the figures computed for the dissertation. No figure of the two articles changes; nothing re-measured; data in the v0.2.1 record. |
| [`v0.3.1`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.3.1) | Version DOI 10.5281/zenodo.25686492; the JSA article's code until v0.3.2. One command for all figures of the article and one for all of the dissertation, which draw them as both texts have them: the marks of significance in Figures 5 and 6 corrected (D52), Figures 3 and S4 clearer (D54). `mbw` and `llcmr` of the whole host next to a program that counts a cgroup (D48), the metrics of a target that has ended (D49) and the processes of a target on Linux 7.0 and later (D50) corrected in the variants that had them wrong; two more tests, on what a disk reads (D51) and on common events of the processor (D53). Nothing re-measured; data in the v0.2.1 record. |
| [`v0.3.2`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.3.2) | Version DOI 10.5281/zenodo.25733183; the JSA article's code until v0.4.0. `membw_est` of a cgroup, which could read too high in v0.3.0 and v0.3.1, corrected in v2.1 and v3.3 (D59). What else ran in the first study, the clock of the processor, why its network pair stands still, and the variants of today on its two kernels, with four more tests and their readings (D55 to D58). The harness gives every variant the same `mbw` ceiling, records the state of the processor and can hold its clock. The figures are those of v0.3.1, pixel by pixel (D60). Nothing re-measured; data in the v0.2.1 record. |
| [`v0.4.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.4.0) | Version DOI 10.5281/zenodo.25852726; the JSA article's code until v0.5.0, and the runs of its experiments on a second host as a data file (D76). Neighbors of several kinds next to five victims, in a VM and on bare metal, and the cost of the profilers on bare metal, in Docker and in a VM, with the criteria written before the runs (D63, D65, D69; results in D72). The cost next to a second active cgroup, with a control (D70, D73; results in D74), and a test of why the disk load stands still in a guest (D71, D75). Tests of the claims of the article on the archive and a script for every number of it (D62, D64, D66, D68), the nine figures of the revised article, and what a review found in the first study (D67). The profilers are those of v0.3.2. Nothing re-measured on the first host, whose data are in the v0.2.1 record. |
| [`v0.5.0`](https://github.com/GGRV-PUCRS/across-intp/releases/tag/v0.5.0) | Version DOI 10.5281/zenodo.25898713; the JSA article's code. Neighbors bound to the disk and to the network next to the five victims in a VM of the second host, with the criteria written before the runs and the runs as a data file (D78; results in D81). The rate metrics per completed operation on the runs of December, and the direction of each change (D79; results in D80). No profiler changes (D82) |

The production profiler built from V2.1 and V3.3 is `intp`, packaged for
Ubuntu in [`ppa:norohim/intp`](https://launchpad.net/~norohim/+archive/ubuntu/intp);
its `SYNC.md` names the commit of this repository it is synced with. The
code of v2.1 and v3.3 that reads the counters and makes the values from them is the
same as that of `intp` 0.13.0 (D59). v0.2.8 brought the measurement fixes of intp
0.11.0 here (D34), v0.3.0 those of intp 0.12.0 (D39, D42, D45), and v0.3.1 and v0.3.2
the later ones (D48, D49, D59).

## Variant Comparison

| Feature                  | V0 classic | V0.1 k68 | V0.2 helper | V1 native | V1.1 helper | V2 stable-abi | V2.1 cgroup | V3.1 bpftrace | V3 ebpf-ring | V3.2 eBPF-CORE | V3.3 ebpf-core-cgroup |
|--------------------------|:----------:|:--------:|:-----------:|:---------:|:-----------:|:-------------:|:-----------:|:-------------:|:------------:|:--------------:|:----------------:|
| Kernel module required   |    Yes     |   Yes    |     Yes     |    Yes    |     Yes     |      No       |     No      |     No        |      No      |      No        |       No         |
| Userspace helper         |    No      |   No     |     Yes     |    No     |     Yes     |      n/a      |     n/a     |     Yes       |     Yes      |      Yes       |       Yes        |
| Debuginfo required       |    Yes     |   Yes    |     Yes     |    Yes    |     No      |      No       |     No      |   No (BTF)    |   No (BTF)   |   No (BTF)     |     No (BTF)      |
| Kernel crash risk        |    High    |   High   |     Low     |    Low    |     Low     |     None      |    None     |    None       |     None     |     None       |      None        |
| Min kernel (technical)   |   <=4.13   |   6.8+   |  5.15 GA    |    6.8+   |     6.8+    |     4.14+     |    5.8+     |    5.8+       |     5.8+     |    5.8+        |      5.8+         |
| Kernel tested/gated      |   <4.14    |  >=4.19  | 5.10-<6.0   |4.19-<6.8* |   >=4.19    |     >=5.8     |    >=5.8    |    >=5.4      |    >=5.10    |    >=5.10      |      >=5.8        |
| Per-cgroup attribution   |     No     |    No    |     No      |     No    |     No      |      No       |     Yes     |     No        |      No      |      No        |      Yes         |
| netp                     |     x      |    x     |      x      |     x     |      x      |       x       |      x      |       x       |       x      |       x        |       x          |
| nets (service-time)      |     x      |    x     |      x      |     x     |      x      |       ~       |      ~      |       x       |       x      |       x        |       x          |
| blk                      |     x      |    x     |      x      |     x     |      x      |       x       |      x      |       x       |       x      |       x        |       x          |
| mbw                      |     x      |    x     |      x      |     -     |      x      |       x       |      x      |       x       |       x      | x + raw MB/s   |   x + raw MB/s   |
| llcmr                    |     x      |    x     |      x      |     x     |      x      |       x       |      x      |       x       |       x      |       x        |       x          |
| llcocc                   |     x      |    -     |      x      |     -     |      x      |       x       |      x      |       x       |       x      |       x        |       x          |
| cpu                      |     x      |    x     |      x      |     x     |      x      |       x       |      x      |       x       |       x      |       x        |       x          |
| Framework                | SystemTap  | SystemTap| SystemTap+C | SystemTap | SystemTap+C |     None      |    None     |   bpftrace    |    libbpf    |    libbpf      |     libbpf       |
| Per-event introspection  |    Yes     |   Yes    |     Yes     |    Yes    |     Yes     |      No       |     No      |     Yes       |     Yes      |      No        |      No          |
| AMD EPYC compatible      |  Partial   |  Partial |   Partial   |  Partial  |   Partial   |      Yes      |     Yes     |     Yes       |      Yes     |      Yes       |      Yes         |
| ARM server compatible    |    No      |   No     |     No      |    No     |     No      |    Partial    |   Partial   |   Partial     |    Partial   |    Partial     |    Partial       |

x = supported, ~ = polling approximation, - = disabled in this build

"Min kernel (technical)" is what the mechanism itself needs (V0 needs the
`intel_cqm` driver that mainline removed in 4.14). "Kernel tested/gated" is the
window that `variant_kernel_ok` in `bench/run-intp-bench.sh` enforces; the eBPF
variants need BTF, and V3 and V3.2 use a 5.10 floor even though the mechanism
exists from 5.8.

\* V1's gate is stale: it dates from before V1 was documented as a kernel 6.8+
variant (`variants/v1-stap-nohelper/README.md`), and it refuses 6.8 and later.
V1 is structural evidence and was not part of the measured campaign.

**Differences from the SBAC-PAD 2026 paper (Table I, frozen).** This repository
follows the variant documentation and the harness code. Where Table I differs,
the repository value is the one to use:

| Variant | Paper, "Min. kernel" | This repository | Source |
|---|---|---|---|
| V0.1 | <=6.5 HWE | 6.8+ (a minimal 6.8 adaptation; compile gate 4.19+) | `variants/v0.1-stap-nollc/README.md`, `variant_kernel_ok` |
| V2 | 5.15+ | 4.14+ technical, for the monitoring groups of `resctrl`; >=5.8 gated (`CAP_PERFMON`) | `variants/v2-c-abi/README.md`, `variant_kernel_ok` |
| V0.2 | 5.10 <= k < 6.0 | same window; technical target is 5.15 GA | `variant_kernel_ok` |

The paper's column mixes minimums, ceilings and gate windows; the two kernel
rows of the Variant Comparison table keep them apart.

## The 7 Metrics

- **netp** -- Network physical utilization (NIC TX+RX bandwidth)
- **nets** -- Network stack utilization (kernel networking service time)
- **blk** -- Block I/O utilization (disk busy percentage)
- **mbw** -- Memory bandwidth utilization (LLC-to-DRAM traffic)
- **llcmr** -- LLC miss ratio (cache misses / cache references)
- **llcocc** -- LLC occupancy (bytes of last-level cache occupied). While a program
  reads files from a disk, its value is a lower bound, and a low one does not mean
  that the cache is free: the processor counts what is read from the disk for no
  program (D51)
- **cpu** -- CPU utilization (user + system time percentage)

### VM-portable metrics (separate `--portable-metrics` benchmark)

A stock KVM guest cannot measure `mbw`/`llcocc` (resctrl is host-only) or a
comparable `llcmr` (the LL-read PMU events are not virtualized). `v2.1` and `v3.3`
therefore offer eight additional columns -- six portable metrics computed by the
**guest's own kernel** plus a scheduling-regime pair -- as a SEPARATE, flag-gated
benchmark (`--portable-metrics`); the canonical 7-metric
fingerprint above and its on-disk schema are left untouched. Design + status:
[docs/reports/8th-metric-vm-portable-design.md](docs/reports/8th-metric-vm-portable-design.md).

- **schedlat** -- run-queue wait of the target's threads, % of interval × CPUs
  (eBPF `sched_wakeup`→`sched_switch` in v3.3; per-thread `/proc/<tid>/schedstat`
  in v2.1, PSI `cpu.pressure` as fallback); *directional*. Threads that end
  between samples are missing in `/proc`: v2.1 has no value for `schedlat` and
  `psp` when they used more than 5 % of the target's CPU time (D42)
- **psi_mem** -- PSI `memory.pressure` (memory-capacity contention); *descriptive*
- **membw_est** -- DRAM-bandwidth estimate (LLC misses × 64 B / interval, MB/s; the
  bandwidth complement `psi_mem` is blind to, and the metric that survives in-guest); *descriptive*
- **psi_io** -- PSI `io.pressure` (`blk`'s contention companion); *descriptive*
- **schedthr** -- CFS throttling (`cpu.stat` `throttled_usec`, a confound guard;
  reads 0 without a `cpu.max` limit and counts only the cgroup's own limit); *descriptive*
- **steal** -- hypervisor-stolen vCPU time (`/proc/stat`; VM-global, reflects host
  CPU contention only); *descriptive*
- **psp** -- involuntary preemptions/s of the target's threads (scheduling regime;
  not Volpert's PSP, whose throttling role `schedthr` plays)
- **idle_preempt** -- idle-CPU takeovers/s: the target's tasks dispatched onto a
  previously idle CPU (scheduling regime; eBPF-only, `--` in v2.1)

## Directory Layout

```text
.
|-- README.md                  This file
|-- LICENSE                    MIT license
|-- CITATION.cff               Citation metadata (software + the SBAC-PAD 2026 paper)
|-- VERSIONS.md                Variant-naming map (current vs legacy pre-2026-05-05)
|-- DECISIONS.md               Decision log, including the two release refreshes (D10, D11)
|-- METRICS-ALIGNMENT.md       Per-metric equivalence across variants, and where it is only approximate
|-- Makefile                   Build entry points for the compiled variants
|-- capabilities-sbacpad.env   Capability snapshot of the campaign host
|-- run-big-batch.sh           Full campaign driver (stress-ng + HiBench, all envs)
|-- run-smoke-all.sh           Fast all-variant sanity sweep
|-- ub22run.sh / ub24run.sh    Per-OS campaign drivers (kernel 5.15 leg / kernel 6.8 leg)
|-- docs/                      Cross-variant documentation
|   |-- READER-MAP.md          Start here if you arrived from the paper
|   |-- METRICS-DEEP-DIVE.md   Probe points, formulas and constants behind the 7 metrics
|   |-- VARIANT-COMPARISON.md  Detailed rationale for each of the eleven variants
|   |-- KERNEL-6.8-CHANGES.md  What kernel 6.8 broke and why
|   |-- PORTABILITY-ROADMAP.md Cross-kernel, cross-arch analysis
|   |-- HARDWARE-COMPATIBILITY.md  RDT / PQoS / MPAM feature tables
|   |-- EXPERIMENT-STRATEGY.md Operational gotchas, run discipline, workload->metric stress map
|   |-- V3-OVERHEAD-FINDINGS.md  Context-switch amplification, its decomposition, the mbw silent clip
|   |-- CROSS-ENV-CAMPAIGN.md  bare / container / VM campaign design
|   |-- NETP-SYNTHETIC-TRAFFIC.md  veth + iperf3 workload rationale
|   |-- PAPER-CROSS-REFERENCES.md  Historical (writing phase); draft section numbering
|   |-- images/                Repository banner
|-- shared/                    Components used across variants
|   |-- intp-detect.sh         Hardware capability detection
|   |-- intp-preflight.sh      Pre-run environment gate
|   |-- intp-resctrl-helper.sh resctrl companion daemon
|   |-- intp-ebpf-checkout.sh  libbpf/vmlinux.h bootstrap for the eBPF variants
|   |-- validate-cross-variant.sh  Cross-variant output contract check
|-- variants/                  One directory per IntP implementation variant
|   |-- v0-stap-2022/          Unmodified 2022 IntP (SystemTap; needs pre-4.14 cqm_rmid)
|   |-- v0.1-stap-nollc/       Compilation recovered by dropping llcocc (6/7 metrics)
|   |-- v0.2-legacy-intp-baseline/  MEASURED `intp-baseline`: kernel 5.15, V0-faithful stap + userspace helper
|   |-- v1-stap-nohelper/      Kernel 6.8+, stap-native probes (mbw/llcocc disabled)
|   |-- v1.1-stap-modern/      Kernel 6.8+, stap + userspace helper (architectural proof)
|   |-- v2-c-abi/              MEASURED `C-ABI`: pure C over procfs / perf_event_open / resctrl
|   |-- v2.1-c-abi-cgroup/     Pure C, per-cgroup attribution (cgroup v2 + perf cgroup mode, no eBPF)
|   |-- v3-ebpf-ring/          eBPF/CO-RE with libbpf, ring-buffer-streaming
|   |-- v3.1-bpftrace/         bpftrace scripts + Python orchestrator + resctrl
|   |-- v3.2-ebpf-core/        MEASURED `eBPF-CORE`: eBPF/CO-RE, in-kernel aggregation (paper §III-A)
|   |-- v3.3-ebpf-core-cgroup/ eBPF/CO-RE, per-cgroup targeting + in-kernel aggregation (JSA cross-deployment path)
|-- bench/                     Campaign harness and analysis pipeline
|   |-- OVERVIEW.md            Workload table, campaign stages, run accounting
|   |-- run-intp-bench.sh      stress-ng campaign driver (per-variant kernel gates live here)
|   |-- run-os-campaign.sh     Per-OS leg orchestration
|   |-- publish-sbac-results.sh  Merge a campaign tree into sbac-results/ layout
|   |-- plot/                  Full plotting pipeline + camera-ready figure gate
|   |   |-- dissertation/      Figures of the dissertation
|   |-- hibench/               HiBench Spark subset provisioning and sweep
|   |-- setup/                 Testbed provisioning, REPRODUCTION.md
|   |-- findings/              Per-campaign empirical notes
|   |-- cause-tests/           Tests for the causes of differences in the campaign, with their readings
|   |-- deploy/                Remote deployment helpers
|   |-- iada/                  IADA downstream-classifier integration
|-- sbac-results/              Provenance record ONLY -- the data itself is a release asset
|   |-- PROVENANCE.md          Chain from the measurement sessions to the published tarballs
|   |-- README.md              Layout of the published tree inside the artifact
```

The campaign output tree (`results/`) is gitignored: it is reproduced by the
drivers above, and its published form ships as the release assets described in
[Where the measurement data lives](#where-the-measurement-data-lives).

## Quick Start

### V0 (stap-2022) -- Original IntP (kernel <= 4.13)

```bash
cd variants/v0-stap-2022
sudo stap -g intp.stp <PID> <interval_ms>
```

Requires: SystemTap, kernel debuginfo, kernel <= 4.13. Later kernels do not have the
field `cqm_rmid`, which the script reads, so it does not compile on them. On Ubuntu
22.04 (kernel 5.15), use V0.2.

### V0.1 (stap-nollc) -- Updated for Kernel 6.8 (LLC disabled)

```bash
cd variants/v0.1-stap-nollc
sudo stap -g intp-6.8.stp <PID> <interval_ms>
```

Requires: SystemTap, kernel debuginfo, kernel 6.8+. Note: llcocc returns 0.

### V0.2 (legacy-intp-baseline) -- stap-2022-faithful + userspace helper (kernel 5.15 GA / Ubuntu 22.04)

```bash
cd variants/v0.2-legacy-intp-baseline
make
sudo INTP_HELPER_IMC_PMU_TYPE=14 \
     INTP_HELPER_DRAM_BW_MBPS=34000 \
     INTP_HELPER_L3_SIZE_KB=35840 \
     ./intp-helper <comm-pattern> &
sudo bash generate-stp.sh
sudo stap -g intp.recal.stp <comm-pattern>
# after run: kill the helper
```

Requires: SystemTap, kernel debuginfo, **kernel 5.15 GA (Ubuntu 22.04)**,
Intel RDT (resctrl) for `llcocc`, uncore IMC PMU for `mbw`. Same helper
pattern as stap-modern, but the SystemTap script keeps the paper-faithful stap-2022
probes (no softirq tapset switch). The helper isolates the two RCU-unsafe
operations (uncore IMC perf events, cqm_rmid LLC occupancy) from probe
context, eliminating stap-2022's fragility cliff on the Canonical RCU-backport
kernel.

### V1 (stap-nohelper) -- Stap-native (5/7 metrics; no helper, no embedded I/O)

```bash
cd variants/v1-stap-nohelper
sudo stap -g intp-resctrl.stp <comm-pattern>
```

Requires: SystemTap 5.x, kernel debuginfo, kernel 6.8+. mbw and llcocc are
reported as 0 (deferred to stap-modern).

### V1.1 (stap-modern) -- Stap + userspace helper (full 7/7 metrics, RCU-safe)

```bash
cd variants/v1.1-stap-modern
make
sudo ./intp-helper <comm-pattern> &
sudo stap -g intp-v1.1.stp <comm-pattern>
# after run: kill the helper
```

Requires: SystemTap 5.x, kernel headers, kernel 6.8+, Intel RDT (resctrl)
for `llcocc`, uncore IMC PMU for `mbw`. mbw/llcocc gracefully degrade to 0
if hardware is unavailable.

### V2 (C-ABI) -- C: procfs / perf_event / resctrl

```bash
cd variants/v2-c-abi
make
sudo ./intp-c-abi -p <PID> -i <interval_ms>
```

No framework dependencies. Requires: resctrl for mbw/llcocc.

### V2.1 (c-abi-cgroup) -- C: c-abi-cgroup per-cgroup attribution

```bash
cd variants/v2.1-c-abi-cgroup
make
# system-wide / per-PID (like v2):
sudo ./intp-c-abi --pids <PID> --interval <seconds>
# per-cgroup (continuous, child-inclusive) -- e.g. a container's cgroup:
sudo ./intp-c-abi --cgroup /sys/fs/cgroup/<path> --interval <seconds>
```

C-ABI's hybrid-C sibling with continuous per-cgroup attribution: cpu/blk/llcmr read
cgroup v2 `cpu.stat`/`io.stat` and `perf_event_open` cgroup mode when `--cgroup`
is given; disk bandwidth self-detects. `nets` stays system-wide (softirq is
host-global without eBPF). One code path serves bare co-located processes,
containers, and VM guests -- the container / IADA path of the JSA article; see
`variants/v2.1-c-abi-cgroup/DESIGN.md`. Requires kernel 5.8+ (cgroup v2);
resctrl for mbw/llcocc.

```bash
# VM-portable benchmark: append the 6 portable columns (separate, canonical 7
# untouched). Same flag on v3.3. Analyze with bench/analyze-portable.py.
sudo ./intp-c-abi --cgroup /sys/fs/cgroup/<path> --portable-metrics --interval 1
```

### V3.1 (bpftrace) -- bpftrace

```bash
cd variants/v3.1-bpftrace
sudo ./run-intp-bpftrace.sh <PID> <interval_ms>
```

Requires: bpftrace, kernel BTF, resctrl for mbw/llcocc.

### V3 (ebpf-ring) -- eBPF/CO-RE

```bash
cd variants/v3-ebpf-ring
make
sudo ./intp-ebpf-ring -p <PID> -i <interval_ms>
```

Requires: libbpf, clang, kernel BTF, resctrl for mbw/llcocc.

### V3.2 (eBPF-CORE) -- eBPF/CO-RE in-kernel aggregating

```bash
cd variants/v3.2-ebpf-core
make
sudo ./intp-ebpf-core --pids <PID> --interval <seconds>

# Critical acceptance gate before campaign inclusion:
sudo make test-amplification
```

eBPF-CORE is the in-kernel-aggregating variant specified in paper §III-A:
same probe set as ebpf-ring, but the 16 MiB ring buffer is replaced
with per-CPU + per-PID counter maps polled once per `--interval`.
The userspace consumer is no longer draining a continuous event
stream, which eliminates the 194-416x context-switch amplification
documented in paper §V-B -- the auxiliary rerun measures eBPF-CORE at
1.0x the no-profiler baseline on all three reference loads.

Requires: libbpf, clang, kernel BTF, resctrl for mbw/llcocc (same as
ebpf-ring). Adds a trailing `mbw_raw_mbps` diagnostic column to the TSV
output (suppressible via `--no-raw-mbw`); the first 7 columns stay
byte-compatible with ebpf-ring.

### V3.3 (ebpf-core-cgroup) -- eBPF/CO-RE per-cgroup

```bash
cd variants/v3.3-ebpf-core-cgroup
make
# per-cgroup (child-inclusive) -- e.g. a container's cgroup; --pids has no effect:
sudo ./intp-ebpf-core-cgroup --cgroup /sys/fs/cgroup/<path> --interval <seconds>
# container alias / VM guest:
sudo ./intp-ebpf-core-cgroup --target-container /sys/fs/cgroup/<path> --interval <seconds>
sudo ./intp-ebpf-core-cgroup --target-vm <nic> --cgroup /sys/fs/cgroup/<qemu-scope> --interval <seconds>
```

ebpf-core-cgroup is the eBPF/CO-RE counterpart of c-abi-cgroup: it keeps eBPF-CORE's
in-kernel aggregation but adds per-cgroup targeting, attributing the canonical 7
metrics to one container or VM-guest cgroup instead of system-wide.
`--cgroup` (or its alias `--target-container`) scopes a cgroup;
`--target-vm <nic>` / `--tap-iface <nic>` source VM `netp` from the
host tap/vnet interface while the other six metrics are scoped via
`--cgroup` over the QEMU scope. `--no-diag-cols` suppresses the
trailing diagnostic columns. This is the active eBPF profiler for the
JSA cross-deployment suite; see
`variants/v3.3-ebpf-core-cgroup/DESIGN.md`.

Requires: libbpf, clang, kernel BTF, kernel 5.8+ (cgroup v2), resctrl
for mbw/llcocc.

### Full per-OS campaign (one command)

`ub24run.sh` and `ub22run.sh` (repo root) run the entire SBAC-PAD
pipeline for one OS leg end to end: veth setup -> stress-ng (cluster
down) -> bring Hadoop/Spark/HiBench up -> HiBench (cluster up) -> tear
down -> publish into `sbac-results/`.

```bash
sudo bash ub24run.sh             # Ubuntu 24.04 leg -- v1.1, v2, v3.2 (bare metal)
sudo bash ub22run.sh             # Ubuntu 22.04 leg -- v0.2 (bare metal)
sudo bash containerun24.sh       # container leg -- v2.1 in LXC/LXD (JSA article)
sudo bash ub24run.sh --dry-run   # preview every step, run nothing
```

`ub24run.sh`/`ub22run.sh` wrap `bench/run-os-campaign.sh` (`--help` for all
knobs and the `SKIP_*` resume flags); `containerun24.sh` is the c-abi-cgroup
container counterpart -- it pins the `container-lxc` env and drives
`run-big-batch.sh` (stress-ng leg; HiBench off until a container HiBench
launcher exists). See
[bench/setup/REPRODUCTION.md](bench/setup/REPRODUCTION.md) section 9b.

## JSA article: cross-deployment suite

The JSA article runs the SAME application across six deployment legs --
bare → docker (container) → podman (container-podman) → incus
(container-lxc) → k3s (container-k8s) → vm-guest -- and profiles each
with the per-cgroup variants V2.1 (c-abi-cgroup) and V3.3 (ebpf-core-cgroup),
reporting paired deltas against the `bare` baseline. Each metric carries a
claim class wired to the W4 faithfulness verdicts: `cpu` is absolute, `llcmr`
is directional, and the remaining metrics are descriptive. The parity contract
treats network mode and storage backend as the only treatment variables, with a
per-run `caps_applied` audit so the legs stay comparable.

The `vm-guest` leg yields valid per-cgroup `cpu`, but the RDT/PMU metrics
(`mbw`, `llcocc`, `llcmr`) are structurally gapped under KVM -- resctrl is
host-only and last-level-cache perf events are not virtualized. The VM
path therefore uses a separate, flag-gated benchmark
(`--portable-metrics`: `schedlat`, `psi_mem`, `membw_est`, `psi_io`,
`schedthr`, `steal`, plus the scheduling-regime pair `psp` and
`idle_preempt`) so the canonical 7-metric contract (netp nets blk mbw
llcmr llcocc cpu) stays intact. See
[docs/CROSS-ENV-CAMPAIGN.md](docs/CROSS-ENV-CAMPAIGN.md),
[docs/DECISIONS-container.md](docs/DECISIONS-container.md), and
[docs/reports/8th-metric-vm-portable-design.md](docs/reports/8th-metric-vm-portable-design.md).

## Documentation

- [Hardware Compatibility](docs/HARDWARE-COMPATIBILITY.md) -- RDT, PQoS, MPAM tables
- [Kernel 6.8 Changes](docs/KERNEL-6.8-CHANGES.md) -- What broke and the fix paths
- [Metrics Deep Dive](docs/METRICS-DEEP-DIVE.md) -- Kernel probe points, formulas, constants
- [Portability Roadmap](docs/PORTABILITY-ROADMAP.md) -- Cross-kernel, cross-arch analysis
- [Variant Comparison](docs/VARIANT-COMPARISON.md) -- Detailed rationale for each variant
- [Experiment Strategy](docs/EXPERIMENT-STRATEGY.md) -- Operational gotchas, run discipline, workload→metric stress map
- [Paper Cross-References](docs/PAPER-CROSS-REFERENCES.md) -- Historical (writing phase): maps each `[TODO: ...]` of the SBAC-PAD draft to the repo doc carrying the material; the published paper is mapped in [Reader Map](docs/READER-MAP.md)
- [Bench Findings Index](bench/findings/README.md) -- Centralized empirical findings (stap-2022 baseline diagnosis, stap-nohelper reliability notes)

## References

- **Original IntP source repository:** [projectintp/intp](https://github.com/projectintp/intp).
- **Original IntP paper:** Xavier, M. G., Cano, C. H. C., Meyer, V., and De Rose, C. A. F. (2022). *IntP: Quantifying Cross-Application Interference via System-Level Instrumentation*. SBAC-PAD 2022, Bordeaux, France, pp. 231-240. IEEE. PUCRS. PDF: <https://repositorio.pucrs.br/dspace/bitstream/10923/24018/2/IntP_Quantifying_crossapplication_interference_via_systemlevel_instrumentation.pdf>. IEEE: <https://ieeexplore.ieee.org/document/9980934/>.
- **IADA (interference-aware scheduler that consumes IntP):** Meyer, V., da Silva, M. L., Kirchoff, D. F., De Rose, C. A. F. (2022). *IADA: A dynamic interference-aware cloud scheduling architecture for latency-sensitive workloads*. Journal of Systems and Software, vol. 194, pp. 111491. PUCRS.
- **iprof -- eBPF interference profiler (related work, TU Berlin):**
  - Gögge, R. (2023). *Finding noisy neighbours: Measuring application interference with system-level instrumentation using eBPF*. Master's thesis, Technical University of Berlin. Supervised by Sören Becker and Prof. Dr. Odej Kao.
  - Becker, S., Gögge, R., Kao, O. (2024). *Measuring application interference with system-level instrumentation*. Proc. IEEE International Conference on Big Data (BigData 2024), pp. 3648-3653. doi:10.1109/BigData62323.2024.10825462. Technical University of Berlin.
- **PRISM (related work, Utrecht):** Landau, D., Barbosa, J., Saurabh, N. (2025). *eBPF-based instrumentation for generalisable diagnosis of performance degradation*. arXiv:2505.13160. <https://arxiv.org/abs/2505.13160>. Code: <https://github.com/EC-labs/prism>.
- **eBPF vs SystemTap overhead methodology:** Volpert, S., Winkelhofer, S., Domaschka, J., Wesner, S. (2025). *Towards eBPF overhead quantification: An exemplary comparison of eBPF and SystemTap*. ICPE '25 Companion, pp. 122-129. ACM. doi:10.1145/3680256.3721311.
- **CO-RE portability study:** Zhong, S., Liu, J., Arpaci-Dusseau, A. C., Arpaci-Dusseau, R. H. (2025). *Revealing the unstable foundations of eBPF-based kernel extensions*. EuroSys '25. ACM. (University of Wisconsin-Madison.)
- **Intel RDT measurement caveats:** Sohal, P., Bechtel, M., Mancuso, R., Yun, H., Krieger, O. (2022). *A closer look at Intel resource director technology (RDT)*. RTNS '22, pp. 127-139. ACM. doi:10.1145/3534879.3534882.
- **CO-RE reference guide:** Nakryiko, A. *BPF CO-RE reference guide*. <https://nakryiko.com/posts/bpf-core-reference-guide/>.

## License

MIT -- see [LICENSE](LICENSE).
