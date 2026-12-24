# Figures of the dissertation

The Master's dissertation behind this repository reports two studies: the one
published at SBAC-PAD 2026, on bare metal, and the one written for the Journal of
Systems Architecture, on containers and virtual machines. Nine of its figures
were computed only for it, and two scripts of this directory draw them. The
others are figures of the two articles, drawn again with the names that the
dissertation gives to the variants. An appendix of the dissertation lists the
script and the data of every figure.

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
| | `victim-speed.pdf` | speed of each victim next to the memory-bandwidth aggressor |

`plot-causes.py` reads the two tables of this directory and nothing else:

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
its design, but the variants were not final yet. The rest of their data is not
public.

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
- `app15_query_inerge` is `app15_query_merge`, which the harness misspelled.

### The two tables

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
  `bench/analyze-article-text.py` prints the same values from the archive.
- `one_socket` and `two_sockets`: three repetitions on a 2x Xeon Silver 4514Y
  host, with victim and aggressor on one socket or on separate sockets.

## Figures taken from the two studies

`labels.py` changes the printed names in a copy of the plotting scripts. The
data, the axes and the colors stay as they are. From the root of the repository:

```bash
mkdir tree && git archive HEAD | tar -x -C tree
python3 bench/plot/dissertation/labels.py tree
cd tree
```

The commands below run in `tree`, with the packages of
`bench/plot/requirements.txt`. `OUT1` to `OUT3` are new directories.

**First study.** `DATA1` is `sbac_results-publish/`, from
`across-intp-sbac-results-v0.1.0.tar.gz` (release v0.1.0).

```bash
python3 bench/plot/render-paper-figures.py DATA1 --out OUT1
```

Of the files in `OUT1/figures/`, the dissertation uses `fig01b`, `fig02`,
`fig04`, `fig04b`, `fig04c`, `fig07`, `fig10`, `fig11` and `fig13`.

**Second study.** `DATA2` is `IntP-JSA-consolidated-data/`, from
`IntP-JSA-complete-data-20260918.tar.xz` (release v0.2.1).

```bash
bash bench/render-jsa-paper-figures.sh DATA2 OUT2
```

The script ends by checking what the figures print. It reports the headers of
the two fingerprint figures as missing, because `labels.py` changes them.

**Scheduling analysis.** The simulation results are in the repository. The
command above draws the comparison with the known classes
(`fig_truthscore.pdf`), and this one the degradation index per set of metrics:

```bash
R=bench/iada/results/sim-experiments-20260916
python3 bench/plot/plot-iada-sim.py $R/gate-T1-A-n10.tsv \
    --tier-b-tsv $R/gate-B-psp-n20.tsv --out OUT3
```

The architecture of the first study and the decision procedure are drawn in
LaTeX and have no script here.
