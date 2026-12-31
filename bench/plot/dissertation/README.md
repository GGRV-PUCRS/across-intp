# Figures of the dissertation

The Master's dissertation behind this repository reports two studies: the one
published at SBAC-PAD 2026, on bare metal, and the one written for the Journal of
Systems Architecture, on containers and virtual machines. Nine of its figures
were computed only for it, and two scripts of this directory draw them. The
others are figures of the two articles, drawn again with the names that the
dissertation gives to the variants. An appendix of the dissertation lists the
script and the data of every figure.

## All figures in one command

`bench/render-dissertation-figures.sh` draws the 35 files from the two public data
archives. It needs Python 3 with `pip install -r bench/plot/requirements.txt`, and
takes about a minute. From an empty directory:

```bash
git clone --branch v0.4.0 https://github.com/GGRV-PUCRS/across-intp.git
mkdir sbac-data jsa-data
curl -L https://github.com/GGRV-PUCRS/across-intp/releases/download/v0.1.0/across-intp-sbac-results-v0.1.0.tar.gz | tar xz -C sbac-data
curl -L https://zenodo.org/records/23071202/files/IntP-JSA-complete-data-20260918.tar.xz | tar xJ -C jsa-data
across-intp/bench/render-dissertation-figures.sh sbac-data jsa-data/IntP-JSA-consolidated-data figures
```

| Files in `figures/` | What they show | Data |
|---|---|---|
| `first-study/` | the figures of the SBAC-PAD article: profiles, clusters, overhead, colocation, HiBench, discrimination index and the trace with a changing load | release v0.1.0 |
| `second-study/` | the figures of the JSA article and of its supplement, with `fig_psi` and `fig_fingerprint_v21_prefix`, which the article does not have; `fig_tiers` and `fig_truthscore`, on scheduling | release v0.2.1; the two on scheduling, `bench/iada/results/` |
| `dissertation/` | the nine figures below | release v0.1.0 and this directory |

With a fourth argument, the command also draws the two figures of the runs on the
second host, `fig_neighbors` and `fig_cost`, into `second-study/`: 37 files. The
argument is the directory with `d63/`, from the data file of those runs (release
v0.4.0). `bench/analyze-neighbors.py` computes their tables from the runs, and
`plot/plot-neighbors.py` and `plot/plot-cost.py` draw them.

```bash
mkdir runs
curl -L https://github.com/GGRV-PUCRS/across-intp/releases/download/v0.4.0/across-intp-second-host-runs-20261231.tar.xz | tar xJ -C runs
across-intp/bench/render-dissertation-figures.sh sbac-data jsa-data/IntP-JSA-consolidated-data figures \
    runs/across-intp-second-host-runs-20261231
```

Two figures of the dissertation have no data and are drawn in LaTeX: the
architecture of the first study and the decision procedure.

## Figures computed for the dissertation

| Script | File | What it shows |
|---|---|---|
| `plot-first-study.py` | `sample-loss-all-variants.pdf` | samples lost per run, in every variant that ran |
| | `ctxsw-amplification.pdf` | context switches with v3 and v3.2, relative to the load alone |
| | `variant-correlation.pdf` | correlation between the solo profiles of every variant that ran |
| | `hibench-llcocc.pdf` | cache occupancy that each variant reports on HiBench |
| | `profiles-nonmeasured.pdf` | solo profiles of the variants that the article leaves out |
| | `traces-nonmeasured.pdf` | the 600-second trace with a changing load, in four variants |
| | `hibench-nonmeasured.pdf` | HiBench under each antagonist profile, in the variants that the article leaves out |
| `plot-causes.py` | `tool-vs-system.pdf` | agreement of two sets of profiles when only the tool changes, and when only the kernel changes |
| | `victim-speed.pdf` | throughput of each victim under colocation with the memory-bandwidth aggressor |

The command above draws them too. To draw them alone, `plot-causes.py` reads two
tables of this directory and nothing else:

```bash
python3 bench/plot/dissertation/plot-causes.py OUTDIR
```

`plot-first-study.py` compares the first study with the exploratory runs, which
came before it and are described below. `PUBLISHED` is the directory where you
extracted `across-intp-sbac-results-v0.1.0.tar.gz` (release v0.1.0):

```bash
python3 bench/plot/dissertation/plot-first-study.py PUBLISHED OUTDIR
```

### The exploratory runs

`exploratory/` holds what the figures read from these runs. The 47 files in its
directories are copies without changes, and `v2-kernel-5.15.tsv` has means
computed from 204 runs. The runs are from the host of the first study and follow
its design, but the variants were not final yet. All their files are in the Zenodo
record [10.5281/zenodo.25722566](https://doi.org/10.5281/zenodo.25722566). Its script
`check-means.py` compares this directory with them, and computes the means again
from the samples of each run.

| Files | What they hold | Variants | Dates (2026) |
|---|---|---|---|
| `bench-full/aggregate-means.tsv` | means of each run, synthetic workloads | v1.1, v2, v3, v3.1 | May 8 to 11 |
| `bench-full/fragility-summary.tsv` | samples lost in each of these runs | v1.1, v2, v3, v3.1 | May 8 to 11 |
| `bench-full/bare/` | the 600-second trace, one line per second | v3, v3.1 | May 9 |
| `hibench-merged/` | means of each HiBench run, one table per antagonist profile | v1.1, v2, v3, v3.1 | May 9 to 12 |
| `v2-kernel-5.15.tsv` | means of the 12 runs of each synthetic workload, on kernel 5.15 | v2 | May 13 and 14 |
| `intp-aux-rerun-*/` | output of `vmstat` during three loads, with and without the profiler | v3, v3.2 | May 17 and 18 |

They support the results of the first study and do not replace them. Some of
their readings are known to be wrong:

- `mbw` of v3 reads 99 % in 16 of the 17 synthetic workloads, whatever they do.
  The bandwidth that counts as 100 % was a million times too low
  (`DECISIONS.md`, D35, item 5). HiBench is not affected.
- `mbw` of v2 came from `resctrl` and stays below 0.03 % in the synthetic
  workloads, on both kernels. In the first study it comes from the memory
  controllers.
- `blk` of v2 reads 99 % on `app15_query_merge` with kernel 5.15, however busy the
  disk is, because that kernel counts whole clock ticks (`DECISIONS.md`, D43).
- `cpu` of v3.1 is about 16 % below that of v2 in the synthetic workloads,
  because updates were lost (`DECISIONS.md`, D27, item 10).
- v1.1 loses 15 % of its samples on average, and all of them in the worst run.
  On HiBench its `llcocc` reads almost zero, because it looks for the processes
  of the target by name.
- Three of the six HiBench jobs, terasort, wordcount and kmeans, failed in every run
  of the four variants, so their means are of a host without a job (`DECISIONS.md`,
  D67, item 4). The figures `hibench-nonmeasured.pdf` and `hibench-llcocc.pdf` read
  them.
- `app15_query_inerge` is `app15_query_merge`, which the harness misspelled.

### The three tables

**`tool-vs-system.tsv`** holds Pearson correlations between two sets of
profiles. A profile is the mean of 12 repetitions of one synthetic workload,
alone, on bare metal; there are 17 workloads. In the first row, v0.2 is compared
with v2, both on kernel 5.15. In the second, v2 on kernel 5.15 is compared with
v2 on kernel 6.8. The runs of v0.2, and of v2 on kernel 6.8, are those of
release v0.1.0; the profiles of v2 on kernel 5.15 are in
`exploratory/v2-kernel-5.15.tsv`. Their `netp` is multiplied by 10 and limited to
100 before both comparisons: v2 divided it by the speed of a 10 Gbit/s interface
on kernel 5.15, and of a 1 Gbit/s interface on kernel 6.8. The two values of
`mbw` say little, because v2 reads almost zero on kernel 5.15: they only show
that the two streaming workloads stand out in every set. This command computes
the table again, with `PUBLISHED` as above:

```bash
python3 bench/plot/dissertation/tool-vs-system.py PUBLISHED
```

**`victim-speed.tsv`** holds the operations per second of each victim next to
`app05_streaming`, divided by those of the victim alone, on bare metal. Both are
medians of what stress-ng reports. Columns that end in `_c` are v2.1, the ones
in the figure; those that end in `_ebpf` are v3.3.

- `first_host`: 12 repetitions of the archived campaign.
- `one_socket` and `two_sockets`: three repetitions on a 2x Xeon Silver 4514Y
  host, with victim and aggressor on one socket or on separate sockets.
  `second-host-runs.tsv` has the value of each of these 120 runs. It also has the CPUs of
  the host that were busy (`busy_cpus`) and their clock (`clock_ghz`), both computed from
  `groundtruth.tsv` as `bench/analyze-article-text.py` does for the first host, and how many
  workers of `app07_ordering` the kernel ended for lack of memory from the start to the end
  of the run (`killed_workers`, from the kernel log of the host).
  `bench/analyze-cause-tests.py` prints them. `app13_query_scan` alone keeps only half a CPU
  busy, and its clock means nothing: it reads up to 3.6 GHz, more than the 3.4 GHz that the
  processors allow.

This command computes the table again. `ARCHIVE` is `IntP-JSA-consolidated-data/`,
from `IntP-JSA-complete-data-20260918.tar.xz` (release v0.2.1):

```bash
python3 bench/plot/dissertation/victim-speed.py ARCHIVE
```

**`hibench-jobs.tsv`** holds how much longer each HiBench job takes with an
additional workload, in % of its duration alone (medians of 12 repetitions). In
these runs the variants had no target, so a reading that changes with the
additional workload shows what this workload uses, and only the duration shows its
effect on HiBench. The durations are in whole seconds, for jobs of 10 to 50 s, and
the profiles ran one after the other, always in the same order. `dfsioe` is
limited by the disk, which writes at one of two rates on this host, so its
values say nothing about the additional workload. The dissertation gives the range
over the other five jobs. This command computes the table again, with `PUBLISHED`
as above:

```bash
python3 bench/plot/dissertation/hibench-jobs.py PUBLISHED
```

## Figures taken from the two studies

`labels.py` changes the printed names in a copy of the plotting scripts, for
example `C` into `C-cgroup (v2.1)`, and the axis label `interference (%)` into
`reading (%)`. The data, the scales and the colors stay as they are. `bench/render-dissertation-figures.sh` makes the copy, runs `labels.py` and
then the scripts of the two articles in it:

- `bench/plot/render-paper-figures.py`, for the first study;
- `bench/render-jsa-paper-figures.sh`, for the second;
- `bench/plot/plot-iada-sim.py`, for the degradation index per set of metrics, from
  the simulation results in `bench/iada/results/`.
