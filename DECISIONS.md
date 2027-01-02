# DECISIONS.md — HiBench sample-loss reproducibility

Implementation notes / deviations for the 4-phase HiBench timestamp-gap
sample-loss fix. One commit per phase on `main`.

## Conventions applied

- Branch `main`; one commit per phase, using the brief's stated commit messages.
- Commits **omit** the `Co-Authored-By` trailer (per user instruction, 2026-06-01).
- No unrelated reformatting.

## D1 — `extract-fragility.patched.py` is not a separate file

The brief names a provided `extract-fragility.patched.py` as the Phase-2 "source
of truth" to diff against. No such file exists in the working tree or the
provided artifact. Per the user (2026-06-01), that patched reference was folded
directly into the working-tree `bench/plot/extract-fragility.py` modifications.
Verified the edit against the brief's explicit 3-edit description instead
(`expected_from_timestamps()` added after `count_tsv_samples()`; per-run
`interval` + timestamp-gap fallback in `row_for()`; path-based `env` fallback) —
it matches.

## D2 — prior uncommitted pass left a stripped EOF newline

The working tree already held the Phase-1 file (untracked) and the Phase-2 edit
(unstaged). Both files had the trailing newline at EOF removed — a spurious diff
that violates "do not reformat untouched code". Fixed:

- `bench/plot/hibench-sample-loss.py`: restored to byte-verbatim by copying the
  pristine provided copy, then `chmod +x` (Phase 1).
- `bench/plot/extract-fragility.py`: trailing newline restored so the diff vs
  HEAD is only the intended insertions (Phase 2).

## D3 — acceptance tree location; no stall dumps present

Acceptance was run against the provided release tree, which the user relocated
into the repo at `results/across-intp-sbac-results-v0.1.0/sbac_results-publish/`
(`/results/` is gitignored, so it is never committed). This is the **redacted
public payload**: it contains no `stall-monitor/` dumps (`stall-dump-*` count =
0). The shipped `fragility-aggregated.tsv` still carries
`bare legacy-intp-baseline sum_stalls_detected=148` from the full tree, so the extractor must
NOT overwrite the shipped file here (that would reset stalls to 0). See D5
(Phase-2 validation method) and the README do-not-regenerate caveat.

## D4 — Phase 1 validated

`python3 bench/plot/hibench-sample-loss.py <tree> --out-dir <tmp>` reproduces the
shipped `fragility-hibench-aggregated.tsv` exactly over 2016 HiBench reps
(4×504): legacy-intp-baseline 3.03% / max 55.0% (68 reps>5%), stap-modern 4.39% / max 73.08%
(100 reps>5%), C-ABI 0.0% (max 2.38), eBPF-CORE 0.01% (max 1.85).

## D5 — Phase 2 validated without clobbering the shipped artifact

Method: backed up `fragility-aggregated.tsv` + `fragility-summary.tsv`, ran
`python3 bench/plot/extract-fragility.py <tree>`, inspected the regenerated
output, then restored the backups (confirmed byte-identical; bare legacy-intp-baseline
`sum_stalls_detected=148`, `runs_with_stall_dump=28` intact). Results:

- **env=bare UNCHANGED**: legacy-intp-baseline 277 mean 6.38 / max 75.56; stap-modern 277 mean 15.96 /
  max 98.89; C-ABI/eBPF-CORE zero. (Regenerating against this redacted tree reads stall
  counts as 0 — see D3 — which is exactly why the shipped file is preserved,
  not overwritten.)
- **env=hibench NEW (real loss)**: stap-modern mean 4.05 / max 73.08 / 100 runs>5%;
  legacy-intp-baseline mean 2.8 / max 55.0 / 68>5%; C-ABI/eBPF-CORE ~0 (max <2.4). n_runs = 546 = 504
  per-rep + 42 workload-aggregate `run.json` rows (no profiler.tsv → 0 loss),
  which is why the per-variant mean is ~4.05 here vs the Phase-1 tool's 4.39
  (expected, per the brief).

## D6 — paper text reconciled to the reproducible HiBench numbers

The paper (`main.tex`) has been updated to the reproducible timestamp-gap
figures — **stap-modern: 100 of 504 reps >5%, mean 4.39%, max 73.08%** — i.e. exactly
the `fragility-hibench-aggregated.tsv` values produced by `hibench-sample-loss.py`
(an earlier draft predated this definition). The repo task does not modify the
paper; `main.tex` is maintained separately and already compiles clean.
Reviewers regenerating via the unified `extract-fragility.py` see a marginally
lower per-variant mean (~4.05%) for `env=hibench`, because those rows also
include the 0-loss workload-aggregate `run.json` files; the canonical per-rep
figure is 4.39% (see D4/D5).

## D7 — `samples > elapsed_s` in old run.json is expected

The profiler window spans more than the Spark job's own wall-clock `elapsed_s`,
so `samples` can exceed `elapsed_s`. The timestamp-gap method intentionally
ignores `elapsed_s` and derives the window from the profiler `ts` column.

## D8 — Phase 3: env + sample_interval_s in both HiBench run.json writers

- Added `"sample_interval_s":$INTERVAL` (the required field) to **both** the
  per-rep writer (heredoc ~L1251) and the workload-aggregate writer (~L1301).
  Adding it to the aggregate was trivial, so it was not skipped.
- Also stamped `"env":"hibench"` into both writers (the brief's optional
  self-describing-env step), keeping the Phase-2 path-based fallback. Old trees
  (no field) and new trees (field present) therefore classify identically as
  `env=hibench` — extractor output is unchanged either way. Extended the stamp
  to the aggregate writer too (the brief mentioned per-rep) for symmetry.
- Safe: no consumer depends on `env` being absent from HiBench run.json — plot
  scripts/tests read the `env` column of derived TSVs (not run.json);
  `hibench-sample-loss.py` reads only status/elapsed/samples; the script's own
  `rep_is_complete()` resume check greps for `"status":"ok"` only.
- Left the rare `profiler_start_failed` per-rep writer (printf, ~L1143)
  untouched: no profiler.tsv → loss is N/A and the path fallback still
  classifies it (minimal-change).
- Validated: `bash -n` clean; both writers emit valid JSON; a synthetic tree
  proves `extract-fragility.py` honors a recorded `sample_interval_s`
  (interval=2 → loss 0 vs interval absent/=1 → loss 40 on the same 3-sample,
  4 s-span profiler.tsv).

## D9 — Phase 4: reader/reviewer-facing data-quality section

Added a "Data-quality / sample loss" section to the repo's tracked
`sbac-results/README.md` (the scaffold README had none; the detailed copy lives
only in the gitignored published payload). It gives the stress-ng and HiBench
loss formulas, states that `extract-fragility.py` now emits real `env=hibench`
rows, that `hibench-sample-loss.py` is the standalone backfill for old trees,
and that future runs record `sample_interval_s`. Written for readers/reviewers
with **no author-only notes** (per user guidance, 2026-06-01): it cites the
canonical `fragility-hibench-aggregated.tsv` figures (stap-modern 4.39% / max 73.08% /
100-of-504 reps>5%) and explains the unified extractor's ~4.05% nuance for
reviewers. The existing do-not-regenerate / legacy-intp-baseline-stalls-as-counts caveat (under
Anonymization) is left intact and cross-referenced rather than duplicated, plus
a note that `hibench-sample-loss.py` is safe to re-run on the published tree
(writes only `fragility-hibench-*.tsv`) whereas `extract-fragility.py` would
rewrite the stall-bearing tables.

## D10 — v2.1 + v3.3 ported-and-frozen into GGRV-PUCRS/intp (2026-06-10)

The production repository (`GGRV-PUCRS/intp`, local `../intp`) ported
the measured engines at freeze commit `2e87b30fc762` of
`feat/container-based-interference`:

- v2.1 (c-abi-cgroup) → the baseline backend set (per-metric files
  under `src/backends/`, selection semantics from
  `backend_registry.c`, detection/resctrl/perfev/procutil infra).
- v3.3 (ebpf-core-cgroup) → the higher-priority eBPF backends
  (`intp_agg.bpf.c` byte-frozen; `intp_agg.c` split into a refcounted
  loader + per-metric shims).

Contract (recorded in `../intp/SYNC.md`): the migration is one-way and
frozen; the repositories evolve independently. Fixes to the production
profiler belong in intp; this repository remains the experiment
harness and the papers' record. Any future re-sync requires a new ADR
on the intp side and a D-entry here. Cross-variant equivalence checks
against the intp binary must EXEMPT per-cgroup `nets` (the byte-share
proxy divergence, C2) and compare `blk` only within semantic model
families (io_ticks vs svctm vs cgroup-throughput; see intp ADR-0010).

The port was verified file-by-file against the originals (formulas,
constants, vendor event codes, chain order, status assignments):
zero behavioral drift; intentional additions are limited to RMID
hygiene (stale mon_group reaping + a 75% num_rmids budget preflight)
documented in the intp tree.

## D11 — latent per-overflow perf wakeup load in v3.2/v3.3 llcmr (observation from the intp port, 2026-06-11)

While gating the production port (GGRV-PUCRS/intp, see D10), the
v3.3-inherited ctxsw-amplification acceptance test FAILED on a hybrid
client CPU (Intel Core 7 240H, kernel 6.17) at **ratio 6.84** under a
cpu-bound stress-ng load — despite the identical attr passing <= 1.10
on the Sapphire Rapids testbed. A four-arm bisect (no-profiler floor
0.95; pure-C 1.0-equivalent; eBPF minus llcmr 0.95; full default 6.84)
isolated the amplifier to the **llcmr perf-overflow sampling path**:
~6.7k extra context switches/s.

Cause: `attr.wakeup_events = 1` on the sampled LLC events —

- `variants/v3.3-ebpf-core-cgroup/src/intp_agg.c:275`
- `variants/v3.2-ebpf-core/src/intp_agg.c:143`

requests a perf-fd wakeup on every overflow, but in the v3.2/v3.3
design **nothing ever consumes that fd**: the attached BPF program
handles each overflow and the counts live in the counter maps, scaled
by sample_period. The wakeups are pure waste. On the server testbed
the load was invisible (absorbed by the much larger ctxsw baseline and
a different PMU/overflow profile); on a quiet hybrid client CPU it
dominates the ratio.

Fix applied on the production side (intp commit 6127c78): delete the
`attr.wakeup_events = 1;` line. Metric values are unchanged by
construction (the BPF handler runs per overflow regardless); the
amplification gate on the same laptop went 6.84 -> **1.06**.

Resolution (author-approved 2026-06-11): the deletion is APPLIED to
both variants in this commit (with a D11-referencing comment at each
attr site); both rebuild clean. PENDING before the next campaign:
re-run `make -C variants/v3.2-ebpf-core test-amplification` (and the
v3.3 equivalent) as root to re-gate.
- **Measurement-consistency caveat:** any paper-2 overhead legs already
  executed measured v3.3 WITH the wakeup load. Fixing mid-campaign
  changes the overhead characteristics between legs — either re-run
  the affected overhead stages after the fix, or keep v3.3 as-is for
  the remaining legs and annotate.
- v3-ebpf-ring also sets the field (src/intp.c:296) but is retained
  precisely as the documented-overhead predecessor; not a fix target.
- Paper-2 angle: the finding itself is a portability observation for
  the eBPF overhead claim — "<= 1.10x on the reference server" does
  not transfer to client/hybrid CPUs while the wakeup load is present,
  which sharpens the scope qualifier the overhead claims must carry.

## D12 — v2.1 per-cgroup/PID mbw was silently system-wide; shared RMID group; test robustness back-ports (2026-06-12)

Found while closing the intp v0.9.0 release gate on the RDT testbed
(kernel ground truth via a manual resctrl mon_group) and back-ported
here after evaluation, per the alignment review.

**1. v2.1 mbw scope bug (FIXED).** The mbw chain preferred the uncore
memory-controller PMUs (Intel IMC / AMD DF / ARM CMN) unconditionally,
but those count TOTAL socket DRAM traffic and physically cannot
attribute to a cgroup or PID set — so for `--cgroup`/`--pids` targets
v2.1 reported the SYSTEM-WIDE figure as the target's mbw (an idle
cgroup read ~58% while the kernel's own per-RMID mon_group read 0%).
This contradicted v2.1's own scoped-mon_group intent in
`mbw.c:resctrl_init_` and `bench/validate-attribution.sh`'s
`SEPARABLE_METRICS` claim that mbw is "per-cgroup attributable in
v2.1". Fix: the uncore probes now reject non-system targets so the
resctrl mbm backend (per-RMID, isolatable) is selected for
cgroup/PID targets; system-wide keeps IMC (its most accurate source).

**2. v2.1 single-RMID clash (FIXED, required by 1).** With resctrl
selected for a target, mbw and llcocc each created their own mon_group
(`intp_v2_mbw_*` / `intp_v2_occ_*`) and assigned the SAME tasks — but a
task can be in only one RMID, so the loser's group read 0. Both
counters live in one mon_group's mon_data; they now share a refcounted
`intp_v2_rdt_<pid>` group (`resctrl_target_group_acquire/rescan/
release`). Verified on the testbed: one group, heavy cgroup reads mbw
72–99 AND llcocc 74–96 concurrently, idle cgroup mbw isolates to 0.

**Measurement caveats:**
- Any prior per-cgroup or per-PID v2.1 row recorded mbw as the
  system-wide value. `--pids` mbw semantics change from
  IMC-system-wide to task-scoped resctrl (the correct reading of "this
  workload's mbw", and now the same scope v3.3 reports). Re-run or
  annotate affected legs; system-wide rows are unaffected.
- v3.3 needed NO product change (single shared `intp-v3.3` group +
  resctrl for cgroup mbw already — it was right all along; D11's
  "v3.3 mbw over-read" observations vs v2.1/intp were in fact v3.3
  being correctly cgroup-scoped while the others read system-wide).

**3. v3.2/v3.3 test-load-attach robustness (FIXED).** The leak check
compared global `bpftool prog show | wc -l` before/after — on a busy
multi-tenant host the system-wide count churns (the testbed now runs
k3s with ~111 BPF programs; the test false-fails there today), and BPF
teardown is asynchronous (tp_btf programs linger <0.5s post-exit).
Now counts only the variant's OWN program names and polls up to 5 s
for the async drain. Per-variant name lists (v3.2 has
tp_sched_process_* and no cg_skb/tp_schedlat). Verified 3/3 PASS on
the k3s-busy testbed.

**Evaluated and deliberately NOT changed:**
- `shared/validate-cross-variant.sh` — already sequential and
  PID-targeted; the system-wide/concurrent parity bugs existed only in
  intp's port of it, fixed there (intp 7c19e21).
- `bench/validate-attribution.sh` — FLAG: its intra leg profiles
  heavy/idle/slice-TOTAL with three CONCURRENT v2.1 instances whose
  cgroups OVERLAP (total ⊇ heavy+idle). With per-target mon_groups,
  the instances steal each other's tasks via the same single-RMID
  physics as (2) — per-(metric, instance) values can read ~0 or flap
  with the rescan cadence. Needs sequential windows or disjoint legs
  before its resctrl rows are trusted; left to the paper-2 analysis
  pass rather than a mechanical rewrite here.

> The two entries below arrived from `main` with the camera-ready work and
> were renumbered on this branch: `main`'s D10 and D11 are D13 and D14 here,
> since this branch had already allocated D10-D12 in June.

## D13 — camera-ready release refresh: two assets, redacted raws, recreated tag

The camera-ready figure pipeline merged as `862dc6d` (no-ff, PR #1). The
release plan changed twice from the original "tag never moves, assets
clobbered in place" stance, both by author decision:

1. **The raw sources are now public.** `consolidation-raw.tar.gz` joins the
   anonymized artifact as a second release asset: the five source campaign
   sessions (two hosts; *corrected by D41:* one host with two systems), the
   Fig. 6 auxiliary reruns, and the fusion trees
   (`ub24-concat`, `ub22-and-24-full`) with their PROVENANCE records. The
   original privacy rationale had weakened — the rented testbed nodes are
   decommissioned and the hostname/IP mapping was already public in
   `ANONYMIZATION.md`.
2. **The tag is recreated, not preserved.** `v0.1.0` is deleted and re-cut
   at the final post-merge commit so the release's source snapshot matches
   the code that produced the camera-ready figures. Acceptable because the
   camera-ready (due 2026-09-05) is not yet submitted; the risk that a
   submission-phase evaluator pinned the old `9795c5b` hash is accepted.

One redaction was applied to the raws before publication, after an audit
found host auth-log content in `stall-monitor/`: the `journal tail` section
of every heartbeat (5,292 files) and the auth units (sshd, CRON, PAM,
systemd-logind) of every `stall-dump-*/journal.txt` (262 files, 1,454
lines) exposed login source IPs and an SSH key fingerprint. Kernel,
SystemTap and stress-ng journal lines — the stall evidence — are untouched;
each touched file carries a marker. A full-tree scan for auth patterns,
key material and platform tokens is clean. The published fragility tables
remain the canonical v0.2 stall counts; `ANONYMIZATION.md` in the payload
was rewritten to record both assets' policies.

## D14 — post-camera-ready audit: stale amplification figure, draft section numbering

An audit against the accepted camera-ready found the repository publishing a
context-switch amplification figure the paper contradicts, plus cross-references
to a draft section numbering that no longer exists.

1. **`188-390x` was wrong; the correct figure is `194-416x`.** Recomputed from
   the published artifact's raw `vmstat` traces
   (`extra/intp-aux-rerun-v3-20260524-164742/`) with `parse_vmstat_cs` from
   `bench/plot/plot-aux-rerun.py`, mean of 3 reps per cell: `ref_stream` 194x,
   `ref_cpu` 404x, `ref_disk` 416x. The paper's §V-B figure is right and the
   repository's was stale — it predates the 2026-05-24 auxiliary reruns and had
   propagated to 22 sites across 12 files, including two C source comments and
   the `test-no-ctxsw-amplification.sh` diagnostics. The 1.10 acceptance
   threshold in that test is unchanged; only the messages were. The same
   computation over `intp-aux-rerun-v3.2-*` gives 1.0x on all three loads,
   confirming §V-B's "leaves vmstat unchanged".

2. **`V3-OVERHEAD-FINDINGS.md` §1 had the workload attribution backwards.** It
   claimed bursty I/O sat at the low end of the range and CPU-bound load at the
   high end. `ref_disk` is in fact the maximum and `ref_stream` the minimum —
   a case the sentence did not mention. Replaced with the measured table.

3. **Draft section numbers swept to the camera-ready.** `section VIII` →
   `§III-A`, `section V-D` and `section VI (overhead decomposition)` → `§V-B`,
   `§IV-C` → `§IV` (which has no lettered subsections). `§IV-E` had no target
   at all: the `mbw` silent-clip material was cut from the camera-ready, so
   those five sites now point at `docs/V3-OVERHEAD-FINDINGS.md` §3. Two
   references were deliberately left alone — `bench/OVERVIEW.md` §9.7 maps the
   2022 IntP paper, and `v3-ebpf-ring/DESIGN.md` quotes iprof's paper §III.A.

4. **`docs/READER-MAP.md` added.** The paper points readers at the companion
   repository nine times without saying where; `PAPER-CROSS-REFERENCES.md` is
   historical and uses draft numbering. The new map covers those promises plus
   the `figures/` → `published/<subset>/` filename mapping, whose two aliases
   (`new-fig01b_*` for the merged subset, `merged-fig11_rep_errorbars` for stem
   `fig11_idi_bars`) were otherwise undiscoverable.

5. **Two artifact-only figure specs.** Measuring all 33 PDFs in `published/`
   put the audit's premise straight: the D13 refresh covered the eleven stems in
   `PAPER_FIGURES`, leaving 22 at the exploratory plotter's default size, and
   exactly **one** of those 22 was below the 6.5 pt floor —
   `new/fig01b_per_variant_bars` at 5.8 pt, 670x421 pt. `merged/fig13` was
   off-format (1088x457 pt) but legible at 7.0 pt, and the other 20 are all at
   or above 7 pt. None of the 22 is a stale copy of a placed figure: each is a
   different variant subset's cut of the same panel.

   The two that matter are now specs with `artifact_only=True`, rendered at
   `TEXT_WIDTH` and gated like the rest but not copied into `figures/`, so the
   Overleaf drop-in still holds exactly the eleven the paper includes.
   `fig_iada_segmented` needed a layout change to go with it: `cols = min(2, n)`
   turns the three-variant cut into a 2x2 grid with an empty cell, so
   camera-ready mode now gives every variant its own column, matching what
   `fig01b` already did. The two-variant subset the paper places is a 1x2 grid
   either way, so Fig. 4 is unaffected. The gate report now ships as
   `published/QA-FIGS.md`, which `PROVENANCE.md` had promised without
   delivering, alongside a `published/README.md` that separates the 13 gated
   figures from the 20 campaign renders.

6. **The published figures were kept, not re-rendered.** A full re-render
   reproduces the data exactly — the gate's visible-string delta is empty for
   all eleven, and rasterising published against re-rendered shows every bar,
   error bar, PCA point, cluster assignment and dendrogram merge distance in the
   same place. But no PDF matched byte-for-byte, and only two matched at the
   content-stream level, under matplotlib 3.10.7 and 3.10.9 alike (the two
   versions are identical to each other here, so the version is not the cause).
   `constrained_layout` solves the axes packing from measured text extents, so a
   different fontconfig shifts the plot box by a fraction of an inch. Since the
   camera-ready references the published PDFs and nothing about them is wrong,
   only the two artifact-only figures were replaced; 31 of the 33 are unchanged
   bytes. `render-paper-figures.py` claimed the run was "deterministic: same
   inputs produce byte-identical layout" — true only within one pinned
   environment, and now documented as such.

7. **`PROVENANCE.md` no longer pins the tag's commit hash.** It claimed
   `9795c5b` and "the tag does not move", both contradicted by D13. Since the
   tag is re-cut at every asset refresh, any hash written here goes stale by
   construction; `git rev-parse v0.1.0` is now the stated authority. The asset
   count is also reconciled with D13's wording (two tarballs plus `SHA256SUMS`).

The release keeps version `v0.1.0`, the tag is re-cut at this pass's head, and
the assets are clobbered in place. The camera-ready PDF is untouched: no placed
figure was re-rendered, so the 11-page layout stands.

## D15 — v0.2.0: container-based interference published; pinned re-sync with GGRV-PUCRS/intp (2026-09-22)

The container-based interference work (PR #1, `feat/container-based-interference`,
C25 to C37 in `docs/DECISIONS-container.md`, the S15/S16 simulator campaigns)
is released publicly as **`v0.2.0`** of `GGRV-PUCRS/across-intp`. This
repository (`cutting-edge-intp`) stays the private working copy; its `main`
is pushed to a branch of across-intp and merged there through a pull request,
so every commit hash cited in this log resolves in the public repository.

1. **`v0.1.0` stays the SBAC-PAD 2026 artifact.** Its tag, release assets and
   the D13/D14 re-cut policy are unchanged. A `release/v0.1.0` branch on
   across-intp points at the same commit, for readers who want the artifact
   tree without downloading the release tarballs.
2. **`v0.2.0` is the JSA artifact.** The tag is cut from source; the campaign
   results and the frozen campaign archive (indexed by its manifest) are
   attached to the release as assets afterwards, as the JSA data-availability
   statement describes. Outputs committed under `bench/iada/results/` travel
   with the tree, and the SBAC-PAD data stays attached to `v0.1.0`.
3. **Re-sync with the production line.** D10's port-and-freeze contract is
   replaced on the intp side by a pinned re-sync (intp ADR-0012, intp
   `SYNC.md`). The pin is the commit that introduces this entry, reachable from
   across-intp `main` and tagged `v0.2.0` there. What moved: nothing new in
   code — D11 and D12 were already back-ported — plus two production fixes
   found during the audit that do not change the variants here:
   - intp's pure-C target resolution read `cgroup.procs` of the target cgroup
     only. Under the cgroup v2 no-internal-processes rule a nested container
     cgroup (Incus `.lxc`, systemd `init.scope`) lists no PIDs at the top, and
     the per-task `llcmr` backend then fell back to system-wide counting. intp
     now reads the subtree recursively, as v3.3 does (`read_cgroup_pids_rec`).
     v2.1 keeps its non-recursive read (C25); campaign results are unaffected
     because the harness targets leaf cgroups. *Superseded for the compose
     suites by D16, and for Incus by the correction of C38 of 2026-12-23:*
     the processes of both are in children of the target, and v2.1 RDT
     enrollment is recursive since v0.2.1 (C38).
   - intp records where the `mbw` ceiling came from and flags the DDR4
     fallback that produced the 42 656 MB/s campaign ceiling (C34). The
     derivation itself (IMC channels x configured MT/s x 8 B) is the same as
     v2.1 `src/detect.c` and was correct on the testbed (281 600 MB/s).
     *Corrected by D26:* v2.1 counted the free-running IMC PMUs as
     channels and detected 422 400 MB/s there.
4. **Portable metrics stay fenced in production.** intp keeps
   `system.portable.*` behind `--experimental` until the JSA verdicts are
   final: PSI was falsified as a bandwidth signal and `membw_est` carries the
   C31 net-path caveat.

## D16 - v0.2.1: v2.1 per-thread scheduler metrics and recursive RDT enrollment (2026-09-28)

**Status: code fixed and released in v0.2.1; affected cells not re-measured;
manuscript discloses the defect (Discussion, threats) and takes real-application
class counts from v3.3.** Fix commits: `3067a0a` (v2.1 per-thread
`schedlat`/`psp`, recursive RDT enrollment), `68f3007` (v2 per-thread
`schedlat` for `--pids`), `fd1ab9e` (metric docs, C38 F3); `2ab09e1` is the
build fix both variants need on current compilers. Test outcomes are in C38.
The release ships the v0.2.0 data unchanged. Version DOI:
[10.5281/zenodo.23071202](https://doi.org/10.5281/zenodo.23071202) (concept
10.5281/zenodo.21959350), published 2026-09-30.

1. **What was wrong** (C38). v2.1 `schedlat` and `psp` read one thread per
   process (the TGID's own `/proc` counters), so multi-threaded real
   applications read ~0; and v2.1 RDT enrollment read `cgroup.procs` of the
   target only, so a compose suite's parent slice enrolled no task and `mbw` and
   `llcocc` read 0. The Incus containers of the spine enrolled none either
   (*corrected on 2026-12-23*, C38).
2. **Fix.** Per-TID accounting with per-TID baselines for `schedlat` and `psp`;
   recursive resctrl enrollment with an immediate first enrollment (C38).
3. **Re-run scope.** v2.1 Tier B (`app18`–`app21`) and Tier C (`app22`) × `bare`,
   `container`, `vm-guest` × 12 reps × 120 s = 180 cells; gates (a)–(d) in C38.
   v3.3 and all spine results are unchanged; the spine sanity check in C38
   decides whether that statement needs a re-run behind it. *Corrected on
   2026-12-23:* the 84 v2.1 runs of the spine in Incus read `mbw` and `llcocc`
   as 0 for the same reason, and would need a re-run too (C38).
4. **Provenance.** The v0.2.0 Tier B and Tier C trees stay in the v0.2.1 release
   under `provenance/v0.2.0/`. `v0.2.0` is superseded, not edited or re-tagged.
   `provenance/v0.2.0/README.md` records which cells of the (unchanged) v0.2.0
   assets are pre-fix, where the v2.1 Tier B/C trees live in both archives, and
   their checksums. One release and one DOI must hold everything the paper
   cites, so the v0.2.1 release re-attaches the v0.2.0 data assets unchanged
   (both tarballs and `SHA256SUMS`); the Zenodo snapshot of v0.2.1 then carries
   code, data and the pre-fix trees together. The trees are not copied into the
   git tree as well: that would duplicate 18 MB the same DOI already archives.
5. **Tag policy.** See D17.

## D17 - v0.2.1 tag is cut once and never re-cut (2026-09-30)

`v0.2.1` is an annotated tag on the merge commit of
`fix/v2.1-thread-scope-v0.2.1` into `main`, pushed once and never moved,
deleted or re-created. The D13 re-cut practice (delete `v0.1.0` and re-tag at
the final commit) does not apply to Zenodo-archived releases: the Zenodo
GitHub integration takes its snapshot (source zipball plus the release
assets present at that moment) when the release is published, and the
version DOI then names that snapshot for good. A re-cut tag would make the
DOI's archive disagree with the tag of the same name. A later correction is a
new patch release (`v0.2.2`), never a re-cut. The same holds for `v0.2.0`,
which has a DOI (10.5281/zenodo.22970881): it is superseded by v0.2.1, and
only its release notes are edited (a notes edit does not create a Zenodo
version). `v0.1.0` has no Zenodo record; its tag also stays where it is.

## D18 - fingerprint figure split for v0.2.1 (2026-09-30)

The JSA `fig:fingerprint` was two halves cropped from the combined F12 render
(`crop-fig14-fingerprint.py`); the v3.3 half had no workload labels, and the
v2.1 half showed C38 pre-fix readings as if they were measurements.
`plot-tierb-fingerprint.py` now renders one self-contained figure per variant
(`--variants`, `--pdf`) and can hatch the pre-fix cells (`--mask c38-prefix`,
rule in `C38_PREFIX_MASK`). Choices:

1. **Input.** `results/p2-realapps-combined/` is not in the tree. The figure
   needs the status column (proxy markers), so `fingerprints-tagged.tsv` is
   regenerated from the frozen archive (`final/04-tier-b-realapps`,
   `final/05-tier-c-dsb`) with `bench/analyze-tierb.py --tag-status`, as
   `bench/render-jsa-paper-figures.sh` does. Its untagged twin is
   byte-identical to `derived/p2-realapps-combined/fingerprints.tsv` in the
   archive, so no value moved.
2. **Normalization.** Color is normalized per (environment, metric) over the
   variant shown, with masked cells left out, so a pre-fix 0 or a stale value
   never sets the scale. Colors therefore differ from the combined render;
   annotated values do not.
3. **Under-driven marker.** Judged over all variants in the TSV, not the one
   shown, so both figures flag the same apps as the combined render. No app is
   flagged on the v0.2.0 data (web-search and DSB were re-driven), so the
   marker and its legend entry do not appear; the code path is kept.
4. **Pre-fix fill.** Light grey with a dark cross-hatch and no value, legend
   "pre-fix, not interpreted"; distinct from "unavailable" (blank cell with a
   grey dash).
5. `crop-fig14-fingerprint.py` is marked obsolete, not deleted: it still
   reproduces the v0.2.0 figures.

## D19 - v0.2.1 Zenodo record: data files added by hand (2026-09-30)

Publishing the `v0.2.1` release (assets: the two v0.2.0 data tarballs and
`SHA256SUMS`) produced Zenodo record 23071202 with the source zipball only;
the GitHub integration does not archive release assets. Both the deposit API
and the records draft API refused to add files to the published record
("Bucket is locked for modifications"), so the three files were uploaded by
hand through the Zenodo web interface (Edit, then Publish; the DOI is
unchanged). The record now holds the zip, the two tarballs and `SHA256SUMS`,
and their MD5 sums match the release assets. The v0.2.0 record (22970881)
holds the same data files and is untouched. For any later release: expect to
add data assets to the Zenodo record by hand, and do it in the web interface.

## D20 - JSA-facing presentation of v0.2.1, docs only (2026-10-01)

The JSA manuscript cites release v0.2.1 by its version DOI
(10.5281/zenodo.23071202). This entry records how the repository presents
that artifact to JSA readers. No tag, release or Zenodo version is created:
the changes go to `main`, to the v0.2.1 GitHub release notes, and to the
description of Zenodo record 23071202 (DOI, files and version unchanged).

1. **What to cite.** README.md opens with a "JSA artifact (release v0.2.1)"
   section. The version DOI is the citation; the concept DOI
   (10.5281/zenodo.21959350) is named only as "latest release". v0.1.0, the
   SBAC-PAD artifact, has no Zenodo record (the concept holds v0.2.0 and
   v0.2.1 only), so it is cited by its tag, never by the concept DOI.
   CITATION.cff gains `doi` and `identifiers` with both DOIs.
2. **Where the data are.** The data section now names Zenodo record 23071202
   first and the GitHub releases v0.2.0 and v0.2.1 second; it previously
   pointed only to GitHub assets.
3. **Figure and table map.** Built against the manuscript as of 2026-10-01
   (Figs. 1 to 15, A.1, A.2; Tables 1 to 7), with PAPER-SYNC.md as the change
   log. Fig. 15 (decision procedure) is TikZ in the manuscript and has no
   script; Table 1 is literature only.
4. **Regeneration sequence.** README.md gives an explicit command sequence
   instead of `bench/render-jsa-paper-figures.sh`. That script shows two
   problems against the manuscript: it reads the archive's
   `01-tier-a-cross-deployment/cross-deployment.tsv` as shipped (710 rows,
   predating app16/app17; regenerated: 994), so Fig. 8 loses two workloads;
   and it passes `--by-env-tsv`, adding a third row to Fig. 5. Without the
   S3 work tree its `fig_idi_decomp` step also crashes (not a manuscript
   figure). The script is left as is. The sequence was run on 2026-10-01
   from a clean clone and the Zenodo tarball: Figs. 1, 3 to 13 and A.1 are
   pixel- and text-identical to the manuscript files at 150 dpi, as was
   Fig. 2 before item 6; Figs. 14 and A.2 are visually identical with the
   same values (Matplotlib 3.10.7 vs 3.11.2 page bounds); none is
   byte-identical (embedded creation date).
5. **Licenses.** README.md states CC BY 4.0 for the data tarballs and MIT
   for the code. The Zenodo record's license field reads MIT for the whole
   record and is not changed without the owner's decision.
6. **Fig. 2.** `bench/plot/plot-fig-arch.py` drops the "(§ cost/placement)"
   placeholder and draws the classifier, simulator and scheduling stages
   with dashed edges inside an enclosure labelled "context, not evaluated",
   matching the caption. Page size unchanged (7.17 x 2.66 in); the manuscript
   file is replaced by hand in Overleaf.
7. **Wording.** "Paper 2" (and "paper #2", "paper-#1") becomes "the JSA
   article" (or "SBAC-PAD") in README.md and VERSIONS.md. DECISIONS logs keep
   their wording. Em and en dashes are removed from README.md and
   CITATION.cff.
8. **Hygiene.** The decommissioned testbed address 157.180.55.33 does not
   occur in the tree or in history (`git log -S` on all refs is empty). The
   testbed's public address in `bench/setup/REPRODUCTION.md` becomes
   `<testbed-host>`. The author's home directory becomes `~/` in docs, logs,
   generated reports and the recorded smoke-run `input.txt` files, and
   `$HOME` or `os.path.expanduser` in script defaults (same behavior on the
   original machine). Windows download defaults in four plot scripts become
   a relative `figs`. The host is decommissioned, so history is not
   rewritten.

## D21 - JSA figure labels after the advisor review (2026-10-25)

The advisor review of the JSA manuscript asked for scientific rather than
metaphorical language, text a reader can follow before reading the article,
and no internal jargon. The manuscript text was revised first; this entry
brings the figures in line with it. Only labels and one schematic change: no
statistic, value, color scale, panel layout or page size. The frozen archive
is untouched; the figures were rendered with the README.md sequence (not
`bench/render-jsa-paper-figures.sh`, see D20 item 4), Matplotlib 3.11.2.

1. **Label convention.** `bench/plot/jsa_style.py` is the single source:
   `VARIANT_LABEL` (v2.1, v3.3, unchanged) and the new `ENV_LABEL` /
   `env_label()` (`bare` bare metal, `container` Docker, `container-podman`
   Podman, `container-lxc` Incus, `container-k8s` k3s, `vm-guest` KVM guest;
   unknown ids print as given). `container-k8s` ran on k3s, so the old `k8s`
   label was wrong as well as internal. "bare metal" fits everywhere,
   including the tick labels, so the short form "bare" is not used. The
   ids stay in the data, the directory layout and the selection code; only
   printed text changes. `plot-fig2-3-4-6-8-jsa.py` keeps `VARIANT_LABELS`
   and `ENV_SHORT` as aliases of the two maps (`plot-fig6-v2-jsa.py` imports
   them). Where a JSA renderer took labels from a module that also feeds
   SBAC-PAD or Seminario figures, the label is overridden at the JSA call
   site: Fig. 5(b) uses `jsa_style.VARIANT_LABEL` instead of
   `plot-w4-summary.py`'s "C-ABI v2.1" / "eBPF-CORE v3.3", and Figs. 11 and
   A.1 map `plot-cross-environment.py`'s raw ids through `env_label` at the
   tick-label step. Other text: the corridor label reads "0.8 to 1.25×
   equivalence corridor", the Fig. 12 legend says "canonical" instead of
   "canonical-7", the Fig. 3 footer joins its two clauses with a colon
   instead of an em dash. No en or em dash remains in figure text except
   the "unavailable" cell marker of Figs. 14 and A.2, which the caption
   calls a dash.
2. **Figs. 11 and A.1 tick density.** The shorter environment labels widen
   these constrained-layout panels, and Matplotlib's automatic x locator
   then printed a different set of tick values (0.00 to 0.15 instead of 0.0
   and 0.1, for example). `plot-fig9-a3-jsa.py` now sets the same locator
   with its count fixed at the value the narrower panels produced
   (`MaxNLocator(nbins=2, steps=[1, 2, 2.5, 5, 10])`), so every printed
   number is as before. `check_against_banked` passes.
3. **Fig. 2 simplification.** Column 3 keeps `profiler.tsv` and, inside the
   dashed "context, not evaluated" enclosure, two stages joined by one
   arrow: interference classifier and scheduling decision, evenly spaced.
   The three classifier configuration boxes (`canonical-7`, `proxy-swap`,
   `full-fingerprint`) and the `CloudSimInterference` box are removed: the
   article never defines them. Columns 1 and 2 and the page size are
   unchanged (column 1 still reads "Incus/LXC", as before).
4. **Graphical abstract.** The old title, the phrase struck from the article
   title, is gone. `bench/plot/plot-graphical-abstract-jsa.py` writes
   `graphical-abstract-JSA.pdf` and `.png` (3984 x 1592 px, ratio 2.5):
   title "Interference profiling across deployment environments", the
   subtitle given in the review brief, and a 3 x 3 availability panel
   (bare metal, containers, KVM guest by hardware-backed canonical,
   software canonical and portable metrics). It reads the Fig. 1 input with
   the Fig. 1 loaders. Each cell holds one unlabeled square per metric; a
   column pools both variants and all its environments. Rule: unavailable
   if no variant reads the metric in any of the column's environments;
   available if every variant reads it from its own backend everywhere;
   available through a proxy otherwise, provided every non-native reading
   is a substitute-backend (PROXY) reading; any other mix stops the script.
   On this data the rule yields one proxy square in the software row of
   every column (v3.3 `nets`) and, in the KVM guest, hardware-backed row
   unavailable / proxy / available (`mbw`; `llcocc`, v2.1 proxy and v3.3
   absent; `llcmr`). The subtitle wraps onto two lines: on one line it
   would print below 4 pt at the 13 cm width the journal displays the
   abstract at.
5. **Figure numbering.** The manuscript's floats moved so that results sit
   in the results sections and figures are cited in order. README.md's
   figure map follows the new order (Fig. 3 pipeline, 4 claim class,
   5 faithfulness, 6 `membw_est` proxy, 7 PSI, 8 preemption, 9 cadence,
   10 overhead, 12 victim delta, 13 in-guest proxy; 1, 2, 11, 14, 15, A.1
   and A.2 unchanged), Table 6 is "summary of results", and Table 2 names
   the environments Docker, Podman, Incus, k3s and KVM guest. Renderer
   output names are unchanged.
6. **Validation** (baseline: the same sequence on unmodified `main`).
   V1, label scan of the 16 figures and the graphical abstract: none of the
   internal labels, `neighbour`, `survives`, U+2013, or U+2014 outside
   Figs. 14 and A.2; the remaining `Docker` tokens are the intended labels.
   V2, the multiset of numeric tokens equals the baseline for every data
   figure, once digits that belong to labels (`k8s`/`k3s`, `v2.1`/`v3.3`,
   `canonical-7`) are set aside. V3, every page size within 0.5 pt of the
   baseline (largest change 0.07 pt in height). V4, `qa_fig_fonts.py` has
   no JSA spec table and is not changed here (it feeds SBAC-PAD and the
   Seminario); its own span and clip checks, run over the JSA set, find
   minimum font sizes and clip flags identical to the baseline (the
   rotated 12 pt band labels of Figs. 14 and A.2 overhang the page by
   3.5 pt in both, a `bbox_inches="tight"` artifact). V5, `fig_membwproxy`
   holds 0.81, 413 and 412; `fig_fingerprint_v33` holds v3.3 and
   unavailable; `fig_fingerprint_v21_prefix` holds v2.1 and "pre-fix, not
   interpreted"; `pytest bench/plot/tests` passes (50 tests). V6, a before
   and after sheet at 100 dpi went to the author for a visual check. Figs. 9
   and 10 needed no change: their JSA renders already pass the V1 scan.

## D22 - JSA figures in the revised manuscript's vocabulary (2026-11-24)

The revised JSA manuscript names the variants after their mechanism, C
(v2.1) and eBPF (v3.3), and the metric groups original (the canonical 7),
complementary (portable), control (guard) and estimate (a reading through a
substitute backend); the "directional" claim class became rank-based. Its
figures were rendered with that vocabulary outside the repository, so `main`
reproduced them only with the D21 labels, and its Figure 1 is the attribution
column of `fig_arch.pdf` alone. This entry brings the renderers in line.
Analysis keys, ids, file names and data do not change; only printed text
does. It supersedes the variant labels of D21 item 1 (v2.1, v3.3) and the
"canonical" legend of its Fig. 12.

1. **Single source.** `bench/plot/jsa_style.py`: `VARIANT_LABEL` maps v2.1
   to C and v3.3 to eBPF; new `FAMILY_LABEL`, `ESTIMATE`, `CLASS_LABEL` with
   `class_label()` (`dir` prints as rank, `directional` as rank-based) and
   `RESOURCE_CLASS_LABEL` with `resource_class_label()` (`regime` prints as
   scheduling). `jsa_style` feeds JSA renderers only; the SBAC-PAD and
   Seminario figures use `paper_style` and do not change.
2. **Renderers.**
   - `plot-fig2-3-4-6-8-jsa.py`, availability legend: "available
     (estimate)" and "unavailable" (were "available (proxy backend)" and
     "structurally unavailable").
   - `plot-cadence-curves.py`, JSA functions only: class suffixes through
     `class_label()`, sensitivity column ticks through `VARIANT_LABEL`.
   - `plot-tierb-fingerprint.py`: variant header through `VARIANT_LABEL`,
     class block "scheduling", legend "reading from an estimate".
   - `plot-fig11-fig12-jsa.py`: "original", "complementary", "control
     (expect flat)", "estimate", "(est.)", "original (RDT)", "unavailable in
     this environment", "reading from an estimate"; variant markers through
     `VARIANT_LABEL`.
   - The claim-class, faithfulness, `membw_est`, PSI, preemption and
     overhead figures already read `VARIANT_LABEL`; f42518b already printed
     "rank-based" and "estimate" in the claim-class legend.
3. **Figure 1.** `plot-fig-arch.py --attribution-only` writes column 1
   alone: the same drawing saved through a fixed window 112 pt wide that
   starts 70.45 pt from the figure's left edge, over the full tight height
   (112 x 191.4 pt). The README sequence uses it.
4. **Check against the revised manuscript's files** (README sequence on
   `IntP-JSA-complete-data-20260918.tar.xz`, Matplotlib 3.11.2, C39
   applied):
   - pixel-identical at 600 dpi: `fig_arch`, `fig_anomaly`,
     `figA_anomaly_v33`, `fig_faithfulness`, `fig_pipeline`, `fig_preempt`,
     `fig_victim`;
   - same text and numbers (multiset of `pdftotext` tokens), layout only:
     `fig_claimclass` (whole page 0.36 pt to the right), `fig_availability`
     and `fig_overhead` (legend spacing; overhead also marker stacking),
     `fig_cadence` (legend and glyph placement), `fig_membwproxy`,
     `fig_psi`, `fig_vmproxy` (glyph edges, at most 0.11 % of pixels);
   - `fig_fingerprint_v33`: the manuscript's file prints the class header
     "isk"; the render prints "disk".
   The manuscript's files came from a code state that is not in the
   repository. Renders from this commit replace them in Overleaf, so the
   article's figures are the release's output. `fig_fingerprint_v21_prefix`
   and `fig_psi` are not in the revised manuscript and follow the same
   vocabulary. `pytest bench/plot/tests`: 50 passed.

## D23 - v0.2.2: the revised JSA manuscript's code release (2026-11-24)

`v0.2.2` is the patch release D17 anticipated for a correction after
v0.2.1. It re-measures nothing and carries no data assets.

1. **Contents.** C39 (the mbw ceiling: fallback made fatal, ceiling
   recorded per run, banked v3.3 cells rescaled in the analysis through
   `provenance/mbw-ceiling.tsv`, `docs/reports/w5-victim-delta.md`
   regenerated), C40 (opt-in `--cpu-norm cgroup` for v2.1 and v3.3; the
   default stays `online`, so no published value moves) and D22 (figures in
   the revised manuscript's vocabulary, `fig_arch --attribution-only`).
2. **What the article cites.** The code by the version DOI of v0.2.2; the
   data by the version DOI of v0.2.1 (10.5281/zenodo.23071202), whose
   record holds the three data files (D19). The data files are not
   re-attached to v0.2.2, so its Zenodo record holds the source snapshot
   only and nothing has to be uploaded by hand this time. The concept DOI
   (10.5281/zenodo.21959350) is never the citation (D20).
3. **Tag.** Annotated tag `v0.2.2` on the merge commit of
   `release/v0.2.2` into `main`, pushed once and never moved (D17). The
   GitHub release is published from that tag, which creates the Zenodo
   version.
4. **After publishing.** Put the new version DOI in `CITATION.cff` (top-level
   `doi` and a new `identifiers` entry) and in README.md's "What to cite",
   the way v0.2.1's DOI went in (57d2d94), and in the manuscript (see
   PAPER-SYNC.md, v0.2.2).
5. **Production profiler.** intp 0.10.0-beta2 ports C40 (same algorithm,
   `--print-schema` reports the basis) on top of its v0.2.1 sync; the
   article names it as the maintained profiler.

## D24 - v0.2.2 Zenodo record 24507470 (2026-11-24)

Publishing the `v0.2.2` release (tag on `a1aad1a`, the merge of
`release/v0.2.2` into `main`, D17) produced Zenodo record 24507470,
version DOI 10.5281/zenodo.24507470, under the unchanged concept DOI
10.5281/zenodo.21959350. As D23 planned, the record holds the source
zipball only (`GGRV-PUCRS/across-intp-v0.2.2.zip`); no data file was
attached, so nothing was uploaded by hand. `CITATION.cff` takes the new
DOI as its top-level `doi` and lists it next to the v0.2.1 DOI, which
stays the citation for the data; README.md's "What to cite" gives both.

## D25 - IMC CAS_COUNT encoding, uncore socket coverage and eBPF blk attribution, ported from intp 0.10.0 (2026-12-12)

Defects found while gating intp 0.10.0 on a 2x Xeon Silver 4514Y
host (Emerald Rapids, DDR5, kernel 7.3.8; same uncore driver as Sapphire
Rapids). intp fixed them
(ADR-0015, ADR-0016 and its every-socket uncore fix). intp and across-intp
are kept in mutual sync, which replaces the "fix only in intp, record here"
SYNC wording: each fix is ported into every affected variant, except
`v0-stap-2022`, which stays byte-intact as the snapshot equivalent to the
original IntP. The published results keep their releases and DOIs
(v0.1.0, v0.2.x); rows taken before this entry carry the old behavior.

1. **IMC CAS_COUNT encoding (v0.2, v1.1, v2, v2.1).** `perfev.c` and the
   v0.2/v1.1 helper hardcoded event 0x04 umask 0x03/0x0c, which equals the
   kernel's `cas_count_read`/`cas_count_write` aliases only on SNB-EP
   through Skylake-SP. On Sapphire Rapids the aliases are event 0x05
   umask 0xcf/0xf0 (both DDR5 sub-channels) and the old umask counts one,
   so mbw read half; on Ice Lake-SP it misses writes; on Granite Rapids it
   is not CAS_COUNT. The encoding now comes from each PMU's
   `events/cas_count_*` aliases through its `format/` directory, scaled by
   the alias `.scale`/`.unit`; the fixed encoding is the fallback for
   kernels without aliases. v2/v2.1 rank `perf_uncore_imc` first for
   system-wide mbw (D12), so system-scope v2/v2.1 mbw on the Gold 5412U
   testbed read about half, the likely source of the gap D11/D12
   attributed to v3.3 reading high. Banked rows whose mbw backend is
   `perf_uncore_imc` need this factor before any re-analysis.
2. **Uncore reads on one socket (v0.2, v1.1, v2, v2.1).** Each IMC PMU
   was opened on CPU 0 only, so a multi-socket host read the first
   socket (C41 recorded it for v2/v2.1). Each event is now opened on every
   CPU of the PMU's `cpumask`, and the free-running pseudo PMUs are
   skipped. The single-socket Gold 5412U testbed read the same counters
   as now; there only the encoding halved mbw.
3. **v3.3 per-cgroup blk.** The service time was gated on the task
   current at `block_rq_complete`, which runs in interrupt context, so
   completions away from the submitter were lost or charged to a
   bystander. A request now belongs to the target by its owner
   (`bio->bi_blkg`, read at issue) when the target has its own io css,
   and otherwise by its submitter, stamped at `block_rq_insert` (or at
   issue on the direct-issue path), keyed by request pointer;
   requeue and merge keep the map consistent. The
   `tp_btf/block_bio_complete` writeback top-up is gone: with an io css
   the owner rule charges writeback, and without one the target has no
   io.stat either. The `blk_MBps` diagnostic reads the same per-cgroup
   `blk_bytes`. The svctm model (C7) is unchanged.
4. **v3.2 and v3 per-PID blk.** The same class of defect under `--pids`:
   a `should_monitor_current()` gate at `block_rq_complete`. intp has no
   per-PID blk, so the rule of item 3 is carried over with the PID filter
   in place of the cgroup: the submitter's tgid and filter verdict are
   stamped at `block_rq_insert` (or at issue on the direct-issue path),
   keyed by request pointer, with the same requeue/merge handling, and
   decide at completion; v3's ring-buffer event carries the submitter's
   pid/tid. Writeback is submitted by a kernel worker and stays
   unattributed per PID. System-wide runs count every completed request,
   as before; only the in-flight key changes, from `(dev<<32)|sector`
   (which two requests could share) to the request pointer. In the
   SBAC-PAD tree v3.2 reads blk 0.00 in every rep of
   `app15_query_merge`, where v0.2 and v1.1 (system-wide) read 58-64 %.

Validation on that host, one variant at a time, mbw scaled by the
harness ceiling (140.8 GB/s), under `stress-ng --stream 32` with the kernel
aliases reading 113.1 GB/s: v2 and v2.1 read 28.2 GB/s before (encoding
and one socket, a quarter), 56.3 GB/s with the encoding alone and
112.7 GB/s with both; the v0.2 and v1.1 helpers read 28.2 before and
114.0 GB/s after. blk, v3.3 before / after / intp 0.10.0, disk from
`io_ticks`: light direct I/O next to a heavy neighbor 0.00 / 32.8 / 33.7 %;
the same alone 0.00 / 8.67 / 7.85 % (disk 28.6 %); idle target next to a
heavy neighbor 0 / 0 / 0; heavy target without its own io css 36.3 / 100 /
100 % (disk 100 %). Per-PID blk under `--pids`, v3.2 and v3 before /
after: light direct I/O alone 0.00 / 8.00 % for both (disk 31-35 %); next
to a heavy neighbor 0.00 / 33.6 % (v3.2, disk 100 %) and 0.00 / 19.7 % (v3,
disk 76.6 %); idle target 0 / 0; heavy target 32.9 / 100 % and
33.5 / 100 % (disk 100 %). Unit tests of v2, v2.1, v3.2 and v3.3 pass.

Not ported:
- `v0-stap-2022`: frozen snapshot.
- `v0.1-stap-nollc`: it keeps v0's IMC code (PMU type 14, CPUs 0 and 1,
  a 34 GB/s ceiling), which does not address the IMC on current hosts
  at all; a fix needs the PMUs and configs filled in at launch, as v0.2
  does, and is pending a decision on how far v0.1 may move from v0.
- `v3.1-bpftrace` (mbw from resctrl, system-wide blk) and
  `v1-stap-nohelper` (no mbw) are not affected.

## D26 - v2/v2.1 mbw ceiling from populated channels, ported from intp 0.10.0; built binaries untracked (2026-12-12)

1. **Ceiling (v2, v2.1).** `detect_memory_bandwidth_max_bps()` took every
   `/sys/devices/uncore_imc_*` entry as a memory channel. Sapphire Rapids
   adds four `uncore_imc_free_running_*` pseudo PMUs over the same
   controllers, so a fully populated single-socket host with 8 channels
   counted 12, and a partly populated host counted as fully populated. The
   ceiling now counts populated channels on every socket, as intp does
   (`fix(detect): base the mbw ceiling on populated memory channels`) and as
   `shared/intp-detect.sh` does for the harness since C41: distinct EDAC
   (controller, channel) pairs, else the DIMMs `dmidecode -t 17` lists
   (capped at `uncore_imc` boxes x sockets), else boxes x sockets, else
   2 channels; the speed comes from `dmidecode` or is the DDR4 default.
   `--list-backends` prints the derivation next to the value, and the
   parsers are unit-tested on fixture trees and `dmidecode` text.

   *Effect on the banked data.* The JSA campaign (v0.2.0) let v2.1 detect
   its own ceiling. On the Gold 5412U testbed it detected 12 x 4400 MT/s x
   8 B = 422 400 MB/s, not the audited 281 600 MB/s, so banked v2.1 `mbw`
   reads 2/3 of the share on the audited ceiling: multiply by 1.5 before
   comparing it with the rescaled v3.3 `mbw` (C39). The archive agrees: on
   the same `mbm_total_bytes`, the v2.1/v3.3 ratio of the `mbw` medians is
   0.62 to 0.69 (2/3 = 0.67). Magnitudes and point differences of v2.1
   `mbw` grow by 1.5; a per-metric correlation and the sign of each delta
   do not change, while a correlation over fingerprints that mix metrics
   does. No JSA row reads `mbw` from `perf_uncore_imc`, so D25 item 1
   does not compound with this factor there.

   The SBAC-PAD campaign (v0.1.0) let v2 detect its own ceiling too: the
   harness passed none to v2 before v0.2.3 (#15). Its v2 `mbw` comes from
   `perf_uncore_imc`, so both factors apply, 1/2 from the encoding and 2/3
   from the ceiling: banked v2 `mbw` reads 1/3 of the audited share,
   multiply by 3. The archive agrees: rescaled by 422.4/281.6, v2 matches
   the v1.1 helper, which has the encoding defect only (app04_streaming
   84.5 vs 84.5 GB/s, app05_streaming 72.6 vs 72.0 GB/s).

   C39, C41 and the R3 audit (`r3-mbw-audit.md`) said v2.1 self-detected,
   or every rule gave, 281 600 MB/s on the testbed; they counted 8 PMUs and
   missed the free-running ones. The factors rest on the code, the archive
   and the validation below; the testbed was not recounted. Since v0.2.2
   the harness passes its ceiling to v2.1 (C39), and since v0.2.3 to every
   binary variant (#15), so later harness runs do not depend on the
   detected value; earlier v2 runs, the SBAC-PAD ones included, and runs of
   the binaries alone did. The analyzers do not
   apply the factor in this release, and no figure changes.

   *Validation* on a 2x Xeon Silver 4514Y host (Emerald Rapids, 4 of 16
   channels populated, DDR5 at 4400 MT/s; 8 `uncore_imc` boxes and 4
   free-running PMUs), `stress-ng --stream 4` in one cgroup, one variant at
   a time, `mbw` from `resctrl_mbm` as in the JSA rows: v3.3 with a
   281 600 MB/s ceiling 19.9 %; v2.1 of v0.2.2 with the same ceiling
   20.1 %, and with its own (422 400 MB/s) 13.0 %. The patched v2 and v2.1
   detect 140 800 MB/s (4 channels from EDAC), as intp and the harness do,
   and v2.1 then reads 40.0 % on the same load.

2. **Built binaries untracked.** Seven ELF files were committed on
   2026-06-06 and 2026-06-07: five profilers under names the Makefiles no
   longer produce, `intp-hybrid` in v2 and v2.1, `intp-ebpf` (v3),
   `intp-eBPF-CORE` (v3.2) and `intp-ebpf-cgroup` (v3.3), and the v2
   unit-test binaries `tests/test-detect` and `tests/test-procutil`. The
   v2.1 `intp-hybrid` predates D12 and reads the IMC for a cgroup target,
   unlike the `intp-c-abi-cgroup` the harness runs. Running any of them
   yields an older code version, built for another host. They are removed,
   `.gitignore` covers every variant's build outputs, and CI fails when a
   tracked file is an ELF object. Build each variant from source
   (`make -C variants/<variant>`).

## D27 - Audit on the two-socket host: per-CPU LL-cache events, llcocc denominator, netp interface; eBPF cpu and nets limits recorded (2026-12-12)

An audit of v2, v2.1, v3.x and the harness on the 2x Xeon Silver 4514Y
host (Emerald Rapids, kernel 7.3.8, two L3 domains) found the defects
below. All are fixed but the per-cgroup nets proxy (item 6), which is
recorded without a code change. None changes a published row beyond what
item 4 states.

1. **System-wide LL-cache events on CPU 0 only (v2, v2.1).**
   `perfev_open_llc_cache()` opened a system-wide event pair with
   `cpu = 0`, so system-wide `llcmr` (`perf_hwcache`, `perf_raw`) and
   `membw_est` counted CPU 0 alone. On the host, with the load on the odd
   CPUs, `perf stat -a` read an LLC miss ratio of 34.6 % and
   `perf stat -C 0` 20.0 %; v2 read 22.5 % and v2.1 13.3 %. The callers
   now open one pair per online CPU (`/sys/devices/system/cpu/online`)
   and sum them, as intp 0.10.0 does (`fix(perfev): open system-wide
   LL-cache events on every online CPU`); a CPU that goes offline in
   between is skipped, any other failure rejects the backend.
   *Effect on the banked data:* cgroup and PID targets were not affected,
   and every banked metric row used one: the harness passes the workload
   cgroup, whose PIDs v2 reads at start, and v2.1 opens cgroup-mode
   events per CPU. Only the SBAC-PAD overhead runs of v2
   (`overhead/bare/v2`, 36 runs) were system-wide; their cost covers one
   event pair instead of one per CPU. *Corrected by D34:* the HiBench runs
   of v2 were system-wide too.

2. **llcocc denominator on multi-socket hosts (v3, v3.2, v3.3).**
   `resctrl_read_llcocc()` divided the occupancy summed over every L3
   domain by the L3 size of CPU 0, so a two-socket host read twice the
   share until the clamp at 100. On the host a load pinned to node 0 read
   62 % in v3.3 and 32 % in v2.1, which divides by L3 x sockets. The
   denominator is now the L3 of CPU 0 times the socket count, as in v2.1
   and intp; an `--llc-size-bytes` override stays the whole denominator.
   The single-socket testbed of both articles is not affected.

3. **netp interface (v2, v2.1, v3, v3.2, v3.3, harness).** The `netp`
   denominator is the speed of the default interface. The variants took
   the first interface that was up in `/sys/class/net` readdir order,
   which the kernel sets, and `shared/intp-detect.sh` the first that was
   up by name. Neither is the route, and they need not agree: the JSA
   campaigns recorded `INTP_NIC_IFACE=cni0` (the k3s bridge, 10 Gbit/s),
   while the profilers' choice was not recorded. All now take the
   interface of the IPv4 default route with the lowest metric, then the
   first physical interface that is up, by name (ported from intp
   0.10.0), and the harness passes `INTP_NIC_SPEED_MBPS` to every variant
   as `--nic-speed-bps` (override: `INTP_BENCH_NIC_SPEED_BPS`), so the
   recorded speed is the one used.

4. **Effect of item 3 and of the nets proxy on the JSA class counts.**
   `netp` enters the JSA in absolute terms only in the real-application
   class counts (`bench/analyze-tierb.py`, network class when
   `max(netp, nets) >= 10`). Corrected on 2026-12-23, with the numbers
   that `bench/analyze-article-text.py` prints: this item said that only
   app20 in containers changes, and that it does in both variants.
   On the host the speed was that of the 10 Gbit/s bridge: v2.1 reads
   93.2 % for app19 where the host counted 93.9 % of 10 Gbit/s. In the VM
   it changed between runs of one load: v3.3 reads about 50 % for app19 in
   eight runs and 100 % in four, and v2.1 4.5 % for app22 in ten and 45 %
   in two. Of 1 Gbit/s, app20 web-search reads 11 % in v2.1 and 8 to 9 %
   in v3.3, on bare metal and in Docker, so it may gain the network class
   (3 to 4 classes). No other count changes, and every application still
   activates at least two classes. Item 6 changes none: `nets` of a cgroup
   cannot exceed that of the whole host, which is 6 % for app20.

5. **cpu credited at switch-out (v3, v3.1, v3.2, v3.3) or keyed by
   process (v1, v1.1); fixed.** The BPF programs started a task's clock
   when it was switched in and credited the time when it was switched
   out. A CPU-bound task that was rarely switched out was credited
   seconds late, in one lump that the 100 % cap of its sample then cut,
   and a thread already on a CPU when the programs attached was not
   counted until its next switch. On the host (kernel 7.3), four
   `stress-ng --cpu` workers pinned to four CPUs read 26 % of the cgroup
   capacity in v3.3 (v2.1: 100 %); four threads spinning before the
   profiler started read 43 %, in a 4-s cycle of 25, 25, 25 and 100.
   Kernel 7.3 offers only the full and lazy preemption modes, switchable
   at run time: under full the same workers read 47 % to 52 %, so lazy
   preemption makes it worse but is not the cause. Without contention a
   CPU switches tasks only every few seconds, for periodic kernel work,
   under either mode.
   v3, v3.2 and v3.3 now sum `sched_stat_runtime` (`tp_btf`), which the
   kernel fires in `update_curr()`, where it adds to the task's runtime
   and to its cgroup's `cpu.stat`: on every tick of a running task and
   when it leaves the CPU. v3.1 sums the same tracepoint (and item 10).
   v3 and v3.2 also filter on the task's TGID: the old code passed the
   thread id, so a thread other than the main one counted only if the
   fork tracker had added it, and threads already running at attach
   never did. On the host the patched v3, v3.1, v3.2 and v3.3 read what
   `cpu.stat` and `/proc/stat` read in every case, in both modes.
   v1 and v1.1 (SystemTap) already closed open intervals at each report,
   but keyed the interval's start by TGID (the tapset's `prev_pid`), so
   two threads of one process running at once shared one start time and
   a process with threads on several CPUs read at most about one CPU;
   they now key by thread. SystemTap 5.3 resolves no tracepoint on the
   host's kernel 7.x, so v1 and v1.1 were checked by `stap -p1 -g` only.
   *Added by D58:* they now ran on the kernels 5.15 and 6.8, and read right.
   v0, v0.1 and v0.2 sample with `timer.profile` (v0.1 has no `cpu`) and
   are not affected; v0 is not changed in any case.
   *Effect on the archives.* What decides it is contention, not the
   kernel. The JSA campaigns (kernel 6.17) gave each tenant 16 CPUs, so
   app10's 24 workers shared CPUs and were switched out often: v2.1 and
   v3.3 `cpu` medians are equal for every Tier-A workload on bare metal
   and in every container engine (18.5/19.0, 25/25, 33/33, 33/33, 3/2).
   The JSA reports the in-guest case (section 6.1.2), where app05 read
   42.5 against 75. The SBAC-PAD campaign (kernel 6.8) ran the solo
   workloads on all 48 CPUs, with at most one worker per CPU, and its
   v3.2 `cpu` shows the cycle: three low samples and one at the 100 %
   cap for app06, app08, app09 and app10, bursts for app03 to app05. A
   rep mean keeps the late credit as long as the lump stays under the
   cap, so app03, app04, app05, app08 and app09 read within 1.7 points
   of v2 (24.1 to 32.1 against 25 to 33; corrected by D64, this item said 1.1). The cap cut app06 (27.6
   against 33) and app10 (28.9 against 50). (Corrected by D55: this item
   also said that the cycle does not lower the r of v3.2 against
   `/proc/stat` busy time. It does, where that time varies.) The thread
   filter above shows in
   `app12b_udp_veth` (iperf3, one thread per stream): v3.2 reads 0 where
   v2 reads 33.9 and the host was 35.6 % busy. With v2's value in that
   cell, the r of `cpu` between v2 and v3.2 over the 17 applications is
   0.97 instead of 0.90. (Corrected by D35: this item said that app13 to
   app15 were DuckDB and showed the filter. They are stress-ng disk loads,
   and v3.2 reads them right.) The v1.1 rows of the SBAC-PAD artifact (v1.1 is
   not one of the paper's three measured versions) show the TGID keying:
   stress-ng runs one process per worker, so the synthetic rows read
   within 0.5 points of v2, but HiBench's executors are JVMs with many
   threads, and v1.1 reads `cpu` 14.8 on average over the 42 HiBench
   cells, against 25.2 in v0.2 and 30.4 in v2; kmeans without an
   antagonist reads 3.9 against 36.7 in v2. Replacing that column with
   v0.2's moves the v1.1-v2 correlation of the five HiBench families
   from 0.59 to 0.60; the gap stays in the cache family. intp 0.10.0
   takes the same BPF change and still prefers `cpu.stat` and
   `/proc/stat` under `--engine=auto`.

6. **Per-cgroup nets proxy (v3.3; loopback fixed by D42).** `nets` was
   `nets_sys x bytes(cgroup) / bytes(every non-loopback device)` (C2).
   Traffic that crosses a veth pair or a bridge counts more than once in
   the denominator: on the host, a single traffic source behind a veth
   pair read 0.51 of its share and one behind the docker bridge 0.33.
   Between two containers of one bridge a packet counts four times: app19
   reads 25 where the whole host reads 99. Loopback traffic counted for the
   cgroup and not for the devices, so a load that has no other read 0
   (app11 and app18 in 95 % of the seconds in the VM), or the value of the
   whole host once other traffic crossed a device. D42 fixes the loopback
   part; packets still count at each device. Item 4 has the effect on
   the JSA counts: none.
7. **Harness cpusets (bench; fixed).** With `INTP_CPUSET_C` set,
   `_compute_cpusets` returned the status of its last `[ -z ]` test, and
   `set -e` ended the run before it printed anything. No archived campaign
   set that variable; the Kubernetes run on the host did, and produced no
   data until the function returned 0.
8. **W5 pair selection (bench; fixed).** A W5 pair id is
   `<victim>__vs__app05_membw`, so `--w5 --workloads <victim names>`
   selected no pair, and the stage logged `done` without running anything.
   A victim's name now selects its pair, and a pair stage that selects
   nothing warns.
9. **Resctrl rescan of a cgroup target (v2.1, v3.3; fixed, port of
   intp 0.10.0).** A task forked inside the monitoring group inherits its
   RMID; one that enters the cgroup from outside (an exec into a
   container, a shell that writes `cgroup.procs`) does not. The rescan
   re-assigned the member set on the first five samples and then every
   fifth, so such a task was counted in `mbw` and `llcocc` up to five
   samples late. On a DuckDB query loop of 1.4 s processes, `mbw` read
   0.5 GB/s while the cgroup's LL-cache demand misses alone came to
   1.6 GB/s. Every sample now writes the cgroup's TIDs that the group
   lacks. The archived campaigns ran long-lived stress-ng workers forked
   inside the cgroup and are not affected. v2, v3 and v3.2 enroll the
   target only at startup; they stay as they are.

10. **Lost updates in the bpftrace scripts (v3.1; fixed).** Every
    accumulator was `@x = @x + v`, a read and a write of one shared map
    value, so updates from CPUs that fired at the same time were lost.
    Ticks of busy CPUs arrive together: with four CPUs busy, the CPU
    script summed 2.25 s of runtime per second against 4.00 s from a
    per-CPU `sum()`, and v3.1 read `cpu` 3 % where 6.25 % was expected.
    `blk`, `netp`, `nets` and `llcmr` used the same pattern. All five
    scripts now use per-CPU aggregations (`sum()`, `count()`), printed
    each interval with `print()`, which sums them over CPUs, before the
    JSON line; the orchestrator merges the two. bpftrace before 0.21
    (0.20 on Ubuntu 24.04) cannot read an aggregation's value in
    `printf`, so the scripts still run there. On the host, under eight to
    ten busy CPUs with disk and cache load, the old CPU script read 0.86
    and 0.91 of `/proc/stat` in two runs and the new one 1.01 and 1.02.
    `blk` (about 1,000 requests/s) and `llcmr` (2.2e8 to 2.7e8
    references/s, sampled every 10,000) agreed with `/proc/diskstats`
    and `perf stat -a` within 5 % in both, so the loss matters where
    events on several CPUs coincide, as ticks do. `netp` and `nets` were
    not measured.
    *Effect on the archive:* no data release holds v3.1 runs. In the
    exploratory runs of May 2026 behind the dissertation (kernel 6.8,
    the SBAC-PAD host; means in `bench/plot/dissertation/exploratory/`),
    v3.1 `cpu` read a median 0.84 of v2 on the
    synthetic workloads (0.75 to 0.98) and 0.78 on HiBench, where v3,
    with the same attach point and the sum taken in user space, read
    0.97 to 1.0 outside the cases of item 5. `blk`, `netp` and `nets`
    sit near their cap and correlate with v2 at 1.00 per metric. The
    fingerprint correlations of those runs barely move without `cpu`
    (with v2 0.934 to 0.939, with v3.2 0.875 to 0.877, the HiBench
    families 0.957 to 0.972).

*Validation.* The five variants build with their Makefiles and pass their
unit tests on kernel 7.0. On the host the defects were measured with the
v0.2.3 binaries; the patched ones are checked against `perf stat -a`, the
two L3 domains and the route there before the next release.

## D28 - Memory traffic of the Data Streaming Accelerator is invisible to MBM (2026-12-14)

A tenant can move memory without its CPUs: Sapphire and Emerald Rapids
carry a Data Streaming Accelerator (DSA) that user programs drive through
a work queue. The test asked whether the memory traffic of those copies
reaches the tenant's `mbw`. It is recorded without a code change.

*Test.* On the 2x Xeon Silver 4514Y host, one boot with `no5lvl`: kernel
7.3.8 runs 5-level paging by default, and with it the IOMMU disables
shared virtual addressing, which user-mode DSA needs. A process in a
cgroup on node 0 copied 2 MiB buffers for 30 s, in one run by the CPU
and in the next through a dedicated user work queue of the socket-0
DSA. Three repetitions each.

- CPU copies (7.4 to 7.5 GB/s copied): the system IMC read 20.7 to
  21.0 GB/s; v3.3 `mbw` (MBM of the cgroup's group) 14 to 15 %, about
  20 to 21 GB/s; v2 (system IMC) 14.7 %. They agree.
- DSA copies (27.8 GB/s copied): the system IMC read 56.0 GB/s and v2
  40 %, the same bandwidth; v3.3 `mbw` read 0 % in all three runs.
- Reading `mbm_total_bytes` directly over 10 s: with the CPU copying,
  the process's monitoring group and the root group's total (which
  includes its children) both read 24.4 GB/s; with the DSA copying, both
  read 0.00 GB/s on both L3 domains. The device's traffic is counted
  under no RMID.

*Consequence.* MBM attributes bandwidth to the RMID of the core that
issues the request. A copy issued by the accelerator has none, so a
tenant that offloads copies to it loads the memory controllers while
its per-cgroup `mbw` (v3.x, intp in cgroup mode) reads nothing, and even
MBM summed over the host misses it. Only the IMC counters (v2's
system-wide `mbw`) see it. No workload of the archives drives the DSA.
Kernel users of the accelerators (DSA and IAA, for example compression
for zswap) need no shared virtual addressing and were not tested.

## D29 - The v2/v2.1 llcocc proxy read a window of microseconds; two guest LLC effects recorded (2026-12-14)

Step 9 of intp's release gate runs intp inside a KVM guest. Its first
run, after intp 0.10.0, found that the `llcocc` miss-ratio proxy did not
repeat `llcmr` as documented. The proxy came from v2.1, and v2 has the
same code. intp 0.10.1 fixes it (intp ADR-0019), and this entry ports
the fix to v2 and v2.1. v0 is not touched.

*Defect.* `proxy_from_miss_ratio` called `intp_llcmr_last_value()`,
which read the LL-cache counters again and consumed their deltas.
`llcmr` is read before `llcocc` in every sample, so the proxy measured
only the microseconds between the two reads, and its values were ratios
of a few events. v2.1's own C38 log shows it
(`variants/v2.1-c-abi-cgroup/tests/logs/c38-local-root-20260930-172435/T2-outputs/new-cg.json`):
`llcmr` reads 19 to 22 % while the proxy reads 0, 12.5, 7.7, 6.7 and
6.25 %, which are 1/8, 1/13, 1/15 and 1/16.

*Fix.* `llcmr` keeps the value it returned last, and the helper returns
that value. The proxy therefore repeats the `llcmr` of the same sample,
clamped at 99. On the 2x Xeon Silver 4514Y host, inside a guest, intp
with the same fix reads the proxy equal to `llcmr` in every sample.

*Effect on the archives.* The proxy runs only where resctrl is missing.
In the archives that is v2.1 in the KVM guest (C36). The SBAC-PAD rows
took `llcocc` from resctrl and do not change. The JSA campaign uses the
guest cells in four places:

- Fig. 1 and Fig. 3 (availability and claim class) mark the cells as
  proxy. That stays true.
- The W4 section (`sec:w4`, PAPER-SYNC.md) calls the guest `llcocc` "a
  live reading via the miss-ratio proxy". It was a reading, but not of the interval's miss
  ratio.
- Section 4.6 and Fig. 5 (IADA R2) report v2.1 guest `llcocc` on app16 at
  -31 %, a sign flip against the host environments. That is an artifact
  of the defect.
- Section 7.5 gives the v2.1 gate accuracies (0.644, 0.489, 0.879) and
  reads them as v2.1 carrying "a real, if proxy, `llcocc` signal". The
  v2.1 training sets carry the defective guest `llcocc` as a feature, so
  that reading does not hold.

The corrected guest `llcocc` is the `llcmr` of the same row, clamped at
99, so it can be rebuilt from the archived rows without new runs. That
re-analysis is pending, and the manuscripts are not changed here.

*Recorded, not changed.*

1. **v3.3 counts the guest's cache events in coarse steps.** In a guest,
   v3.3 counts the architectural cache events by overflow, one per
   100 000 events per CPU (C25). The counters start at zero, so a short
   sample at a low rate reads 0. An idle 8-vCPU guest read `llcmr` 0 in
   every 1 s sample, while a counting reading of the same events gave 10
   to 38 %. `membw_est` comes from the same miss counter, so it moves in
   steps of 100 000 x 64 B per CPU, which is 64 MB/s at a 0.1 s cadence.
   Under a streaming load the two readings agree. Whether these steps
   contribute to the guest's cadence drift of `llcmr` and `membw_est`
   (Section 4.6, 24 to 29 %) was not checked. intp 0.10.1 reads guest
   `llcmr` from a counting backend.
2. **The bench's LLC workloads are lighter inside the guest.** The
   harness launches guests with `-cpu host,pmu=on`, and with it QEMU
   advertises a 16 MiB L3 to the guest unless `host-cache-info=on` is
   set. stress-ng sizes `--cache` buffers from that L3. The bench's LLC
   workloads pass `--cache N --cache-level 3` without `--cache-size`:
   app01_ml_llc, app02_ml_llc and cpu_v_cache. So they run a 16 MiB
   buffer inside the guest and the full L3 elsewhere. On the 4514Y host,
   `stress-ng --cache 4` read a miss ratio of 0.001 in the guest and
   0.60 on the host; with `--cache-size 64M` the guest also reads 0.60.
   The testbed's guests were launched the same way, but their advertised
   L3 was not recorded. Loads larger than the LLC read the same in the
   guest as on the host: streaming 0.85 against 0.80, random access 0.946
   against 0.936. So the guest's architectural events follow the load,
   and C36 stands.

## D30 - The ctxsw amplification test compares medians of 1 s samples under a switch pair, ported from intp (2026-12-14)

Step 3 of intp's release gate runs intp's copy of v3.3's
`test-no-ctxsw-amplification.sh`. On 2026-12-14 it failed three times on
the 2x Xeon Silver 4514Y host, at 1.21 to 1.33, and passed when it ran
again. intp's ADR-0020 has the analysis:

- 8 cpu workers on 64 CPUs hardly switch, so each 90 s window measured
  the host's idle background, about 150 switches/s.
- An ssh login to an Ubuntu host runs `pam_motd`, 1,500 to 4,000
  switches in 1 to 3 s. Each failure had one login more in the
  profiler's window than in the baseline's.
- intp's copy runs intp's default backends. On kernel 6.9 and later a
  resctrl counter read is a kworker round trip, about 10 switches per
  1 s sample with 2 L3 domains, 5 to 10 % of that background. The v3.2
  and v3.3 copies run the profiler with `--no-resctrl --no-perf-events`
  and do not pay it.

*Change.* Both copies, in `variants/v3.2-ebpf-core` and
`variants/v3.3-ebpf-core-cgroup`, now:

1. run one stress-ng load for the whole test, with a switch pair paced
   at `SWITCH_FREQ` Hz (500 by default, about 2,000 switches/s on that
   host) next to the `WORKLOAD` workers;
2. split the baseline into `DUR`/2 seconds before the profiler starts
   and `DUR`/2 seconds after it stops;
3. take 1 s `vmstat` samples, with the header printed once and the
   since-boot row dropped, and compare the median with the profiler
   against the median of both halves, at the same limit of 1.10;
4. fail as inconclusive when the medians of the two halves differ by
   more than the limit or the baseline switches less than `SWITCH_FREQ`
   times per second, and fail when the profiler stopped before the end
   of its window.

`SWITCH_FREQ=0` restores the paper's reference load. The median ignores
a burst from outside the test, the split baseline cancels drift, and the
limit applies to the workload's switch rate instead of the host's idle
background. A draining loop still fails by far: with intp's copy of the
test, a bpftrace loop that drains one record per `sched_switch`, run in
place of the profiler, read 146x.

*Effect on the archives.* None. §V-B's 194-416x for V3 and 1.0x for
v3.2 come from sums over the raw `vmstat` traces of the auxiliary reruns
(D14, `bench/plot/plot-aux-rerun.py`), not from this test. Releases up to
v0.2.5 keep the old test.

*Validation.* On the 2x Xeon Silver 4514Y host (kernel 7.3.8), built
from `main` with this change: v3.3 read 1.0002 (medians of 2,147.5 and
2,148 switches/s) and v3.2 read 1.0005 (2,146 and 2,147); each profiler
switched once per second itself. intp's copy read 1.004 on a quiet host,
1.006 with two ssh logins injected into the profiler's window (the sums
read 1.034), and 1.048 with `SWITCH_FREQ=0` (medians of 145 and 152).
Nothing in the archives is re-measured.

## D31 - The guest llcocc proxy is rebuilt from the archived llcmr in the analysis (2026-12-14)

D29 left the re-analysis of the archived proxy readings pending. This
entry does it in the analysis code. Nothing is re-measured and the
archive is not modified.

*Rule.* A capture whose header names `proxy_from_miss_ratio` as the
`llcocc` backend (status `PROXY` in `parse_backend_status`) gets its
`llcocc` replaced, row by row, by the `llcmr` of the same row clamped to
0 to 99. That is what the fixed proxy returns (D29). Captures with any
other `llcocc` backend are untouched. `INTP_LLCOCC_RAW=1` keeps the
archived readings, as `INTP_MBW_RAW=1` does for C39 and `INTP_ALL_RUNS=1`
for C42.

*Where.* `bench/intp_metrics.py` applies it in `parse_capture`, which
the analyzers share (`analyze-cross-deployment.py`, `analyze-tierb.py`,
`analyze-cadence.py`, `analyze-portable.py`, `analyze-faithfulness.py`,
`analyze-host-agreement.py`). The scripts that read captures on their
own call the same two helpers, `llcocc_is_reconstructed` and
`llcocc_from_llcmr`: `plot/make-aggregate-means.py`,
`plot/plot-p2-15metric.py`, `plot/plot-fig2-3-4-6-8-jsa.py`,
`iada/scripts/campaign-to-trainsets.py` and `convert-profiler-to-meyer.py`.
`ci/tests/test_llcocc_reconstruction.py` runs each reader on a guest
capture of the archive, with and without the variable.

*Affected data.* Of the 3402 captures under `final/`, 372 declare the
proxy, all of v2.1 in the KVM guest: 84 in campaign 01, 156 in 02, 72 in
03, 48 in 04 and 12 in 05. They hold 61 116 samples once the first of
each capture is dropped, as the analysis does. The archived proxy equals
the clamped `llcmr` in 10 272 of them and differs in 50 844, by a median
of 5 points (90th percentile 19, maximum 89). No row has one of the two
metrics without the other, and no `llcmr` exceeds 99. The v3.3 `nets`
proxy, the other `PROXY` status of the archive, is unrelated.

*Effect on the JSA* (the archive analysed with and without
`INTP_LLCOCC_RAW=1`; figure numbers of the revised manuscript):

- Sampling interval (Section 6.4.2, Figure 8): the pooled `llcocc` of
  v2.1 on app05_streaming deviates from its 0.1 s reading by up to 9 %,
  not 10 %, so the range over variants and workloads is 9 to 16 %. In
  the guest alone, app16_cpu_oversub reads -29 % at 5 s instead of
  -31 %. D29 called the -31 % an artifact of the defect. The defect
  accounts for 2 points of it: the rest is the proxy itself, a miss
  ratio, which falls with the interval on that workload (guest `llcmr`
  -29 %) where the occupancy of the host rises.
- Figure S2, v2.1: the KVM guest box of the `llcocc` panel moves from a
  median of 10.4 to 2.2, from above bare metal (6.0) to below it. The
  Kruskal-Wallis statistic of the panel does not change (p = 1.77e-09).
- Colocation (Section 6.3.2): the guest `llcocc` deltas of the five
  victims become their `llcmr` deltas. The guest row of the direction
  summary goes from 4 significant cells, all rising, to 5, with 4
  rising and 1 falling (app13_query_scan, not testable before). The
  "16 of 17" of the text counts host cells and does not change. Figures
  5 and 6 draw the median Cliff's delta over the victims, 1.0 before
  and after, and are pixel-identical.
- `cross-deployment.tsv`: the guest `llcocc` medians of five workloads
  change (app05 86 to 87, app10 10 to 2, app13 0 to 61, app16 25 to 27,
  app17 96 to 98.5), all still significant against bare metal; app10
  changes sign. Three Incus rows change their BH q-value only. No
  figure draws these cells by value: Figure 9 shows their reliability
  level and Figure S4 their availability, both pixel-identical.
- Real applications: the v2.1 guest `llcocc` medians of app18 to app22
  go from 3, 15, 0, 17 and 6 to 1, 15.5, 30, 30 and 9. Figure S3 shows
  v3.3 and does not change; `fig_fingerprint_v21_prefix.pdf`, which is
  not in the revised manuscript, changes in those five cells.
- Unchanged: Figures 1 to 7, 9, S1, S3 and S4 (pixel-identical), and
  the cpu range and `llcmr` rho of Section 6.1.1, which use host
  combinations only.

*Reports.* Regenerated under `docs/reports/`, 11 lines in all:
`p2-cadence-sweep.md` (1), `p2-cadence-sweep-by-env.md` (2),
`w5-victim-delta.md` (1), `p2-tierb-15metric.md` (5) and
`p2-tierc-15metric.md` (2). With `INTP_LLCOCC_RAW=1` the analyzers
reproduce the previous text of all five. `p2-cross-deployment-15metric.md`
and `p2-portable-15metric.md` were banked before C42 and stay as they
are; in the second, the rule changes one cell (the guest median of v2.1
across workloads, 10 to 27). The derived tables archived with the data
(`cross-deployment.tsv`, `w5-victim-delta.tsv` and `cadence-fidelity.tsv`
under `final/`, `derived/p2-realapps-combined/fingerprints.tsv`) keep the
archived readings.

*IADA.* The v2.1 transfer gate of S4
(`bench/iada/DECISIONS-sim-experiments.md`) trains on bare metal and
Docker and tests on the guest, so only its test sets carried the
defective feature. Rebuilt with `INTP_LLCOCC_RAW=1`, the sets reproduce
the banked `s4-transfer-v21.tsv` and `s4-confusion-v21.tsv` byte for
byte: accuracy 0.644, 0.489 and 0.879 for T1, A and B. With the rule the
gate reads 0.619, 0.449 and 0.883. The disk class loses recall in T1
(0.872 to 0.717) and A (0.773 to 0.573), where 221 and 269 more samples
of app13_query_scan are classified as memory; its guest `llcocc` is the
cell that moves most, from 0 to 61. B changes by 45 samples. The three
accuracies stay above those of v3.3 (0.508, 0.426, 0.780). S4 read the
v2.1 gate as carrying "a real, if proxy, `llcocc` signal"; what the
guest carries in that column is `llcmr` a second time. Outputs:
`bench/iada/results/s4-llcocc-rebuilt-20261214/`. The S16 outputs keep
their values as the record of that pass. The revised JSA manuscript does
not report the gate.

*Render.* `bench/render-jsa-paper-figures.sh` regenerates
`cadence-fidelity.tsv` from the sweep instead of reading the archive's
copy, takes `--raw-llcocc` next to `--all-runs`, and checks the rule on
the derived tables: `llcocc` equals `llcmr` in the 84 guest rows of
`aggregate-means.tsv` (in 11 of them with `--raw-llcocc`, where the
regenerated cadence table must equal the archive's). With both flags it
renders the manuscript's figures as they were before C42 and this
entry: against the manuscript's files, with Matplotlib 3.11.1 at 150
dpi, Figures 2, 4 to 9 and S1 to S4 are pixel-identical and Figure 3
differs in one pixel.

The same pass made the script usable away from the testbed, which it was
not: the staging directories move with `JSASTAGE`; a missing reference
tree is reported as skipped (it printed "VALIDATION OK"); `fig_idi_decomp`
reads the tracked `s2-intervals.tsv`; the text checks fall back to
`pdftotext` when `pymupdf` is missing; Figure 1 is drawn with
`--attribution-only` (D22), pixel-identical to the manuscript's at 300
dpi; and the two fingerprint checks look for the labels D22 introduced
(they reported correct figures as missing).

## D32 - make-aggregate-means dropped the guest's netp column (2026-12-14)

Found while checking D31 on the derived tables.

*Defect.* `bench/plot/make-aggregate-means.py` read every capture with
its first field as the index, because host captures carry an unlabelled
timestamp before the 15 metrics. Captures taken inside the guest have no
timestamp, so their first metric, `netp`, went to the index, and
`aggregate-means.tsv` had no `netp` for the KVM guest: 168 rows of
campaign 01, both variants. `intp_metrics.parse_capture`, which the
analyzers use, aligns the fields with the header and was not affected;
`cross-deployment.tsv` has the guest's `netp` rows.

*Fix.* The script compares the width of the first data row with the
header's and takes the first field as the index only when the row has
one field more. On the archive the table changes in those 168 cells and
nowhere else, with pandas 3.0.2, 3.0.5 and 3.1.2.
`ci/tests/test_aggregate_means.py` covers both layouts.

*Effect on the JSA.* `aggregate-means.tsv` feeds Figure S2 only. Its two
`netp` panels gain the KVM guest box, at 0 for app10_search under both
variants. The Kruskal-Wallis test in the title of the v2.1 panel now
runs over six environments instead of five and reads p = 0.437 instead
of 0.429, not significant either way (0.416 instead of 0.406 with every
run). The v3.3 title stays n/a. `plot-fig9-a3-jsa.py` checks the titles
against the new values. The manuscript's text cites none of them. No
option restores the old panels, so with `--all-runs --raw-llcocc` the
render of Figure S2 now differs from the manuscript's earlier file in
its two `netp` panels; the other figures D31 lists stay pixel-identical.

## D33 - v0.2.7: the revised JSA manuscript's code release (2026-12-15)

The revised manuscript, in internal review and not yet submitted, cites
release v0.2.7 for the code (version DOI 10.5281/zenodo.25218281)
instead of v0.2.2 (D23). v0.2.7 renders its figures with the corrections
found after publication that change them: the 15 Incus runs excluded by
C42 and the guest `llcocc` rebuilt from the archived `llcmr` (D31), with
the guest's `netp` in Figure S2 (D32). The data citation stays the
v0.2.1 record, 10.5281/zenodo.23071202.

`CITATION.cff` takes the v0.2.7 DOI as its top-level `doi` and `0.2.7`
as its version, which has followed the cited release since v0.2.2; the v0.2.2 DOI
stays among its identifiers. README.md's "What to cite" and Releases
table and `PAPER-SYNC.md` say the same. v0.2.2 remains the code of the
figures before those corrections, and `render-jsa-paper-figures.sh
--all-runs --raw-llcocc` renders them from v0.2.7 as v0.2.2 did, except
the two `netp` panels of Figure S2. If the internal review leads to
another release before submission, the entry that moves the citation
again supersedes this one.

## D34 - Wrong readings fixed in v2, v2.1, v3, v3.2 and v3.3, ported from intp 0.11.0 (2026-12-23)

A load test of each component and several reviews of intp 0.11.0 found
readings that were wrong without a warning. That code came from the
variants here, which had the same defects. Each fix went to every variant
that it applies to, one commit per fix.

1. **Sockets and last-level caches (all five).** The sockets were counted
   in the first 16 KiB of `/proc/cpuinfo`, about ten CPUs, and the L3 as
   one per socket. A host that numbers the CPUs of one socket first showed
   a single socket: `llcocc` read double, and the `mbw` ceiling of v2 and
   v2.1 could be half. AMD EPYC has several L3 per socket. Both are now
   counted in `/sys/devices/system/cpu`, and `llcocc` is a share of the sum
   of the L3 sizes.
2. **Cache counters of `llcmr` and `membw_est` (all five).** For a target
   made of processes, v2 and v2.1 opened one counter per process, which
   counts its main thread and what that one starts later. They now open one
   per thread. The per-CPU counters are now open on every online CPU, or the
   backend is not used: the cgroup counters of v2.1 and all of v3.x assumed
   the CPUs 0 to n-1 and left out one that failed. Every variant raises its
   soft limit of open files when it needs to. Without counters, v3.x prints
   `llcmr` as `--` and not as 00.
3. **`netp` (v2, v2.1, v3.3).** v2 and v2.1 subtracted the sum over all
   interfaces. When one went away, such as the veth of a container that
   stopped, the subtraction wrapped and `netp` read 99 for one sample. The
   difference is now taken interface by interface, without the limit of 32.
   v2.1 reads every network namespace of the target at each sample; it read
   the one of the first process, and nothing after that process had ended.
   With `--target-vm`, `netp` has no value while the tap cannot be read.
   v2.1 and v3.3 read 0 then and too much in the next sample, and v2.1 read
   the traffic of the host when the tap was missing at the start.
4. **`blk` and `nets` (v2, v2.1).** `diskstats` stopped after 64 lines and
   the fallback of `nets` after 32 interfaces. For a partition in `--disk`,
   `blk` of a cgroup (v2.1) takes the ceiling of its disk; it took 500 MB/s
   for any SATA or SAS disk.
5. **`cpu` (v2, v2.1).** `cpu` read 100 for one sample when the cgroup was
   created again (v2.1), and 0 when one process of a list ended.
6. **Resctrl groups of `mbw` and `llcocc` (all five).** The group now holds
   the threads of the target and no others. It left out the processes after
   the first 4096 of a tree and, in v2.1 and v3.3, the threads after the
   first 8192, and it took in what a member had started and had moved to
   another cgroup. When the kernel refuses a thread, because it is in a
   control group of its own, both metrics are unavailable from resctrl; they
   read 0. A thread that just ended can show as 0 in `cgroup.threads`, and
   writing 0 to `tasks` adds the writer: on kernel 7.3.8, 48 of 57 readings
   of v2.1 had the profiler itself in the group. The list is now read again,
   up to 20 times, until it has no 0. v2 made one group for `mbw` and
   another for `llcocc`, so with both on resctrl `mbw` stood still; they now
   share one. Without resctrl, v3 and v3.2 print `--` and not 00.
7. **Targets (all five).** A target that does not exist or that `/proc`
   hides is refused with exit status 1. The whole host was measured instead,
   and v2, v3 and v3.2 also did that for a cgroup whose processes are all in
   the cgroups below it, as in an LXC container. A process counts once,
   however it is named. Up to 4096 are taken and more are refused; v2 and
   v2.1 stopped at 256 and v3 and v3.2 at 64, without a message. v2 and
   v2.1 also refuse a network interface or a disk that does not exist. v3.3
   measures by cgroup only, and now says that `--pids` has no effect.
8. **First interval (all five).** It starts when every counter is open. In
   v2 and v2.1 the first sample read up to 6 % high for a process with many
   threads (measured in intp), in v3 it held every event since the programs
   were attached, and in v3.x its `mbw` was always 0.

*Not applicable.* v3, v3.2 and v3.3 count `netp`, `nets`, `blk` and `cpu`
in the kernel, so items 3 to 5 reach them only in the tap of v3.3. v2, v3
and v3.2 still take the processes of the target at the start, with what
those start later (D27, item 9). Not ported: the options that intp 0.11.0
now refuses (a value that is not a number, a stray argument, `--tap-iface`
without `--target-vm`) and the changes to its library, output formats and
packages. v0 to v1.1 and v3.1 do not share this code and were not audited
for these defects (v3.1 was, later: D45).

*Effect on the archives.* Derived from the archived data. Nothing is
re-measured, and releases and DOIs stay as they are.

- **JSA `llcmr`: none.** v2.1 (`llcmr=cgroup` in every capture) and v3.3
  read the events of the cgroup as root, which count every thread.
- **SBAC-PAD `llcmr` of v2: 0 for iperf3.** v2 has no cgroup events: it
  takes the processes that the cgroup lists and counted their main threads.
  The stress-ng loads run one process per worker. iperf3 3.16, the version
  of Ubuntu 24.04, runs one thread per stream: v2 reads 0 in the 24 runs of
  `app11b_tcp_veth` and of the pair `tcp_v_tcp_veth`, where v3.2 reads 36
  and 40. Over the 17 applications, the r of `llcmr` between v2 and v3.2 is
  0.96 as published and 0.995 without `app11b_tcp_veth`. The r of their
  whole fingerprints is 0.910 as published and 0.915 with v3.2's value in
  that cell.
- **HiBench `llcmr` of v2: CPU 0 alone (corrects D27, item 1).** That item
  says that every published metric row had a cgroup or PID target.
  `run-hibench-subset.sh` passes none, so the 504 HiBench captures of v2
  are system-wide (`cpu=procfs_system`), and v2 counted the cache events of
  CPU 0 only until v0.2.3. Its `llcmr` is 14.1 on average over the 42
  cells, where v0.2 and v3.2 both read 24.6. The r between v2 and v3.2 is
  0.43, as published; between v0.2 and v3.2 it is 0.87.
- **JSA `netp` of v2.1: 99 in one cell.** `app21_cs_imanalytics` in the KVM
  guest reads 99 in 96 of 1,428 samples, eight in each of its 12 runs, and
  0 in all the others; v3.3 reads 0 throughout. The container of that batch
  job restarts about every 15 s (`restart: always`), and its veth goes with
  it. The analysis takes the median of a run, which is 0, so no class count
  and no figure changes. The mean of a run is 6.7 instead of 0.
- **First sample of `mbw` in v3.2 and v3.3: 0.** The JSA analysis drops the
  first sample of a run. The SBAC-PAD means include it: `mbw` of v3.2 is low
  by 1.1 % of its value in the solo runs and by 2.4 % in HiBench (medians of
  the runs that read 5 or more).
- **Profiler in its own group: not known.** In KVM guests, on a cgroup
  whose threads kept ending, 1 of 13,492 readings of `cgroup.threads` had a
  0 on kernel 6.8, the one of the SBAC-PAD campaign, and 772 of 12,771 on
  kernel 7.0. Kernel 6.17, of the JSA campaigns, was not tried.
- **Not reached.** The testbed of both articles has one socket, one L3 and
  48 online CPUs. Every capture of v2 and v3.2 with a cgroup had processes
  to follow. No archived run used `--target-vm`.

*`llcocc` of app10 is a lower bound.* This is how the hardware counts and
not a defect of the code. The L3 charges a line to the group that brought
it in. The harness starts the load, waits `WARMUP` (15 s) and then starts
the profiler, so what the load had in the L3 by then is not counted. Seven
campaign loads were run in both orders on a 2x Xeon Silver 4514Y host. Only
app10, which does nothing but compute, changed much: 1.5 % with the load
first and 8.1 % with the profiler first. Its published value is a lower
bound: 5 to 6 % on the host in the JSA and 2 % in the SBAC-PAD campaign.
(v2.1 in Incus reads 0 there for every load, for another reason: its group
stayed empty, the defect F2 of C38, fixed in v0.2.1.)

*Validation.* The five variants build with gcc 13.3 and clang 18.1 without
new warnings and pass their tests. Each fix has a test that fails on the
old code. Those tests need neither root nor RDT: they run in user, mount
and network namespaces on simulated `/proc`, `/sys` and interfaces
(`make run-tests` in v2 and v2.1, `make test-unit` in v3.x). For v3.x,
`make test` now also runs the program as root on a simulated resctrl tree
(`tests/integration/test-simulated.sh`); it passed in KVM guests with
kernels 6.8 and 7.0.

*On hardware (2026-12-23).* The five variants ran on a 2x Xeon Silver 4514Y
host (kernel 7.3.8, two L3 of 30 MiB) next to those of v0.2.7:

| Check | Reference | v0.2.7 | Now |
| --- | --- | --- | --- |
| sockets and L3 that the program finds | 2 and 60 MiB | 2 and 30 MiB in all five | 2 and 60 MiB in all five |
| `llcmr`, 8 threads that already ran, `--pids` | `perf stat -p`: 20.2 | v2, v2.1: 0 | v2, v2.1: 20.2 |
| profiler in the group of a cgroup whose threads come and go | never | v2.1: 129 of 129 looks, v3.3: 122 | none of 129, both |
| threads of that cgroup outside the group | none | up to 6, for 0.25 s at most | the same |
| a thread of the target in a control group | warning, no value | value, no warning, all five | warning, no value, all five |
| `llcocc` of a load on socket 1 | files of the group: 19 to 33 | within 1.3 points | within 1.0 point, all five |
| `mbw` of the same | group and controllers: 44 to 45 | the same | the same |
| `mbw` of v2 with `llcocc` from resctrl as well | 44.2 | 0 | 44.3 |
| first sample of `mbw`, v3.x | the samples after it: 44.3 to 44.7 | 0 | 44.2 to 44.4 |
| `netp` of a VM whose tap goes away for 3 s and returns | 8.3, none while away | v2.1: 99, then 0; v3.3: 0 while away | none while away, then 8.3 |
| the same with no tap at the start | none, then 8.3 | v2.1: all traffic of the host; v3.3: 0 to the end | v2.1 refuses it; v3.3: none, then 8.3 |

`make test` of v3, v3.2 and v3.3 passes there as root. So does
`tests/run-c38-all.sh` of v2.1 (T1, T2 and, for the first time, T3),
once v3.3 detects the right ceiling (D35, item 5). The host switches
context 0.996 times as often with v3.2 running as without it, and 1.000
times with v3.3. The eBPF cache counters read `llcmr` too high at high
rates, before and after the port (D35). A CPU with several L3 per socket
(EPYC) was only simulated.

## D35 - Five more wrong readings, found while D34 was ported and validated (2026-12-23)

Items 1 to 3 are also in intp and are fixed there in a change of its own.

1. **The time that a value covers (v2, v2.1).** After a failed reading a
   metric kept its old counter, but the next value was divided by one
   interval and not by the two that it covered. A kernel that answers
   `Unavailable` once for `mbm_total_bytes` made `mbw` read 60 in the next
   sample of a group that used 30 %. `cpu` lost the CPU time of a sample
   when `/proc/stat` could not be read. Each metric now keeps the time of
   its last good reading and divides by the time since then. When the
   profiler itself was held up, it took the samples that it had missed one
   right after the other, each over some microseconds. It now leaves them
   out.
2. **`blk` from sysfs (v2, v2.1).** In `/sys/class/block/<disk>/stat` the
   time with I/O is the tenth field. The code took the ninth, the requests
   in flight, so a disk that `diskstats` showed 37 % busy read 0. This
   backend serves only when `/proc/diskstats` cannot be read, or by
   `--force-backend blk:sysfs`.
3. **`blk` while the disk cannot be read (v2, v2.1).** `diskstats` took a
   file that it could not read for a busy time of 0. That sample read 0 and
   the next one 99, for the time since the boot. Neither backend gives a
   value now, and one that cannot be read at the start is not used.
4. **The processes of the target (v3, v3.2).** The kernel programs look a
   process up in a map of 8192 entries. The one that runs at each fork also
   added the ID of every new thread, and only IDs of first threads were
   taken out. A load that keeps starting threads filled the map, in 3 s in
   a KVM guest with 17 threads alive at most, and the processes that it
   started after that did not count. The entry of a process was also taken
   out too early, when its first thread ended. The process then stopped
   counting if other threads went on or if one of them had called `exec()`,
   and the CPU time since the last tick was lost, which is most of what a
   short process has. The map now holds processes only, until the kernel
   frees them. When more than 8192 are alive, the program says so once.

   Share of the CPU time in `cpu.stat` that v3 / v3.2 counted, in a KVM
   guest with kernel 7.0:

   | Target | Before | Now |
   | --- | ---: | ---: |
   | one process that computes | 99 / 100 % | 99 / 100 % |
   | the same, after 62,000 threads have come and gone | 34 / 35 % | 100 / 97 % |
   | a process whose first thread ended before the one that computes | 0 / 0 % | 99 / 100 % |
   | a process in which another thread called `exec()` | 0 / 0 % | 100 / 100 % |
   | processes of 0.3 ms, one after another | 23 / 24 % | 99 / 100 % |
   | processes of 2 ms, one after another | 76 / 77 % | 100 / 100 % |

5. **The `mbw` ceiling that v3, v3.2 and v3.3 detect.** They took every
   DIMM slot that `dmidecode` lists as a memory channel, and left the
   product in MB/s where the rest of the code expects bytes/s. On the
   2x Xeon Silver 4514Y host the ceiling was 1.4 MB/s and not 140.8 GB/s,
   so without `--mem-bw-max-bps` any traffic reads 100 in v3 and thousands
   of percent in v3.2 and v3.3. They now detect it as v2 and v2.1 do (D26)
   and `--list-capabilities` shows how.

*Not applicable.* v3.3 filters by cgroup ID and has no such map. The `mbw`
of v3.x has no value for the sample after a failed reading either, so
nothing is doubled there. v0 to v1.1 and v3.1 were not audited (v3.1 was, later:
D45).

*Effect on the archives: no published value changes.*

- **Item 1.** In the 1,620 captures of v2.1 (JSA) and the 817 of v2
  (SBAC-PAD), no metric lacks a value in the middle of a run, except
  `schedlat` and `psp` of `app21_cs_imanalytics` in the KVM guest: 28
  samples have none. The value after it is 0, but for three of `psp` (1 to
  3 per second), and the median of each of those runs is 0. No sample came
  late in the captures that record the time; those of the KVM guest do not.
- **Item 2.** No capture used `blk=sysfs`.
- **Item 3.** A reading that failed would show as a 0 followed by 99. No
  capture of v2 has that. In v2.1, five captures of app13 in the KVM guest
  do, but its disk goes from 0 to 99 and back all the time.
- **Item 4.** v3.2 had a target in the stress-ng and iperf3 runs of the
  SBAC-PAD campaign, not in HiBench (D34). Those loads start their threads
  and processes at the beginning, before the profiler: in KVM guests, with
  smaller sizes, no stress-ng load started another one later, except app07,
  whose workers come back when the OOM killer took them. For the 15
  stress-ng loads, the `cpu` of v3.2 is within 2 points of the CPU time
  that stress-ng itself reports, apart from app06 and app10 (D27, item 5).
- **Item 5.** The harness has passed the ceiling to v3 and v3.2 since
  2026-05-17, and to v3.3 from the start. The auxiliary reruns of v3 and
  v3.2 of 2026-05-24 (`extra/` in v0.1.0: the idle host and the overhead
  references, 42 captures) were made without it, and their `mbw` is not
  a measurement: 100 in 1,817 of the 1,890 samples of v3, up to 14,574
  on the idle host in v3.2. No published figure, table or text uses it.
  The other 73 samples of v3 are multiples of 16, one step of the byte
  counter (45,056 bytes) over 281,600 bytes/s.
  `docs/V3-OVERHEAD-FINDINGS.md` put such values down to memory channels
  that read zero; corrected there.

*Known, not fixed: the eBPF cache counters sample.* In v3, v3.2 and v3.3,
`llcmr` and `membw_est` come from one interrupt per 1,000 events. Once an
event has used its share of `kernel.perf_event_max_sample_rate`, the kernel
stops it until the next timer tick. The kernel also lowers that limit by
itself: 20,000 on the 2x Xeon Silver 4514Y host, where the default is
100,000. References reach it before misses do, so `llcmr` reads too high:

| Load, 8 threads | `perf stat` | v2.1 | v3, v3.2, v3.3 |
| --- | ---: | ---: | ---: |
| 88 M references/s per thread | 22.1 | 22.1 | 91 to 93 |
| bursts of 20,000 reads, 2 to 40 ms apart | 24 to 26 | 24 | 29 to 50 |
| one read at a time, 15 M references/s per thread | 20.0 | 20.0 | 20.3 to 21.1 |
| one read at a time, 9 M references/s per thread | 83.1 | 83.1 | 82.3 to 83.3 |

It is older than the port: `main` reads the same. The JSA campaign has it in
two loads of v3.3 on the host. The loss is smallest in the environments
measured first (bare metal, Docker) and largest in the one measured last
(k3s), as if the limit fell during the campaign:

| JSA, single runs, v3.3 against v2.1 | bare metal | Docker | Podman | Incus | k3s |
| --- | ---: | ---: | ---: | ---: | ---: |
| app17, highest rate of a sample, M misses/s | 367 / 650 | 294 / 650 | 183 / 649 | 189 / 652 | 116 / 654 |
| app17, misses that v3.3 did not count | 41 % | 45 % | 60 % | 64 % | 68 % |
| app17, median `membw_est`, MB/s | 1158 / 1281 | 1236 / 1240 | 1044 / 1403 | 997 / 1328 | 911 / 1386 |
| app11, references, M/s | 363 / 428 | 355 / 413 | 323 / 420 | 293 / 447 | 207 / 413 |
| app11, median `llcmr` | 18 / 15 | 21 / 11 | 22 / 11 | 8 / 5 | 10.5 / 5 |

Next to app05 (bare metal), app11 reads `llcmr` 54 against 39. In the first
three environments most of its difference has another cause: the programs
that v3.3 runs for each packet add cache misses of their own to the cgroup.
*Corrected by D40:* the load itself has more misses under v3.3 than under
v2.1, and these programs do not cause it. The other loads, the KVM guest
(one interrupt per 100,000 events) and the real applications agree.
*Corrected by D38:* app13 loses part of its events too, on the host. No
conclusion of the article changes: with the
values of v2.1 for these two loads, the rank correlation over the 70 host
cells goes from 0.85 to 0.86 for `llcmr` and from 0.81 to 0.82 for
`membw_est`. On the 2x Xeon Silver 4514Y host, app11 with the command of the
campaign reads 12.4 in v2.1; with v3.3 running, `perf stat` counts 19.9 and
v3.3 itself reads 30.7.

v2 and v2.1 count every event. v3.3 could do the same, since it opens its
events for the cgroup; v3 and v3.2 would have to read the counters at each
switch of task.

*D27, item 5 corrected.* It took app13 to app15 for DuckDB and their low
`cpu` in v3.2 (1.5, 1.6 and 2.2, against 3.4, 4.0 and 3.1 in v2) for lost
threads. The logs show `--hdd` and `--iomix` of stress-ng, which reports
1.5, 1.6 and 2.6 % for the runs of v3.2 and 3.4, 3.9 and 2.9 % for those of
v2: the loads themselves used less CPU time in the runs of v3.2. The load
that lost threads is `app12b_udp_veth`.

*Validation.* Each fix has a test that fails on the old code. Those of v2
and v2.1 run without root (`make run-tests`). The one of v3 and v3.2 runs
as root (`tests/integration/test-process-tree.sh`, in `make test`): in KVM
guests with kernels 6.8 and 7.0 the old programs fail each of its cases and
the new ones pass.

On the 2x Xeon Silver 4514Y host (kernel 7.3.8), before (D34) and after:

| Check | Reference | Before | Now |
| --- | --- | --- | --- |
| `blk` from sysfs (v2, v2.1), a real disk | `/proc/diskstats`: 6 | 0 | 5.5 to 6.1 |
| `mbw` of a steady load, v2 and v2.1 stopped for 3 s | 45 | 99, 0, 0 and 21 | 45, the lost samples left out |
| `cpu` of the same, v2.1 | 12.5 | 44, 0, 0 and 6 | 12.5 |
| ceiling that v3, v3.2 and v3.3 detect | 4 channels x 4400 MT/s: 140.8 GB/s | 1.4 MB/s | 140.8 GB/s |

All tests of the five variants pass there as root with gcc 15.2, and
those of v3, v3.2 and v3.3 also with clang 21.1. v2 and v2.1 do not
compile with clang on that host, and neither do those of v0.2.7: the C
library of Ubuntu 26.04 makes `strchr()` a generic macro, which
`-std=c99 -Wpedantic -Werror` refuses. With that warning off they
compile and pass. The load test of v3 now counts its own programs only
and gives the kernel time to free them, as those of v3.2 and v3.3 do
(D12).

## D36 - A network load under both variants, and the scripts behind the article's comparisons (2026-12-23)

The overhead set of the JSA campaign has a CPU, a streaming and a disk load,
but none that uses the network. The revised manuscript states this limit and
what the campaign shows of such a load. This entry holds the evidence. No
profiler code changes.

**In the campaign.** `bench/analyze-variant-pairs.py` compares the operations
per second that stress-ng reports for one load under v2.1 and under v3.3. Only
the logs of bare metal have them. Ratio of v3.3 to v2.1, medians of 12 runs:

| Load | reported set | the same, with the v2.1 runs of the same day | set of 2026-06-08 |
| --- | ---: | ---: | ---: |
| app11, network (32 processes) | 0.859 | 0.870 | 1.006 |
| app13, disk | 0.854 | 0.982 | 1.000 |
| app01, app05, app10, app16, app17 | 0.991 to 1.053 | 0.987 to 1.009 | 0.990 to 1.002 |

The reported set has v2.1 runs of 12 June and v3.3 runs of 10 June. With the
v2.1 runs of 10 June (`superseded/p2-15metric-xdeploy-1of3-prerun-banked`) the
difference of app13 goes away, and that of app11 stays. In the set of 8 June
(`superseded/p2-15metric-xdeploy`) app11 had 32 CPUs, one for each process, and
not 16. Next to app05 it completes 8 % fewer operations under v3.3. The
campaign has no run of app11 without a profiler, so it cannot say which of the
two variants changes the load.

**On a second host** (2x Xeon Silver 4514Y, kernel 7.3.8), app11 with the
command of the campaign, 8 runs of 5 s per case in rotating order. Operations
per second:

| app11 | no profiler | v2.1 | v2.1, the seven original metrics | the same without `llcmr` | v3.3 |
| --- | ---: | ---: | ---: | ---: | ---: |
| on 16 CPUs, median | 14,892 | 15,854 | 15,765 | 15,145 | 14,771 |
| range | 14,614 to 14,963 | 15,404 to 15,980 | 15,426 to 16,282 | 14,735 to 15,470 | 14,508 to 15,296 |
| against no profiler | | +6.5 % | +5.9 % | +1.7 % | -0.8 % |
| on 32 CPUs, median | 17,441 | 19,252 | | | 17,257 |
| range | 17,300 to 19,557 | 18,729 to 19,967 | | | 16,577 to 18,385 |
| against no profiler | | +10.4 % | | | -1.1 % |

v3.3 leaves the throughput as it is, to about 1 %, and v2.1 raises it. On 16
CPUs, each run with v2.1 is above every run without a profiler. Without
`llcmr`, the only one of the seven metrics that opens hardware counters for the
cgroup, most of the gain goes away. Why these counters speed the load up was
not looked into. On this host, the difference between the variants is therefore
not a cost of v3.3, and in the campaign it may not be one either. The throughput
of a network load should be compared only between runs under the same profiler.

*Repeated on 2026-12-24, with D40.* The runs above have 5 s each, from the
start of the load, and no reference `perf stat`. With the warm-up of the
campaign, the result on 16 CPUs holds: v2.1 raises the operations by 6 % (5 to
7), and v3.3 lowers them by 2 % (1 to 3). Next to the reference, as in the
campaign, v2.1 raises them by 9 % (8 to 11), and v3.3 changes them by 1 % (0 to
2). The 10 % on 32 CPUs do not hold: v2.1 raises the operations by 2 % (-2 to
+7), and by 6 % (3 to 8) next to the reference, and v3.3 lowers them by 5 % (4
to 5) and by 3 % (0 to 5). There, the load has almost no cache misses: 0.9
million per second, against 313 million on 16 CPUs.

The kernel counts the run time of the eBPF programs: with app11 on 16 CPUs,
those of v3.3 take 0.54 of a CPU together (3.4 % of the 16), and the two that
see each packet of the cgroup 0.11. All sets of the campaign, the overhead set
included, ran a v3.3 built from 607e868, which also asked for a wake-up at every
cache sample (D11). That changes nothing here: 15,759 operations per second
against 15,794 without it (medians of 5 runs).

**The conference releases.** `bench/analyze-conference-agreement.py` recomputes
the correlations of the SBAC-PAD paper from `aggregate-means.tsv` of v0.1.0,
with the readings that each defect reaches corrected or left out: `mbw` (D25,
D26), `blk` of the disk loads (D25, item 4), `llcmr` of v2 where it counted one
thread or one CPU (D34, item 2; D27, item 1) and `cpu` of v3.2 in app06, app10
and app12b (D27, item 5). Pearson's r:

| Corrected or left out | v2 and v3.2 | the same, each metric standardized | SystemTap with modern | all four | v2 and v3.2, HiBench |
| --- | ---: | ---: | ---: | ---: | ---: |
| nothing, as published | 0.909 | 0.815 | 0.714 | 0.775 | 0.976 |
| `mbw`, `blk` | 0.934 | 0.884 | 0.711 | 0.774 | 0.974 |
| `mbw`, `blk`, `llcmr` | 0.940 | 0.890 | 0.716 | 0.779 | 0.985 |
| `mbw`, `blk`, `llcmr`, `cpu` | 0.946 | 0.906 | 0.716 | 0.780 | 0.985 |

The agreement between v2 and v3.2 that the paper reports holds, and rises.
Taken alone, `llcmr` goes from 0.960 to 0.995 and `cpu` from 0.903 to 0.997.

**The `cpu` defect on the second host.** D27 shows it on other loads. With 24
workers of `stress-ng --cpu`, the load of app10, `cpu.stat` gives 37.5 % of the
CPUs. The v3.2 of v0.2.3 reads 32.2, 26.6 and 20.3 in three runs, and that of
this release 37.5 in each. For one process with eight threads (12.5 %), they
read 0 and 12.5.

## D37 - v0.2.8: the revised JSA manuscript's code release (2026-12-23)

Supersedes D33. The internal review of the revised manuscript led to one more
release before submission: it now cites v0.2.8 for the code (version DOI
10.5281/zenodo.25579627) instead of v0.2.7. The data citation stays the v0.2.1
record, 10.5281/zenodo.23071202.

v0.2.8 renders Figures 9, S2 and S4 without the `mbw` and `llcocc` of v2.1 in
Incus, which the campaign did not measure (C38), and has the scripts behind
the comparisons of the variants and of the conference releases (D36). The
other figures are pixel-identical to those of v0.2.7.

`CITATION.cff` takes the v0.2.8 DOI as its top-level `doi` and `0.2.8` as its
version, as D33 did for v0.2.7, whose DOI stays among its identifiers.
README.md and `PAPER-SYNC.md` say the same.

## D38 - Wrong readings of v0.2.8 that intp 0.12.0 corrects (2026-12-23)

*Since then:* all of them are fixed: item 20 by D42, which has two more such
readings, and the others by D39 and D45. D45 also has the defects of v3.1. The
text below is about v0.2.8.

The review of intp 0.12.0 found more values that are wrong without a warning.
The variants have them too. D39 fixes items 11 and 12, and 9 and 10 for the
`mbw` of the memory controllers. This entry says which variant reads what, so
that a user of v0.2.8 can tell when a value is not a measurement. Each item
was checked in the code of v0.2.8, and the first table has those that were
also provoked on a host. v0 to v1.1 were not looked at, and v3.1 only for D45.

*The target*

1. **A cgroup that is created again (v2.1, v3.3).** Both look the cgroup up
   once, at the start. When a service restarts, it gets a new cgroup with
   the same path. From then on v3.3 reads 0 for all that its kernel
   programs count, and v2.1 for `llcmr` and `membw_est`.
2. **No target (v3.3).** Without `--cgroup`, v3.3 takes `netp`, `nets`,
   `blk`, `llcmr` and `cpu` from the counters of a target that does not
   exist, so they are 0 on a busy host. Its other metrics are those of the
   host. v3 and v3.2 read all of them from the host. This item is not in
   the list of intp: it showed up in the checks below.
3. **The place of the target in the hierarchy (v3.3).** The kernel programs
   look for the target at the depth that its path has below
   `/sys/fs/cgroup`, down to 16 levels. In a cgroup namespace, and in the
   hybrid hierarchy of systemd, the depth is another one and they read 0.
4. **cgroup v1 (v2.1).** `cpu` of a v1 directory counts only the processes
   that were in it at the start.
5. **Long paths (v2, v2.1).** When the path of a file of the target passes
   299 characters, `psi_mem` and `psi_io` are those of the whole host.

*CPU time*

6. **KVM guests (v2, v2.1).** The kernel has the time of a guest in `user`
   and once more in `guest`, and the code adds up both. On a host with
   guests, `cpu` of the whole host reads up to twice its value, and what is
   divided by the total reads low: `nets`, `steal` and the `cpu` of a
   process. The harness adds up both in the `cpu_stat.tsv` of the overhead
   runs, but not in `groundtruth.tsv`.
7. **CPUs that go off line or come back (all five).** The number of CPUs is
   the one of the start. `cpu` of v2.1 and v3.x, `schedlat` and the `nets`
   of v2 and v2.1 are computed with it.
8. **`--cpu-norm cgroup` (v2.1, v3.3).** The CPUs that the target may use
   are looked for in its own cgroup. When only a cgroup above it has the
   limit in `cpuset`, every CPU of the host counts.

*Hardware counters*

9. **Counters that another program uses too (v2, v2.1).** When the events
   of all programs do not fit in the counters of a CPU, the kernel counts
   them in turns and tells each program for how long. The code does not
   use that time, so `membw_est` reads low. v3, v3.2 and v3.3 lose samples
   in the same way. *Fixed for `mbw` by D39.*
10. **The time between two readings (v2, v2.1).** The counters behind
    `membw_est` and `mbw` are read one after the other, but one time is
    taken for all of them. It matters with samples of some milliseconds.
    *Fixed for `mbw` by D39.*
11. **A memory controller that cannot be opened (v2, v2.1).** `mbw` leaves
    it out and reads low. *Fixed by D39.*
12. **AMD and ARM (v2, v2.1).** By reading only, since no such host was
    available: `mbw` counts one memory channel of each AMD socket, and on
    ARM an event that does not exist. The raw codes of `llcmr` for AMD
    belong to another unit; they serve only when the kernel has no
    last-level cache event. *Fixed by D39.*
13. **A CPU that was off line, or a suspend (all five).** The counters are
    opened once. That CPU, or every CPU after a suspend, no longer counts.

*Network and disk*

14. **Another network namespace (v2, v2.1, and v3.3 with `--target-vm`).**
    The interfaces are read in `/sys/class/net`, which belongs to the
    namespace that mounted `/sys`. A profiler started with `nsenter -n`
    reads those of the old one.
15. **Disks that come and go (v2, v2.1).** `blk` of the whole host compares
    the sum over all disks with the sum before. For one sample, a disk that
    goes away hides the others, and one that comes brings its whole past. A
    disk that the kernel does not count (`queue/iostats`) reads 0.
16. **Volumes and loop devices (v2.1 and v3.x).** What a cgroup writes to
    LVM, LUKS, md or a loop device is in `io.stat` once for each device on
    its way to the disk, and v2.1 adds up all of them. The kernel programs
    of v3, v3.2 and v3.3 count the requests of loop devices and of
    multipath next to those of the disks below.

*resctrl*

17. **Control groups (all five).** For the whole host, `mbw` and `llcocc`
    from resctrl are those of the default control group, and what runs in
    another one is left out. A target in another one has no value, with a
    warning (D34).
18. **Two profilers at once (all five).** A thread is in one monitoring
    group at a time. The second profiler takes the threads of the first or
    loses them to it, and the one without them reads 0. All the instances
    of v3.3 share one group, which the first to end removes; so do those of
    v3 and of v3.2. This is why D26 asks for one profiler at a time.
19. **Samples in which the group changed (v2.1, v3.3).** `mbw` and `llcocc`
    are those of the monitoring group also when a thread of the target was
    out of it for part of the sample.

*Threads*

20. **Threads that join the target (v2.1).** `schedlat` and `psp` add all
    that a thread did since it started, and not since it came. So does the
    `schedlat` of v2 and v2.1 after a thread could not be read once.

Two smaller ones, both in v2 and v2.1: the hardware counters ask for root
where `CAP_PERFMON` would do, so the value is missing and not wrong; and
`nets` from packet counts, which serves only when `/proc/softirqs` cannot
be read, has the defect of item 15.

*Measured.* On the 2x Xeon Silver 4514Y host (kernel 7.3.8), v0.2.8 next to
a build of intp 0.12.0 made before its release. The number of the item is
in parentheses. The last column covers both engines of intp, except for
`blk` on volumes: there it has the one that measures as the variant does.

| Check | Reference | v2.1 | v3.3 | intp 0.12.0 |
| --- | --- | ---: | ---: | ---: |
| `cpu` after the cgroup is created again (1) | `cpu.stat`: 12.5 | 12 to 13 | 0 | 12.5 |
| `llcmr` of the same (1) | 98 before | 0 | 0 | 97 to 98 |
| `cpu` without a target (2) | `/proc/stat`: 7.5 | 7 to 8 | 0 | 7 to 8 |
| `blk` without a target (2) | disk busy 83 % of the time | 75 to 91 | 0 | 75 to 100 |
| `psi_mem` of a target that sleeps, long path (5) | 0 | 8 to 22 | 0 | 0 |
| `cpu` of the host, eight KVM guests with one busy CPU each (6) | `/proc/stat`: 12.6 | 22 | 0 (item 2) | 12.5 to 12.7 |
| `--cpu-norm cgroup`, 4 busy threads, limit of 8 CPUs above (8) | 50 | 6 | 6 | 50 |
| `membw_est`, MB/s, next to a program that counts eleven events (9) | 8,700 without it | 3,500 to 3,700 | 4,900 | 8,600 to 8,700 |
| `blk`, file on a loop device, 93 MB/s of 1,000 (16) | 9 | 17 to 21 | | 8 to 10 |
| `blk`, file on a RAID 1, 93 MB/s to each half (16) | 19 | 42 to 52 | | 17 to 21 |
| the same, service time of the requests (16) | | | 4 to 5 | 2 to 3 |
| `mbw` of the host, load in a control group (17) | files of that group: 60 | 61 | 0 | 60 to 61 |
| `psp` when a thread joins that had switched 2,529 times (20) | 1 to 2 | 2,524 | 2 | 0 to 2 |
| `schedlat` of the same, after 7 s of waiting (20) | 0 | 11 | 0 | 0 |

With two v2.1 on one load (18), the second one reads 0 for `mbw` and
`llcocc`. With two v3.3 on two loads, the first one has no value from the
moment that the second one ends.

*With the loads of the campaign.* Seven loads of the JSA campaign ran on the
same host in a cgroup with 16 CPUs of one socket, the memory of that socket
and files on one ext4 disk, without RAID or volumes, as on the testbed.
v2.1, v3.3 and the two engines of intp took turns, one at a time, three
times each. For app05, app10, app11, app13 and app16, `mbw`, `llcocc` and
`cpu` of v0.2.8 are within 2 points of those of intp 0.12.0 (medians). `blk`
of app13 is 30 in v2.1 and in the stable engine, and 100 in v3.3 and in the
eBPF engine. app01 and app17 change over time, so their runs cannot be
compared one by one.

*D35 corrected: app13 loses cache events too.* D35 says that only app11 and
app17 lose part of them in v3.3. Here `perf stat` counted the same two
events of the same cgroup while the profiler ran. Share that v3.3 counted,
over two runs of each load (six of app13 alone), with the kernel's limit at
20,000 samples per second:

| Load | references | misses | `llcmr` of v3.3 | `llcmr` of `perf stat` |
| --- | ---: | ---: | ---: | ---: |
| app05 | 100 to 101 % | 100 to 101 % | 97 | 97 |
| app11 | 58 to 59 % | 93 to 94 % | 40 to 41 | 25 to 26 |
| app13 | 42 to 52 % | 32 to 38 % | 57 to 63 | 78 to 83 |
| app13 next to app05 | 79 to 86 % | 74 to 83 % | 71 to 74 | 74 to 79 |
| app17, run at 1 GB/s | 100 % | 100 % | 94 | 94 |
| app17, run at 4 to 16 GB/s | 57 % | 57 % | 100 | 99 |

The limit explains the loss of app13. It has few events on average, but
they come in bursts: a CPU reaches 100 M per second for some milliseconds,
and the limit lets 20 M pass, at 1,000 events per sample. Applied to the
counts of each CPU in steps of 5 ms, it leaves 32 to 34 % of the misses and
44 % of the references. app05 slows the bursts down to 38 M per second at
most, so less is lost.

The eBPF engine of intp 0.12.0 counts instead of sampling and had 98 to
102 % of both events in app05, app11 and app13. In app17, which changes
within a second, its two runs had 98 and 120 % (`perf stat` itself was
counted 79 % of the time there).

In the campaign, v3.3 reads `membw_est` of app13 lower than v2.1 in four of
the five host deployments: 55 against 94 MB/s on bare metal, 48 against 52
in Docker, 64 against 97 in Podman and 66 against 85 in Incus. In k3s it is
64 against 59. Its `llcmr` is 12 or 13 against 14 to 17. The load has a part
in it: on bare metal the host counted 19 % fewer misses too in the runs of
v3.3. Relative to the misses of the host, the mean `membw_est` of v3.3 is 17
to 24 % lower than that of v2.1 in the four, and equal in k3s. The same
comparison over all loads, deployments and stages of the archive shows no
fourth load.

Next to app05 both variants read the same for app13: 82.5 and 81.5 MB/s on
bare metal, and 74.5 in Docker. So its change under colocation reads too
high in v3.3, and on bare metal it has the opposite sign: from 94 to 82.5
in v2.1 (Cliff's delta of -0.97) and from 55 to 81.5 in v3.3 (1.00).
`docs/reports/w5-victim-delta.md` has both.

No conclusion of the article changes. With the values of v2.1 for the three
loads, the rank correlations of D35 are 0.86 and 0.82, as with two. The text
does not use that change of app13, and with the values of v2.1 the two
figures of the colocation effects have the same pixels, since they show the
median over the five victims. The real applications app19 to app21 agree
within 9 %.

*Effect on the archives: no published value changes* for items 1 to 20.

- **Target (1 to 5).** In the JSA archive every capture has a cgroup as its
  target. The harness makes one for each run, the slices of the real
  applications included, and does not create it again while the profiler
  runs. The only runs whose `cpu` goes to 0 and stays there are the 15 of
  Incus that C42 leaves out. The longest path has 170 characters.
- **CPU time (6 to 8).** v2.1 took `cpu` from the cgroup in every run and
  `--cpu-norm` was not used. The harness starts a VM only for the runs of
  that deployment, in which the profiler is inside it, and takes no CPU off
  line.
- **Hardware counters (9 to 13).** The harness ran `perf stat` next to the
  profiler. In every line of its 3,240 files (2,232 different runs) there is
  a count, and the kernel had counted the event 100 % of the time. On the
  second host these four events leave `membw_est` of v2.1 and v3.3 as it is
  without them. When nine more are open, the four are counted only 52 to
  67 % of the time, so the archive would show such a case.
- **Network and disk (14 to 16).** The profiler ran in the namespace of the
  host or of the guest. The work files were on ext4 on an NVMe disk, without
  RAID or volumes, and `blk` of app13 in Incus (80 in v2.1) is close to that
  of bare metal (76.5).
- **resctrl and threads (17 to 20).** The harness makes a control group only
  for the SystemTap variants and puts nothing in it. It ran one profiler at
  a time: the times of the 2,340 different runs of the archive, overhead
  runs included, do not overlap. A load is in its cgroup at least 10 s
  before the profiler starts, and the threads that it starts later begin
  there.
- **SBAC-PAD.** All runs are on bare metal, without guests, and have no
  portable metrics, so neither `membw_est` nor `psp`. v2 watched the host
  (540 captures) or processes (277), and the 1,104 solo and pairwise runs do
  not overlap. `mbw` of v2, with the factors of D25 and D26, is within 8 %
  of that of v3.2 in the five solo loads that use the memory most, so no
  memory controller was left out. (Most of the `perf-stat.txt` of v2 and
  v3.2 have no counts: `perf` watched a process that did not run. They say
  nothing about item 9.)

## D39 - `mbw`, `llcmr` and `membw_est` on AMD and ARM (2026-12-23)

Item 12 of D38 in full, and what items 9 to 11 say of `mbw`, are fixed in v2
and v2.1, as in intp 0.12.0. v3 to v3.3 take `mbw` from resctrl only, and v0,
v0.1, v0.2 and v1.1 count the memory controllers of Intel only. The review of
this change found more wrong readings of these metrics, which are fixed too.
One of them is on Intel as well: the `mbw` of a process target in v2.

**What was wrong.** `mbw` of the whole host prefers the counters of the
memory controllers over resctrl. On AMD it opened the event 0x07 with umask
0x38 of `amd_df`. That is the first of eight,
`dram_channel_data_controller_0` to `_7`, one for each memory channel of the
socket, and the metric `nps1_die_to_dram` of Linux adds up all of them. With
its eight channels in use, an EPYC read an eighth. The events are those of Zen
to Zen 3 (`tools/perf/pmu-events/arch/x86/amdzen{1,2,3}/data-fabric.json`).
Zen 4 has a PMU of the same name, but other events, and counts its memory in
`amd_umc_*` (`amdzen4/memory-controller.json`). The variants used the old
event there too, also with resctrl at hand. On ARM they opened the event 0x04
of `arm_cmn_*`, which is none, and read 0.

**What they do now.**

- On Zen to Zen 3, by family and model, `mbw` adds up the eight channels. The
  PMU has four counters, so the kernel makes the events take turns. Each one
  goes by the time that it was counted, and with one that had no turn in the
  sample there is no value.
- From Zen 4 on `perf_amd_df` is not offered, and resctrl takes over.
- On ARM `mbw` counts `hnf_mc_reqs`, looked up in sysfs. A CMN-S3 mesh does
  not have this event, and resctrl takes over there.
- When one memory controller cannot be opened, Intel included, the backend is
  not used. That one was left out.
- `perf_raw` of `llcmr` is gone on AMD, whose codes were those of the PMU of
  the L3, opened on the one of the core. On ARM it divided the misses of the
  reads by the reads and the writes, and now by the reads.
- A core of AMD counts nothing beyond its L2, and Linux gives the events of
  the L2 for those of the last level. `llcmr` is `degraded` there, or has no
  value in v2 on Zen, and `membw_est` has none. The same goes for an ARM CPU
  without last-level events, where the generic ones are those of the L1. Its
  raw events count nothing and are not used: `llcmr` read 0. v2 and v2.1 warn
  at the start, since the TSV has no place for `degraded`. v3.3 has no `llcmr`
  and no `membw_est` where the generic events are not of the last level.
- Without EDAC, 100 % of `mbw` has no more channels on Zen to Zen 3 than the
  processor. Two DIMMs in a channel counted as two channels, and `mbw` read
  half. A warning says when the number of channels or their speed is a guess.
- `mbw` and `llcocc` from resctrl have no value in a sample in which one L3
  domain has no count, which AMD can answer ("Unavailable"). The others were
  added up: `mbw` read 0, and 99 when the count was back. A target without any
  traffic at the start, whose group has no counts there yet, keeps resctrl; it
  had no `mbw` in the whole run.
- When a count falls, as those of `amd_df` do after a suspend, `mbw` has no
  value once. It read 99.
- `mbw` of a process target comes from resctrl in v2 too. It was that of the
  whole host, which D12 corrected in v2.1 only.

**Not fixed here.** v3 to v3.3 add up the L3 domains that have a count, take
two DIMMs in a channel for two channels, as `shared/intp-detect.sh` does, and
v3.1 always reads `llcmr` from the generic events. (D45 fixes the first two, but
for `shared/intp-detect.sh`, and changes what this entry says of the raw events
and of `llcmr` on AMD in v2 and v3.3.)

**What was checked.** No such host was available. The tests stand in for the
kernel, with the numbers of its event tables, and each fails with the code of
v0.2.8. The binaries also ran on made-up hosts with half of the memory
bandwidth in use:

| Host | v0.2.8 | now |
| --- | ---: | ---: |
| Zen 2 and Zen 3, eight channels | 6 | 50 |
| Zen 4 and Zen 5, with resctrl | 6, of an event that is not in their tables | 50, from resctrl |
| ARM with a CMN-S3 mesh, with resctrl | 0 | 50, from resctrl |

All campaigns ran on Intel hosts. On Intel the counters are the same as
before; only the time that they are divided by is now their own. On the 2x
Xeon Silver 4514Y host, under a steady load, both versions of both variants
read 25.3 to 25.4. With six more events on each memory controller, which has
four counters, v0.2.8 reads 12.5 and the new code 24.9. For a process with one
busy thread, next to a load on the other CPUs, the files of a monitoring group
of its own give 0.36, and so do v2.1 and the new v2. v2 of v0.2.8 reads 23.6
there. So the `mbw` of the 277 captures of v2 in the SBAC-PAD data that have
processes as the target is that of the whole host.

## D40 - Where four differences of the campaign come from (2026-12-24)

The campaign shows four differences that its own data do not explain. The tests
of this entry found the cause of three, which the supplement of the revised JSA
manuscript now gives. That of the fourth is open. The scripts and the readings
of every run are in `bench/cause-tests/`, and `bench/analyze-cause-tests.py`
prints the numbers below. Those of the campaign come from
`bench/analyze-article-text.py`. No profiler code changes.

The tests ran on the 2x Xeon Silver 4514Y host (kernel 7.3.8), with the
profilers of v0.2.8 and stress-ng 0.17.06, the version of the campaign. The
load has one thread of each of 16 cores, and the profiler runs on the other
socket.

**Preemptions in Incus.** In the campaign, every load but app11 is preempted 60
to 1300 times per second more in Incus than on bare metal. Incus gives each
container a cookie of the kernel's core scheduling, as a protection against
attacks: the two threads of a core then run, at the same time, only tasks with
the same cookie. When a task of the host wakes up on the second thread, the
kernel therefore stops the container on the first. In the test, a small
program wakes up 100 times a second on the second thread of each core.
Preemptions per second, two runs:

| Load | outside a container | in Incus | in Incus, cookie removed |
| --- | ---: | ---: | ---: |
| 12 CPU-bound processes, one per core | 23, 12 | 1,232, 1,231 | 20, 14 |
| 24 processes on the 16 CPUs (app10) | 2,884, 2,837 | 4,083, 4,101 | 2,866, 2,868 |

With the first load, the difference is one preemption for each wake-up. With
both, it goes away with the cookie. The speed of the loads changes by less
than 1 %. The archive does not record the cookie, but its readings have the
same pattern: for app05 under v3.3, about 1,090 more preemptions per second
come with about 1,080 more dispatches onto an idle CPU (`idle_preempt`).

**Preemptions at short intervals.** The harness runs `perf stat -I` over the
whole system as its reference. At each sample it visits every CPU, and stops
the process that runs there. `psp` of app05, median of the samples of each run:

| Interval | Variant | without the reference | with it |
| --- | --- | ---: | ---: |
| 0.1 s | v2.1 | 20, 10, 30 | 140, 120, 140 |
| 0.1 s | v3.3 | 10, 30, 30 | 119, 148, 139 |
| 1 s | v2.1 | 23, 19, 19 | 33, 33, 32 |

app05 keeps 12 to 13 CPUs busy, so this is one preemption per sample and CPU.
The interval sweep of the campaign fits the same sum at every interval: about
20 preemptions per second and 13 per sample. A short interval does not improve
the reading of a rare event. The reference also raises `membw_est` of app16 at
0.1 s, from 188 to 197 MB/s. That is a small part of what this reading changes
with the interval in the campaign (24 to 28 %), and the rest has no known
cause.

**Cache misses of app11.** The host of the campaign counted up to 1.5 times as
many LLC misses next to v3.3 as next to v2.1. C31 and D35 named the programs
that v3.3 runs for each packet as the cause, but the campaign has no run of
app11 without a profiler. The test adds it.

The runs have the warm-up of the campaign, 15 s, and then 30 s of counts, with
resctrl mounted, as it was there. The harness also ran a `perf stat` on all CPUs
next to every profiler, as its reference, and it changes the result. So each
case runs with it, as in the campaign, and without it, as when a profiler is
used alone. The misses are known only with it. The memory traffic, which resctrl
counts for the socket of the load, is known in both. All cases ran three times
on bare metal and three in Docker. The table compares each one with the load
alone in the same round, with 95 % intervals:

| Case, against the load alone | Misses, with the reference | Operations, with it | Memory traffic, without it | Operations, without it |
| --- | ---: | ---: | ---: | ---: |
| v2.1 | -22 % (-23 to -21) | +9 % (+8 to +11) | -13 % (-15 to -11) | +6 % (+5 to +7) |
| v2.1 without its cache counters | -2 % (-2 to -1) | +1 % (0 to +2) | -2 % (-5 to +2) | 0 % (-1 to +2) |
| the cache counters of v2.1 alone | -20 % (-22 to -18) | +9 % (+7 to +10) | -6 % (-8 to -5) | +3 % (+2 to +4) |
| the same, for a cgroup without tasks | -18 % (-19 to -17) | +7 % (+6 to +9) | -4 % (-6 to -3) | +1 % (0 to +2) |
| the same, for whole CPUs | -1 % (-2 to +1) | 0 % (0 to +1) | 0 % (-1 to 0) | 0 % (-1 to 0) |
| v3.3 | -6 % (-10 to -2) | +1 % (0 to +2) | +4 % (-1 to +9) | -2 % (-3 to -1) |
| v3.3 without its sampled events | -3 % (-4 to -1) | -3 % (-4 to -2) | -2 % (-5 to +1) | -3 % (-4 to -2) |
| v3.3 without its network programs | -2 % (-6 to +3) | +4 % (+3 to +5) | +3 % (0 to +6) | +1 % (0 to +2) |

The gap of the campaign is there: next to v3.3, the load has 1.17 times the
misses of v2.1 on bare metal and 1.24 in Docker, and completes 8 % fewer
operations. It comes from v2.1. The cause is the three cache counters that v2.1
opens for the cgroup of the load. Alone, next to the reference, they do almost
the same, and v2.1 without them hardly changes the load. They need not count
anything: for a cgroup without tasks the effect is almost as large, and for
whole CPUs there is none. The likely cause is therefore the work of the kernel
each time a CPU goes from one cgroup to another, when it takes the counters off
the CPU and puts them back. This work was not measured. It does not explain why
v3.3, which opens sampled events for the cgroup, changes the misses so little.
*Completed by D46:* it also depends on the state of the host. After a restart, the
samples of v3.3 add a third of misses, and v2.1 takes few away.

The programs that v3.3 runs for each packet do not add misses: with them, the
load has 3 % fewer (4 to 3), and completes 3 % fewer operations.

Neither variant leaves the scheduling of a network load as it is. The host
switches between tasks 28 % less next to v2.1 than without a profiler, and 49 %
less next to v3.3 (17 and 43 % without the reference).

**No answer: app11 in k3s and Incus.** There, app11 is preempted about twice
as often as in the other environments. It is so under both variants, and in
both rounds of v2.1, so it does not come from the moment of the runs:

| Environment | v2.1, 10 and 11 June | v2.1, 12 and 13 June | v3.3, 10 to 12 June |
| --- | ---: | ---: | ---: |
| bare metal | 29,731 | 33,008 | 17,386 |
| Docker | 32,644 | 36,015 | 19,984 |
| Podman | 34,465 | 35,332 | 21,289 |
| Incus | 73,259 | 71,652 | 38,264 |
| k3s | 71,953 | 70,108 | 42,395 |

In k3s and Incus, the container has a network stack of its own, and Docker and
Podman ran on the network of the host. The test gives app11 a network stack of
its own on the second host. Preemptions per second and dispatches onto an idle
CPU, under v3.3, three runs:

| Network of the load | Preemptions | Dispatches onto an idle CPU |
| --- | ---: | ---: |
| that of the host | 142,356, 163,704, 146,014 | 12,894, 10,689, 10,222 |
| its own | 146,701, 171,095, 163,423 | 18,472, 17,114, 17,672 |
| its own, with connection tracking | 184,052, 160,222, 169,406 | 14,780, 15,720, 16,193 |
| its own, with the packet filter of the host | 147,830, 143,435, 151,438 | 11,941, 11,833, 12,472 |
| that of the host, and a cookie elsewhere | 44,749, 50,301, 47,060 | 33,398, 32,454, 34,367 |
| its own, and a cookie elsewhere | 34,176, 33,448, 34,119 | 53,884, 53,712, 54,082 |

A network stack of its own does not double the rate. The last two rows show
what does change it here: a process that only sleeps, elsewhere on the host,
with a core-scheduling cookie of its own. One task with a cookie is enough for
the kernel to turn core scheduling on for every CPU (`sched_core_get()`), and
then it chooses the tasks of all of them in another way. The containers of the
Incus test have such cookies. That is why app11 was preempted only 54,000 to
59,000 times per second there, on the network of the host.

Whether this explains the campaign is not known. In every set that has `psp`,
k3s ran after Incus, and a task that had kept its cookie would have made the two
alike. But the archive does not record cookies, and that host is no longer
available. The preemption rate of a network load should be compared only
between runs in the same environment, on a host in the same state.

*D35 corrected.* It gives the same wrong cause for `llcmr` of app11, and so did
the table of defects in README.md.

## D41 - The SBAC-PAD campaign ran on one host, not on two (2026-12-23)

`sbac-results/PROVENANCE.md` said that the five sessions behind the conference
paper ran on two different hosts, and five other files repeated it. It was one
Xeon Gold 5412U machine that boots either Ubuntu 22.04 or 24.04, as the paper
and the testbed section of README.md say. The raw sources in
`consolidation-raw.tar.gz` agree:

- The sessions follow one another, with at least 69 minutes to change the
  system. First and last sample, in UTC:

  | Session | System | From | To |
  | --- | --- | --- | --- |
  | `ub24-campaign-20260518_021737` | 24.04 | 18 May 00:17 | 21 May 07:40 |
  | `ub22-campaign-20260521_162957` | 22.04 | 21 May 16:30 | 22 May 04:28 |
  | `ub24-campaign-20260522_183908` | 24.04 | 22 May 16:39 | 23 May 03:51 |
  | `ub24-campaign-20260523_131301` | 24.04 | 23 May 11:30 | 23 May 17:38 |
  | `ub22-campaign-20260523_184651` | 22.04 | 23 May 18:47 | 24 May 01:46 |

- Both systems record the same CPU, cache, memory and network interface, and
  each has its own disk: `nvme0n1` for 22.04 and `nvme1n1` for 24.04.

The two host names in the records are those of the two systems. No number
changes. Kernel, system and version of stress-ng still differ between v0.2 and
the other variants.

## D42 - Threads that have ended and loopback traffic: two more wrong readings of v0.2.8, fixed (2026-12-23)

The review of intp 0.12.0 found two more values that are wrong without a
warning. Both were known here as limits, the first since C38 and the second
since D27 item 6. The rest of D38 came after the release of intp 0.12.0 (D45).
These two came first, because the first changes what test T2 of C38 demands.

**Threads that have ended (v2.1, and v2 with `--pids`).** `/proc` has the
counters of the threads that are alive. What a thread did after the last sample
goes away when it ends, and one that lives between two samples is never seen.
`schedlat` and `psp` (v2 has only the first) then read too low, down to 0. The
kernel keeps the CPU time of ended threads in that of their cgroup (`cpu.stat`)
and of their process (its CPU clock). So both metrics now compare that time
with the CPU time of the threads that they saw. When more than 5 % is missing,
the sample has no value (`--`), and the first such sample writes a warning. It
has none either when a process of a list has ended. The next sample starts from
a new baseline.

The same functions now leave out what a thread did before it joined the
target (D38 item 20), and take a thread that got the ID of an ended one for a
new one. Where the kernel does not fill `schedstat`, `schedlat` falls back to
PSI instead of reading 0, and `psp` has no value.

Four busy threads on one CPU of a laptop with 16 CPUs (kernel 7.0), ten samples
of 1 s. Three of them wait at any time, so `schedlat` is 19:

| Each thread lives for | `schedlat`, v0.2.8 | `psp`, v0.2.8 | both, now |
| --- | ---: | ---: | --- |
| the whole test | 19 | 334 to 336 | the same values |
| 5 s | 6 to 19 | 107 to 337 | 19 and 334 to 338 in 8 samples, none in 2 |
| 1.5 s | 5 to 19 | 97 to 338 | 19 and 335 to 339 in 3 samples, none in 7 |
| 500 ms | 4 to 6 | 79 to 107 | no value |
| 50 ms | 0 to 1 | 4 to 19 | no value |
| 5 ms | 0 | 3 to 4 | no value |

v3.3 counts in the kernel and reads 19 in all six cases, so it is the one to use
for a load with short threads. The second reading of each thread costs little:
with 501 threads and one sample per second, v2.1 takes 1.3 % of a CPU instead of
1.2 %.

**Loopback traffic (v3.3).** `nets` of a cgroup is the network time of the host
times the share of the cgroup in the traffic. The traffic of the cgroup had
that of loopback, and the traffic of the host did not. A target that only uses
loopback therefore read 0 when no other packet passed, as in the VM of the
campaign, and the value of the whole host when one did. The host now counts
loopback too. Two connections over loopback that send as fast as they can, on
the same laptop, both versions at the same time:

| Target | `nets_sys` | `nets`, v0.2.8 | `nets`, now |
| --- | ---: | ---: | ---: |
| both ends | 80 to 82 | 80 to 82 | 81 to 82 |
| the sending end | 80 to 82 | 80 to 82 | 40 to 41 |
| the receiving end | 80 to 82 | 80 to 82 | 40 to 41 |
| a cgroup without traffic | 80 to 82 | 0 | 0 |

A packet still counts once at each device that it passes, so `nets` of a
container behind a bridge is up to four times too low (D27 item 6).

*Tests.* `test-sim` has both kinds of target with threads that end, start, join
and take the ID of another one. T2 now has three lives of threads and demands
the right value or none. `test-nets-share` checks the share alone, and
`test-nets-share.sh` (root, part of `make test`) the traffic above. v0.2.8 fails
T2 and `test-nets-share.sh`. The present code passes these four, on the laptop
and on the 2x Xeon Silver 4514Y host (kernel 7.3.8), as well as T1 and the other
tests of v2, v2.1 and v3.3. T1 and T2 ran with v3.3 as the reference. Two tests
count only on a server that does nothing else. There, T3 passes, and
`make test-amplification` finds 0.997 times as many context switches with v3.3
as without it (limit 1.10).

*Effect on the archives: no published value changes.*

- **Threads.** They would make v2.1 read less than v3.3. For the synthetic loads
  of the JSA campaign, `schedlat` of v2.1 is 0.98 to 1.11 times that of v3.3
  wherever it is not 0. `psp` of app01, app10 and app16 is 0.95 to 1.02 times.
  For the real applications, the archived values of v2.1 are those of the first
  thread only (C38), and no class count uses them. The SBAC-PAD runs do not have
  these metrics.
- **Loopback.** D27 items 4 and 6 have the runs concerned and why no class
  count changes. The archived `nets` of v3.3 stays as it is.

## D43 - `blk` of v2 on kernel 5.15: the kernel counts whole clock ticks (2026-12-24)

v2 reads `blk` from the time that the kernel counts as busy for the disk
(`io_ticks`, field 13 of `/proc/diskstats`). In the exploratory runs of the first
study, it reads 99 % in every second of app15 on kernel 5.15. On kernel 6.8, in
the published runs too, it reads 44 %. The dissertation gave this difference
without a cause.

*Cause.* The kernel. On 5.15, a request that starts adds the whole clock tick,
4 ms on Ubuntu, unless the tick was counted before (`update_io_ticks()` in
`block/blk-core.c`). It does not matter how long the request takes. A load that
starts one request in every tick therefore reads as a disk that is always busy.
Linux 6.10 adds the time since the last event instead, and at a start only if
another request is in flight (commit 99dc422335d8). The 6.8 kernel of Ubuntu
24.04 has this change. The audit of intp 0.12.0 found the defect.

*Test.* `bench/cause-tests/disk-busy-time.sh`, in one virtual machine with the
kernels of Ubuntu 22.04 and 24.04, three runs each, in % of the time. A disk
cannot be busy for longer than its requests take together:

| Load | Kernel | Busy, as the kernel counts it | All requests together |
| --- | --- | ---: | ---: |
| app15 | 5.15.0-217 | 100 | 96 to 101 |
| app15 | 6.8.0-163 | 61 to 62 | 92 to 98 |
| one read of 4 KiB at a time | 5.15.0-217 | 100 | 17 to 18 |
| one read of 4 KiB at a time | 6.8.0-163 | 16 to 18 | 16 to 18 |

*Effect on the archives: no published value changes.* The published runs of v2
are all on kernel 6.8. The runs on 5.15 are only in Section 5.7 of the
dissertation (`bench/plot/dissertation/`). v2.1 reads `blk` of a cgroup from
`io.stat`, which has no busy time. On a kernel that counts whole ticks, `blk` of
v2, and of v2.1 for the whole host, can be far too high with short requests. D45
limits it to the time that the requests took.

## D44 - `llcocc` of the socket load: the kernel and stress-ng both change it (2026-12-24)

In the exploratory runs of the first study, v2 reads `llcocc` at 96 % on app11
with kernel 5.15. On kernel 6.8, in the published runs too, it reads 38 %. The
SystemTap variants show the same difference, 86 % under v0.2 on 5.15 and 39 %
under v1.1 on 6.8, so the load itself holds less of the cache on the newer
system. Between the two systems the kernel changed, and so did stress-ng (0.13.12
and 0.17.06). The dissertation gave this difference without a cause.

*Test.* `bench/cause-tests/socket-load.sh`, on a 2x Xeon Silver 4514Y host: the
load alone in a virtual machine on one socket, read from the host through resctrl.
It has 10 workers instead of 16, because the cache has 30 MB instead of 45 MB.
Median and range of eight runs, in % of the cache:

| Kernel | stress-ng 0.13.12 | stress-ng 0.17.06 |
| --- | ---: | ---: |
| 5.15.0-217 | 83 (81 to 85) | 70 (67 to 74) |
| 6.8.0-163 | 67 (63 to 71) | 57 (51 to 62) |

*Cause.* Both. Each change alone lowers the occupancy by 10 to 17 points. Version
0.13.12 opens a connection for every round of messages, and 0.17.06 sends 5000
rounds through each one (`--sock-msgs`). What in the kernel does it was not found.
It is not that Linux 5.19 and later return network buffers to the CPU that
allocated them: with this turned off on 6.8 (`net.core.skb_defer_max=0`, four runs
per version), the medians change by less than 2 points. Nor is it the table in which the
kernel keeps the connections (D57), which the guests of this test did not use and the
first host did: on this host itself (Linux 7.3.8, three runs each), the load of 0.13.12
holds 87 % of the cache with it and 85 % without.

*Limits.* The test explains the direction of the difference and not its size, 58
points on the first host. There the cache is larger, and the load ran next to a
profiler, which matters too: on kernel 6.8, v3.2 reads 60 % for the same load. The
share of stress-ng is less certain than that of the kernel. In a first round with
another guest, two runs per case, it made no difference on 5.15 (75 and 78 %),
while the kernel did with both versions.

*Effect on the archives: no published value changes.* `llcocc` of app11 can be
compared only between systems with the same kernel and the same stress-ng.


## D45 - The corrections of intp 0.12.0 are in v2, v2.1 and v3 to v3.3 (2026-12-24)

intp 0.12.0 is released (10.5281/zenodo.25611656). What it corrects is now
corrected here too: in v2, v2.1, v3, v3.2 and v3.3, which share its code, and in
v3.1 as far as bpftrace can do it. That fixes every item of D38, and what D39
left open in v3 to v3.3. v0 to v1.1 do not share this code and were not looked
at. The tag v0.2.8 keeps the code behind the published results.

Two rules are behind most of it. A value that was not measured is `--`, and not
0 or a part of the value. And when a value is not what its column seems to say,
the profiler tells so once, at the start, in a line on stderr that begins with
`note:`. It is of the whole host although there is a target, its 100 % is a
guess, or the kernel knows it only by its clock tick.

**What is new in the metrics.** The numbers are the items of D38. The `DESIGN.md`
of each variant has the details.

- *Cache misses (`llcmr`, `membw_est`).* v3, v3.2 and v3.3 ran a BPF program at
  one event in so many. The kernel limits how often it runs, so a load with many
  events or with bursts lost a part of them (D35, D38), and one with few misses
  read 0. They now read counters that count every event, with the code of v2.1.
  All five variants scale the counts when other programs use the counters of the
  CPU too (9), go by the time between the two readings of each counter (10), and
  open the counters again when a CPU came back or the host was suspended (13).
  `CAP_PERFMON` is enough for them, where v2 and v2.1 asked for root.
- *Memory bandwidth and cache occupancy (`mbw`, `llcocc`) from resctrl.* The
  monitoring groups are made in the control groups that the threads of the
  target are in, and the whole host is the sum of all control groups (17). Each
  run has groups of its own, with a lock on them, so several profilers can run
  at once, also of different variants. A thread that one of them measures stays
  with it, and the other one has no value meanwhile (18). Nor is there a value
  for a sample in which a thread was outside the groups (19).
- *CPU time (`cpu`, `schedlat`, `steal`).* The number of CPUs is that of the
  sample (7), and the time of KVM guests counts once (6). What the kernel adds
  at its clock tick can be more than a short sample holds. The rest now counts in
  the next sample; it was cut off. `--cpu-norm cgroup` finds a limit that only a
  cgroup above the target has (8), and v2.1 reads the CPU time of a cgroup v1
  directory (4).
- *Network (`netp`, `nets`).* v2 and v2.1 read the interfaces in
  `/proc/net/dev`, and so does v3.3 for a VM: after `nsenter -n` these are the
  right ones (14). In v3.3, `netp` of a cgroup no longer has the traffic over
  loopback, which no link carries, and `nets` of a cgroup is its part of all the
  time in softirqs. That time is the sum over all CPUs and can be more than the
  interval. It was cut at 100 % before the part was taken, and now after it.
- *Disk (`blk`).* Each disk has a baseline of its own (15), and what a cgroup does
  on a volume, an array or a loop device counts once (16). On Linux 5.0 to 5.17,
  v2 and v2.1 take a disk to be busy for no longer than its requests take. That
  corrects what D43 found: in a virtual machine with kernel 5.15, one read of
  4 KiB after another with 2 ms in between keeps the disk busy 21 % of the time.
  v2 of v0.2.8 reads 99 there, and now 20 to 23.
- *Pressure (`psi_mem`, `psi_io`).* A long path is not cut any more (5).

**What the target is.**

- *v2.1 and v3.3 follow the cgroup.* When a service restarts, it is measured
  again from the next sample on (1). v3.3 finds the target from the cgroup that
  a task or a request belongs to, up to 64 levels above it, and no longer from the
  depth of the path (3). Without `--cgroup` it measures the whole host (2).
- *v2, v3 and v3.2 measure processes.* With `--cgroup` these are the ones that
  the cgroup and those below it have at the start, and what they start from then
  on. All metrics of the target go by the same list; `cpu` and `schedlat` of v2
  are the exception, which read only the processes of the start. In v3 and v3.2
  the list has room for 8192 processes. Both refuse a target when the profiler
  runs with process IDs of its own, as in a container, since the BPF programs
  see others.
- *`netp` and `nets` of v3 are of the whole host* also with a target, as in v2
  and v3.2. v3 counted the packets that passed while the target ran, so a process
  that only receives read 0. At 20 MB/s, v3 and v3.2 now both read 32 % of
  a link of 1 Gbit/s.

v3 now also says when its ring buffer was full and events were lost.

**v3.1**, which nobody had looked at, had defects of its own:

- It wrote 0 for what it did not measure.
- Its scripts always reported once per second. With `--interval 2`, `netp`,
  `nets` and `blk` read half, and with 0.5 twice their value.
- Only the first thread of each process was in the resctrl group, all runs
  shared one group, and the whole host was the default control group only.
- `nets.bt` paired the start and the end of a softirq by thread. The idle task is
  thread 0 on every CPU, so softirqs on several idle CPUs lost their starts to
  each other. With six UDP flows, `nets` read 13 to 17 % too low.
- `llcocc` was relative to the last-level cache of one socket, so it read twice as
  much on a host with two. Decimals were cut off, where v3 to v3.3 round them.
- With newer versions of bpftrace, `make validate` never ended.

Three limits stay. bpftrace cannot read a counter, so `llcmr` is still a sample of
one event in 10,000. `--pid` selects the target of `mbw` and `llcocc` only. And the
kernel skips the timer of a script now and then under a load with many events:
that row has no value, and the next one has the mean of both intervals.

**Shared modules.** The files that count cache events, detect the hardware, and
read `/proc` and resctrl (`count`, `detect`, `perfev`, `procutil`, `resctrl`) are
the same in v2.1 and in `common/` of v3, v3.2 and v3.3. A correction is made in
v2.1 and copied. `ci/tests/test_shared_modules.py` fails when they differ.

**One correction that intp 0.12.0 does not have.** To notice a CPU that went off
line and came back between two samples (13), the counters of the whole host were
opened again when the time of one of them fell behind. But the kernel also stops
these times for a moment at each change from one cgroup to another, as soon as any
program counts a cgroup. So `llcmr` and `membw_est` of the whole host could have no
value for as long as another profiler measured a cgroup. The same happened to `mbw`
of v2 and v2.1 when a load slept and woke on a CPU that reads the memory controllers.
Now a counter that fell behind is read once more, and only one that stands still is
opened again. On a laptop with kernel 7.0, with v3.3 on a service that sleeps and a
load that sleeps and wakes on one CPU, `llcmr` of the whole host had a value in none
of five samples in all five variants, and has one in all of them now. The 2x Xeon
Silver 4514Y host gives the same result. There v2.1 and v3.3 read 9 where `perf stat`
has 9.5 %. With that load on CPU 0, one of the two that read the memory controllers
of this host, `mbw` of v2 and v2.1 had no value in five samples either. Now it reads
33 in all of them, where `perf stat` has 46.0 GB/s of 140.8, or 32.7 %. In virtual
machines with kernels 5.15, 6.8 and 7.0, a CPU that went and came back is still
noticed, in 12 of 12 cases. D48 corrects two cases that this left.

**Earlier entries.** Two statements of D39 no longer hold. `perf_raw` of `llcmr`
is for Intel only now. And where the kernel has no last-level cache events, v2
takes the generic ones as v2.1 does, with the status `degraded` and a `note:`, and
does not go without a value. The unit test `test-nets-share` of D42 is now a part
of `test-sample`.

**What was checked.** On the 2x Xeon Silver 4514Y host (kernel 7.3.8), the
checks of D38 again, now with the corrected variants and the released intp
0.12.0 in turns. The loads are not the same as in D38, so some references
differ. The column of v0.2.8 repeats what D38 found:

| Check | v0.2.8 (D38) | Reference | Now | intp 0.12.0 |
| --- | --- | --- | --- | --- |
| `cpu` after the cgroup is created again (1) | v3.3: 0 | 12.5 | v2.1, v3.3: 12.5 | 12.5 |
| `llcmr` of the same (1) | v2.1, v3.3: 0 | 94 before | v2.1, v3.3: 94 | 94 |
| `cpu` without a target (2) | v3.3: 0 | `/proc/stat`: 12.6 | v2, v2.1, v3.2, v3.3: 12.6 | 12.6 |
| `blk` without a target (2) | v3.3: 0 | disks busy 4 to 6 % of the time | all six: 4.0 to 5.4 | 4.4 and 5.4 |
| `psi_mem` of a target that sleeps, long path (5) | v2.1: 8 to 22 | 0 | v2, v2.1, v3.3: 0 | 0 |
| `cpu` of the host, eight KVM guests with one busy CPU each (6) | v2.1: 22, v3.3: 0 | `/proc/stat`: 12.5 | v2, v2.1, v3.2, v3.3: 12.5 | 12.5 |
| `--cpu-norm cgroup`, 4 busy threads, limit of 8 CPUs above (8) | v2.1, v3.3: 6 | 50 | v2.1, v3.3: 50 | 50 |
| `membw_est`, MB/s, next to a program that counts eleven events (9) | about half of it | 4,070 without it | v2.1, v3.3: 4,040 | 4,040 |
| `blk`, file on a loop device, 102 MB/s of 1,000 (16) | v2.1: twice as much | 10.2 | v2.1: 10.2 | 10.2 |
| the same, service time of the requests (16) | v3.3: twice that of intp | | v3, v3.2, v3.3: 2.5 | 2.6 |
| `mbw` of the host, load in a control group (17) | v3.3: 0 | files of that group: 2.9 | v3, v3.2, v3.3: 2.9; v2, v2.1: 3.2 | 3.2 |
| `mbw` of a second profiler on the same load (18) | v2.1: 0 | 2.9 | v2, v2.1, v3.1, v3.3: no value, and a warning | |
| `psp` when a thread joins that had switched 1,680 times (20) | v2.1: all of them | 0 | v2.1, v3.3: 0 | 0 |
| `schedlat` of the same, after 2 s of waiting (20) | v2.1: 11 | 0 | v2.1, v3.3: 0 | 0 |

In the row of the control group, v2, v2.1 and intp read the memory controllers,
which also count what the rest of the host does.

All variants agree on one load, eight threads that read 64 MB each at random,
as their target: `cpu` 12.5, `mbw` 2.9, `llcmr` 93.7 to 93.9, `llcocc` 48.8 to
49.7 and `membw_est` 4,064 to 4,070 MB/s. intp has the same. v3.1 reads 13, 3, 93
and 49, since it has no decimals.

Two readings need a word. v3 reads 13.5 for the `cpu` of the host where `/proc/stat`
has 13.1. It takes every event out of its ring buffer and so uses CPU time itself,
in short pieces that `/proc/stat`, which goes by the clock tick, sees only in part;
v3.2 next to it reads the same as v3. On an idle host this work also makes most of
the cache events, so `llcmr` of the host can read 64 to 79 in v3 where the others
read 5. Next to a load that uses the memory, v3 and v3.2 read 72, as `perf stat`
does. And the kernel gives the counters of a CPU to those who count the whole CPU
before those who count a process. So next to a program that takes all of them, v2,
v3 and v3.2 have no value for `llcmr` and `membw_est`, where v2.1 and v3.3, which
count a cgroup on every CPU, go on.

All tests of the six variants pass on this host, those that need root and those
of C38 and D42 too, the C code built with gcc and with clang. v3.2 and v3.3
still do not add context switches: the host makes 1.00 times as many with each
of them as without, and the limit of the test is 1.10. The harness of the
campaigns ran one load with all six, from the detection to the tables.
`test-metrics-equivalence.sh` of v3.2 and v3.3 had never given a result with
GNU awk, took `--` for 0, and had a load that changes all the time, so two runs
never saw the same. All three are corrected, and the one of v3.3 now compares
the metrics of a cgroup, as it says.

With `--target-vm`, a virtual machine on a laptop with kernel 7.0, which got 20 MB/s
over a link of 1 Gbit/s and had one busy CPU: v2.1 and v3.3 read `netp` 16.0 and
`cpu` 6.5, as the counters of its interface and of its cgroup have them.

*Not checked:* AMD and ARM hosts, which were only simulated (D39); a suspend; a CPU
that goes off line, except in a virtual machine and with events that need no PMU;
I/O on an array or on a multipath device.

What the counters of v3.3 do to the network load of D40 is in D46.

*Effect on the archives: no published value changes*, and nothing was measured
again. The reasons that D38 gives for its items hold for the corrections here.
Three more things show in the JSA archive, all of them in v3.3:

- **The part of the network time.** The time of the whole host was cut at 100 %
  before the part of the cgroup was taken. app19 therefore reads exactly 25 in
  every sample, a quarter of 100, since each packet counts at four devices (D27,
  item 6). app22 reads up to 46 and not more. The real values are higher. The class
  counts stay as they are: app18, app19 and app22 are far above the limit of 10,
  and app20 is below it because the whole host is.
- **Traffic over loopback.** `netp` of app11 reads 100, and it would now read 0, as
  in v2.1. The article says that the two variants count this traffic differently.
- **Cache events.** v3.3 lost a part of them in app11, app13 and app17. D35 and D38
  have the numbers.

The SBAC-PAD data have v3 only in the overhead runs, whose result is the cost and
not a metric. The profiles of v3 and v3.1 are only in the exploratory runs behind
some figures of the dissertation (`bench/plot/dissertation/`). They took one
sample per second, so the interval of the scripts of v3.1 does not matter there.

## D46 - The network load again: both variants change its cache misses, and the state of the host decides how much (2026-12-24)

D40 says that the gap in cache misses between the two variants on the network
load (app11) comes from v2.1, and that v3.3 adds none. That holds only for the
state that the host was in. It was restarted some hours later, and there the same
test gave another picture. The kernel, the load, the CPUs and the profilers
(v0.2.8) are the same. Bare metal, with the reference of the harness; the changes
are against the load alone in the same round, in three rounds, and in seven for
v3.3 after the restart:

| | Misses, D40 | after the restart | Operations, D40 | after the restart |
| --- | ---: | ---: | ---: | ---: |
| the load alone | 313 M/s | 136 M/s | 15.1 k/s | 16.9 k/s |
| v2.1 | -22 % | -6 % (-13 to +2) | +10 % | +7 % (+4 to +10) |
| the cache counters of v2.1 alone | -21 % | -3 % (-8 to +1) | +9 % | +7 % (+5 to +9) |
| v3.3 | -9 % | +30 % (+26 to +33) | +1 % | -2 % (-3 to -1) |
| v3.3 without its sampled events | -3 % | -6 % (-14 to +3) | -3 % | -4 % (-5 to -3) |
| v3.3 without its network programs | -5 % | +30 % (+21 to +39) | +4 % | +1 % (-1 to +3) |

- **After the restart, the gap comes from the samples of v3.3.** v3.3 of v0.2.8
  runs a program at one cache event in 1,000. Without these samples, the load has
  no more misses than alone.
- **The counters of v2.1 speed the load up in both states**, by 7 to 10 %. They
  lowered its misses by a fifth in D40, and hardly do after the restart.
- **The programs that v3.3 runs for each packet add no misses**, in either state.

**The memory that other programs have used is part of this state.** In the hours
after the restart, the load alone kept its level, 133 to 143 M/s. Then
`memory-use.sh` had another program use the free memory of the node of the load, and
give it back, before each round. The level was another one almost each time, and it
decided how many misses v3.3 of v0.2.8 added. The other two columns have the
corrections of D45, with which v3.3 counts the events as v2.1 does:

| Round, and what used the memory | The load alone | v2.1 | v3.3 | v3.3 of v0.2.8 |
| --- | ---: | ---: | ---: | ---: |
| 1, the cache of a file | 143 M/s | -3 % | -10 % | +27 % |
| 2, the same, then pipes | 410 M/s | -7 % | -19 % | 0 % |
| 3, the same, then pipes | 124 M/s | -4 % | -19 % | +31 % |
| 4, the cache of a file | 249 M/s | -17 % | -26 % | +17 % |
| 5, the cache of a file | 251 M/s | -19 % | -26 % | +14 % |
| 6, the same, then pipes | 364 M/s | -8 % | -14 % | +8 % |
| 13, the cache of a file | 173 M/s | | -12 % | |
| 14, the same, then pipes | 405 M/s | | -13 % | |
| **misses, all rounds** | | -10 % (-17 to -3) | -18 % (-23 to -12) | +16 % (+4 to +28) |
| **operations, all rounds** | | +9 % (+7 to +11) | +3 % (+2 to +5) | -3 % (-5 to -1) |

**Why.** Rounds 7 to 12 of `memory-use.tsv` have the load alone. There, 78 to 90 % of
its misses are in two places of the kernel: where it clears a block of memory that it
has just allocated for data of the network, and where it copies the data to the
receiver. After the file, the load had 175 and 185 M/s, and clearing a block of 32 KiB
took 51 or 52 misses. After the pipes, it had 368 to 445 M/s, and 88 to 134 misses per
block, although it allocated fewer blocks. So more of the memory that the kernel then
hands out has left the cache.

The likely reason is the lists of free blocks of the kernel: after the pipes they hold
11 GB, and after the file 0.4 to 1.2 GB, so a block waits longer before its next use.
This is not proven. Of the eight rounds after the pipes, two do not fit. Round 3 had as
many free blocks as the others, and few misses. In round 14 the load had 405 M/s right
after the pipes, and 238 M/s two runs later, so the level can also change without
another program. What the lists of the host were like in D40 is not known.

So v3.3 no longer adds misses, but no variant leaves the load as it is. A `note:` of
the profilers says so.

*What follows.* The campaign has no run of this load without a profiler, and does
not say in which state its host was. So it is not known how much of its gap comes
from each variant. The gap does not come from a change of that state: v2.1 ran before
and after v3.3 there, and counted the same misses to within 4 %. C31 decided not to
sample the packets, and that stays right, since the programs for the packets add
nothing. The cache misses of a network load should be compared only between runs under
the same profiler, on a host in the same state.

The readings are `cache-misses-after-restart.tsv`,
`cache-misses-after-memory-use.tsv` and `memory-use.tsv` in
`bench/cause-tests/readings/`.

## D47 - v0.3.0: the revised JSA manuscript's code release (2026-12-25)

Supersedes D37. The manuscript now cites v0.3.0 for the code (version DOI
10.5281/zenodo.25617184) instead of v0.2.8, because its supplement quotes readings
of `bench/cause-tests/` (D40, D46), which no earlier release has. The data
citation stays the v0.2.1 record, 10.5281/zenodo.23071202. The dissertation cites
v0.3.0 too, for the same tests (D43, D44) and for the scripts and tables of
`bench/plot/dissertation/`.

No figure of the article changes: v0.2.8 and v0.3.0 render the same 21 figures
from the archive, pixel by pixel, and the same derived tables. The profilers do
change (D39, D42, D45), and the campaign was not repeated with them. The tag v0.2.0
keeps the code that ran the campaigns.

`CITATION.cff` takes the v0.3.0 DOI as its top-level `doi` and `0.3.0` as its
version. The DOI of v0.2.8 stays among its identifiers. README.md and
`PAPER-SYNC.md` say the same.

## D48 - The counters of the whole host next to a program that counts a cgroup (2026-12-25)

D45 left two cases in which another program that counts the events of a cgroup
makes `mbw` of the whole host wrong without a warning, in v2 and v2.1. In the first
one, all five variants can also lose `llcmr` of the whole host, and `membw_est` where
they have it. Every release up to v0.3.0 has both. Without such a program nothing
changes. A target that is a process or a cgroup is not affected, which was tried for
both. The corrections are those that `intp` received after its 0.12.0.

**It read 0.** Some programs have their cgroup counters on from the start. When one
of them already counts, the kernel does not begin to count on that CPU before a task
of another cgroup runs there, by the code of Linux, and a counter that is switched
on after it was opened, as ours were, waits too. Since Linux 6.2 this includes the
memory controllers. In virtual machines with invented ones, whose true `mbw` is 50,
v2 and v2.1 had no value until such a task ran on the CPU that reads them, and 0 in
every sample from then on, with kernel 6.8 and with 7.0. `llcmr` and `membw_est` had
no value until then.

This needs a CPU on which nothing else counts. The hardware watchdog of Linux has a
counter on every CPU and hides the case: with a counter like that one, the same runs
read 50. The 2x Xeon Silver 4514Y host has the watchdog, and there v0.3.0 reads 33
next to such a program, where `perf stat` has 46.1 GB/s of 140.8. So the case is one
of virtual machines and of hosts where the watchdog is off (`kernel.nmi_watchdog=0`).
`perf stat -G`, v2.1 and v3.3 switch their cgroup counters on after they opened them,
and do not cause it.

Now the counters of a CPU are on from the start, and all these samples are right.
The function that opens them was also tried with a software counter on kernels 5.15,
6.1, 6.8, 6.12 and 7.0. Next to such a program it counted nothing before, and counts
from the start now.

**It read too low.** For this one any program that counts a cgroup is enough, v2.1 or
v3.3 on a cgroup too, but only on Linux 6.2 to 6.6.1. At each change from one cgroup
to another, these versions stop the counters of the memory controllers for a moment,
and the traffic in the meantime is not counted. Later versions stop only their times.
D45 accepts a counter whose time falls behind as long as it goes on, which is right
for the later versions only. With kernel 6.8 and the change of cgroups of 6.2 to
6.6.1, next to a load that sleeps and wakes every 200 us on the CPU that reads the
memory controllers, `mbw` read 42 where 50 is true. Now it has no value there.
`llcmr` is a ratio, and stays right.

`detect_cgroup_stops_uncore()` goes by the name of the kernel. Its list is that of
`intp`: Linux 6.2 to 6.6.1, and RHEL 9.3 and 9.4. It also says yes for some that do
not need it, which are those before 6.2, where neither the counters nor their times
stop, and 6.5.12, which has the correction.

**What remains.**

- On those kernels `mbw` of the whole host is missing next to such a program, when
  tasks of different cgroups take turns on the CPU that reads the memory controllers.
- When that CPU goes off line, the kernel moves the counters to another one. The
  traffic until then is missing from the sample: 4 to 20 ms of it in the virtual
  machines.
- v1.1 was not changed. By its code, it has no check for the second case.

**The published data.** None of it depends on this. In the archive of the JSA, all
1,248 captures that have `mbw` take it from resctrl, and none from the memory
controllers. In that of the SBAC-PAD paper, 817 captures of v2 read the memory
controllers, on kernel 6.8, which does not have the second case. For the first one,
nothing counted a cgroup: the harness ran one profiler at a time, next to a
`perf stat` of a process or of whole CPUs. The readings show no sign of it either.
Where the repetitions of a workload read 3 % or more, none is below 60 % of their
median. The ten workloads and pairs for which v2 reads 0 have at most 0.6 % in the
other variants, one of which, v3.2, takes `mbw` from resctrl. In the files of May 2026
(`bench/plot/dissertation/`), `mbw` of v2 comes from resctrl, and the readings of
`bench/cause-tests/` have no `mbw`. The 2x Xeon Silver 4514Y host has kernel 7.3.8 and
the watchdog, so neither case reaches what was measured there.

**Tests.** The unit tests see that the counters of a CPU are on from the start
(`test-perfev-alias`), go through names of kernels (`test-detect`), and read `mbw`
with times that fall behind, on both kinds of kernel (`test-perfev-set`,
`test-counters`). Without any one of the corrections, at least one of them fails.
All tests of the five variants pass on a laptop with kernel 7.0, those that need root
too, with v2 and v2.1 built with gcc and with clang.

## D49 - The metrics of a target that has ended (2026-12-25)

After the last process of a target had ended, five variants went on with its
metrics. `cpu`, `blk`, `mbw`, `llcmr` and `membw_est` read 0, which is what a target
at rest reads, and `llcocc` read what the target had left in the cache. In v3.1 this
is about `mbw` and `llcocc` only, since its other metrics are of the whole host.
Every release up to v0.3.0 has these values. Only v0.3.0 of v2 and v2.1 said on stderr
that the target had ended. A target of processes is affected, and no other: while the
cgroup that v2.1 or v3.3 measures is gone, its metrics have no value since D45.

Now the metrics of the target have no value from the next sample on, and those of
the whole host go on. The sample in which the last process ends still has the values
up to then, but for what `/proc` no longer has of it, such as `cpu` in v2 and v2.1
(D45). One line on stderr says what happened. v2.1 and v3.3 also say when the cgroup
of the target is gone. The rule is that of `intp` after its 0.12.0.

**When a target has ended.** The target is the processes of `--pids`, and in v2, v3
and v3.2 also those that the cgroup of `--cgroup` has at the start (D45). In v2 and
v2.1 it ends with the last of them, and then what v2 reads from the files of that
cgroup has no value either. In v3, v3.1 and v3.2 it is also what these have started,
and it has ended when nothing of that runs any more. A process that nobody has waited
for yet has ended too. When another thread than the first calls `exec()`, `/proc` can
show for a moment a process without any thread, so the profilers look a second time.

v3 and v3.2 go through the list that their BPF programs keep, which must have every
process of the target (D50). One that starts while they do can be missed, so the program
that adds it to the list also counts it, and the target has only ended when that number
stayed the same. This was tried in virtual machines with kernels 5.15 and 7.0, on a
target of 3,000 processes, each of which starts the next one and ends after 0.3 ms.
Without the number the target seemed to end too early in 23 of 105 runs, and with it
in none of 106.

**Another program with the same ID.** The kernel gives the ID of a process that has
ended to another one some time later. v3 and v3.2 had the first 64 processes of the
target in a second list, which kept the IDs. A program that got one of them counted in
`cpu` and `blk`, also after the target had ended, in a test with nearly all of its CPU
time. The second list is now empty as soon as the first one is complete. v3.1 put such
a program in its monitoring group. It now goes by the time at which the process
started as well.

**What remains.**

- What the processes of `--pids` started can run longer than they do. In v2 and v2.1
  it was in `mbw`, `llcocc`, `llcmr` and `membw_est` until its own end, but not in
  `cpu`. Now none of them has a value, and the line on stderr says so. With a cgroup,
  v2.1 measures all of it.
- v2 and v2.1 count another program with the ID of a process that has ended when the
  kernel gives the ID again within one interval. No line says so. This is rare, since
  all other IDs come first.
- A cgroup that v2.1 or v3.3 measures can still be there without a process, like that
  of a load that the harness has not removed yet. Its metrics go on, `cpu` as 0, and no
  line says so, since another process can enter it at any time.
- v3 and v3.2 do not look at the processes that their list of 8,192 had no room for,
  which a line on stderr tells. A target that starts a process and ends while v3, v3.1
  or v3.2 is only starting has ended for them, since `/proc` no longer says whose
  process that was. The line on stderr therefore says "as far as IntP could follow it".
- The SystemTap variants (v0 to v1.1) go by the name of a program, which can start
  again. They were not looked at.

**The published data.** No profile shows a target that ended, since the loads of the
campaigns run longer than the profiler. The samples agree. After an end there would be
more zeros in a row than anywhere before. The archives of both articles have 4,844
profiles without those of C42, and no `cpu` has that in 4,784 of them. In the other 60,
loads over a veth pair, it is 0 from the start, but `llcocc` changes until the end. Nor
has any `cpu` of v2 and v3 in the exploratory runs of May 2026
(`bench/plot/dissertation/`), but for 60 of 1,634 that are 0 from the start. v3.1 is
only in these runs. Its `mbw` is 0 from the start in 238 of 817 profiles. In 4 others
it has more zeros at the end than before, but there it is 0 or 1 % all the time.

**Tests.** The unit tests of v2, v2.1, v3 and v3.2 go through targets that end, also
while the list is read, and `test_orchestrator.py` does so for v3.1. `cli.sh` (v2,
v2.1), `test-process-tree.sh` (v3, v3.2) and `test-simulated.sh` (v3, v3.2, v3.3) end
a real target next to the profiler. Without any one of the corrections at least one of
them fails. Only the count of the started processes can be missing without a failure:
it shows in some runs of `test-process-tree.sh`, and not in all.

On a 2x Xeon Silver 4514Y host with kernel 7.3.8, a load of eight threads was ended
while each variant measured it. From the next sample on, `mbw`, `llcmr` and `cpu`
read 0 before in v2, v2.1, v3 and v3.2, and `mbw` in v3.1. Now they have no value.

On that host, `make run-tests` of v2 and v2.1 passes with gcc, and with clang and
`-Wno-c11-extensions` (D35). So do `make test-unit test` of v3, v3.2 and v3.3, and
`make test test-live` of v3.1. The tests of v3, v3.2 and v3.3 that need root also pass
in virtual machines with kernels 5.15, 6.8 and 7.0.

## D50 - Processes that v3 and v3.2 missed since Linux 7.0 (2026-12-25)

On Linux 7.0 and later, v3 and v3.2 did not see some of the processes that a target
starts. Such a process was missing from `cpu` and `blk`, and so was all that it started
later, without a warning. Every release up to v0.3.0 has this. The end of a target (D49)
would also have been seen too early. `intp` does not have the defect: its BPF programs
follow a cgroup, and need no list of processes.

**The cause.** A BPF program adds each new process to the list of the target (D35). It
ran at the tracepoint `sched_process_fork`. Up to Linux 6.19 a task cannot lose the CPU
there, and since 7.0 it can. Until that task goes on, the kernel does not run the
program for any other process that is started on that CPU, whoever starts it.

**The correction.** The program now runs at `sched_wakeup_new`. The kernel gets there a
moment later in the same fork, with the interrupts off, and before the new process can
run.

**How much was missing.** That depends on what the lost process goes on to do. In
virtual machines with kernel 7.0, a target of twelve chains of processes that each
start the next one lost some in 51 of 172 runs, and the least that `cpu` showed was 30 %
of its CPU time. Shells that start pipelines of short commands lost 0.2 % at most, in 6
of 15 runs. With the correction nothing was lost in 173 runs of the first load.

**What remains.** The kernel can skip the programs that follow the requests to the disks
in the same way, in v3, v3.2 and v3.3. With 32 readers of a loop device this happened to
one of them 316 times in 4.78 million, and `blk` read 100 % all the same.

**The published data.** Not affected. All captures, also those of May 2026, ran on Linux
5.15, 6.8 or 6.17.

**Tests.** `test-process-tree.sh` has a target that takes the CPU away from a program
that starts processes all the time. On kernels 7.0 and 7.3.8 it fails in nearly all runs
with the program at `sched_process_fork`, in both variants.

## D51 - What a program reads from a disk can take the cache, and no group has it (2026-12-26)

While a program reads files from a disk, the `llcocc` of all programs on its socket
falls, and so does the count of all groups of resctrl together, as if the cache were
free. It is not: a neighbor finds its data gone. The processor counts what a disk brings
to the cache for no program, so no variant can correct this. It is the limit of D28 for
the cache. It was seen next to services that `intp` measured, and after its 0.12.0 the
`docs/METRICS.md` of `intp` describes it too. No profiler changes.

**The test.** `bench/cause-tests/disk-reads.sh` ran on a 2x Xeon Silver 4514Y host with
kernel 7.3.8, ten times on each socket. A program uses files of 1 GB on an SSD behind a
RAID controller, one after another. A neighbor on the same socket goes through 15 MB of
its own memory, rests for 0.4 s, and goes through them again. With its data in the cache
one access takes 28 to 29 ns, and without them 98 to 107 ns.

| The program | All groups together have, of 30 MB, lowest and highest count | One access of the neighbor after its rest, median of five |
|---|---|---|
| does nothing | 28 to 30 MB | 28 to 29 ns |
| reads from the disk, through the page cache | 0.4 to 9 MB | 91 to 102 ns |
| reads from the disk, without the page cache, and goes through the data | 11 to 29 MB | 51 to 71 ns |
| the same, but does not look at the data | 21 to 30 MB | 31 to 34 ns |
| reads the same files from memory | 28 to 30 MB | 98 to 100 ns |
| writes to the disk, through the page cache | 28 to 30 MB | 94 to 104 ns |

The neighbor also loses its data to a program that reads from memory, and after most
rests to one that writes to the disk. This is the usual contention, and the whole cache
still belongs to some group. Only next to the programs that read from the disk does the
cache look free, most of all through the page cache. Without the page cache, the neighbor
loses a part of its data to a program that goes through what it reads (five runs on each
socket), and almost none to one that does not.

**What has the cache.** After a program had read a file of 1 GB from the disk, it went
through the last 16 MB of it and found them in the cache, nearly all of them on socket 0
and about half on socket 1. One access took 38 to 39 ns on socket 0 and 72 to 74 ns on
socket 1, against 106 ns for 16 MB from the middle of the file. All groups together had
less than 2 MB. This was tried by hand, five times on each socket.

**The cause, as far as known.** A device writes into the last-level cache, and once a
program has read the data they can spread over all of it (IDIO, MICRO 2022, for a network
card; A4, ISCA 2025, for SSDs). Intel lists a count of the occupancy of devices only for
Granite Rapids and Sierra Forest (RDT architecture specification, revision 1.4, appendix
A.2), and the CPUID of this host has none (leaf 0FH, subleaf 1, EAX bit 9). Two things
were not explained. The data still belong to no group after the program has read them.
With the program on socket 1 and the page cache in the memory of socket 0, where the disk
is attached, the count does not fall, and the neighbor keeps its data but for a part of
them in the first rest of each run (`read-far`). With the sockets the other way round, the
count falls and the neighbor loses its data.

**The published data.** No row changes. The disk loads app13 and app14 only write to the
disk: in none of the runs behind their results did the host read more than 0.3 MB/s on
average. Two loads read from it.

- app07 of the second study reads 4 to 8 MB/s in the median run on bare metal and in
  Docker, most likely its own memory from the swap. That is more than a thousand times
  less than what the host reads from memory next to it (`bench/analyze-article-text.py`),
  so the effect on its `llcocc` is small. Alone in the rerun on the second host it reads
  3 MB/s, and 12 in Incus, at least 700 times less than from memory.
- app15 of the first study reads 10 to 12 MB/s in the median run of v1.1, v2 and v3.2, and
  26 MB/s in that of v0.2. It does so in every second, so the archive cannot tell what its
  `llcocc` would be without reads: it may be too low. It is already the largest value of
  app15 in v2 and v3.2, and a higher one would not change that. In v0.2 and v1.1 the
  largest is `blk` (64 and 58 %, against 29 and 39 % for `llcocc`), and a higher `llcocc`
  could pass it.

The HiBench runs did not record what they read, but their mean `llcocc` is 88 % or more in
every run of v2 and v3.2, so little of it can be missing there.

**The harness.** It added up all lines of `/proc/diskstats`, a disk and its partitions, so
`disk_read_mb` and `disk_write_mb` of `groundtruth.tsv` are twice what the host read and
wrote in both studies. No manuscript quotes them. The correlation of `blk` with its
reference in the first study uses their sum, and a factor of two does not change it. The
table of `docs/reports/W4-faithfulness-r2.md` has them as `gt_disk`. The rates above have
every byte once, and from now on the harness adds up only the disks.

## D52 - The marks of significance in the colocation figures (2026-12-26)

In the figures of the colocation results, a filled marker says that the change is
significant for at least half of the five victims. Three scripts draw them:
`plot-fig11-fig12-jsa.py`, `jsa-fig-w5.py` and `plot-w5-victim-delta.py`. They left out
the changes marked `-` and `n/a`, but not those marked `n.s.`, which is what the analysis
writes for a change that is not significant. So 7 of the 84 markers of `fig_victim.pdf`
were filled and should be open:

- `schedlat` on bare metal and in Docker, under v2.1 and v3.3 (two of the five victims);
- `schedlat` (two), `cpu` (one) and `idle_preempt` (one) in the KVM guest, under v3.3.

In `fig_vmproxy.pdf`, the bar of `schedlat` on bare metal said "signif." and now says
"n.s.". Its axis is also a little wider, since a note ran over the edge of the panel.
`psp` and `idle_preempt` had the color of the seven original metrics, and now have that
of the complementary ones.

Only the figures were wrong. The table that they read, the tests behind it and the
numbers that the manuscripts quote stay as they are. Releases v0.2.0 to v0.3.0 draw the
wrong marks.

## D53 - What common events of the processor can say without RDT (2026-12-26)

Without RDT, as in a KVM guest, there is no bandwidth of the memory and no occupancy of
the cache. v2 and v2.1 then report the miss ratio in the place of `llcocc` (D29), and
`membw_est` makes a bandwidth of the misses of the cache. Other profilers take only
events that most processors count: iprof (Gögge 2023; Becker et al. 2024) has the miss
ratio of the cache and the share of stalled cycles. Can such events stand for what RDT
measures?

**The test.** `bench/cause-tests/portable-counters.sh` measured both at the same time on
a 2x Xeon Silver 4514Y host with kernel 7.3.8. The loads app01 to app17 ran alone on
eight cores, and five of them also next to app05 on the other eight cores of the socket,
three runs each, with counts of 10 s. Two criteria were set before the first run:
Spearman's rho over the 17 loads alone, and, next to app05, the direction of a change,
which counts if no run lies among the runs alone. The event of iprof for the memory
(`stalled-cycles-backend`) does not exist on this processor: among those of Intel, Linux
has it only for Nehalem, Westmere and Sandy Bridge. On Sandy Bridge it counts the cycles
in which nothing is executed, so the test takes `uops_executed.stalls`.

| Event | Rho with the occupancy | Rho with the bandwidth | Same direction as the occupancy | Same direction as the bandwidth |
|---|---|---|---|---|
| miss ratio of the cache | 0.65 (0.20 to 0.90) | 0.73 (0.32 to 0.91) | 0 of 4 loads | 1 of 3 |
| miss ratio of the reads (`llcmr`) | 0.63 (0.14 to 0.91) | 0.81 (0.48 to 0.96) | 0 of 4 | 1 of 3 |
| stalled cycles | -0.27 (-0.72 to 0.33) | 0.27 (-0.32 to 0.73) | 0 of 4 | 1 of 3 |
| cycles stalled on the memory | 0.30 (-0.28 to 0.76) | 0.66 (0.18 to 0.91) | 0 of 4 | 1 of 3 |
| read misses (`membw_est` on a host) | 0.57 (0.04 to 0.90) | 0.86 (0.55 to 0.99) | 2 of 4 | 3 of 3 |
| all misses (`membw_est` in a guest) | 0.68 (0.21 to 0.94) | 1.00 (0.94 to 1.00) | 1 of 4 | 2 of 3 |

In parentheses is the 95 % interval of a bootstrap over the loads.

**No event stands for the occupancy.** Next to app05, app01, app07, app10 and app11 lose
cache, and the miss ratio of all four rises. The `llcocc` of v2 and v2.1 in a guest
repeats that ratio, so it rises too, as in the guest of the JSA campaign. It is a sign of
contention, and not an occupancy. The output already names its source
(`proxy_from_miss_ratio`), and the design notes of both variants now say this.

**All misses rank the loads as the bandwidth does** (rho 0.995). Times 64 bytes, they are
46 to 85 % of it for the 14 loads above 1 GB/s: a line that is written back is not a
miss. `membw_est` takes them in a guest. On a host it takes the read misses, which are
0.5 to 55 %. To take all misses there too is a candidate for a later release. It would
change the readings of `membw_est`, so this entry does not do it.

**The stalled cycles** rise in all five loads next to app05, in those that lose bandwidth
and in the one that gains some.

No profiler changes, and no published number does. The test covers one model of processor.

## D54 - Every figure of the two texts from the public files, and v0.3.1 (2026-12-27)

A reader who has only the public files should get every figure of the JSA article and
of the dissertation, and the release that they cite should draw the figures as they
have them. The check started from an empty directory, with v0.3.0 from GitHub and the
data from the GitHub and Zenodo records. All figures with data came out. Seven things
were wrong or missing:

1. **The last command of the README stopped with an error**, in v0.2.8 and v0.3.0. It
   draws the graphical abstract, which the article does not have. The script pools the
   four container environments, and had no rule for `mbw` and `llcocc` of v2.1 in Incus,
   which the campaign did not measure (C38). They no longer count there.
2. **v0.3.0 draws the wrong marks of significance** in Figures 5 and 6 (D52).
3. **The README inside v0.3.0 names v0.2.8** as the code to get, because it changed only
   after the release. It now names its own release, and a test compares it with
   `CITATION.cff`. A version DOI exists only after the release, so the README points to
   the concept DOI for it.
4. **The figures of the dissertation needed seven commands**, and the first of them,
   `git archive`, does not work in the copy that Zenodo keeps, which has no Git history.
   `bench/render-dissertation-figures.sh` draws all 36 files, with or without Git.
5. **One figure had only medians behind it.** `second-host-runs.tsv`, in
   `bench/plot/dissertation/`, now has the speed of each of the 120 runs on the second
   host, and `victim-speed.py` computes the table of the figure from them and from the
   archive. The result is the table that was there.
6. **`render-jsa-paper-figures.sh` could write into the data.** It works on links to the
   archive. The commands of the README leave three tables there, and the script then wrote
   over them through the links, with the same numbers. It now only reads the archive, and
   runs with one that is write-protected.
7. **CI did not run the tests of the plotting scripts.** It does now.

**Three figures of the article are clearer.** Figure 3 (`fig_membwproxy.pdf`) had a line
where the misses per second equal the MB/s. Such a line means nothing, and it pressed
all points into a corner. The line is now at 64 bytes per miss, what a miss transfers.
The points lie below it, because on a host `membw_est` counts the read misses of the
cgroup and the reference counts all misses of the host. Figure S4
(`fig_availability.pdf`) had eleven metrics and now has all fifteen, so it also shows
that `nets` of v3.3 is an estimate. Figures 2 and 3 say "reference" and "interval" like
both texts, where they said "ground truth" and "corridor".

No number changes in the figures or in the texts. `v0.3.1` (version DOI
10.5281/zenodo.25686492) supersedes v0.3.0 as the code that both texts cite (D47). The
data stays the record of v0.2.1.

## D55 - What else ran in the first study, and which of its explanations do not hold (2026-12-28)

Every number that the dissertation takes from the SBAC-PAD paper and from its data was
computed again, from the files of v0.1.0 and the campaigns behind them. The values of
the paper are right. Some of its explanations are not, and some of its loads did not run
as the paper says. The campaign was not repeated. `bench/analyze-first-study.py` prints
the numbers of items 1 to 5 from the two archives of v0.1.0, and two tests are new in
`bench/cause-tests/`, on the 2x Xeon Silver 4514Y host.

1. **The harness ran a script next to v0.2, and next to no other variant of the paper.**
   `bench/v0-stall-monitor.sh` looks for signs that SystemTap is about to stall the host.
   It went through the kernel log twice in each of its rounds, and started a shell and a
   `date` for every line. The log had about 8,000 to 8,600 lines. In the overhead runs a
   round took 24 s, of which the script slept for 5, so it was at work 79 % of the time,
   on about one CPU.
   - *CPU time and context switches.* Next to v0.2, the host has 88 s more of CPU time in
     use on the CPU reference and 85 s on the memory reference, and 1.2 and 1.4 million
     more context switches. Nearly all of it is the script. In app10, the host is 50.3 %
     busy while the script sleeps and 52.4 % while it works, and 50.2 % next to v2 on the
     same system (a run before the study). v1.1 is SystemTap as well and ran without the
     script. It adds 3 to 4 s and fewer than 100,000 switches.
   - *Throughput.* The paper gives 4.3 % for the CPU reference, as the cost of the
     SystemTap bridge. `stall-monitor.sh` runs the same load without any profiler, and
     stops the script and lets it go on every 3 s. The load is 2.9 % slower while the
     script works than while it stands still (2.4 to 3.1 % in four runs). At 79 % of the
     time, that is 2.3 of the 4.3 %. The study itself agrees: next to v0.2, that load
     loses 4.3 % in the overhead runs, and 3.1 % in the runs of app10 alone, where the
     script worked 44 % of the time. In the runs before the study (10.5281/zenodo.25722566),
     it loses 4.1 to 4.5 %, at 67 to 78 %. So more than half of the 4.3 % is the script.
     For the memory reference, that is not known. In the test it is 1.2 % slower while the
     script works, but in the study it loses as much at 38 % of the time (1.4 %, app04
     alone) as at 79 % (1.3 %).
   - *What stays.* v2 and v3.2 ran without the script. What SystemTap costs on a network
     load does not come from it either: v1.1 costs as much there as v0.2.

   The script now starts one `date` for each look at the log, and finds the same lines.
   In the test, it takes 2 to 5 s of CPU time in 50 s instead of 42 to 48 s. Whole runs of
   the CPU reference are 2.5 to 2.7 % slower next to the script of the study, and within
   0.2 % of the load alone next to that of now in two runs of three. (In the third, the
   load itself was busy for 1 % less.) The harness still runs it next to v0 and v0.2.

2. **v0.2 and v1.1 lose a sample when SystemTap skips the probe that answers the read.**
   The paper explains the 6.4 % that v0.2 loses with the polling of its helper and with a
   full buffer, and counts 148 stall heartbeats. A sample is read from a procfs file that
   a probe of the script fills in. SystemTap skips a probe that waits too long for the
   variables that the probes share (`MAXTRYLOCK`), and then the read returns nothing. On
   the UDP stream between two namespaces (app12b), v1.1 lacks 84 to 89 of the 90 samples
   of each run, and reports 87 to 104 skipped probes. Two thirds of the samples that v0.2
   loses are of app11 and app12. The 148 are alarms of the script of item 1. It takes
   more than eight processes that wait for a disk as a stall, which is normal for the disk
   loads: 72 of the alarms are in app15, 71 in the disk pair, 4 in app13 and 1 in app14.

3. **The two loads of the network pair (`net_v_net`) stand still next to v0.2.** In all
   12 runs, the host is 86 to 90 % busy until about the time when v0.2 attaches, and almost
   idle afterwards, but for the script of item 1. `netp` of v0.2 reads 5 % there, and 99 %
   for one of these loads alone. Without this pair, the discrimination index of v0.2 is
   +6.2 points for the cache and +0.6 for the CPU, instead of -1.5 and -3.0. *Corrected by
   D57, item 2:* this entry said that v0.2 stops the loads. It does not. The table in
   which the kernel keeps its connections was full.

4. **Most of the correlations with the references say little about the backends.** The
   paper gives, for each variant, the mean r of `cpu`, `blk` and `netp` over its runs,
   and explains the low ones by scope, by saturation, or by traffic that a hook does not
   see. An r within one run needs a load that changes, and most of these do not.
   - `cpu`: in most runs, the busy time of the host has a standard deviation of one point
     or less, and next to v0.2 most of that is the script of item 1. In app01, where it
     changes most (4.5 points), all three variants reach 0.95 to 0.98. The means are 0.24
     for v0.2, 0.54 for v2 and 0.23 for v3.2.
   - `blk`: in app05, app08 and app09, which write in bursts, all three reach 0.80 to
     0.96. In app13 and app14 the disk is busy all the time. There, v2 and v3.2 have an r
     of about 0, and v0.2, which reads 99 every second, has none. The means are 0.70 for
     v0.2, 0.45 for v2 and 0.51 for v3.2.
   - `netp`: the 0.07 of v0.2 comes from 12 runs, 11 of them of a stream that keeps the
     metric at 99.
   - The late credit of D27, item 5, does lower the r of `cpu` in v3.2, which that item
     denied. In app02, its readings go from 27 to 100 % while the host stays between 60
     and 67 %. The r is 0.18 with samples of 1 s, 0.63 with means of 4 s and 0.77 with
     means of 8 s. v2 has 0.94.

5. **The disk of the testbed writes at one of two speeds, in both studies.** Why is not
   known. Nothing in the harness sets it, and it can change within a run.
   - *SBAC-PAD.* app13 and app14 write 2.8 GB/s in all 24 runs of v2, and about 1.2 GB/s
     in all 24 of v3.2 and in 17 of the 24 of v0.2. The disk reference does 2,680
     operations per second in the session of v2, but for its first two rounds, and about
     1,030 in that of v3.2, with or without the profiler. The paper explains the spread of
     this reference by the queue depth. `blk` of v0.2 and v2 reads the same at both
     speeds. `cpu` does not: v0.2 reads 7 % for app13 at the high one, and 2 to 3 % at the
     low one.
   - *JSA.* app13 alone in Docker under v2.1 spends more than half of the time at the low
     speed in 7 of the 12 runs, and none of it next to app05. The effect size of app05 on
     its `blk` is 0.58, and 0.00 among the faster runs. On bare metal under v3.3, 8 of
     the 12 runs alone spend more than a tenth of the time at the low speed, so the disk
     victim does 1.18 times as much work next to app05 as alone.

6. **`netp` of v3.2 was a percentage of the speed of another interface (D27, item 3).**
   On the streams between two namespaces (app11b, app12b and the pair), v2 reads 96 to
   97 % and v3.2 reads 19 %. In `link-speed.sh`, three copies of the v3.2 of that study
   read such a stream at the same time. With the 10 Gbit/s that the interfaces of the
   pair report, it reads 19.2 %, which is what their counters say. With 1 Gbit/s, the
   limit of the pair, it reads 100 %. The copy that found the speed by itself took that
   of a card that the stream does not use.

7. **Six more statements of the paper that its data do not support.**
   - *The small discrimination index of v0.2.* The paper explains it with the polling of
     1 s. All three variants read the occupancy of the cache once per second. v0.2 selects
     its target by the name of the program, and both loads of a pair are stress-ng, so it
     reads them together: 86 % in `cpu_v_cache`, where v2 and v3.2 read 2 % for the victim,
     as they do when it runs alone.
   - *The size of the index.* The victims of the pairs run fewer workers than the loads
     alone. The whole fall of `cpu` in v2 is that: 16 % with eight workers, and 50 % with
     24. About half of the fall of the cache is the choice of the loads for the pairs. The
     sign of the index holds.
   - *`mbw` of v2.* The paper says that it comes from resctrl. All 276 files record the
     memory controllers, which count the whole host, so in a pair it includes the
     antagonist. D39 changed the variant.
   - *The four groups of loads.* The paper says that no variant changes them. They were
     computed on the mean of the three variants. Alone, only v0.2 gives the same four: v2
     and v3.2 set the loopback loads apart from those between two interfaces, which their
     `netp` counts and loopback is not.
   - *The largest metric.* It does not name the target of the load in all 17 loads.
     `llcocc` is the largest one in app06 to app09, in all three variants.
   - *A metric that is not available.* v2 prints `--` for it, not a zero.

*What follows.* No published value changes, and no figure. An overhead run has to count
what the harness starts next to each variant, and not only the variant. A load that is
compared between variants has to be checked first, with its own count of operations or the
bytes that the host moved. The dissertation has these explanations instead of those of
the paper. The JSA article does not use the overhead of the first study, and has item 5
in its supplement.

*Two numbers of earlier records are corrected.* D27, item 5, says so in its place. In D46,
the cache counters of v2.1 alone speed the load up by 7 % (+5 to +9) after the restart,
not by 8 % (+4 to +13).

## D56 - The clock of the processor: what the runs had, what changes it, and an option to hold it (2026-12-28)

The harness sets the CPU frequency governor to `performance` for its runs. This is the
default since 17 May 2026, just before the first published campaign. The logs of the
SBAC-PAD campaigns and the metadata of every part of the JSA data have it. Turbo stayed
on, and no run recorded that. The cycles that the harness counted (`groundtruth.tsv`) show
what the clock did.

1. **With turbo, the clock falls as more CPUs become busy.** On the host of the campaigns
   (base clock 2.1 GHz), the median over the runs of the JSA data on bare metal is:

   | Load | busy CPUs | clock |
   | --- | ---: | ---: |
   | app17 | 8 | 3.50 GHz |
   | app01 | 10 | 3.37 GHz |
   | app05 | 12 | 3.13 GHz |
   | app10, app11 | 16 | 3.03 and 3.01 GHz |
   | app01 next to app05 | 18 | 2.80 GHz |
   | app10 or app11 next to app05 | 28 | 2.39 and 2.40 GHz |

   Between the 12 runs of one case it differs by 1.5 % in the median, app13 left out,
   which hardly uses the CPU.
2. **So a part of what each victim loses next to app05 is the clock.** It falls by 17 to
   21 % for all five. The article says so of the CPU victim. Against the same load alone:

   | Victim | operations per second, v2.1 / v3.3 | clock | operations per cycle |
   | --- | ---: | ---: | ---: |
   | app01, cache | 0.38 / 0.37 | -17 / -17 % | 0.45 / 0.45 |
   | app07, memory | 0.75 / 0.74 | -20 / -21 % | 0.94 / 0.93 |
   | app10, CPU | 0.63 / 0.63 | -21 / -21 % | 0.79 / 0.80 |
   | app11, network | 0.56 / 0.60 | -21 / -20 % | 0.71 / 0.75 |

   `bench/analyze-article-text.py` prints both tables from the archive.

   The loss is real for whoever runs the victim, but it does not all come from the cache
   and the memory. On the 2x Xeon Silver 4514Y host, the clock of these victims does not
   fall on bare metal when app05 starts (-0.2 % at the lowest), so what they lose there
   has no such part.
3. **The clock of that host is steady because its deep idle state is off.** Its processors
   allow 3.4 GHz with up to 8 active cores in a socket, and 2.6 GHz with all 16. A core at
   rest counts as active unless it is in a deep idle state, here C6. The firmware does not
   list C6, so Linux leaves it off. `bench/cause-tests/busy-cores.sh` shows the effect
   (`busy-cores.tsv`), for the CPU load and for the memory load. As the host is, the clock
   is 2.6 GHz with one busy core of a socket and with all 16. With C6 switched on for the
   test, it is 3.4 GHz with one, 3.3 GHz with eight, and 2.6 GHz with 16. With the base
   clock of 2.0 GHz as the limit, it is 2.0 GHz in all of these cases.
4. **Heat does not change the clock of that host.** In 8 minutes of the CPU load on all 64
   CPUs, it is 2.59 GHz in every second, at 73 °C and 133 W per processor at most. In 2
   minutes of vector operations it is the same. The kernel has counted no thermal event
   since the start of the host, on 24 December. Without turbo, the CPU load is 23 %
   slower, as much as the clock, and not steadier.
5. **The speed of the CPU load there changes with the place of its workers.** In 12 runs
   with 24 workers on both threads of 24 cores, 16 of one socket and 8 of the other, the
   clock was 2.59 GHz in every half second, and the speed was not constant. The kernel at
   times puts more than 8 workers on the 8 cores of the second socket and leaves cores of
   the first one idle. Each worker too many costs 4.7 % of the speed of the whole load, up
   to 14 % (r = -0.995 over 378 half seconds). With one thread of each core for the load,
   three runs are within 0.3 %. The campaigns do not have this case: their host had one
   socket.
6. **The tests of `bench/cause-tests/` did not set the governor.** Their readings of 23 to
   26 December (D40, D44, D46, D51 and D53) come from the default of that host,
   `schedutil`. It keeps busy CPUs at the same 2.59 GHz. For the network load of D40 and
   D46 the counts show it: next to v2.1, or to its cache counters alone, the 16 CPUs do
   0.1 to 0.2 % fewer cycles per second, while the load does 7 to 10 % more operations.
   Three more rounds with `performance` agree
   (`cache-misses-performance-governor.tsv`): 6 and 7 % more operations, with 0.1 % fewer
   cycles. The changes in the cache misses lie between those of D40 and D46, and so do
   the misses of the load alone.

*Decision.*
- Turbo stays on by default, so that new runs can be compared with the published ones, and
  because servers run like that.
- `INTP_BENCH_CPU_MAX_KHZ` holds the clock. A limit that the processor keeps with all CPUs
  busy, such as its base clock, makes the clock of a load the same alone and next to an
  aggressor. It is the mode for a comparison that has to tell the cache and the memory from
  the clock. `busy-cores.sh` shows whether a host needs one. That of item 3 does not, as
  long as C6 stays off. The harness puts the old limit back at the end, and ends the run if
  the host does not take it.
- `metadata.txt` now has the state of turbo (`cpu_turbo`), the deepest idle state that is
  on (`cpu_deepest_idle`), the limit (`cpu_max_khz`), and how many slowdowns because of
  heat the CPUs counted during the runs (`cpu_throttle_events`). The harness warns when
  that is not zero.
- A preflight check that ended a run left the governor at `performance`. It is now put back.
- The tests of `bench/cause-tests/` set the governor as the harness does (`clock.sh`), and
  `stall-monitor.sh` gives each worker of the load a core.

## D57 - Why `mbw` of v0.2 is wrong in some runs, and why the network pair stands still (2026-12-28)

Whoever repeats the first study or uses its data has to know two things about the runs of
v0.2. In some of them, `mbw` is a percentage of a wrong bandwidth. And the two loads of the
network pair stand still, which D55 took for an effect of SystemTap. The profiler causes
neither. `bench/analyze-first-study.py` prints the numbers from the archives of v0.1.0.

1. **In some runs, `mbw` is a percentage of a placeholder.** `mbw` is the traffic of the
   memory as a percentage of the bandwidth of the host. The harness asks
   `shared/intp-detect.sh` for this bandwidth again before each run of v0.2.
   - *Cause.* In v0.1.0 to v0.2.2, the script reads the speed of the memory with
     `dmidecode --type 17 | grep -m1 'Configured Memory Speed'`. `grep` leaves at the first
     match. When `dmidecode` still has something to write then, it ends with an error. The
     script runs with `pipefail`, where this error counts for the whole pipeline, so it
     throws away the speed that it has just read. It answers with a placeholder instead:
     42,656 MB/s, two channels of DDR4-2666. The host of the study has 281,600 MB/s. Which
     of the two programs is faster changes from call to call.
   - *How often.* In 3 of the 817 runs of v0.2 in the study. In the runs of May
     (10.5281/zenodo.25722566), in 75 of the 233 of the first set, in 7 and 2 of the 277 of
     the two others, and in 4 of the 504 with HiBench. On the 2x Xeon Silver 4514Y host, the
     script of v0.1.0 gives the placeholder in 35 of 150 calls when the host is idle, and in
     122 of 150 when all CPUs are busy. That of v0.2.2 does so in 40 and 117, and that of
     v0.3.1 in none.
   - *Effect.* `mbw` is 6.6 times too high. In the study, app15 reads 0.63 % instead of
     0.10 % in run 3, and the HiBench job `dfsioe` next to the network-stack load 5.41 %
     instead of 0.82 % in run 2. The CPU reference reads 0 in run 11, as in all others. With
     these three corrected, the figures of the paper and of the dissertation stay the same
     in every pixel, except for differences in Figure 2 of the paper that the eye does not
     see. No correlation of `mbw` between two variants changes by more than 0.003.
   - *How to find such a run.* The helper writes the bandwidth into `profiler.helper.log`,
     here `dram_bw=42656`. Multiply `mbw` of that run by 42,656 and divide it by the
     bandwidth of the others. A reading at its limit of 99 cannot be corrected.
   - *Other variants.* Up to v0.2.2, the helper of v1.1 got no value, and took 281,600 MB/s
     on any host. The C and eBPF variants get one value for a whole campaign, so all of its
     runs have the placeholder or none has. In the JSA campaign, v3.3 had it until 12 June
     (C34), and the analysis corrects that (C39). The same cause is probable there, but no
     file proves it.

   v0.2.3 reads the whole output of `dmidecode` first, so its answer no longer changes from
   call to call. Four defects around it stayed until v0.3.1, and are corrected now:
   - Nothing checked what v0, v0.2 and v1.1 got before each run. C39 made a placeholder an
     error for the other variants only, and a bandwidth given by hand
     (`INTP_BENCH_MEM_BW_MAX_BPS`) did not reach these three. The harness now looks once,
     ends the campaign if it finds only the placeholder, and gives one value to all variants
     and runs.
   - The HiBench script took a placeholder for any variant without a word. It now ends too,
     and `run.json` has the value (`mbw_ceiling_bps`). `run-big-batch.sh` gave a value that
     was set by hand to the HiBench runs and not to the others.
   - On a host whose memory cannot be read, the generators of v0 and v0.2 failed, because
     the text that explains the placeholder had parentheses, which their `eval` cannot read.
   - The generator of v0 takes MB/s for Mbit/s, so `mbw` of v0 would read eight times too
     high. v0 stays as it is, and the harness gives it eight times the value. No archive has
     a run of v0.

2. **The network pair stands still because the kernel drops its connections.** This
   corrects item 3 of D55.
   - *The log of the kernel.* The script of D55, item 1, kept it next to every run of v0.2.
     In the 12 runs of the pair it says `nf_conntrack: table full, dropping packet`, and in
     none of the other 301. The first message comes 16 to 20 s after the start of the load.
     SystemTap loads its module at 18 to 19 s, which made it look like the cause. In 11 of
     the 12 runs, the message comes first.
   - *Why the table is full.* When something on a host asks for it, as Docker does, the
     kernel keeps every connection in a table, and for two minutes after its end. By default
     the table has 262,144 entries. The stress-ng of Ubuntu 22.04 (0.13.12) opens a
     connection for every round of messages. The kernel gives its end of the connection one
     of 14,116 port numbers, the even half of the usual range. So a load with 16 ports to
     connect to leaves up to 225,856 entries, which fit, and the pair, with 24, up to
     338,784, which do not. The kernel then drops each new connection, and both loads wait.
   - *Test.* `connection-table.sh` runs the pair without a profiler on the 2x Xeon Silver
     4514Y host, three times for 60 s. The loads keep the host 63 % busy for 21 s. Then the
     table is full, and they use 1 % of its CPU time, and less than 10 % in 97 % of the
     seconds. When the kernel does not keep their connections, the same loads keep the host
     64 % busy to the end. So does the pair with the stress-ng of Ubuntu 24.04 (0.17.06),
     67 % busy, which leaves fewer than 400 entries. The larger load alone leaves 224,626 to
     224,736. In a virtual machine with 32 CPUs on that host, the pair also ran to the end
     with a table of 1,048,576 entries, and left 285,358 in it after 110 s.
   - *Limits of the test.* It ran on Linux 7.3.8, and not on the 5.15 of the study, whose
     host is gone. The size of the table there is the default, and not a reading. *Added by
     D58:* in virtual machines with the kernels 5.15 and 6.8, the answer is the same.
   - *Why only v0.2.* It is the only variant of the study on Ubuntu 22.04. The others, and
     the JSA campaigns, had stress-ng 0.17.06, which sends thousands of rounds over one
     connection. In the runs of May, the two loads used some of the same ports, and seven of
     the eight workers of one of them ended at the start.
   - *What stays.* All values, and what D55 says about the discrimination index. In this
     pair, v0.2 measured a host at rest, so its rows say nothing about v0.2.
   - *Lost samples.* The rest of the host also hides how many samples v0.2 loses in this
     pair: 4 % in the study, but 55 and 65 % in the second and the third set of May, in
     which the pair ran. Over all loads, v0.2 loses 6.4 % in the study, and 8.0 and 8.7 % in
     these sets, so the first number is too low for a host on which the pair runs.

   The harness now warns before a campaign in which this can happen, and says which setting
   avoids it: `sysctl -w net.netfilter.nf_conntrack_max=1048576`. It does not change the
   setting. After each run it looks into the log of the kernel. A run during which the
   table was full gets the note `connection_table_full` in `run.json` and `index.tsv`, and a
   warning. `metadata.txt` has the size of the table.

3. **Three more scripts could get a wrong answer in the way of item 1.** They look for a
   name with `grep -q` in the output of a program that is still writing.
   - `setup-host-legacy.sh` looks for the headers and the debug symbols of the kernel in
     `dpkg -l`. On a laptop, this finds nothing in 200 of 200 calls, and the summary of the
     script says that they are missing.
   - `setup-spark-hibench.sh` looks for `ssh.service` in `systemctl list-unit-files`, to
     restart it after a change of its keys. This misses it in 166 of 200 calls.
   - `snapshot-vm.sh` looks for a virtual machine that still uses the image that it copies,
     and could miss it.

   All three now read the whole output first.

*For whoever repeats the first study.*
- Take the scripts from this entry on, and not those of v0.1.0 to v0.2.2. If you have runs
  of these, look for `dram_bw=42656`. This shows how often a host loses the speed of its
  memory (5 of 200 on the idle 2x Xeon Silver 4514Y host, and 65 of 200 with all CPUs busy):

  ```bash
  sudo bash -c 'set -o pipefail; n=0; for i in {1..200}; do dmidecode --type 17 | grep -m1 "Configured Memory Speed" >/dev/null || n=$((n + 1)); done; echo "$n of 200"' 2>/dev/null
  ```

- On Ubuntu 22.04 with Docker, make the table larger before the campaign (item 2).
- Look for `connection_table_full` in `index.tsv`, and repeat those runs.

## D58 - The variants of today on the two kernels of the first study (2026-12-28)

SystemTap does not work on the kernel 7.3.8 of the 2x Xeon Silver 4514Y host, and the host
of the first study is gone. So what D27 corrected in v1 and v1.1 had never run, and the
test of D57, item 2, had not run on the kernel of the study. An Ubuntu 22.04 with both
kernels of the study, 5.15.0-177 and 6.8.0-111, now runs in virtual machines on that host.
It has the SystemTap of the study (5.2, from source) and the stress-ng of its v0.2 runs
(0.13.12).

1. **v0 does not compile on kernel 5.15.** The compiler stops at the two lines that read
   `cqm_rmid`, a field that Linux 4.14 removed. Several files knew this, and others named
   6.6, 6.7 or 6.8 as the limit: the quick start, the README of v0.2, and the harness and
   the preflight, which both let v0 run on 5.15. They now say 4.13. On Ubuntu 22.04, v0.2
   stands for v0, as in the study. `variants/v0-stap-2022/` is frozen, with its README, which
   still says that the study measures v0 on 5.15.

2. **The CPU time of a program with several threads is right in v1 and v1.1 (D27, item 5).**
   A program keeps four threads busy, each on a CPU of its own, on a machine with eight. The
   right value of `cpu` is 50.

   | Variant | Kernel | Before D27 | Now |
   | --- | --- | --- | --- |
   | v1 | 5.15 | 12 | 50 |
   | v1.1 | 5.15 | 12 | 50 |
   | v1.1 | 6.8 | 12 | 50 |

   The old versions count one of the four threads. This is the defect behind `cpu` of v1.1 in
   the HiBench runs of the SBAC-PAD tree, 14.8 where v2 reads 30.4.
   v0.2 is not affected. It reads 55 here, because it counts ticks of the clock, and the
   idle CPUs of a virtual machine lose some of them. On the host of the study it reads 49
   where the right value is 50 (app10).

3. **The network pair also stands still on the kernels of the study (D57, item 2).**
   `connection-table.sh` ran three times for 60 s in a virtual machine with 32 CPUs, without
   a profiler, and with the table of the default size:

   | Kernel | Case | Full after, s | Host busy before, % | and after, % | Seconds below 10 % after it |
   | --- | --- | --- | --- | --- | --- |
   | 5.15.0-177 | the pair | 28, 29, 28 | 92 | 9 to 12 | 82 to 83 % |
   | 5.15.0-177 | the pair, connections not kept | never | 92 | -- | -- |
   | 5.15.0-177 | the larger load alone | never | 85 | -- | -- |
   | 6.8.0-111 | the pair | 46, 46, 46 | 91 | 43 to 47 | 23 to 31 % |
   | 6.8.0-111 | the pair, connections not kept | never | 92 | -- | -- |
   | 6.8.0-111 | the larger load alone | never | 83 | -- | -- |

   So the cause in D57 also holds on the kernel of the study. The table fills later here than
   in the study (16 to 20 s), whose host had 48 CPUs. On 6.8, it fills so late that the runs
   end soon after. The last case of the test, with the stress-ng of Ubuntu 24.04, needs a
   newer C library than Ubuntu 22.04 has. The test now says so and ends; before, it went on
   and measured nothing. The rows are in
   `bench/cause-tests/readings/connection-table-kernels.tsv`.

4. **What builds on Ubuntu 22.04.** v2 and v2.1 build with its own packages, and read 50 for
   the program of item 2 on both kernels. v3, v3.2 and v3.3 do not build. They need libbpf 0.8,
   and v3.3 needs 1.0, which its README did not say. Ubuntu 22.04 has 0.5.

5. **Three defects on the way to repeat the leg of Ubuntu 22.04.** A short campaign with v0,
   v0.2, v2 and v2.1 ran on kernel 5.15, after `setup-host-legacy.sh` and the preflight.
   - *The harness ended at its start, without a word, on a host that does not count the heat
     events of its CPUs.* A virtual machine does not, nor does a processor of AMD or ARM. The
     defect came with D56 and is in no release. There was a test for such a host, but it ran
     the functions without the options of the harness, under which a failed command ends it.
   - *The first run of v0.2 had no sample.* A run waits 30 s for the module of SystemTap.
     The first time, SystemTap reads 750 MB of debug symbols from the disk, which took 32 s
     here. The harness now compiles the scripts in its build stage, before any load runs.
   - *The last line of `setup-host-legacy.sh` named an option that the preflight does not
     have*, and v0 instead of v0.2.

6. **`nets` of the SystemTap variants is in seconds.** It adds up time in whole seconds and
   does not divide by the interval, as the script of 2022 does. An iperf3 over loopback keeps
   the CPUs in the network softirqs for 0.24 s of each second on 6.8, and v2 reads 22 %. Next
   to v1.1 it is 0.48 s, and v1.1 reads 0. On 5.15, v2 reads 19 %, and v0.2 reads 0 while the
   CPUs spend 0.39 s. This stays as it is, because these variants keep the output of the
   script of 2022.

*Limits.* A virtual machine has no RDT and no counters of the memory controllers. So `mbw` and
`llcocc` of v0.2 and v1.1 are not tested here, and their overhead is not either. v0.1, v0.2 and
v1 need the debug symbols of the kernel, which were there only for 5.15. The tests of items
2, 4 and 6 are short and ran once.

*Effect on the archives:* none.

## D59 - `membw_est` of a cgroup goes by a clock, and intp has the same code (2026-12-28)

`membw_est` of a cgroup could be far too high in v2.1 and v3.3, without a warning. Only
v0.3.0 and v0.3.1 have the defect, since D45 made the counters go by their time. `intp`
0.12.0 has it too. It was found there, and the correction is the one of `intp` 0.13.0.

**The cause.** When there are more events than counters, the kernel lets the events take
turns, and tells for how long each one was enabled and for how long it really counted. The
variants divide one by the other to estimate what a counter missed. For the counters of a
cgroup, the first time should stand still while the cgroup is not on the CPU. But the kernel
can go on with it on a CPU that the cgroup has left. The variants then took a time in which
nothing ran for one in which the counter waited for its turn, and estimated misses that
never happened. When the kernel does this is not known: a program that only watches those
times did not see it. `llcmr` is a ratio of two counts with the same error, and is right.

**The correction.** A software clock of the kernel, opened for the same cgroup on each CPU,
says for how long the cgroup ran there, and takes the place of the first time. In v3.3 this
takes one more counter for each CPU, as in v2.1, and only with `--portable-metrics`. Where
the clock cannot be opened, `membw_est` has no value and `llcmr` goes on. The counters of
the whole host and of processes do not have the defect and stay as they were.

**What was measured.** Six threads that read 64 MB each at random, on the 2x Xeon Silver
4514Y host (kernel 7.3.8), four samples of 1 s each, in GB/s. The misses of the whole host,
which has no other load, are the reference: 2.9 to 3.0.

| What else counts the cgroup | v2.1, v0.3.1 | v3.3, v0.3.1 | both, now |
| --- | --- | --- | --- |
| nothing | 29.52, 3.49, 3.49, 3.49 | 2.99, 2.99, 4.48, 3.49 | 2.99 in all |
| `perf stat -I 100 -G`, one event | 3.49 in all | 3.49, 2.99, 2.98, 2.99 | 2.97 to 2.99 |
| the same with two events, so that they take turns | 9.11 to 9.81 | 9.11 to 9.80 | 2.97 to 2.98 |

How often it happens changes from run to run. With 16 threads that work for 5 ms and sleep
for 45 ms, `main` of `intp` read 1.6 times the right value alone, and 19 times next to
`perf stat` with two events.

**The published data.** Not affected. The campaigns ran v0.2.0, whose v2.1 did not scale its
counts and whose v3.3 sampled the events (D38). The readings of `bench/cause-tests/` that
came from the later code do not show it: next to the misses of the socket, `membw_est` of the
versions that scale is the same as that of v0.2.8, or lower. Where these tests count a cgroup
with `perf stat`, which divides the same two times, the events never had to wait.

**In step with `intp`.** `intp` 0.13.0 moves its pin from v0.2.6 to v0.3.2 (its ADR-0022).
Without comments, layout and names, the code of both that reads the counters and makes the
values from them is the same, this correction included. The BPF programs of v3.3 and of
`intp` are identical.

**Tests.** `test-perfev-set` (v2.1) has counters whose time goes on without the cgroup, and
`test-hardware` (v3, v3.2 and v3.3) checks which reading takes the clock. Both fail without
the correction.

## D60 - v0.3.2: the code that both texts cite (2026-12-28)

Both texts cite v0.3.1 (D54). They need a later release, for two reasons.

- **They quote what came after it.** The dissertation has the tests `stall-monitor`,
  `link-speed`, `busy-cores` and `connection-table`, and the article the clock of the
  processor and the cause of the pair of network loads that stops (D55 to D58). A reader
  should find all of it in the release that is cited.
- **`membw_est` can read too high in v0.3.1** when its target is a cgroup (D59). It is one of
  the metrics that the article adds, and somebody who runs the cited code on another host
  would get wrong values without a warning.

v0.3.2 (version DOI 10.5281/zenodo.25733183) supersedes v0.3.1 as the code that both texts
cite. No script that draws a figure has changed. From the public files, the two commands of
D54 give the same figures as before, pixel by pixel. No number in the texts changes. The
data stays the record of v0.2.1.

**A test that failed by chance.** `test-lost-events.sh` of v3 stopped the profiler for one
second, in which two pairs of processes had to fill its buffer of 1 MiB. That takes 21,845
changes from one process to another. On four CPUs of the 2x Xeon Silver 4514Y host there
were 279 per second, since a process with a CPU of its own hardly ever waits for the other.
The test failed there in one of three runs, and once in the CI. The two processes of a pair
now share a CPU, and the profiler stays stopped until the buffer must be full. The test
passes 20 times out of 20 there, on 64, 4, 2 and 1 CPU, and still fails when the warning is
missing. The profiler was right, and did not change.

## D61 - The graphical abstract says what the article says (2026-12-28)

The journal takes a picture that sums up the article, next to it and not in it. The one of D21
had three problems by now:

- **Its words are not those of the article.** It spoke of canonical, hardware-backed and
  portable metrics, which D22 replaced.
- **It showed a table, and not the subject.** A reader who does not know the profiler could
  not see that two applications share a server, nor what changes in a container or a virtual
  machine.
- **It was hard to read at the size of the journal**, 500 x 200 pixels. Its smaller text was
  below 6 pt at 13 cm.

`bench/plot/plot-graphical-abstract-jsa.py` now draws three servers from left to right: bare
metal, containers, and virtual machines. Each has an application, its neighbor, what they
share, and the place of the profiler. Under it there is one square per metric, and a line with
the finding. No text is smaller than 6.9 pt at 13 cm, and the font is Arial, or Liberation Sans
with the same widths.

**The squares still come from the data.** They no longer tell apart what is read directly, from
an estimate, or not at all. A square is full when the metric comes from the same kind of source
as on bare metal, and empty otherwise. So `nets` of v3.3, an estimate everywhere, is no loss,
and `llcocc` in the KVM guest is one, since only the estimate of v2.1 is left. All eight
complementary metrics are there now: `psp` and `idle_preempt` were missing. A variant counts
for the metrics that it reads on bare metal, because `idle_preempt` is from v3.3 alone. On this
data the containers keep 15 of 15 metrics and the KVM guest 13; `mbw` and `llcocc` are lost.

The name, the arguments and the size of the output are the same.

*Effect on the archives:* none. The article and the dissertation do not have this picture.

## D62 - What the archive says about the claims of the article (2026-12-29)

A critical reading of the JSA draft asked for numbers that the archive has and the article did
not give. `bench/analyze-validity.py` computes them, without a new run. Its answers:

- **Do containers read what bare metal reads?** The article only said that no large difference
  was found. A test of equivalence asks more: the 90 % interval of the ratio of the medians has to
  lie within 0.8 to 1.25 (two one-sided tests at 5 %). Of 392 readings, 378 were measured, and 191
  of them are at least 5 points on bare metal. There, 174 are equivalent, 9 undecided and 8
  different. The 8 belong to app11, whose misses fall on the host's own counters too. Of the other
  187 readings, none changes by more than 2 points.
- **Do the metrics order the loads as their reference?** The article counted every load once per
  environment, 70 points for seven loads. With the load as the unit, rho is 0.82 for `llcmr` and
  0.75 (v2.1) and 0.86 (v3.3) for `membw_est`, and in the VM 0.94 to 1.00. The earlier set of 864
  runs gives 0.90 to 1.00. The intervals are wide, as seven loads allow: 0.35 to 1.00 for `llcmr`,
  0.37 to 1.00 for `membw_est` under v3.3, and -0.06 to 1.00 under v2.1, which includes zero. They
  count all ways to draw the loads again. The p-values come from all orders of the loads: the usual
  approximation gives 0.023 where the exact value is 0.034.
- **How much of the bandwidth does `membw_est` read?** 5 % of `mbw` for app05 and 1 to 32 % for
  the others, on bare metal and in the same runs. Both order the loads alike.
- **What changes in the VM?** `llcmr` reacts in all five victims, `membw_est` in four. `schedlat`
  and `psi_io` say how the cache and the disk victim suffer. The memory victim loses workers for
  lack of memory, 20 per run alone and 13 next to the aggressor, which no text said.
- **Can the order of the runs explain the changes?** The repetitions of a cell follow each other,
  and a victim alone was measured 4 to 71 hours before its pair. The loads that v2.1 ran twice, 37
  to 51 hours apart, agree in 180 of 190 readings, and 39 of 40 significant changes next to the
  aggressor are larger than the change between the two dates. In the VM, an earlier set of the
  same victims (8 June, six repetitions, 96 GiB per guest, no CPU pinning) ran the pairs three
  hours after the victims alone, and has the same changes: `llcmr` +3.5 to +33 points and -3 for
  the disk victim; `membw_est` +3.1 to +5.5 GB/s for the cache and network victims, +0.3 to +0.4
  for the CPU and disk victims, and -5.1 for the memory victim.
- **Do the workers that the kernel kills explain what the memory victim reads?** No. The one run
  next to the aggressor without a kill reads 16.7 GB/s, the median of its group, and the runs alone
  with 5 or 6 kills instead of 20 read 22.4 and 22.3 against 23.4.
- **How many tests?** 626, of which 419 are significant and 387 stay so after Bonferroni.
- **Did the counters of the reference take turns?** No: 1,775,244 readings of `perf stat`, all of
  them over the whole interval.

**One rule for the reliability levels.** `llcmr` was rank-based with rho 0.66, `membw_est`
descriptive with 0.81 to 0.94, and `schedlat`, `psp` and `idle_preempt` rank-based without any
reference. `CLAIM_CLASS` now follows one rule: a metric is rank-based when it has a reference and
rho is at least 0.6 over the loads, under both variants, in every set that has the reference and
runs synthetic loads alone. `llcmr` and `membw_est` are; the other three are descriptive. The real
applications are outside the rule: over the five of them, `membw_est` against the misses of the
host has rho 0.40 outside the VM, because web-search moves 17 to 19 GB/s by RDT and reads 0.2.

*Effect on the archives:* none. The class column of `cross-deployment.tsv` and the figure of the
reliability levels change.

## D63 - Neighbors of several kinds, the loss of the victim, and the cost outside bare metal (2026-12-29)

*This entry was written before the runs. Their results are in a later entry.*

D62 shows what the archive cannot say. In the VM, every victim had the same neighbor, so the
runs do not tell how often a metric changes next to a harmless one. The operations that the
victims completed there were not kept. And the cost of the profilers was measured three times
per point, on bare metal only. The first host is gone, so the questions go to the 2x Xeon
Silver 4514Y host.

**Neighbors (`--stage neighbors`).** The five victims of W5, each alone (`none`) and next to a
VM that runs only its kernel (`idle`), one that keeps its 16 CPUs busy and hardly uses memory
(`cpu`), and three that use memory bandwidth (`membw1`, `membw3`, and `app05_membw`, the
aggressor of W5). Victim and neighbor share the cache and the memory of one socket and no core;
the profiler of the host's counters and all services run on the other socket. In every round each
cell runs once, in a new random order; ten rounds in the VM, eight on bare metal without `idle`.
60 s per run, one sample per second, both variants. New next to W5:

- the log of stress-ng comes back from the guest, so the loss of the victim is measured inside the
  VM, and all of it next to the neighbor, whose load starts first;
- RDT counts on the host the traffic and the cache of each VM, a reference for `membw_est` in the
  VM that does not come from the same events;
- app07 asks for memory that the guest has.

**Cost (`--stage overhead`).** Four loads (CPU, streaming, disk, and now network), without a
profiler and with each variant, on bare metal, in Docker and in the VM, 60 s, twelve rounds.

**What will count as what.** Fixed now:

1. The *loss* of a victim next to a neighbor is 1 minus the ratio of its median operations per
   second to those next to `idle` (on bare metal, to those alone). It is *harmed* when the 95 %
   bootstrap interval of the loss lies above 5 %, and *unharmed* when it lies below 5 %. Between
   them nothing is claimed.
2. A metric *reacts* when its readings differ from those next to `idle` (Mann-Whitney,
   Benjamini-Hochberg at 5 % over the metrics of a victim, neighbor and variant).
3. A reaction in a harmed victim is a hit, and one in an unharmed victim a false alarm. `none`
   against `idle` is a check of the method: nothing should react there.
4. The question is not whether the complementary metrics react, but whether they tell more than
   `llcmr`, which IntP already had: hits and false alarms of each metric, and whether the size of
   its change follows the loss (Spearman's rho over the victims and neighbors).
5. The cost is the ratio of the throughput with and without the profiler in the same round. The
   article gives the median and the 95 % interval over the rounds, and the interval is what counts.

A run counts when it has 55 samples and the operations of the victim. One that fails is repeated
in its round, and nothing else is left out. The script of the analysis is tested on made-up data
before it reads a run. Fewer than six complete rounds are not used. If the answer is that the
complementary metrics tell no more than `llcmr`, the article says so.

**What a short test changed before the runs (29 December).** One run of 20 s per kind of cell
ended without an error, and its data showed four defects of the harness. They are corrected, and
the criteria above stay as they were:

- *The disk of a guest was in memory.* Its image was in `/tmp`, a tmpfs on this host: the disk
  victim of the VM ran at full speed while the disk of the host wrote 0 MB. The image now lies in
  the work directory, on the same filesystem as the files of the other environments (C43), and
  `run.json` names this filesystem. The archive is not affected: there, the disk of the first host
  worked during the same runs. The repetition of W5 on this host (15 December) is: its 12 runs of
  the disk victim in the VM wrote 0 MB, against about 1 GB per sample in the 24 on bare metal and
  in Docker (`groundtruth.tsv` has 2.2, because that release counted the partition and its disk),
  so they say nothing about a disk.
- *The memory victim still lost its workers.* What fills the memory is not the size of the
  allocations but their number, 65536 per worker: with 2 GB instead of 16 GB the kernel killed 23
  workers in 25 s, against 7. With the allocations of W5 and `--malloc-max 8192`, the load peaks at
  16 GB, no worker dies, and the traffic is no smaller (34 against 29 GB/s).
  W5 has the same limit outside the VM. At 2 GiB for every 1,000 allocations that each worker may
  keep, the load wants about 129 GiB, and the first host gave it 83 GiB and 8 GiB of swap (C43), so the kernel most
  likely killed workers there on the host as well, which the archive does not record. The kernel
  log of 15 December on this host does: on bare metal, a median of 13 per run alone, 7 next to the
  aggressor on the same socket, and 14 with the aggressor on the other. In the last case the
  victim keeps its speed, so the kills do not explain the 44 % that it loses in the second.
- *The cost in Docker had no throughput.* `docker run -d` prints the id of the container, and the
  log of the load went away with it. The harness now follows the log.
- *Going on with a campaign started the neighbor of every pair that was done*, which cost its boot
  and replaced the log of the first one.

**What a review changed before the runs (29 December).** The harness, the comparisons and the
analysis were reviewed, and the campaign was simulated. What this showed is corrected, again
without a change of the criteria:

- *The loads of bare metal could use the memory of both sockets.* stress-ng multiplies the size of
  the cache by the memory nodes that a process may use, so app01 had a buffer of 60 MB for a cache
  of 30, missed half of its accesses alone, and missed fewer next to the aggressor. The loads now
  get the node of their CPUs (`INTP_BENCH_MEMS=0`). The runs of 15 December on bare metal and in
  containers have the larger buffer. In a guest, and on the first host, there is one node.
- *The guests were not quiet.* Every boot fetched the lists of packages for 10 to 25 s, over the
  start of the load, and about one guest in thirty started an upgrade
  (`INTP_BENCH_VM_PACKAGES=0`).
- *The cost was diluted.* The load ran for 65 s and the profiler for 60 of them. It now runs with
  the load from the start. On bare metal the harness tells it the cgroup of the load, because the
  load enters it a moment after its start. A run whose profiler did not work to the end does not
  count; it would read as a cost of zero.
- *The harness and the counters of the host ran on any CPU*, and now on the other socket, as this
  entry says.
- *A neighbor whose load never started was not noticed.* Such a run does not count, and is
  repeated.
- *One failure could end the campaign or pass unnoticed.* A copy out of a guest that fails, a guest
  that ends only with SIGKILL, and one that stalls no longer stop the harness, and a run that was
  cut short, which has no `run.json`, runs again. A rehearsal with stand-ins for the VMs, the
  containers and the loads ends with every run in its place in each of these cases.
- *The analysis* used cells of three rounds, left out `mbw` and `llcocc` on bare metal, where they
  are measured, and compared the median second of loads that work in bursts. It now asks for the
  six rounds of this entry, has every metric that exists in an environment, tests exactly also
  with ties, compares the traffic of whole runs, and lists what it leaves out. Next to each rho it
  prints the range that rho takes when no reading changes, which is not centered on 0: the victims
  that lose most can also be the ones whose readings vary most.

With six rounds, a metric that alone reacts reaches 5 % (q = 0.03) only when none of its runs
overlaps with the others, so the ten rounds matter. With a spread of 5 % between runs, as the
cache victim has on this host, a victim without a loss stays undecided in half of the cases even
with ten.

**What a review of the draft added to the analysis (29 December).** The text of the article was
written while the runs were going on, and it was reviewed before any run was read. The
criteria above stay as they are. The script now also prints:

- the count of hits and false alarms with a Bonferroni correction, and with harm from 3 % and from
  10 %. Benjamini-Hochberg lets a metric react more easily where other metrics react, and these are
  mostly the harmed pairs, so it can favor hits over false alarms. If the count changes with the
  other rules, the article says so;
- what the metrics of waiting and of preemption say in the pairs in which `llcmr` is wrong, which is
  what question 4 asks, and whether the last check of the article's procedure finds the harmed pairs;
- the correlation of `membw_est` with the traffic that RDT counts, over the five victims, as in the
  rest of the article, and within each victim. The pairs of one victim are not independent;
- the clock of the busy CPUs in each run, the share of the traffic of a VM that goes to the memory
  of its processor, the readings that are at the end of their scale before a neighbor comes, and
  the CPU time of the profilers. The VMs are bound to CPUs and not to memory, and outside the VM the
  profiler runs on the other processor, so its own CPU time costs the load nothing there.

The order is random within an environment. The environments follow each other in blocks of rounds,
so a difference between two of them is not protected against a slow change of the host.

**Names in the article (29 December, before any run was read).** The article uses the terms of the
literature for what this entry defines, with the same limits and tests. A pair is a *case*; a harmed
pair is a *degraded* case, an unharmed one is *not degraded*, and between them it is *inconclusive*.
A metric that reacts *responds*; a hit is a *true positive*, and a false alarm a *false positive*. The
loss is the *throughput loss*, a loaded neighbor a *colocated workload*, and the stage `neighbors` the
*second colocation set*. `bench/analyze-neighbors.py` prints these names since the same day.

## D64 - A script for every number of the article (2026-12-29)

Section 5.5 of the JSA article said that scripted analyses produce all results except one count.
A check of the article and its supplement looked for the command that prints each
measured number, about 940 in all. 50 had none, 11 differed from what the script prints, and
three errors were behind them:

- *The MB of stress-ng has 2^20 bytes.* A round of STREAM reads 12 bytes per floating-point
  operation, and the log lines give 1.048576 between the two. `mbw` counts 10^9. Table S4 divided
  one by the other, so its ratios were 5 % too high: v3.2 reads 0.96 of the reference on app04 and
  1.06 on app05, not 1.00 and 1.13. In Section 7.4 the rate is 129 to 133 GB/s, not 123 to 127.
- *The earlier reference sets also have runs of the wrong target* (C42): 2 of the 250 and 16 of the
  864. `provenance/excluded-runs.tsv` lists them now. The lowest ratio of `cpu` to the host's own
  count is 0.93 in the 250 runs, not 0.90, so the largest deviation in both sets is 9 %, not 10 %.
  No correlation and no interval changes at two decimals.
- *in-memory-analytics (app21) starts again about every 15 s.* The supplement said that no workload
  does. Single samples of its `llcocc` are low, and the medians that the article uses are not.

The numbers without a script now have one, in the script that prints their neighbors, and the
readings of the second host that the article quotes are in `bench/cause-tests/readings/`. What is
still made by hand is the class count inside the VM.

A second check compared each of these scripts with the article. The numbers stand, and some
sentences needed more care: which loads a range covers, and whether a value is a mean or a median.
One unit was not exact. `perf stat` reads the counters of the host every 1.003 to 1.006 s, and its
counts were taken as counts per second. The misses of the streaming load are 84.3 to 86.4 GB/s, not
84.7 to 86.7, and `membw_est` in the VM is 0.84 to 0.99 of them, not 0.83 to 0.98.

On the same day, the detailed list of the corrections, their effect on the conference paper (with the
two tables that were S4 and S5) and the list of releases moved from the supplement of the article to
[docs/ARTICLE-CORRECTIONS.md](docs/ARTICLE-CORRECTIONS.md). The supplement keeps the table and one
paragraph per subject, and Section S8 there is now S7.

## D65 - Does the release of the profiler change its cost? (2026-12-29)

*This entry was written before the runs. Their results are in a later entry.*

The cost of the profilers was measured in June on the first host, with the v2.1 of v0.2.0 and a
v3.3 built from commit 607e868. This v3.3 differs from that of v0.2.0 in one line of code, a wake-up
at every cache sample (D11). D63 takes the cost with the variants of v0.3.2 on the 2x Xeon Silver
4514Y host. Between the two, the processor, the kernel, the profilers and the way of measuring
changed: in June, `perf stat` ran in every arm, the profiler covered 90 of the 100 s of the load,
load and profiler shared the one socket, and there was no network load. The first host is gone. What can
still be measured is the part of the profilers: the programs of June and those of today on the same host.

What changed in the profilers since then:

- v3.3 counts the cache events instead of sampling them, with up to four counters per CPU instead of
  two, takes the CPU time from another tracepoint, follows more steps of a block request, and
  counts the packets of the loopback interface;
- v2.1 reads the scheduling delay and the preemptions of every thread of the load in each sample, where
  that of June read one thread per process;
- both look at the RDT group in every sample instead of every fifth.

**Design.** Bare metal, the four loads of D63, 60 s each. In every round each load runs five times,
in a new random order: without a profiler, and with v2.1 and v3.3 of today and of June
(`--overhead-release June=CHECKOUT`). Twelve rounds, one sample per second, the CPUs and the memory
of D63. All four are built with the same compiler. A short run checks first that
the profilers of June still load on this kernel and read something: `cpu` of the CPU load, `mbw` of the
streaming load, `blk` of the disk load, and `netp` or `nets` of the network load.

**What will count as what.** The *difference* is the cost of v0.3.2 minus the cost of the June program in the same
round, in percentage points of the throughput without a profiler, for each variant and load: the median
over the rounds and its 95 % bootstrap interval.

1. The two programs have *the same cost* when the whole interval lies within 1 point of zero.
2. They have *another cost* when the interval leaves out zero and does not lie within 1 point of it.
3. Otherwise nothing is claimed. This is likely for the disk load, whose throughput changes most from
   run to run.

There are eight comparisons, so an interval may leave out zero by chance (0.4 of them on average).
Fewer than six complete rounds are not used.

**Limits.** The runs tell whether the programs matter. They do not separate the processor, the kernel and
the way of measuring, and they do not cover Docker or the VM. Every process of the four loads has one
thread, so they do not say what reading every thread costs in a load with many. The v3.3 of June samples,
and the kernel lowers its limit of samples per second by itself when the interrupts take long, which
changes what this program does. The queue writes the limit down every minute and puts it back at the end,
and the entry with the results says how far it fell.

## D66 - Runs without a target in the reference set of 250 runs (2026-12-29)

In 75 of the 250 runs of 3 June 2026 (`dev-runs/container-solo-5cls-r2`), v2.1 measured the whole
system: the harness of that day gave it no target in Docker, Podman and k3s, and the first line of its
output says `scope=system-wide`. Its `cpu` came from `/proc/stat`, the source of the reference itself,
and its `llcmr` from the cache events of CPU 0. The JSA article used this set as evidence that `cpu`
and `llcmr` of a container are right, which these runs cannot show. The v3.3 of the same set always
had a cgroup.

- `provenance/excluded-runs.tsv` lists the 75 runs under a new rule, `target-system-wide`, and
  `bench/check-excluded-runs.py` checks the rule against the data. In the other eight sets that the
  article uses, no run matches it.
- *What changes.* `cpu` against the host: 88 combinations instead of 100, with the same range of 0.91
  to 1.02. `llcmr` of v2.1 in this set: Spearman's rho over the five loads is 0.90 (0.11 to 1.00) instead
  of 0.70 (-0.87 to 1.00), so the range over the two earlier sets is 0.82 to 0.94 instead of 0.70 to
  0.94. The 90th percentile of the variation between the runs of a combination is 0.083 instead of
  0.087. Figure 2 has 12 points less. No reliability level changes.
- *Two other points of the archive that the article did not say.* CloudSuite and DeathStarBench ran in
  Docker Compose in the runs labeled bare metal too (`notes=compose_on_host` in `run.json`), so for them
  the two labels stand for one configuration. And `blk` of v2.1 in the VM is the busy time of the disks
  only for the synthetic loads; for the applications it comes from the `io.stat` of their cgroup.

The first study has the same kind of runs in its HiBench part, on purpose: `run-hibench-subset.sh` gives
no variant a target. The paper says that they attach to the driver process.
[docs/ARTICLE-CORRECTIONS.md](docs/ARTICLE-CORRECTIONS.md), part 2, now says what these runs measured and
what the idle host and the duration of the jobs add to them.

## D67 - What a review of the dissertation found in the first study (2026-12-29)

The dissertation was checked against the public data, the code and the cited sources. Most of what the
check found is about its text. The points below are about the SBAC-PAD paper or this repository.
`bench/analyze-first-study.py` prints the numbers, from the archive of v0.1.0 and, for item 4, from the
package of May 2026 (10.5281/zenodo.25722566). No published value changes.

1. *Agreement.* r between v2 and v3.2 is 0.91 over the 119 means of the loads alone, and 0.90 to 1.00 for
   each metric alone. In 52 of the means both variants read almost zero, because a load uses only some of
   the resources. Without them, r is 0.85.
2. *`cpu` of v0.2 in the two loads over loopback* is 13.2 and 8.4 %. stress-ng reports 46.7 and 41.5 % for
   its own workers in these runs, and the host is 45 and 39 % busy. So a probe for each packet, which slows
   the load, explains only a part of the distance to v2 (62.5 and 63.0 %). The rest is CPU time that v0.2
   does not record. The cause is not known.
3. *Context switches.* The paper says that `vmstat` on the same runs confirms the count of v3.2. The
   overhead runs have no `vmstat` file. Only the auxiliary runs have one, and their loads are others (48
   CPU-bound, 48 streaming or 4 disk workers). The overhead runs have a second event of `perf stat`,
   `context-switches`, which the eBPF program does not hide: 26, 30 and 4 % more switches under v3.2, and
   31, 25 and 1 % under v2, which loads nothing into the kernel.
4. *HiBench jobs that failed.* In the runs of May 9 to 12, before the study, terasort, wordcount and kmeans
   failed in every run of v1.1, v2, v3 and v3.1, which are 1,008 of 2,016 runs. The first two had no input,
   and the third ran out of memory. The harness of that week wrote `"status":"ok"` for them. Since May 17 it
   writes `spark_failed` and repeats the run, and no run of the paper failed. Two figures of the
   dissertation read the means of these runs, and their captions say so. The description of the package
   says it too, since December 29.
5. *The seconds before a HiBench job.* The harness starts the profiler 15 s before each job. These samples
   are 35 to 37 % of all, `cpu` is almost 0 in them, and the means of the paper include them: under v2,
   `cpu` of HiBench alone is 19.2 %, and 32.9 % after the start of the job. The agreement does not depend
   on them: r between v2 and v3.2 is 0.98 with them and 0.97 without.
6. *Kernels.* The errors of the kernel under the SystemTap scripts that create counters in a probe (v0.1 and
   the first v1) are recorded for 6.8 only, and no log is kept. On 5.15, v0 does not compile (D58). v2
   needs 4.14 for `llcocc`: `resctrl` came with 4.10, but its monitoring groups with 4.14. v1.1 needs the
   headers of the kernel but not its debug symbols, because it has no probe on a function of the kernel. It
   ran without them in D58. v3.1 measures the whole host in every metric but `mbw` and `llcocc`.

*What changed here.* The script and its tests, part 2 of
[docs/ARTICLE-CORRECTIONS.md](docs/ARTICLE-CORRECTIONS.md), the README of the exploratory runs, the notes of
v0.2, and what each variant needs in `README.md`, `VERSIONS.md`, `docs/HARDWARE-COMPATIBILITY.md`,
`docs/PORTABILITY-ROADMAP.md`, `docs/VARIANT-COMPARISON.md` and the notes of v2 and v2.1.

## D68 - The rule of the reliability levels counts the real applications (2026-12-30)

*This entry was written before any run of D63 was read.*

D62 gave the levels one rule and left the real applications out of it: a metric was rank-based
when rho was at least 0.6 over the loads, under both variants, in every set that has the
reference and runs synthetic loads alone. Only `membw_est` gained from this exception. Over the
five real applications it has rho 0.40 against the misses of the host (exact p 0.52) and 0.26
against `mbw`, where v3.3 measured it, and over the seven synthetic loads of the
cross-environment set the interval of v2.1 reaches below zero (0.75, -0.06 to 1.00, exact p
0.066). A second review of the article pointed at the exception.

**The rule without the exception.** A metric is rank-based when rho is at least 0.6 over the
loads, under both variants, in every set that has the reference and in which the loads run
alone. `llcmr` stays rank-based: over the real applications it has rho 0.70 under both variants
on the host and 0.97 in the VM (`bench/analyze-validity.py --only rank`). `membw_est` is
descriptive again, as before D62.

The threshold stays where it is. With five to seven loads few correlations are significant:
`llcmr` itself is not over the five real applications on the host (exact p 0.23). The article
says that the intervals are wide. A test of significance would be a second change of the rule
after the data.

**The two references of `membw_est` give the same rho.** The misses of the host and `mbw` of the
cgroup put the seven loads of the cross-environment set in the same order under each variant,
so 0.75 and 0.86 come out against both. The two are computed apart.

**What the runs of D63 will be asked.** They have the first reference for `membw_est` in a VM
that does not come from the same events: the traffic that RDT counts on the host for each VM.
The comparison is the one of the rule, rho over the five victims under each variant, with 0.6
as the limit. The article reports it whatever it says. Whether `membw_est` is rank-based inside
the VM alone is looked at again with this result; five synthetic loads are the same kind of
support that the real applications contradicted on the host.

*Effect on the archives:* none. The class column of `cross-deployment.tsv` and the figure of
the reliability levels change: every complementary metric is descriptive.

## D69 - Does `cpu` of a cgroup count a second active cgroup? (2026-12-30)

*This entry was written before any run of D63 was read.*

Every reference of the article counts the whole host. In the 88 comparisons of `cpu` with the busy
share of the host, the load runs alone, and there a profiler that measured the whole system would
agree as well. A second review of the article asked whether the attribution to a cgroup was ever
tested with two active cgroups.

**What the archive has.** The colocation set runs five victims, each in its cgroup, alone and next to
the aggressor in another cgroup, on bare metal and in Docker, under both variants: 20 combinations.
The busy share of the host and `cpu` of the victim are shares of the same 48 CPUs. Next to the
aggressor the host is busier by what the aggressor uses. A reading of the whole system rises as much,
and a reading of the cgroup of the victim does not.

**The rule.** `cpu` counts its own cgroup when, from the victim alone to the victim next to the other
workload, the median reading rises by less than half of what the median busy share of the host does.
Where the host rises by less than 5 points the case is not tested, because the other workload uses too
little CPU time to tell the two readings apart.

**On the archive** (`bench/analyze-validity.py --only attribution`): 20 of 20. The busy share of the
host rises by 18.2 to 26.4 points, and `cpu` of the victim changes by -7.5 to +2.0. These numbers were
seen before the rule was written; the rule goes to the new runs as it is.

**What the runs of D63 will be asked.** On bare metal, each victim runs alone and next to four
workloads in another cgroup. The same rule is applied to them (`bench/analyze-neighbors.py --only
attribution`), and the article reports the count whatever it is. The workloads with one and three
workers keep few of the 64 CPUs busy and may come out as not tested. In the VM the question is not
asked: a guest does not see the CPU time of the host.

**What this does not show.** `cpu` is the only metric with a reference of the same quantity. For the
other metrics the host counts no event per cgroup, so their attribution with a second active cgroup
is not tested here.

*Effect on the archives:* none. Both scripts have a new part, `attribution`, with tests.

## D70 - The cost of the profilers next to a second active cgroup (2026-12-31)

*This entry was written before the runs. Their results are in a later entry. The runs of D63 and D65
had ended, and their results had been read.*

D63 measures the cost of the profilers with the load alone on its CPUs. Both variants count the cache
events of the target with counters in cgroup mode, a group on every CPU, and the kernel takes such
counters off and puts them on again whenever a CPU goes from a task of one cgroup to a task of another.
v3.3 also runs its programs at every switch. A load that has its CPUs to itself causes few switches
between cgroups, so the runs of D63 hardly have this work. The article names it as a limit, and a review
asked for the cost in a container and in a VM with a second active cgroup.

**Design.** The four loads of D63 on the 2x Xeon Silver 4514Y host, 60 s each, one sample per second,
with the CPUs, the memory and the binaries of D63. In every round each load runs three times, in a new
random order: without a profiler, with v2.1 and with v3.3. In every run, those without a profiler
included, a second cgroup runs the CPU-bound neighbor of D63 (`--cpu 16 --cpu-method matrixprod`). It
starts 3 s before the measured load and works until that load is over (`--overhead-second`). Two places:

1. *shared*: the second cgroup has the CPUs of the measured load. In Docker it is a second container on
   the same CPU set. In the VM it is a second cgroup of the same guest, because the profiler of a guest
   sees only the cgroups of its own kernel. The two loads compete for the CPUs, so the measured load
   completes less in every arm; the cost is what the profiler takes away from that.
2. *apart*: the second container has the other eight cores of the same processor. Docker only: a guest
   has no CPUs apart from those of its load.

Six rounds of each place first, then up to twelve of each, as the blocks of D63.

**What will count as what.**

1. The cost is the ratio of the throughput of the load with and without the profiler in the same round,
   as in D63, with the second cgroup active in both. The article gives the median over the rounds and
   its 95 % bootstrap interval, and the interval is what counts.
2. The question is whether the cost next to a second active cgroup differs from the cost of the same
   load alone, which D63 measured on the same host. It *differs* when the 95 % bootstrap interval of the
   difference of the two medians leaves out zero. The two sets have no rounds in common, so each is
   resampled by itself. The article reports both costs and the difference for each load, environment
   and variant, whatever the result.
3. A run counts by the rules of D63, and only if the load of the second cgroup worked from before the
   start of the measured load until its end (`second.tsv` of the run).
4. Nothing in D63 changes. Fewer than six complete rounds of a place are not used. If this set does not
   run, the article keeps the limit that it states.

There are 16 comparisons for the first place and 8 for the second, so an interval may leave out zero by
chance (0.8 and 0.4 of them on average).

**Limits.** The cost of the load alone was measured a day earlier and not in the same rounds, so a
change of the host between the two days would look like a difference; the queue writes down the state
of the host as that of D63 did. The second cgroup runs one kind of load, CPU-bound with 16 workers. A
load whose tasks sleep and wake often makes a CPU switch between cgroups more often. In the shared
place the measured load gets only a part of the CPU time, and the cost is relative to its throughput in
that state. Bare metal is not in this set.

**Added on 31 December, while the runs were under way and before any run of the set was read.** In the
shared place, the work that the counters cause at a switch between the two cgroups may fall on the
load of the second cgroup as well, and the cost above does not have it. Each run records what that
load completes (`second.tsv`), so `bench/analyze-neighbors.py` now also gives what the second load
loses next to each variant, against the run of the same round without a profiler: the median over the
rounds and its 95 % bootstrap interval. It is a description without a criterion, and nothing above
changes. The second load runs from 3 s before the measured one until that one is over, in every arm
alike, so its throughput is of a slightly longer time than that of the measured load.

*Effect on the archives:* none. The harness has a new option, `--overhead-second`, with tests.

## D71 - What `blk` of v3.3 reads for the disk load in a guest (2026-12-31)

*This entry was written after the runs of D63 were read, and before the test at its end was run. The
result of that test is in a later entry.*

**What the runs of D63 show.** The disk victim writes its files through the page cache (`--hdd 8
--hdd-bytes 4G --hdd-write-size 1M`). In the guest, v2.1 reads at least 90 % in every sample of its 60
runs, with a median of 99. v3.3 reads at least 90 % or at most 5 %, and hardly anything between.
Alone, 22 to 27 of the 59 samples of a run are at 90 % or more and 31 to 35 at 5 % or less; next to
the aggressor of W5, 42 to 47 and 11 to 15. The median of a run is therefore 0 or 100: 0 in every run
alone, next to the idle VM and next to the CPU load, 100 in every run next to the aggressor, and one
or the other next to the two smaller memory loads. The count of D63 has this as the one response of
`blk` in a case without degradation. On bare metal, v3.3 reads at least 90 % in every sample of its 40
runs, and so does v2.1, except in some samples next to the aggressor.

**The load itself stops.** In the guest, `cpu` of the cgroup is 0 in 25 to 35 of the 59 samples of
a run alone under v2.1, and in 30 to 35 under v3.3: the load works for about 2 s and then does nothing
for 2 to 3 s, at most 5. Under v3.3, `blk` is at most 5 % in 327 of the 590 samples of the ten runs
alone, and `cpu` is 0 in 316 of these. The medians of `psi_io` and `membw_est` over these samples are
0 too, so the load does not wait there in a state that the kernel counts as waiting for I/O. Over the
samples with `blk` at 90 % or more, the median of `psi_io` is 26 %. Next to the aggressor the pauses are
shorter and fewer (8 to 18 samples). On bare metal the load waits for I/O in almost every sample
(`psi_io` 92 %). The pauses are in the runs of both variants, so they belong to the load in a guest and
not to a profiler.

**What the two readings are in a guest.** They are not the same quantity, and each variant says so in
a note of the run. v2.1 finds no `io.stat` in the cgroup and reads the time in which the disk of the
guest has a request that has not ended, of the whole guest (`blk=diskstats`). v3.3 adds the service
time of the requests of the cgroup, each in the sample in which it ends (D25), and without an io
controller it takes as those of the cgroup the requests that its tasks send themselves. A request
that takes several seconds counts in no sample before its end, and a sample in which many end reads
100 %.

**The io controller is not the reason.** `INTP_BENCH_GUEST_IO=1` gives the cgroup of the load the io
controller, and v3.3 then also has the requests that the kernel sends later for the pages that the
load wrote. Two runs of 60 s with it and two without, on the same host on 31 December: 27 and 30 of
the 59 samples at 90 % or more with the controller, 25 and 25 without. The readings alternate in the
same way, so the campaigns stay as they ran, without the controller.

**What is still open** is what holds the load in the pauses. The disk of a guest is a file of the
host, written through the page cache of the host, and the host writes to its disk all the time: in all
but one of the 1053 intervals of the twenty runs alone, at a median of 977 MB/s. A journal of the
guest that waits for the host to put this file on the disk would stop every task that writes, in a
sleep that is not counted as waiting for I/O, while the request of the journal keeps the disk of the
guest busy. This would give all three readings, but it was not measured. A first guess, the io
controller, was wrong.

**The test** (`bench/cause-tests/guest-disk-pauses.sh`). Three runs of 60 s of the disk victim alone
in a guest under v3.3, through the harness, after the queue of D70: as in D63; with the file system of
the guest mounted with `barrier=0`, so the journal asks for no flush; and with the io controller. Next
to each run, once per second: in the guest, the counters of its disk (requests that ended, requests on
their way, flushes and their time), the CPU time and the I/O pressure of the cgroup, and the kernel
stack of each task of the load and of the thread of the journal; on the host, the system call and the
kernel stack of each thread of the process of the VM.

**What will count as what.** Fixed now, and in `bench/analyze-cause-tests.py` before the runs:

1. The pauses come from *requests held below the guest* when, in the seconds of the first run in which
   the cgroup uses less than 5 % of one CPU, the disk of the guest ends no write although requests are
   on their way (the medians over those seconds).
2. The *flush of the journal* is what holds them when, in those seconds, more than half of the samples
   of the tasks of the load have the journal in their stack, a thread of the VM process waits in a call
   that puts the file on the disk in more than half of the seconds, and the run with `barrier=0` has
   less than a third of the share of such seconds that the first run has.
3. If writes end in those seconds, or the pauses stay without flushes, the article keeps the
   description of the two readings and says that the reason of the pauses was not found.

Whatever the result, the counts of D63 do not change: `blk` of v3.3 keeps its one response in a case
without degradation, and the article explains it.

*Effect on the archives:* none.

## D72 - What the runs of D63 and D65 say (2026-12-31)

*The criteria of D63, D65 and D69 were fixed before the runs, and none was changed after the runs were
read.*

**What ran.** On the 2x Xeon Silver 4514Y host, from 29 to 31 December 2026, with the profilers of
v0.3.2 and the queues of `bench/second-host/` (`run-rounds.sh`, and `run-release-rounds.sh` for the
test of D65): 1000 runs of the neighbors (600 in the VM in ten rounds, 400 on bare metal in eight),
432 of the cost in twelve rounds, and 240 of the test of D65 in twelve rounds. Every run counted at
its first attempt, so none was repeated and none is left out. `bench/analyze-neighbors.py` prints all
that follows, with the names of the article (D63).

**The loss of the victims.** In the VM, 17 of the 40 cases are degraded, 18 are not degraded, and 5
are inconclusive. The cache, memory and network victims lose throughput next to the three memory
loads, and more next to the load that uses more bandwidth: up to 57, 46 and 34 % next to the
aggressor of W5. The disk victim loses 5 to 9 % next to that aggressor only, the CPU victim loses less
than 1 % in every case, and the CPU load degrades no victim. On bare metal, 17 cases are degraded, 17
are not, and 6 are inconclusive; 34 of the 40 cases have there the result that they have in the VM.

**The check of the method.** Each victim alone against the same victim next to the idle VM: of the 36
readings that vary between runs, one responds, `membw_est` of the cache victim under v3.3. By chance
alone, one such response comes in about one experiment in four.

**What the metrics tell.** In the VM, over the two variants, of 17 degraded cases and of 18 cases
that are not degraded:

| metric | true positives | false positives |
| --- | --- | --- |
| `llcmr` | 13 | 8 |
| `membw_est` | 17 | 10 |
| `psp` | 14 | 3 |
| `schedlat` | 5 | 0 |
| `cpu` | 4 | 1 |
| `psi_io` | 1 | 1 |
| `steal` | 1 | 0 |
| `blk` | 0 | 1 |
| `idle_preempt` (v3.3 only, of 8 and of 9) | 5 | 3 |

`netp`, `nets`, `psi_mem` and `schedthr` respond in no case. The response of `blk` is that of D71.

The question of D63 was whether the complementary metrics tell more than `llcmr`. `llcmr` does not
match the loss in 12 cases: 8 false positives, and 4 degraded cases without a response. A metric of
waiting, of preemption or of control (`schedlat`, `psi_mem`, `psi_io`, `schedthr`, `steal`, `psp`,
`idle_preempt`) responds in 1 of the 8 and in all 4, so these metrics are right in 11 of the 12. `psp`
has one true positive more than `llcmr` and fewer than half of its false positives. `schedlat` has no
false positive and misses most degraded cases. `membw_est` responds in every degraded case and in
more than half of the others: like `llcmr`, it tells that a neighbor uses the memory, not that the
victim loses. The size of the change follows the loss for `llcmr`, `membw_est` and `psp` under both
variants, and for `schedlat` under v3.3 only (rho of 0.51 to 0.92, above what it is when no reading
changes). With a Bonferroni correction, and with degradation from 10 % instead of 5 %, the comparison
is the same. With 3 %, `psp` has no false positive, because the memory victim next to the CPU load,
which loses 3 to 4 %, is then no longer a case that is not degraded.

On bare metal, `mbw` responds in 14 of the 17 degraded cases and in none of the 17 that are not
degraded, and `schedlat` in 8 and in none. `llcocc` responds in 16 and in 13, so it does not tell them
apart, `llcmr` in 13 and 7, `membw_est` in 15 and 7, and `psp` in 12 and 9.

**`membw_est` against RDT.** RDT counts on the host the traffic of each VM. Over the five victims,
the rank correlation of the estimate with it is 1.00 under both variants, and within each victim,
over its six configurations, 0.77 to 1.00. The estimate is 45 to 64 % of the traffic for the memory
and the network victim and for the cache victim next to the memory loads, 20 to 24 % for the disk
victim, and 1 to 111 % where a VM has almost no traffic. Its level stays descriptive (D68).

**The changes of the first host.** Of the 31 significant changes of the victims in the VM in the
archive (Table 9 of the article), 24 have the same sign here next to the same aggressor. Five of the
other seven are of the memory victim, which keeps fewer allocations on this host (D63), and two are
`llcmr` of the disk victim.

**`cpu` with a second active cgroup (D69).** On bare metal, `cpu` counts its own cgroup in the 20
cases that the rule tests, those next to the CPU load and next to the aggressor: the busy share of
the host rises by 12.8 to 25.1 points, and `cpu` of the victim changes by -5.5 to 0.0. The 20 cases
next to the loads with one and three workers are not tested, as D69 expected.

**The cost.** Median over the twelve rounds and its 95 % interval, in % of the throughput without a
profiler:

| environment | variant | CPU | streaming | disk | network |
| --- | --- | --- | --- | --- | --- |
| bare metal | v2.1 | 0.0 [-0.6, 0.6] | 0.0 [-0.1, 0.2] | 0.4 [-4.0, 7.1] | -6.8 [-7.9, -4.5] |
| bare metal | v3.3 | -0.1 [-0.7, 1.0] | 0.1 [-0.1, 0.2] | 3.3 [0.4, 5.0] | -0.9 [-1.6, 0.5] |
| Docker | v2.1 | -0.2 [-1.3, 0.6] | -0.1 [-0.1, 0.1] | 2.8 [-0.4, 6.4] | -8.5 [-9.3, -7.5] |
| Docker | v3.3 | -0.1 [-0.7, 0.9] | 0.0 [-0.1, 0.0] | 4.0 [-0.3, 5.5] | -1.4 [-2.1, -0.6] |
| VM | v2.1 | 0.4 [0.0, 0.8] | 0.2 [0.1, 0.3] | -0.2 [-0.5, 0.2] | -0.7 [-1.6, 0.1] |
| VM | v3.3 | 0.9 [0.2, 4.2] | 0.2 [0.0, 0.2] | 0.0 [-0.2, 0.4] | 14.2 [13.2, 15.4] |

On the CPU and the streaming load, the median is below 1 % everywhere. On the network load the cost
depends on the variant and on the environment: next to v2.1 the load completes 6.8 and 8.5 % more on
bare metal and in Docker, and v3.3 costs 14.2 % in the VM, where the profiler has the CPUs of the
load. Outside the VM the profiler runs on the other processor, with 1.0 to 1.8 % of one CPU.

**The release of the profiler (D65).** The cost of v0.3.2 minus that of the program of June in the
same round, in points, on bare metal:

| variant | CPU | streaming | disk | network |
| --- | --- | --- | --- | --- |
| v2.1 | 0.0 [-0.6, 0.6], the same cost | 0.0 [-0.1, 0.1], the same cost | 0.4 [-1.1, 1.4], inconclusive | -2.1 [-3.4, 0.9], inconclusive |
| v3.3 | -0.3 [-0.5, 0.6], the same cost | -0.3 [-0.4, -0.2], the same cost | 3.9 [0.5, 5.8], another cost | 4.7 [3.8, 5.5], another cost |

The limit of samples per second of the kernel was 31,000 in each of the 254 readings of the queue, so
the kernel did not lower it for the v3.3 of June. The runs do not separate the processor, the kernel
and the way of measuring, which also differ from those of June (D65).

**What the criteria did not foresee.** Four readings are at the end of their scale already in the
baseline and cannot rise: `cpu` of the CPU and of the network victim, `nets` of the network victim,
and `blk` of the disk victim under v2.1. The CPUs of the disk victim are busy for short times only,
so the clock of its runs is not known as well as that of the others (2.55 to 2.70 GHz, against 2.60
to 2.63). The cost of the profilers with a second active cgroup was not in these runs; D70 measures
it.

**In the article:** Section 6.3.3 with Figure 5 and Table 10, Section 6.4.1 with Figure 6, and
Section S8 of the supplement with Tables S7 to S11.

*Effect on the archives:* none. The runs are a data file of the release that follows.

## D73 - A control for D70: the network load alone on the day of its runs (2026-12-31)

*This entry was written after the runs of D70 were read and before the control ran. The results of
both are in the next entry.*

The runs of D70 ended, and `bench/analyze-neighbors.py --only second` compares them with the cost of
the load alone, which D63 measured on 30 December. Six of the 24 comparisons differ, and four of the
six are of the network load in Docker. Next to the second cgroup its cost is 8.9 and 8.5 points above
that of the load alone under v2.1, on the CPUs of the load and on other cores, and 5.1 and 5.0 points
above it under v3.3. Alone, the network load completed more with a profiler than without one (D72);
next to the second cgroup it does not. D70 names the day as a limit of these comparisons: a change of
the host between the two days would look like a difference. This control measures the cost of the
network load alone in Docker on the day of D70, on the same boot of the host and after its queue.

**Design.** Six rounds of the network load in Docker, with no second cgroup. In each round the load
runs three times, in a new random order: without a profiler, with v2.1 and with v3.3, 60 s each, one
sample per second, with the harness, the CPUs, the image and the settings of the queue of D70
(`--stage overhead --env container --workloads ref_net --reps 6`, seed 73).

**What will count as what.** For each variant and each place of the second cgroup, with the test of
D70, the 95 % bootstrap interval of the difference of two medians, each set resampled by itself:

1. *The day* explains a comparison of D70 when the cost of the load alone in the control differs from
   its cost in D63, and the cost next to the second cgroup does not differ from the cost alone in the
   control.
2. *The second cgroup* explains it when the cost alone in the control does not differ from that in
   D63, and the cost next to the second cgroup differs from the cost alone in the control.
3. In every other case the two are not separated, and the article says so.

The verdicts of D70 stay as they are, against the runs of D63. The control says only how the article
reads the four of the network load in Docker. A run counts by the rules of D63, and fewer than six
complete rounds are not used.

**Limits.** The control comes after the runs of D70 and not in their rounds. It has the network load
only, while a round of D63 and of D70 has the four loads. It says nothing about the VM, where one
comparison of the network load differs as well, nor about the disk load, where one differs.

*Effect on the archives:* none.

## D74 - What the runs of D70 and the control of D73 say (2026-12-31)

*The criteria of D70 and the rule of D73 were fixed before their runs, and none was changed after the
runs were read. One reading of this entry was defined after the runs of D70 were read, and it is
marked as such.*

**What ran.** On the 2x Xeon Silver 4514Y host, on 31 December 2026, with the profilers of v0.3.2 and
the queue `bench/second-host/run-second-cgroup-rounds.sh`: 432 runs in twelve rounds, 288 with the
second cgroup on the CPUs of the measured load (Docker and the VM) and 144 with it on the other eight
cores of the same processor (Docker). Every run counted at its first attempt, so none was repeated
and none is left out. In every run the load of the second cgroup worked from before the start of the
measured load until its end. After the queue and the test of D71, on the same boot of the host, the
control of D73: 18 runs in six rounds, and all of them count. `bench/analyze-neighbors.py --only
second` prints what follows, and the control with `--second-control`.

**The cost next to a second active cgroup.** Median over the twelve rounds and its 95 % interval, in
% of the throughput without a profiler in the same round, and the difference from the cost of the
same load alone (D72), in points:

| second cgroup | environment | variant | | CPU | streaming | disk | network |
| --- | --- | --- | --- | --- | --- | --- | --- |
| on the CPUs of the load | Docker | v2.1 | cost | 0.1 [0.1, 0.1] | -1.3 [-2.8, 3.0] | -2.3 [-3.1, 2.5] | 0.4 [0.3, 0.8] |
| on the CPUs of the load | Docker | v2.1 | difference | +0.3 [-0.5, +1.4] | -1.2 [-2.8, +3.1] | -5.1 [-8.9, +0.1] | +8.9 [+7.9, +9.8], differs |
| on the CPUs of the load | Docker | v3.3 | cost | 0.2 [0.1, 0.2] | 0.3 [-0.6, 2.4] | -1.7 [-2.8, 2.2] | 3.7 [3.3, 4.3] |
| on the CPUs of the load | Docker | v3.3 | difference | +0.3 [-0.7, +0.8] | +0.3 [-0.6, +2.5] | -5.7 [-7.7, -0.1], differs | +5.1 [+4.2, +6.0], differs |
| on the CPUs of the load | VM | v2.1 | cost | 0.1 [-0.3, 0.8] | 0.4 [0.1, 0.6] | 0.0 [-0.5, 0.2] | 1.7 [-3.5, 3.3] |
| on the CPUs of the load | VM | v2.1 | difference | -0.2 [-0.9, +0.7] | +0.1 [-0.1, +0.3] | +0.2 [-0.4, +0.6] | +2.4 [-3.1, +4.3] |
| on the CPUs of the load | VM | v3.3 | cost | 0.5 [0.2, 1.1] | 0.2 [0.1, 0.3] | -0.1 [-0.5, 0.1] | 9.3 [3.5, 13.3] |
| on the CPUs of the load | VM | v3.3 | difference | -0.4 [-3.7, +0.5] | +0.1 [-0.1, +0.2] | -0.1 [-0.7, +0.2] | -4.9 [-11.0, -0.8], differs |
| on other cores | Docker | v2.1 | cost | 0.0 [-0.3, 0.2] | 0.0 [0.0, 0.1] | 0.7 [-0.8, 2.9] | 0.0 [-0.4, 0.5] |
| on other cores | Docker | v2.1 | difference | +0.2 [-0.7, +1.4] | +0.1 [-0.1, +0.2] | -2.1 [-6.1, +1.6] | +8.5 [+7.5, +9.4], differs |
| on other cores | Docker | v3.3 | cost | 0.2 [0.0, 0.3] | 0.1 [0.0, 0.1] | 1.7 [0.6, 2.7] | 3.6 [3.1, 4.1] |
| on other cores | Docker | v3.3 | difference | +0.3 [-0.7, +0.8] | +0.1 [+0.0, +0.2] | -2.3 [-4.5, +2.5] | +5.0 [+4.0, +5.8], differs |

Six of the 24 comparisons differ: 4 of the 16 with the second cgroup on the CPUs of the load, and 2
of the 8 with it on other cores; by chance alone, 0.8 and 0.4 would. Five of the six are of the
network load, and one is of the disk load in Docker under v3.3. On the CPU and the streaming load
none differs: the differences are between -1.2 and +0.3 points, and the largest upper end of a cost
is 3.0 %, below the 4.2 % of the load alone.

**The network load.** In Docker, its cost next to the second cgroup is 0.4 and 0.0 % under v2.1, on
the CPUs of the load and on other cores, and 3.7 and 3.6 % under v3.3. Alone it completed 8.5 % more
with v2.1 than without a profiler, and 1.4 % more with v3.3 (D72). The differences are nearly the same
in the two places, so they do not depend on whether the two cgroups have the same CPUs. In the VM the
cost of v3.3 is 9.3 % next to the second cgroup and 14.2 % alone, and that of v2.1 does not differ.

**The control (D73).** The network load alone in Docker, on the day of the runs of D70:

| variant | cost alone on that day | minus the cost alone in D63 | cost on the CPUs of the load, minus the control | cost on other cores, minus the control |
| --- | --- | --- | --- | --- |
| v2.1 | -10.7 [-13.9, -7.1] | -2.2 [-5.6, +1.4], not shown to differ | +11.1 [+7.6, +14.4], differs | +10.6 [+7.1, +13.9], differs |
| v3.3 | -1.1 [-3.4, 0.2] | +0.3 [-2.0, +1.7], not shown to differ | +4.8 [+3.5, +7.1], differs | +4.7 [+3.3, +6.9], differs |

By the rule of D73, the second cgroup explains the four comparisons of the network load in Docker,
and the day does not: alone, the load again completed more with v2.1 than without a profiler, and
v3.3 again cost it nothing that the interval shows. Next to a second active cgroup, on its CPUs or on
other cores of the same processor, it does not complete more with v2.1, and v3.3 costs it 3.6 to
3.7 %. Why the load alone completes more with v2.1 was not examined in these runs.

**What the measured load completes.** With the second cgroup on its CPUs and without a profiler, the
load completes 49 to 100 % of what it completes alone: 49 and 50 % for the CPU load in Docker and in
the VM, 85 and 90 % for the streaming load, 98 and 100 % for the disk load, and 70 and 56 % for the
network load. With the second cgroup on other cores it completes 94 to 101 %. The cost is relative to
this throughput.

**What the load of the second cgroup loses** (the reading that D70 added while the runs were under
way). Against the run of the same round without a profiler, the median over the rounds is between
-2.6 and 2.5 % on the CPUs of the load and between -0.1 and 0.3 % on other cores, and 10 of the 24
intervals leave out zero, 6 above it and 4 below. This reading does not isolate a cost. The second
load starts before the measured load and ends after it, and the time in which it runs alone is not
the same in every arm, as D70 took it to be. Its logs (`second/` of each run) have the time: in the
VM it runs for 64.5 to 65.8 s without a profiler, 66.0 s with v2.1 and 67.0 s with v3.3 (medians),
and for the seconds in which it runs alone it has all the CPUs. In Docker the times differ by up to
1.0 s.

*Defined after the runs were read:* what the second load completes per second of its own CPU time,
from the summary of stress-ng in the same logs, against the run of the same round without a
profiler. On the CPUs of the load the median is between -1.9 and 1.6 %, and 11 of the 16 intervals
leave out zero, all above it: the second load completes a little less per second of CPU time with a
profiler on the measured load, at most 1.6 % in the median. On other cores the median is between 0.0
and 0.3 %, and 2 of the 8 intervals leave out zero. `bench/analyze-neighbors.py` prints both readings
and the seconds.

**Limits,** as D70 has them. Except for the network load in Docker, the cost of the load alone is of
the day before. One kind of second load, which hardly sleeps: a load whose tasks sleep and wake often
makes a CPU switch between cgroups more often, and this set says nothing about it. No bare metal. The
control came after the runs of D70, not in their rounds, and has the network load only (D73).

**In the article:** Section 6.4.1 and Section S8 of the supplement with Table S12.

*Effect on the archives:* none. The runs are a data file of the release that follows.

## D75 - Why the disk load stands still in a guest: what the test of D71 found (2026-12-31)

*The rule of D71 was fixed before the runs, and it was not changed after they were read. One table
was added to the analysis after the runs were read, and it says so in its title.*

**What ran.** `bench/cause-tests/guest-disk-pauses.sh` on the 2x Xeon Silver 4514Y host, on 31
December 2026, after the queue of D70: three runs of 60 s of the disk victim alone in a guest under
v3.3, as in D63, with `barrier=0`, and with the io controller. Next to each run, one reading per
second in the guest and on the host, 83 seconds per run. The readings are in
`bench/cause-tests/readings/` (`guest-disk-pauses.tsv`, `guest-disk-pauses-seconds.tsv`), and
`bench/analyze-cause-tests.py` prints the tables and the rule.

**What v3.3 read.**

| case | samples of `blk` | at 90 % or more | at 5 % or less |
| --- | --- | --- | --- |
| as in D63 | 60 | 25 | 33 |
| `barrier=0` | 60 | 60 | 0 |
| io controller | 60 | 24 | 35 |

**The seconds in which the load stands still.** As in D63, the cgroup uses less than 5 % of one CPU
in 41 of the 83 seconds, in 17 pauses of 1 to 4 s. In those seconds (medians) the disk of the guest
ends no write and is busy 100 % of the time, the I/O pressure of the cgroup is 0, and the host writes
1024 MB/s to its disk. Of the samples of the tasks of the load, 86 % have the journal in their stack
(281 in `jbd2_log_wait_commit`, 36 in `wb_wait_for_completion`), and a thread of the process of the
guest is in a sync call in 97 % of the seconds. The disk of the guest ends 76 flushes in the run,
which take 62.8 s together. With the io controller the readings are the same: 43 of the 83 seconds,
in 18 pauses. With `barrier=0` the journal asks for no flush, the load stands still in no second, and
v3.3 reads 90 % or more in all 60 samples.

**The rule of D71.**

1. *Requests held below the guest:* no. No write ends in those seconds, but the rule also asks for
   requests on their way, and that counter of the disk of the guest (`in_flight`) reads 0.
2. *Held by the flush of the journal:* no, because the rule asks it only of requests that are held.
   Its three readings are met: the journal in 86 % of the stacks, the sync call in 97 % of the
   seconds, and the load standing still in 49 % of the seconds with flushes and in none without them.
3. The third clause is not met either: no write ends in those seconds, and the pauses do not stay
   without flushes.

So the rule gives no reason, and it did not foresee this case. The counter of the requests on their
way reads 0 in every one of the 249 seconds of the three runs, also in seconds in which the disk ends
more than 2000 writes. It could not have said yes, and a rehearsal of the test would have shown that.
Why the counter stays at 0 was not examined.

**What the test shows outside the rule.** This reading was made after the runs, so it has less weight
than the rule would have had. The pauses need the flushes of the journal: without them there is none,
in the same guest and on the same day. In the pauses, the tasks of the load wait for the journal to
commit, the process of the guest is in a sync call, and the host writes to its disk. In each of the 17
pauses a flush ends in the last second of the pause or in the next one, and so it is in the 17 pauses
with the io controller that end within the run. This is the course that D71 named as a guess before
the test: the journal of the guest waits for a flush, which the process of the guest answers only when
the host has put the file of the disk on its own disk, and the tasks that write wait for the journal
in a sleep that the kernel does not count as waiting for I/O. While they wait, no request of the
cgroup ends, so v3.3 reads 0, and the disk of the guest is busy with the flush, so v2.1 reads it as
busy. The article says both: that the rule did not find the reason, and what the other readings show.

The counts of D63 do not change: `blk` of v3.3 keeps its one response in a case without degradation.

**In the article:** Section S8 of the supplement.

*Effect on the archives:* none.

## D76 - v0.4.0: the code that both texts cite, and the runs of the second host (2026-12-31)

Both texts cite v0.3.2 (D60). They need a later release, for three reasons.

- **They report experiments that came after it:** the neighbors of several kinds, the cost of the
  profilers in three environments, the cost next to a second active cgroup and the test of the disk
  load in a guest (D63, D65, D70, D71 and D73; results in D72, D74 and D75). The article said that
  their data, automation and analysis were part of the next release.
- **v0.3.2 does not draw the figures of the revised article.** Six of the nine are new (D62, D63).
  It also lacks the scripts behind the tests, the correlations and the numbers of the text (D62,
  D64, D66 and D68).
- **The runs of the second host were in no public place.**

v0.4.0 (version DOI 10.5281/zenodo.25852726) supersedes v0.3.2 as the code that both texts cite. No
profiler changes: under `variants/`, only three notes on the design differ from v0.3.2. The runs of
the second host were made with v2.1 and v3.3 of v0.3.2, and the texts say so. The data of the first
host stay in the record of v0.2.1.

**The data file.** `across-intp-second-host-runs-20261231.tar.xz` is attached to the release and is
a file of its Zenodo record, with its `SHA256SUMS` (13.0 MB, SHA-256
`d1038d6a33808f56256b3479fc90aaf9e9c086a2d59f14abc6bf77e6d2febc54`). It has the output of the 2,129
runs as the harness wrote it, what the queues logged, and a guide, `00-README.md`, with the command
for each table. No run is left out, and every run counted at its first attempt. Two things differ
from the files on the host: its name is `second-host`, in the 1,443 files that `REPLACED.tsv` lists,
and the empty work directories of the harness are not there. `MANIFEST.sha256` has the checksum of
each of the other 21,470 files.

**What was checked,** on 31 December 2026, from a copy of the code without Git, the two public
archives (those of v0.1.0 and v0.2.1, compared with the checksums that GitHub and Zenodo give) and
the data file:

- The commands of the guide print the tables behind D72, D74 and D75.
- Figures 1 to 8 of the article and the five of its supplement are the same as in the text, pixel
  by pixel at 600 dpi: Figures 1 to 3 with Matplotlib 3.10.9, with which they had been drawn, and
  the others with 3.11.1. Figure 9 is the picture of `bench/plot/fig-procedure.tex`.
- `render-dissertation-figures.sh` with its four arguments writes 37 files, and 36 are the same as
  in the dissertation, pixel by pixel. The other one is the diagram of the automation: the
  dissertation had the earlier drawing, whose names were typed in the script, and takes the new one.

**A command that stopped.** `render-dissertation-figures.sh` draws in a copy of `bench/`, `docs/`
and `provenance/`. The diagram of the automation is drawn from the code since 29 December, and it
also reads the scripts of the top directory, which the copy did not have, so the command stopped
there. No release has this defect. The copy now has those scripts, and a test makes the same copy
and asks for the same names.

*Effect on the archives:* none. One data file is new.

## D77 - The data of the first study are also a Zenodo record (2026-12-31)

The two archives of the SBAC-PAD campaign were files of release v0.1.0 on GitHub only. A release on
GitHub has no DOI, and its files can be replaced. The dissertation draws the figures of its first
study from the results archive, and `bench/analyze-first-study.py` reads both (D55, D57 and D67).

They are now a record of their own, 10.5281/zenodo.25854139, of the type dataset. It has the three
files of the release, byte for byte: `across-intp-sbac-results-v0.1.0.tar.gz`,
`consolidation-raw.tar.gz` and the `SHA256SUMS` that covers both. Its date is that of the release,
16 August 2026, and its version is 0.1.0.

Release v0.1.0 and its tag stay as they are. The code of v0.1.0 still has no version DOI: cite the
paper by its DOI and the data by this record.

*Effect on the archives:* none. No file changed; the record is a second copy.

## D78 - Neighbors bound to the disk and to the network in the VM (2027-01-01)

*This entry was written before the runs. Their results are in a later entry.*

The neighbors of D63 use the CPU or the memory bandwidth, and D72 reads the complementary
metrics next to them only. Both texts leave neighbors bound to the disk and to the network to
future work. This set runs them on the 2x Xeon Silver 4514Y host, in the VM, where D72 found
that the complementary metrics tell more than `llcmr`.

**Design.** The five victims of D63, each next to three neighbors in the same rounds: the VM
that runs only its kernel (`idle`), a VM with the load of the disk victim (`app13_disk`), and a
VM with the load of the network victim on other ports (`app11_net`). Both variants, 60 s per run
after 15 s, one sample per second, each cell once per round in a new random order, seed 78:
thirty runs per round. Place, memory, guest image, binaries and the release of stress-ng are
those of D63. At least six rounds and at most eight. A limit of time decides how many, 10:00 UTC
on 2 January, and not a reading of the data.

`idle` runs again because the loss is measured against it and the host of one day is not the
host of another: the runs of D63 are not the reference of this set.

**What each neighbor shares with the victim.** Fixed now, because it bounds what a result means:

- `app13_disk` writes to the image of its own guest, which lies on the same disk of the host as
  the image of the victim. It shares that disk and the page cache of the host, and also the
  cache and the memory of the socket.
- `app11_net` exchanges data over the loopback of its own guest. It shares no network path with
  the victim, only the cache and the memory of the socket. It stands for a tenant whose load is
  bound to the network, not for contention for a network device, about which this set says
  nothing.

**What will count as what.** Items 1 to 3 of D63, unchanged. The loss of a victim is 1 minus
the ratio of its median operations per second to those next to `idle`; it is harmed when the
95 % bootstrap interval of the loss lies above 5 %, unharmed when it lies below, and between them
nothing is claimed. A metric reacts when its readings differ from those next to `idle`
(Mann-Whitney, Benjamini-Hochberg at 5 % over the metrics of a victim, neighbor and variant). A
reaction in a harmed victim is a hit, and one in an unharmed victim a false alarm.

What is read, for each of the two neighbors: which victims it harms, and which metrics react in
the harmed and in the unharmed ones, next to `llcmr`. Item 4 of D63 (whether the size of a
change follows the loss) is computed over the ten loaded cells of each variant and given with
its interval; with ten cells it is reported and is not a criterion.

A run counts when it has 55 samples, the operations of the victim and those of the neighbor. One
that fails is repeated in its round, and nothing else is left out. Fewer than six complete
rounds are not used. Three outcomes are as good as a reaction and are said as they are: a
neighbor that harms no victim, a metric that reacts only in unharmed victims, and a cell whose
runs do not end (two guests that write to one disk may not).

**What stays as it was.** The stage without `--workloads` is the design of D63: the two
neighbors are in a list of their own (`NEIGHBORS_BY_NAME`) and run only when `--workloads` names
their pair. The analysis knows their names and reads the sets of D63 as before.

## D79 - The rate metrics per completed operation, on the runs of D63 (2027-01-01)

*Written after the results of D72 and before any of the values below was computed.*

Three of the metrics count events per second: `psp` and `idle_preempt` (preemptions) and
`membw_est` (bytes, from cache misses). The victims of D63 run in a closed loop, so a victim that
is slowed down completes fewer operations per second, and every count that is tied to an
operation falls with it. D72 reads these metrics per second. Its answer to whether a metric
responds where the victim is harmed therefore cannot tell a change in what an operation costs
from a change in how many operations there are. The runs keep what separates the two: the
operations per second of each run.

**What is computed.** For each run, the value per operation of each of the three metrics: the
reading of the run divided by its operations per second. Then items 1 to 3 of D63 exactly as in
D72, with these three metrics replaced by their values per operation and all others as they are:
the same tests, the same family for Benjamini-Hochberg, the same verdicts of loss. VM and bare
metal, both variants.

**What is read.** For each case in which one of the three responds per second or per operation:

- *follows the throughput*: it responds per second and not per operation. The response says
  that the victim does less, which is what the loss says.
- *beyond the throughput*: it responds per operation as well. An operation of the victim then
  meets more of these events next to the neighbor, or fewer; the sign is given.
- *only per operation*: it responds per operation and not per second. The throughput hid it.

And the counts of item 3 (hits and false alarms) for the values per operation, next to those of
D72.

**What each outcome will mean.** Fixed now:

- A metric whose hits mostly *follow the throughput* is, in those cases, a reading of the lost
  progress of the victim. Inside a VM that is still what a tenant can observe without the
  counters of the application, but the texts must then say that the metric registers the loss,
  not that it shows something about the loss that the loss itself does not.
- A metric whose hits are mostly *beyond the throughput* changes by more than the loss explains,
  and the texts may keep saying that it responds to the interference.
- There is no threshold for "mostly": the texts give the counts.

**Limits, fixed now.** An operation is the unit of each stressor of stress-ng, so a value per
operation compares a victim with itself and never two victims. The division needs the operations
of the load, which the profiler does not have in deployment: this is a check of the evaluation,
not a new metric. A response per operation in an unharmed victim is a false alarm as before.
Nothing changes for the metrics that are not rates.

## D80 - What the values per operation say (2027-01-01)

The analysis of D79 ran on the runs of D63 (`bench/analyze-neighbors.py --only loss,positives,per_operation`).
Its counts per second are those of D72, file for file. Cases are a victim next to one colocated
workload under one variant; both variants together below.

| environment | metric | responds per second: harmed, unharmed | responds per operation: harmed, unharmed |
| --- | --- | --- | --- |
| VM | `psp` | 14 of 17, 3 of 18 | 16 of 17, 5 of 18 |
| VM | `membw_est` | 17 of 17, 10 of 18 | 13 of 17, 8 of 18 |
| VM | `idle_preempt` (v3.3 only) | 5 of 8, 3 of 9 | 2 of 8, 2 of 9 |
| bare metal | `psp` | 12 of 17, 9 of 17 | 15 of 17, 9 of 17 |
| bare metal | `membw_est` | 15 of 17, 7 of 17 | 15 of 17, 11 of 17 |
| bare metal | `idle_preempt` (v3.3 only) | 8 of 8, 3 of 9 | 6 of 8, 3 of 9 |

By the classes of D79, in the harmed cases of the VM: `psp` follows the throughput in 1, is
beyond it in 13, and responds only per operation in 3; `membw_est` follows it in 4 and is beyond
it in 13.

**What the classes of D79 do not separate (seen after the table was read).** In the harmed cases
of the VM, `psp` falls per second in 13 of the 14 cases in which it responds (by 3 to 28 %) and
rises per operation in 15 of the 16 (by 4 to 78 %); the remaining case of each is the disk victim
under the C variant, whose median next to the idle VM is zero and whose rate rises. A count
that is tied in part to the work and in part to the time does exactly this when nothing but the
throughput changes: with `a` events per operation and `b` per second, the rate `a X + b` falls
by less than the throughput `X`, and the value per operation `a + b / X` rises. Both forms then
respond, and D79 calls the case *beyond the throughput* although an operation costs what it did.
The rule of D79 for "mostly beyond the throughput" is therefore not applied: it would say more
than the values do.

What a loss of throughput alone cannot give is a rate that rises per second, or a value per
operation that falls. The analysis now also counts these (`direction()`, added after the first
reading, which the criteria of D79 do not cover):

| environment | metric | loss | cases | more per second | fewer per operation | as the throughput allows | no response |
| --- | --- | --- | --- | --- | --- | --- | --- |
| VM | `psp` | harmed | 17 | 1 | 0 | 16 | 0 |
| VM | `psp` | unharmed | 18 | 3 | 1 | 1 | 13 |
| VM | `membw_est` | harmed | 17 | 11 | 2 | 4 | 0 |
| VM | `membw_est` | unharmed | 18 | 8 | 0 | 2 | 8 |
| bare metal | `psp` | harmed | 17 | 2 | 4 | 10 | 1 |
| bare metal | `psp` | unharmed | 17 | 4 | 5 | 0 | 8 |
| bare metal | `membw_est` | harmed | 17 | 5 | 4 | 8 | 0 |
| bare metal | `membw_est` | unharmed | 17 | 6 | 3 | 2 | 6 |

**What the texts may say.**

- In the VM, the response of `psp` to a harmed victim is a fall, and in 16 of the 17 cases it is
  what the loss of throughput gives by itself. `psp` there registers that the victim makes less
  progress. It is not a sign of a cause, and with a demand that varies a lighter load would
  lower it as well: the reading needs a demand that is stable or a reference.
- In the VM, `membw_est` rises per second in 11 of the 17 harmed cases although the victim does
  less: its operations miss the cache more. That is a change which the loss does not explain.
  It is the cache victim and the network victim; in the memory victim the estimate follows the
  throughput.
- The unharmed cases keep their false alarms in both forms.
- The values per operation need the operations of the load, which the profiler does not have in
  deployment (D79).

*Effect on the archives:* none. The values are computed from the runs of D63 as published.

## D81 - What the runs of D78 say (2027-01-02)

The set of D78 ran on the 2x Xeon Silver 4514Y host from 00:16 to 08:27 UTC of 2 January 2027, with
v2.1 and v3.3 of v0.3.2 and the harness of D78: 240 runs in 8 complete rounds, 30 cells each. Every
run counted at its first attempt, none was repeated and none is left out. In the trial before the
first round, the disk neighbor wrote 123 GB to the disk of the host in one run of full length, next
to a victim that does not write. `bench/analyze-neighbors.py --vm <runs>` prints the tables below;
the criteria are those of D78, unchanged.

**Whom each neighbor harms.** Loss of operations per second against the victim next to the idle VM,
in percent, with its 95 % interval:

| victim | variant | disk neighbor | network neighbor |
| --- | --- | --- | --- |
| cache | C | 5.8 [4.2, 7.8] nothing claimed | 8.6 [5.7, 12.5] harmed |
| cache | eBPF | 5.8 [4.4, 8.0] nothing claimed | 10.7 [6.4, 13.9] harmed |
| memory | C | 9.5 [8.8, 9.9] harmed | 18.6 [18.0, 19.6] harmed |
| memory | eBPF | 9.0 [8.5, 9.6] harmed | 18.8 [17.7, 19.7] harmed |
| CPU | C | 0.2 [-0.1, 2.0] unharmed | 0.4 [0.2, 2.1] unharmed |
| CPU | eBPF | 0.1 [-1.8, 1.5] unharmed | 0.3 [-2.3, 0.5] unharmed |
| network | C | 4.8 [3.7, 5.9] nothing claimed | 15.3 [13.8, 15.9] harmed |
| network | eBPF | 5.5 [4.9, 6.4] nothing claimed | 14.7 [14.2, 15.6] harmed |
| disk | C | 59.9 [58.8, 61.5] harmed | 0.3 [-2.4, 3.5] unharmed |
| disk | eBPF | 60.9 [58.7, 62.4] harmed | 0.2 [-5.9, 3.4] unharmed |

Of the 20 cases, 10 are harmed, 6 unharmed, and in 4 nothing is claimed. The network neighbor,
which shares only the cache and the memory of the socket with the victim, harms the victims bound
to the cache, to the memory and to the network, as the memory neighbors of D63 do. The disk
neighbor harms the disk victim most, and the memory victim by 9 %.

**Which metrics react** (hits over the harmed cases, false alarms over the unharmed ones, both
variants together):

| metric | hits | false alarms |
| --- | --- | --- |
| `llcmr` | 10 of 10 | 3 of 6 |
| `membw_est` | 8 of 10 | 5 of 6 |
| `psp` | 6 of 10 | 1 of 6 |
| `cpu` | 0 of 10 | 1 of 6 |
| `idle_preempt` (eBPF only) | 0 of 5 | 1 of 3 |
| `schedlat`, `psi_io`, `psi_mem`, `schedthr`, `steal`, `blk`, `netp`, `nets` | 0 of 10 | 0 of 6 |

- **No waiting-time metric reacts in any case.** In D63 (D72), `schedlat` and `psi_io` reacted in
  part of the harmed cases; here they do not, not even for the disk victim that loses 60 % next to
  another guest that writes to the same disk of the host. Its `psi_io` has a median of zero in both
  groups (the samples of a run are zero most of the time and high in bursts), and `blk` of v2.1 reads
  99 % of the time busy with and without the neighbor. The only reaction of that victim is `llcmr`,
  which falls by 23 and 24 points. Why the pressure of the guest does not register this wait was
  not tested.
- **The reactions are those of the memory path.** Next to the network neighbor, `llcmr` and
  `membw_est` rise for the cache and the network victims, and `psp` falls for the memory and the
  network victims. For the memory victim `membw_est` and `psp` fall per second by less than the
  throughput and rise per operation (D79, D80): what the loss gives by itself.
- **The last check of the procedure** (an increase of `schedlat`, `membw_est` or `psi_io`) is met
  in 4 of the 10 harmed cases, all by `membw_est`, and in 5 of the 6 unharmed ones.
- The size of the change against the loss (item 4 of D63) stays within the range that no change
  gives, for every metric; with ten cells it was not a criterion (D78).

**What the texts may say.**

- Inside a VM, a neighbor bound to the network in another VM harms the victims that a memory
  neighbor harms, and the same metrics react. The set says nothing about contention for a network
  device (D78).
- Contention for the disk of the host is not seen by the waiting-time metrics of the guest in this
  set: the disk victim loses 60 % and neither `psi_io`, `schedlat` nor `blk` reacts. Together with
  D72, where `psi_io` reacted to memory neighbors, this bounds what the complementary metrics show
  of a contended disk: the result is one victim, one neighbor and one disk.
- `llcmr` reacts in every harmed case and in half of the unharmed ones, as in D72.

*Effect on the archives:* none. The runs are a new data file (D82).

## D82 - v0.5.0: the rates per operation and the neighbors bound to the disk and to the network (2027-01-02)

The article and the dissertation cite v0.4.0 (D76). A third review of the article asked what a
rate per second says in a victim that does less, and the article named neighbors bound to the
disk and to the network as not tested. Both texts now report the analysis of D79 and D80 and the
experiment of D78 and D81, so they need a release that has them. v0.5.0 (version DOI
10.5281/zenodo.25898713) supersedes v0.4.0 as the code that both texts cite.

No profiler changes: `variants/` is that of v0.4.0, and the runs of D78 were made with v2.1 and
v3.3 of v0.3.2, as those of December. What is new:

- `bench/run-intp-bench.sh`: the neighbors `app13_disk` and `app11_net`, which run only when
  `--workloads` names their pair (D78). The stage without it is the design of D63.
- `bench/analyze-neighbors.py`: a set with these neighbors has the cells that it ran (D78), and
  the part `per_operation` gives the rates per completed operation and the direction of each
  change (D79, D80). On the runs of D63, the tables of D72 are the same, byte for byte.
- The results of both, D80 and D81.

**The data file.** `across-intp-second-host-runs-20270102.tar.xz` is attached to the release and
is a file of its Zenodo record, as is the file of December (3.6 MB, SHA-256
`0239b0d6c91c9f4df77c79aca7f7d06dd5e7ca9c05527b255e4547384a35f984`). It has the output of the 240
runs of D78 and of the 4 of its trial as the harness wrote it, what the queue logged, and a guide,
`00-README.md`. As in the file of December, the name of the host is `second-host` in the 492
files that `REPLACED.tsv` lists, the empty work directories are not there, and `MANIFEST.sha256`
has the checksum of each of the other 2,391 files. The file of December
(`across-intp-second-host-runs-20261231.tar.xz`) is unchanged and is also attached; `SHA256SUMS`
of the release has the checksums of both.

**How the set ran.** The queue is that of D63 (`bench/second-host/run-rounds.sh`) with one block.
For each round it asks the harness for the 30 cells by name, with the placement of D63:

```bash
INTP_BENCH_CPUS=16 INTP_BENCH_MEMS=0 INTP_BENCH_VM_PACKAGES=0 bash bench/run-intp-bench.sh \
    --variants v2.1,v3.3 --portable-metrics --duration 60 --warmup 15 --cooldown 10 --seed 78 \
    --stage neighbors --env vm-guest --reps 8 --skip-build --vm-image <image> --output-dir <dir> \
    --workloads <victim>__vs__idle,<victim>__vs__app13_disk,<victim>__vs__app11_net,...
```

**What was checked,** on 2 January 2027: the analysis over the data file prints the tables of D81
and writes the same files as over the runs on the host, byte for byte; the file opened in a new
directory has the checksums of its manifest; no file has the name or an address of the host.

**The DOI in `CITATION.cff`.** Until Zenodo gives this release its version DOI, `doi:` is the
concept DOI, as it was in the commit of v0.4.0. The commit that first named v0.5.0 left the
version DOI of v0.4.0 there; it was found before the tag, and
`ci/tests/test_release_names.py` now fails when `doi:` is that of another release.

*Effect on the archives:* none. One data file is new.
