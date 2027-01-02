# PAPER-SYNC — mapping doc for `main-jsa.tex`

Produced from the repo-side fixes applied per `jsa-repo-fix-brief.md`
(2026-09-16). One row per change, ordered by paper section. This document
does not edit the `.tex` — it hands the maintainer everything needed to do
that by hand. **Rows marked ⚠ change a number the abstract or conclusion
quotes directly; get explicit sign-off before editing those.**

> **For editing the `.tex`, use `TEX-EDIT-GUIDE.md`**, kept alongside
> `main-jsa.tex` in `paper-assets/` (not versioned here) (full-paper audit,
> exact find/replace strings keyed to line numbers, decisions D1–D5). This
> table stays as the change log. Where the two disagree, the guide is
> newer: it corrects the oracle row below (paired test) and adds findings
> this table never covered (cadence exceptions, VM CPU range, overhead
> disclosure gap, sensitivity-arm updates).

| Section/Fig/Table | Old claim/number | New claim/number | Source artifact | Notes |
|---|---|---|---|---|
| `fig:availability` (Fig 1) | Two states per cell: available / structurally unavailable | Three states: available / **available via proxy backend** / structurally unavailable. v2.1 vm-guest `llcocc` moves from implicitly "available" to explicitly "proxy" | `bench/intp_metrics.parse_backend_status`, `cross-deployment-tagged.tsv`, regenerated `fig_availability.pdf` | New hatch pattern in legend; see `docs/DECISIONS-container.md` C36 |
| `fig:claimclass` (Fig 3) | Cell shading = claim class only | Same shading + a hatch overlay on cells backed by a proxy reading (only `llcocc`×`vm-guest`×v2.1 cells) | same as above, regenerated `fig_claimclass.pdf` | Claim class itself (descriptive) is unchanged — only provenance is now marked |
| `sec:w4`, ¶"RDT metrics die at the hypervisor" | (implicitly) mbw/llcocc both go structurally dark in the VM under both variants | v3.3: both structurally dark. **v2.1: `mbw` dark, `llcocc` is a live reading via the miss-ratio proxy fallback (`resctrl → proxy_from_miss_ratio`), not dark** — a real asymmetry between variants worth stating, not silently corrected away | `variants/v2.1-c-abi-cgroup/src/llcocc.c:130-142`; `docs/DECISIONS-container.md` C36 | The v3.3 counterpart ("v3.3 \`--\`-not-\`0\`") stands as already written |
| `sec:w4` / `tab:envs` area, CPU ratio discussion | "1.45 to 1.70 (v2.1) and up to 3.0 to 3.35 in the one-third-footprint run" presented without a mechanism | Add one sentence: the ratio tracks the host/guest CPU-count ratio (48 physical threads / 16 guest vCPUs = 3.0x); renormalizing by that ratio collapses 7 of 10 measured cells into the 0.8-1.25 corridor (checked, not fully proven — 3 cells, mostly low-utilization workloads, remain outside) | `results/p2-15metric-xdeploy-1of3/vm-cpu-renormalized.tsv`; `docs/DECISIONS-container.md` C37 | Disclose the hypothesis and what was checked either way, per the brief |
| `sec:discussion:threats`, "Mid-campaign corrections" (iv) | "`netp` never activates in v2.1 in any environment" | Confirmed correct as currently written — verified against `fingerprints.tsv`: app19 94/94/99, app22 8.5/6/5 (bare/container/vm-guest), avail_frac=1, matches the already-stated correction exactly | `results/p2-realapps-combined/fingerprints.tsv` | No `.tex` change needed; searched for a stale repo-side table making the old (false) claim and found none — the correction already landed correctly |
| `fig:membwproxy` (Fig 9) caption | "The estimated memory bandwidth tracks true memory traffic (uncore IMC read plus write counters)" | "...moves consistently with its own generating signal — a consistency check, not an independent validation (`membw_est` is derived from the same LLC-miss counter the x-axis plots)" | `results/_final/reports/portable-faithfulness.md` (already states this correctly); current renderer's x-axis already says "ground truth: LLC misses/s" — only the `.tex` caption text is stale | The mismatched wording only ever existed in a **superseded** renderer (`plot-p2-15metric.py`, now also fixed for hygiene) — the live figure was never wrong, only this caption sentence is |
| `sec:discussion:threats`, "Simulation limits" area (overhead numbers, `fig:overhead` caption) | "5.6 to 7.7% for v3.3" (disk reference) | Full range both signs: v2.1 disk −9.4% to +2.5%, v3.3 disk −7.5% to +7.7% (n=3/cell — too thin to resolve small effects; flagging as a low-cost future addition, not fabricating more reps) | `results/p2-cadence-overhead/overhead-vs-cadence.tsv` | — |
| `fig:cadence` (Fig 5) caption / body prose near "holds within ±10%... few percent" | Narrower than what Fig 5 itself shows | Scope the ±10%/"few percent" language explicitly to steady-state canonical metrics; the regime workload's `llcmr`/`membw_est` reach −26.5% to −28.5% by 5s cadence (confirmed exact) | `results/p2-cadence-sweep/cadence-fidelity.tsv` | Text-only correction, no data issue |
| `sec:cost:tiers`, `fig:tiers` (Fig 15) ⚠ | "the full-fingerprint classifier scores $5753 \pm 534$" | **$4283.5 \pm 138.2$** (n=20, this session's independent psp-keyed rerun; agrees with the project's own prior n=20 rerun, 4402.3±133, to within 2.7%) | `bench/iada/DECISIONS-sim-experiments.md` S10; `bench/iada/results/sim-experiments-20260916/gate-B-psp-n20.tsv` | Old number kept as documented history (schedlat-keyed, superseded), not deleted. **`paper-assets/figs/fig_tiers.pdf` regenerated from the rebuilt runs only** (T1/A `gate-T1-A-n10.tsv` 6520.9 ± 185.3 / 3618.8 ± 242.9, B `gate-B-psp-n20.tsv`; the older n=5 T1/A run is no longer used). **Also: the figure's in-image explanatory paragraph (the italic block below the two panels) was removed** — put this in the Overleaf `\caption{}` instead, verbatim as it read: "Canonical-7 (T1) and proxy-swap (A) share the same 5-class interference model, so their interference degradation index is directly comparable: replacing the VM-blind RDT memory metric with its portable proxy cuts that index by ~43% in the guest. Full-15 (B) adds a 6th 'oversubscription regime' class the canonical fingerprint cannot represent (T1 mislabels that workload as 'mem'); B carries an extra degradation factor, so its still-lower-than-canonical IDI is achieved while modeling interference the others miss." |
| `sec:cost:tiers`, same figure/discussion ⚠ | "a 10% lower IDI" (B vs canonical, discussed relative to the old 5753/5382.5 baseline) | **~34% lower** (4283.5 vs T1 6520.9, both from the rebuilt runs; T1→A becomes ~45%). The caption text above predates the oracle result; use the guide's E28 caption instead | same | Both supersede "10%" |
| `sec:cost:tiers` / `tab:transfer-gate` (Table 7, Fig 16) | CV acc "near perfect... 0.998–1.000" (within-deployment 5-fold CV) | **Confirmed, not revised**: grouped-by-repetition CV (fixing a real train/test leakage mechanism) reproduces the same 0.998–1.000 range to within 0.0003 accuracy. The leakage mechanism is real and fixed (repo-side), but empirically does not explain the near-ceiling accuracy — every class is a single-resource synthetic stressor, maximally separated by construction, so even leakage-free CV stays near-perfect | `bench/iada/CV-LEAKAGE-FIX.md`; `results/iada-trainsets/tier-eval{,-grouped}.tsv` | ⚠ downgraded from likely-drops to confirmed-unchanged — the brief expected this number to fall; it didn't, and that's the honest finding. No `.tex` change needed to the number itself; consider a one-sentence footnote that grouped CV was checked and confirms it |
| `tab:transfer-gate` (Table 7 host→VM columns) | 0.507/0.426/0.780 (T1/A/B accuracy) | Confirmed unchanged (0.508/0.426/0.780, this session's rerun) — this split is deployment-disjoint by construction, not subject to the CV-leakage mechanism above; rerun only because underlying trainset generation changed (rep_id column added), not a methodology fix | `bench/iada/CV-LEAKAGE-FIX.md` §2.3 note; `results/iada-trainsets/tier-eval-transfer.tsv` | — |
| `sec:methodology:pipeline`, "simulated-annealing placement with migration" | Implies migration cost is optimized | Add a scoping caveat: the SA/SAO search objective (`getTotalInterferenceCost()`) never included migration cost — `migvalue=10` only ever entered a *reported* log line. **Repaired and sensitivity-tested this session**: `-Diada.migCost` flag added to the objective; at the tested magnitude (10, matching the existing reporting constant), no significant change to IDI or migration count (null result, both 95% CIs include zero) | `bench/iada/DECISIONS-sim-experiments.md` S11 | Migration-blindness caveat is the load-bearing sentence regardless of the null result — state both |
| `sec:methodology:pipeline`, "against EVEN, CIAPA, and Segmented baselines" | Promised but never shown anywhere in the repo | **All three now resolved.** **EVEN**: run (first time ever), `interference_avg` T1 49796.5, A 58263.1, B 32790.7 — deterministic (round-robin has no randomness), 6.7-16.2x worse than IASA's search on every tier. **CIAPA**: also now run (first time ever) after fixing a real pre-existing bug (hardcoded 600-sample analysis window crashed against this campaign's 120-sample traces; the first fix attempt avoided the crash but silently degenerated CIAPA's SA search into a no-op — properly fixed, verified non-degenerate) — `idi_avg` T1 15946.6±1079.9, A 13164.7±338.5, B 13004.4±341.9, giving a coherent **IASA < CIAPA < EVEN** ordering on every tier. **Segmented**: confirmed not a distinct code path anywhere in `CloudSimInterference/src` (zero grep hits) — external-citation-only. | `bench/iada/DECISIONS-sim-experiments.md` S12; `bench/iada/results/sim-experiments-20260916/{even-baseline-t1ab-n10,ciapa-baseline-t1ab-n10}.tsv`; **new figure `paper-assets/figs/fig_baselines.pdf`** (`bench/plot/plot-fig-baselines-oracle-jsa.py`, `fig_baselines()`) — grouped bars, log-scale y-axis, IASA/CIAPA/EVEN × 3 tiers | Only "Segmented" still needs a `.tex` decision: drop it from this sentence, or reword to cite it as lineage-only, not run here. EVEN and CIAPA can both go in as real baseline rows/figure series now. **New figure needs a `\widefig{figs/fig_baselines.pdf}` + caption + `\label{fig:baselines}` inserted near this sentence** — not wired into the `.tex` yet |
| `sec:cost` general (no current location — new subsection/paragraph needed) ⚠ | T1/A/B's IDI numbers presented as directly comparable | **Oracle-scoring completed, with a real result.** Each tier's own IDI is self-scored by its own classifier; re-scoring each tier's final placement with a common (tier B) classifier over an identical window shows **T1's self-score is significantly pessimistic vs. the common yardstick** (self 4810.6±276.0 vs. oracle 3843.6±275.9, Δ −967.0, 95% CI [−1196.4,−741.6] — excludes zero), while A's self-score is slightly optimistic (self 3817.0±302.0 vs. oracle 3978.7±402.2, Δ +161.7, **paired** 95% CI [+57.6,+282.9] — excludes zero; an earlier unpaired CI [−127.6,+458.9] was wrong because self and oracle score the same placement). B is an exact self-consistency check by construction (Δ=0). **Across tiers on the common reference, T1 and A placements are not distinguishable (Δ +135 [−149,+421], p=0.39)** — see `paper-assets/TEX-EDIT-GUIDE.md` D1 for what this means for the 43% headline. | `bench/iada/DECISIONS-sim-experiments.md` S13; `bench/iada/results/sim-experiments-20260916/oracle-t1ab-n10.tsv`; **new figure `paper-assets/figs/fig_oracle.pdf`** (`bench/plot/plot-fig-baselines-oracle-jsa.py`, `fig_oracle()`) — paired self/oracle bars per tier, `*`/`n.s.`/self-check(Δ=0) significance tags (rep-level bootstrap, N=10000, seed 20260607, same convention as `p2_ci.py`) | This is the brief's own "most open-ended item," now a genuine finding, not just a caveat: T1's self-scoring problem is a measurable, one-directional bias, not merely a "different scale" comparability note. Worth its own short paragraph/subsection near `sec:cost:tiers`, not just a footnote. **New figure needs a `\widefig{figs/fig_oracle.pdf}` + caption + `\label{fig:oracle}` inserted in that new subsection** — not wired into the `.tex` yet |
| `app:audit`, `fig:a1` (Fig A.1) | Host-count sweep 9→28, flat, framed as "the published host-scaling curve is therefore not reproducible" | **Add a pointer, don't replace**: a new, genuinely density-varying sweep (via a different, newly-added lever — `-Diada.hosts`/`PM_COUNT` turned out to never control placement density at all, due to a hardcoded 4-containers-per-host packing ratio in `xxIntExample.java`) finds a real consolidation curve: IDI 0 → 0 → 64 → 118 → 4264 as apps/host rises 1.0 → 1.5 → 2.0 → 2.82 → 4.0 (n=5/point; the two sparsest points could only report a single-interval, non-converged value due to a separate SA-search performance limitation at low host-density — disclosed, not hidden) | `bench/iada/DENSITY-SWEEP.md`; `F-simexp-density` figure; `bench/iada/results/sim-experiments-20260916/density-sweep/` | New appendix figure/paragraph, existing Fig A.1 text stays accurate for the sweep it describes |
| `sec:conclusion`, "adoption of the psp-keyed regime levels once the rekeying decision is finalized" ⚠ | Framed as still-pending future work | **Resolved this session — adopt, don't leave as future work.** The psp re-key is adopted as tier B's banked default (see the `fig:tiers` row above); rephrase or remove this clause | `bench/iada/DECISIONS-sim-experiments.md` S10 | This sentence becomes stale/contradictory if the `fig:tiers` row above is applied and this isn't also updated |
| `sec:cost:sensitivity` (§7.4) provenance sentence | "They come from two simulation passes... the startup-delay, host-count, ramp-shape, and table-substitution arms come from the earlier pass" | **All arms except the host-count arm now come from the rebuilt toolchain.** E1/E4/E5 were rerun this pass on the psp-keyed build; E3 deliberately not rerun (the density sweep already explains its flatness structurally) | `bench/iada/DECISIONS-sim-experiments.md` S15; `TEX-PATCH-S15.md` §7.1 | Provenance only, no number changes |
| `sec:cost:sensitivity` (§7.4) ramp-shape sentence | step **+1200** CI [+832, +1631]; measured **−619** CI [−744, −482] | step **+996** CI [+801, +1213]; measured **−565** CI [−681, −441] ($n=10$/arm, pooled B reference 4288.4 ± 146.4, n=30) | `sim-experiments-20260916-s15/e4-ramp-{step,measured}-B-psp-n10.tsv`; `summary-s15.tsv` | Same direction and significance as August; both CIs still exclude zero, so the lead-in "both magnitude and shape move the index" is unchanged. Convex remains n.s. (+70) and is still not quoted |
| `sec:cost:sensitivity` (§7.4) table-substitution sentence | "IDI scales by **16 to 25\%**... a combined run of the re-key with the published table (full-fingerprint **$3459 \pm 87$**)" | "IDI scales by **18 to 31\%**... with the published table the full-fingerprint classifier scores **$3507 \pm 159$**". Per tier: T1 −22.0%, B −18.2%, A −30.8% | `sim-experiments-20260916-s15/e5-degtable-paper-{B-psp,T1A}-n10.tsv` | All three tiers from **one build** for the first time; supersedes both the old E5 arm and the S8 combined run. **Tier ordering T1 > B > A is preserved** under the published table, so that clause stands |
| `sec:cost:sensitivity` (§7.4) startup-delay sentence | "finds no significant effect for any configuration" | **Confirmed unchanged.** Rerun on all three tiers x {0, 10, 50} s, n=10 each: all nine cells n.s. | `sim-experiments-20260916-s15/e1-startup-{0,10,50}-{B-psp,T1A}-n10.tsv` | No `.tex` change needed. Standing oddity recorded in S15: at the committed 100 s delay only ~19 post-startup samples exist, yet moving to 0 s changes nothing — raised with the simulator's owner as Q2 |
| `sec:cost:oracle` (§7.5), body ⚠ | "On **the common reference**, canonical-7 and proxy-swap placements are statistically indistinguishable" | "On **the full-fingerprint reference**, ..." — that result is one column of a 3x3 matrix, not a reference-free statement | `sim-experiments-20260916-s15/oracle-ref{T1,A}-t1ab-n10.tsv`; S15 Phase 4 | **Not in the original brief**; required once the matrix showed reference dependence. Precision fix, same data |
| `sec:cost:oracle` (§7.5), appended sentences ⚠ | (nothing — only the tier-B reference existed) | **Case 4: reference-dependent.** Each reference ranks its own configuration first. A − T1: **+135 n.s.** (B ref), **+936** CI [+604, +1231] * (T1 ref), **−227** CI [−434, −21], Welch p=0.057 (A ref). No reference-free placement ordering exists at $n=10$ | same; `summary-s15.tsv`; S15 Phase 4 | Self-checks exact (Δ=0) on all three diagonals, every rep. Tier B's penalty under the 5-class references is mechanical: its regime workload is relabelled plain `cpu` in **100%** of 480 rows (`bench/iada/scripts/label-app16-under-references.R`) |
| **Abstract** ⚠ | "yet **a common classifier rates both placements alike**" | "yet **which placement a common classifier prefers depends on which classifier is used**" | S15 Phase 4; `TEX-PATCH-S15.md` §7.6 | Case 4 consequence. The paper's underlying caution (the 45% gap is an estimate, not a placement gain) **survives and sharpens**; only the justification changes |
| **Highlight 4** ⚠ | "A 45\% simulated IDI gain from a metric proxy **vanishes on a common yardstick**." | "A 45\% simulated IDI gain from a metric proxy **is an estimate, not a placement gain**." | same; `TEX-PATCH-S15.md` §7.7 | Case 4 consequence |
| **Contribution list** (§1) ⚠ | "a common-classifier re-score shows that this gap lies in the scheduler's estimate rather than in placement quality" | "re-scoring against each classifier in turn shows that this gap lies in the scheduler's estimate rather than in placement quality, **no placement ranking surviving a change of reference**" | same; `TEX-PATCH-S15.md` §7.8 | Case 4 consequence |
| **Conclusion** ⚠ | "a common-classifier re-score finds the resulting placements **indistinguishable from the canonical ones**" | "re-scoring against each classifier in turn finds **no ranking of the resulting placements that survives a change of reference**" | same; `TEX-PATCH-S15.md` §7.10 | Case 4 consequence |
| `sec:cost:tiers` forward reference | "Section~\ref{sec:cost:oracle} **separates** that estimation effect from placement quality." | "Section~\ref{sec:cost:oracle} **tests whether** that estimation effect can be separated from placement quality." | same; `TEX-PATCH-S15.md` §7.11 | **Not in the original brief.** §7.5 no longer separates the two effects — it shows they cannot be separated at this $n$ |
| `sec:cost:oracle` (§7.5) figure | `fig_oracle.pdf` only (self vs tier-B oracle) | **New optional figure `fig_oracle_matrix.pdf`** — 3x3 placement-configuration x reference-classifier matrix, self score marked per bar, hatching on the three exact self-checks | `bench/plot/plot-fig-baselines-oracle-jsa.py` `fig_oracle_matrix()` (new `--s15-root` flag); rendered to `new-fig/` | **`fig_oracle.pdf` is unchanged** — verified by pixel comparison against `figs.zip`: all six bars identical in position and height. Maintainer chooses which figure to use; the matrix needs its own `\widefig` + `\label{fig:oracle_matrix}` |
| `sec:methodology:campaigns` | "710 environment-versus-bare comparisons" | **994** | regenerated `cross-deployment.tsv` (`final/01-tier-a-cross-deployment`) | Rows grow because app16/app17 enter the analyzer (`intp_metrics.discover_workloads`); the campaign itself always had them |
| `sec:results` cpu-range sentence | "(0.92 to 1.03)" | unchanged, now tool-backed | `docs/reports/p2-cross-deployment-15metric.md` §1 (incl. app16 rows: 1.00× host / 3.03× guest) | Range statement already correct after the tex fix |
| `sec:results` (6.1.1) cpu against the reference | "ratios of 0.92 to 0.99" over the 60 host combinations above 5 % | **"0.91 to 0.99"** | `bench/analyze-host-agreement.py final/01-tier-a-cross-deployment` | C42: without the 15 Incus init.scope runs, Incus v2.1 app01 goes from 0.923 to 0.914. `INTP_ALL_RUNS=1` gives the previous 0.92 |
| `sec:results` (6.1.1) llcmr rank agreement | "0.85 over the 70 host combinations" | unchanged, now tool-backed | same script | 0.846 with every run, 0.847 without the C42 runs |
| `fig:faithfulness`, `fig:preempt`, `fig:claimclass`, Figure S2 | figures with every run | regenerated without the C42 runs | `bench/render-jsa-paper-figures.sh` (`--all-runs` renders the previous version) | The changes are listed in docs/DECISIONS-container.md C42; Figures 1, 3, 5 to 8, S1, S3 and S4 are pixel-identical |
| `sec:results` portable paragraph + `fig:membwproxy` caption | "on the one-third-footprint host cells, ρ=0.81 over 70 cells" | unchanged, now tool-backed | `docs/reports/p2-portable-15metric.md` §2 host-only rows (0.804/0.807, n=35 per variant = 70 pooled) | Optionally also cite the portable campaign's new host-only rows (0.984/0.979, n=30) as the cleaner estimate |
| `sec:results` cadence paragraph | "rises by 40 to 45%" / "5.5% at 0.1 s to 68% at 5 s" | unchanged, now tool-backed | new `docs/reports/p2-cadence-sweep-by-env.md` (psp +40%/+45%; v3.3 cpu 6→69) | The by-env report is the citable artifact for both guest-specific effects |
| `sec:w5` direction sentence | "16 of 17 … 16 of 19" | unchanged, now tool-backed | `docs/reports/w5-victim-delta.md` direction summary | Sentence stays host-scoped; the guest's 4 rising llcocc cells (v2.1 proxy reads) are now visible in the same table |
| `sec:w5` v3.3 victim `mbw`; `fig_victim.pdf`, `fig_vmproxy.pdf` (Figures 5 and 6 of the revised manuscript) | v3.3 victim `mbw` falls under colocation (δ = −1) while v2.1 rises, read as a disagreement between the variants | v3.3 rises for app01_ml_llc (+3.2 bare metal, +1.8 Docker) and app11_sort_net (+3.0, +2.7), falls for app07_ordering (−3.0 in both) and is flat for app13_query_scan on bare metal (+0.2 in Docker, δ = 0.67), the direction v2.1 reports. Direction summary, host `mbw | v3.3`: 7 significant, 2 falling, 5 rising (was 8, 8, 0). The disagreement was a mixed-ceiling artifact | `bench/intp_metrics.py` `mbw_scale`, `provenance/mbw-ceiling.tsv`, regenerated `docs/reports/w5-victim-delta.md`, `w5-victim-delta-tagged.tsv` and both figures | C39. Already changed in the revised manuscript. No other row of the direction summary moves, so the direction sentence above stands |
| `sec:results` (6.4.2) sampling-interval sentence; Figure 8 | "`llcocc` rises by 10 to 16%" | **"9 to 16%"** | `docs/reports/p2-cadence-sweep.md` (regenerated); `fig_cadence.pdf` from the regenerated `cadence-fidelity.tsv` | D31: the pooled v2.1 curve of app05_streaming includes the guest's proxy; rebuilt from `llcmr`, its largest deviation is 9 %. `INTP_LLCOCC_RAW=1` gives the previous 10 |
| `sec:results` (6.1.2), guest `llcocc` of the C variant; Supplementary S2 | "from an estimate based on the LLC miss ratio" | "from an estimate, the LLC miss ratio of the same sample", with a pointer to a new item of Supplementary S2, which records the defect of the archived estimates (D29) and that the analysis rebuilds them | DECISIONS.md D29 and D31 | The `sec:w4` row above ("a live reading via the miss-ratio proxy") holds for the rebuilt values only |
| `sec:w5` direction sentence | "16 of 17 … 16 of 19" | unchanged | `docs/reports/w5-victim-delta.md` (regenerated) | D31: the guest `llcocc` row of v2.1 is now 5 significant cells, 1 falling and 4 rising, the same as its `llcmr` row; it was 4, 0 and 4. Figures 5 and 6 are pixel-identical |
| Figure S2 (`fig_anomaly.pdf`) | KVM guest box of the `llcocc` panel above bare metal (median 10.4 against 6.0) | below bare metal (2.2); the panel title does not change | `aggregate-means.tsv` (regenerated) | D31 |
| Figure S2 (`fig_anomaly.pdf`, `figA_anomaly_v33.pdf`) | `netp` panels without the KVM guest; title of the C variant's panel "n.s. (p=0.429)" | KVM guest box at 0 in both panels; title "n.s. (p=0.437)" | `aggregate-means.tsv` (regenerated) | D32: the table lacked the guest's `netp`. The eBPF title stays n/a |

## v0.2.1 (C38 / D16 / D17): v2.1 scheduler metrics and RDT enrollment

Already changed in the manuscript. Keep these in sync, and do not reintroduce
claims about v2.1 `schedlat`/`psp` on real applications:

| Section | Current manuscript text | Source |
|---|---|---|
| §4.3 | `idle_preempt` = rate at which the target's tasks are dispatched onto a previously idle CPU; `psp` = involuntary preemptions of the target's tasks | `intp_agg.bpf.h` `psp_count`/`idle_preempt_count`; C38 |
| §7 | `psp` grading sentence uses v3.3 values only (≈7 Redis and data-caching, ≈850 in-memory-analytics, ≈7400 web-search, ≈9900 DeathStarBench, bare metal) | `docs/reports/p2-tier{b,c}-15metric.md` |
| §7.2 | class counts stated "as measured by v3.3" | same |
| §3.2 Related Work | `psp` explicitly distinguished from Volpert's PSP; `schedthr` is the throttling guard | `docs/reports/8th-metric-vm-portable-design.md` §2 |
| Data availability | cites release v0.2.1 and the concept DOI; a `% TODO(v0.2.1)` comment in `main.tex` asks for the version DOI | D16 |

Figure entries (v0.2.1, D17):

| Figure | File | Source | Notes |
|---|---|---|---|
| `fig:fingerprint`, main text | `figs/fig_fingerprint_v33.pdf` | `plot-tierb-fingerprint.py fingerprints-tagged.tsv --variants v3.3 --pdf ...` | Replaces the cropped v3.3 half: self-contained (workload rows, container/vm-guest bands, class header, colorbar, legend). Proxy triangle on v3.3 `nets`; no app is under-driven on this data, so the marker and its legend entry do not appear |
| appendix, v2.1 | `figs/fig_fingerprint_v21_prefix.pdf` | same, `--variants v2.1 --mask c38-prefix` | Replaces `fig_fingerprint_v21.pdf`. Hatched cells = "pre-fix, not interpreted" (`C38_PREFIX_MASK`): `schedlat`/`psp` of app19 to app22 in all environments, `mbw`/`llcocc` of app19 to app22 in container. Needs a `\label` and caption in the appendix |

Both figures normalize color over the one variant shown (masked cells excluded),
so their colors differ from the old combined render; no data value changed. The
input TSV was regenerated from the frozen archive (`final/04-tier-b-realapps`,
`final/05-tier-c-dsb`) with `bench/analyze-tierb.py --tag-status`; its untagged
twin is byte-identical to `derived/p2-realapps-combined/fingerprints.tsv`.

To do after the release (the v2.1 re-run of C38 is not part of v0.2.1):

- [x] Replace `figs/fig_fingerprint_v21.pdf` and `fig_fingerprint_v33.pdf` in the paper assets (new renders above; upload to Overleaf).
- [x] §7.2 class-count sentence takes the real-application counts from v3.3 (DeathStarBench 4 classes on host and guest; the v2.1 MongoDB disk class is stated as a variant difference).
- [x] Fingerprint-figure caption: class counts per application from v3.3; the v2.1 pre-fix cells are declared.
- [ ] Insert the v0.2.1 version DOI, `10.5281/zenodo.23071202`, in Data availability and in the `sacilotto2026acrossintp` entry of `references.bib`, and remove the `% TODO(v0.2.1)` comment. The record holds the source zip, both data tarballs and `SHA256SUMS`. Any citation of the SBAC-PAD artifact (v0.1.0, no Zenodo record) must use the tag, never the concept DOI.
- [ ] Rebuild the PDF and the latexdiff against the reviewed snapshot (Version 1336).

## Figure labels after the advisor review (D21)

Figure text only; no value, scale, layout or page size changed. Figure
numbers are the manuscript's new order (README.md, "Figure and table map").
Replace each file in Overleaf `figs/` by hand.

| Figure | File | Old text | New text |
|---|---|---|---|
| Fig. 1, availability | `fig_availability.pdf` | panel titles `c-abi-cgroup` / `ebpf-core-cgroup`; rows `bare`, `docker`, `podman`, `lxc/incus`, `k8s`, `kvm-guest` | v2.1 / v3.3; bare metal, Docker, Podman, Incus, k3s, KVM guest |
| Fig. 2, architecture | `fig_arch.pdf` | column 3: classifier, three configuration boxes (`canonical-7`, `proxy-swap`, `full-fingerprint`), `CloudSimInterference (closed-loop placement)`, scheduling decision | column 3: interference classifier, one arrow, scheduling decision, inside the same "context, not evaluated" enclosure; matches the revised caption |
| Fig. 3, pipeline | `fig_pipeline.pdf` | footer joined with an em dash | "one command end to end: index.tsv is the single source of truth; resume is idempotent gap-filling keyed on CAMPAIGN_OUT" |
| Fig. 4, claim class | `fig_claimclass.pdf` | as Fig. 1 (variant titles, environment ticks) | as Fig. 1 |
| Fig. 5, faithfulness | `fig_faithfulness.pdf` | (a) titles `c-abi-cgroup` / `ebpf-core-cgroup`, corridor "0.8–1.25×", legend `docker` ... `kvm-guest`; (b) ticks `C-ABI v2.1` / `eBPF-CORE v3.3` | (a) v2.1 / v3.3, "0.8 to 1.25× equivalence corridor", Docker ... KVM guest; (b) v2.1 / v3.3 |
| Fig. 7, PSI | `fig_psi.pdf` | x ticks `bare` ... `kvm-guest` | bare metal ... KVM guest |
| Fig. 8, preemption | `fig_preempt.pdf` | as Fig. 1 (variant titles, environment ticks) | as Fig. 1 |
| Fig. 11, anomaly (v2.1) | `fig_anomaly.pdf` | y ticks `bare`, `container`, `container-podman`, `container-lxc`, `container-k8s`, `vm-guest` | bare metal, Docker, Podman, Incus, k3s, KVM guest; x tick values unchanged |
| Fig. 12, victim delta | `fig_victim.pdf` | panel titles `bare` / `container` / `vm-guest`; legend `canonical-7` | bare metal / Docker / KVM guest; legend "canonical" |
| Fig. 13, in-guest proxy | `fig_vmproxy.pdf` | right panel title `vm-guest` | KVM guest |
| Fig. 14, fingerprint (v3.3) | `fig_fingerprint_v33.pdf` | row bands `container` / `vm-guest` | Docker / KVM guest |
| Fig. A.1, anomaly (v3.3) | `figA_anomaly_v33.pdf` | as Fig. 11 | as Fig. 11 |
| Fig. A.2, fingerprint (v2.1, masked) | `fig_fingerprint_v21_prefix.pdf` | as Fig. 14 | as Fig. 14 |
| Graphical abstract | `graphical-abstract-JSA.pdf`, `.png` | title "What survives the deployment boundary?" | new figure: title "Interference profiling across deployment environments", two-line subtitle, metric-family availability panel (D21 item 4) |

Figs. 6, 9 and 10 are unchanged.

## v0.2.2 (C39 / C40 / D22 / D23): release referenced by the revised manuscript until v0.2.7

| Section | Manuscript text | Source |
|---|---|---|
| Data availability | code: release v0.2.2 of across-intp, by its version DOI (`sacilotto2026zenodo`); data: release v0.2.1 record, DOI 10.5281/zenodo.23071202 (`sacilotto2026data`); the maintained profiler is intp 0.10.0-beta2 (`sacilotto2026intp`) | D23 |
| §4.3, implementation variants | cpu normalization by the cgroup's CPUs is an option of v0.2.2 (`--cpu-norm cgroup`) and of intp 0.10.0-beta2; the experiments use the default, all online CPUs | C40 |
| Supplementary S2, correction (iii) | the factor comes from `provenance/mbw-ceiling.tsv` and is applied by the analysis scripts of release v0.2.2; the colocation table archived with the data predates it | C39 |
| Figures 5 and 6 | deltas with the v3.3 solo arm rescaled (C39) | `w5-victim-delta-tagged.tsv` regenerated |
| All figures | rendered by v0.2.2 (vocabulary in the table below) | D22 |

To do after the release:

- [x] v0.2.2 version DOI `10.5281/zenodo.24507470` in `CITATION.cff` and README.md (D24).
- [ ] The same DOI in the manuscript: `sacilotto2026zenodo` in `refs.bib` and Data availability (replaces `NNNNNNNN` and the `% TODO(v0.2.2 DOI)` markers).
- [ ] Replace the figure files in Overleaf `figs/` and `submission/figures/` with the v0.2.2 renders.
- [ ] Recompile the Supplementary Material and replace `submission/Supplementary_Material.pdf`.

## Figure vocabulary of the revised manuscript (D22)

Figure text only; values do not change. Numbers are the revised
manuscript's (Figure 1 to 10, Supplementary Figures S1 to S4). Replace each
file in Overleaf `figs/` and `submission/figures/` with the render of the
release that carries D22.

| Figure | File | Before (v0.2.1) | Now |
|---|---|---|---|
| Figure 1, attribution path | `fig_arch.pdf` | full three-column architecture | column 1 only (`--attribution-only`), as in the manuscript |
| Figure 2, faithfulness | `fig_faithfulness.pdf` | v2.1 / v3.3 | C / eBPF |
| Figure 3, `membw_est` | `fig_membwproxy.pdf` | v2.1 / v3.3 | C / eBPF |
| Figure 4, preemption | `fig_preempt.pdf` | v2.1 / v3.3 | C / eBPF |
| Figure 5, victim delta | `fig_victim.pdf` | canonical, portable, guard, proxy backend; v2.1 / v3.3 | original, complementary, control, estimate; C / eBPF; C39 deltas |
| Figure 6, in-guest metrics | `fig_vmproxy.pdf` | canonical RDT, portable proxy, unavailable in this deployment, reading via substitute backend, (proxy) | original (RDT), complementary, unavailable in this environment, reading from an estimate, (est.); C39 deltas |
| Figure 7, overhead | `fig_overhead.pdf` | v2.1 / v3.3 | C / eBPF |
| Figure 8, sampling interval | `fig_cadence.pdf` | (dir); v2.1 / v3.3 | (rank); C / eBPF |
| Figure 9, reliability levels | `fig_claimclass.pdf` | v2.1 / v3.3 | C / eBPF (legend: rank-based, estimate, f42518b) |
| Figure S2, anomaly | `fig_anomaly.pdf`, `figA_anomaly_v33.pdf` | unchanged | unchanged |
| Figure S3, real applications | `fig_fingerprint_v33.pdf` | v3.3; regime; reading via substitute backend (proxy) | eBPF; scheduling; reading from an estimate (the manuscript's file printed "isk" for "disk") |
| Figure S4, availability | `fig_availability.pdf` | v2.1 / v3.3; available (proxy backend); structurally unavailable | C / eBPF; available (estimate); unavailable |

Figure S1 (`fig_pipeline.pdf`) and Figure 10 (TikZ in the manuscript) do not
change.

## Guest llcocc rebuilt in the analysis (D31) and the guest's netp in Figure S2 (D32)

The four D31 rows and the D32 row of the first table are the whole change. To
do after the release that carries them:

- [x] Its version DOI in Data availability and in the Supplementary S2 item on the `llcocc` estimate: v0.2.7, 10.5281/zenodo.25218281, which was also the code the manuscript cited until v0.2.8 (D37).
- [x] Replace `fig_cadence.pdf` (Figure 8, also `submission/figures/Figure_8.pdf`), `fig_anomaly.pdf` and `figA_anomaly_v33.pdf` (Figure S2) in the manuscript's `figs/` with the release's renders; the other figures do not change (DECISIONS.md D31 and D32).
- [x] Recompile the Supplementary Material and replace `submission/Supplementary_Material.pdf`.

## v0.2.8 (C38, D34 to D37): release referenced by the revised manuscript until v0.3.0

| Section | Manuscript text | Source |
|---|---|---|
| Data availability, reference list | code: release v0.2.8, version DOI 10.5281/zenodo.25579627; data: unchanged, the v0.2.1 record | D37 |
| Section 4.2 and Table 2 | five defects of the conference releases, with two more: `llcmr` of v2 on one thread, `cpu` of v3.2 credited at switch-out | D27 item 5, D34 item 2, D36 |
| Section 6.1.1; Figures 9, S2 and S4; Section S3 | `mbw` and `llcocc` of the C variant in Incus were not measured, and are shown as unavailable | C38, F2 in Incus |
| Section 6.4.1; Section S2, item (xvii) | a network workload under both variants, on the campaign and on a second host | D36 |
| Section 7; Section S2, item (xvi) | the eBPF variant samples cache events, and loses part of them in two workloads | D35 |
| Table S4 | correlation between the conference releases with the readings of each defect left out | D36 |

Figures 9 (`fig_claimclass.pdf`), S2 (`fig_anomaly.pdf`) and S4
(`fig_availability.pdf`) change; the others are pixel-identical to v0.2.7.

## v0.3.0 (D27, D38, D40, D46, D47): release referenced by the revised manuscript until v0.3.1

The manuscript changed after v0.2.8, and its supplement now quotes readings of
`bench/cause-tests/`, which v0.3.0 is the first release to have. So it cites
v0.3.0. `bench/analyze-article-text.py` prints the numbers whose source below is
the archive.

| Section | Manuscript text | Source |
|---|---|---|
| Data availability, reference list | code: release v0.3.0, version DOI 10.5281/zenodo.25617184; data: unchanged, the v0.2.1 record | D47 |
| Table 4; Sections 6.3.2, 7.2 and S5 | a third of the host has 16 CPUs, not 16 cores: victim and aggressor have CPUs of their own and, with the usual numbering of the CPUs, share eight cores | cpusets of `bench/run-intp-bench.sh` |
| Section 5.3 | the earlier set has 864 runs, not 72: 72 combinations with 12 repetitions | `docs/reports/portable-faithfulness.md` |
| Sections 6.2.3 and 6.4.1; Section S2, item (xvii); Table S1 | the network load itself behaves differently under the two variants: up to 1.5 times the misses and 1.6 times `membw_est` in v3.3. Both variants cause it. v2.1 raises the throughput and lowers the misses with the cache counters that it opens for the cgroup, and the samples that v3.3 takes of the cache events add misses. How much each does depends on the state of the host. The programs of v3.3 in the network path add none. Replaces the cause given in v0.2.8 | archive; D40 and D46, `cache-misses` |
| Section 6.2.4; Section S3 | `psp` in the VM against the host; every load is preempted more often in Incus, because of its core-scheduling protection, and the network load twice as often in k3s and Incus, for a reason that was not found: a network stack of its own does not double the rate on the second host | archive; D40, `incus-preemptions` and `network-preemptions` |
| Section 6.3.2; Section S4 | what each victim loses: 25 to 63 % of its operations for four of the five, and the clock falls from 3.0 to 2.4 GHz | archive: `workload.log` and `groundtruth.tsv` of `02-w5-colocation` |
| Sections 6.3.2 and 7.2 | `schedthr` identified the CPU quota of an earlier set | archive: `superseded/p2-15metric-xdeploy` |
| Sections 6.4, 6.4.2 and 7.3 | a short interval does not improve the reading of a rare event, because the reference adds one preemption per sample and busy CPU. Replaces the advice to sample below one second | archive: `03-cadence-sweep`; D40, `reference-preemptions` |
| Section 7.3 | neither variant is exact on a network load | D36, D40, D46 |
| Section 7.4; Section S2, item (xvi); Table S1 | three loads lose cache events in the eBPF variant, not two: app13 reads 17 to 24 % low, and its `membw_est` changes in opposite directions next to the aggressor | archive; D38 |
| Section S4 | the list of metrics that fall under colocation is complete | `w5-victim-delta-tagged.tsv` |
| Section S5 | the 12 runs of DeathStarBench are at one of two levels of load | archive: `05-tier-c-dsb` |
| Section S5; Section S2, items (xiv) and (xv); Table S1 | on the host, `netp` was relative to the 10 Gbit/s bridge, and in the VM its base changed between runs. Relative to 1 GbE only the count of web-search is close to a limit, and could be one class higher | archive; D27 items 4 and 6 |
| Section S2, item (xv); Table S1 | `nets` of v3.3 takes its share of a network time that is cut at 100 %, so app19 and app22 read too low | archive; D45 |

No figure and no table of results changes. Done after the release:

- [x] Its version DOI in Data availability, the reference list, the supplement and the cover letter.
- [x] What it corrects, in both texts, without a change of the archived values: v3.3 counts every cache event (Sections 4.2 and 7.3, S2 item (xvi)), leaves loopback traffic out of `netp`, counts it in `nets`, and limits `nets` only at the end (S2 items (iv) and (xv)); a sample that misses threads has no value (S2 item (v)) (D42, D45).
- [x] The dissertation: the table of figure sources in its appendix names the scripts of `bench/plot/dissertation/` and the exploratory runs next to them.
- [x] The dissertation, Section 5.7: it quotes `disk-busy-time` and `socket-load` of `bench/cause-tests/` (D43, D44), and says where the tests are.

## v0.3.1 (D51, D52, D54): release referenced by the revised manuscript until v0.3.2

| Section | Manuscript text | Source |
|---|---|---|
| Data availability, reference list, supplement, cover letter | code: release v0.3.1, version DOI 10.5281/zenodo.25686492; data: unchanged, the v0.2.1 record | D54 |
| Figures 5 and 6 | the marks of significance: some changes that are not significant had the mark of a significant one | D52 |
| Figure 3 and its caption | a line at 64 bytes per miss instead of one at equal numbers of misses/s and MB/s; the caption says why the points lie below it | D54 |
| Figure S4 and its caption | all fifteen metrics instead of eleven; `nets` of the eBPF variant is an estimate | D54 |
| Figures 2 and 3 | "reference" and "0.8 to 1.25 interval", the words of the text, instead of "ground truth" and "equivalence corridor" | D54 |
| Figures S1 and S3 | the stage names of the text; larger numbers | commit f34d69d |
| Section 7.4, and a pointer to it in S2 | the processor counts the cache of tasks and not of devices, so the `llcocc` of an application that reads from disk is a lower bound, and a low one does not mean free cache; app13 only writes, and app07 reads, most likely its own memory from the swap, but more than a thousand times as much from memory | the two references there; D51; archive |
| The dissertation, Section 9.6, Tables 4.5 and 10.1, Section 10.4, Appendix A.3 | the same, with the test on the second host; app07 on that host too; app15 of the first study, whose `llcocc` may be too low; HiBench | D51, `disk-reads`, archive |

| The dissertation, Appendix A.4 | one command draws every figure that has data, `bench/render-dissertation-figures.sh`; the speed of each run on the second host is public | D54 |

No table of results and no conclusion changes. Except for the marks of Figures 5 and
6, the figures show the same data as before.

## v0.3.2 (D55 to D60): release referenced by the revised manuscript until v0.4.0

No figure, no table of results and no archived value changes.

| Section | Manuscript text | Source |
|---|---|---|
| Data availability, reference list, supplement | code: release v0.3.2, version DOI 10.5281/zenodo.25733183; data: unchanged, the v0.2.1 record | D60 |
| Section 5.1; Section S1 | the harness sets the CPU frequency governor to `performance`, and turbo stays on: on bare metal, the clock is 3.5 GHz with eight busy CPUs and 2.4 GHz with 28 | D56; archive, `metadata.txt` and `groundtruth.tsv`, with `bench/analyze-article-text.py` |
| Section S4 | the clock falls for all five victims when the aggressor starts, by 17 to 21 %, and per cycle the CPU victim does 20 % fewer operations. It was "21 %" twice, for the CPU victim only | the same |
| The dissertation, Chapters 4 and 5, Table 10.3, Appendix A.3 | what the watchdog of the harness adds to the overhead of v0.2, why v0.2 and v1.1 lose samples, what the correlations with the references say, and the two speeds of the disk | D55, `bench/analyze-first-study.py`, `stall-monitor` and `link-speed` of `bench/cause-tests/` |
| The dissertation, Sections 7.3, 9.3 and 10.5, Appendix A.3 | the clock is a part of what each victim loses on the first host, and not on the second, whose deep idle state (C6) is off | D56, and `busy-cores` of `bench/cause-tests/` |
| Section S7; the dissertation, Chapters 4, 5 and 10, Appendix A.3 | the pair of network loads stands still because the table of connections of the kernel is full, and not because of v0.2; also on the two kernels of the first study | D57, D58, and `connection-table` of `bench/cause-tests/` |
| The dissertation, Section 8.1 | the code that measures is the same in the research variants and in intp | D59 |

## Revision of December 2026 (D62): new figures and tables of the article

The archive is the same. The article shows each reading where it showed a summary, tests that
the containers are equivalent to bare metal, and correlates over the loads.

| Until v0.3.2 | Now | What changed |
|---|---|---|
| Figure 2 (`fig_faithfulness`) | Figure 2 (`fig_agreement`) | the ratios of `cpu` stay; below them, the readings of `cpu` and `llcmr` against the counters of the host |
| Figure 3 | Figure 3 | no rho: the points are single runs |
| Figure 5 (`fig_victim`), Figure 6 (`fig_vmproxy`) | Figure 4 (`fig_victims`) | every victim, metric and environment instead of the median of the victims |
| -- | Figure 5 (`fig_neighbors`), Figure 6 (`fig_cost`) | the experiments of the second host (D63) |
| Figure 7 (`fig_overhead`) | Figure S5 | the overhead on the first host, moved to the supplement |
| Figure 8 (`fig_cadence`) | Figure 7 (`fig_intervals`) | each environment instead of their median |
| Figure 9 (`fig_claimclass`) | Figure 8 (`fig_levels`) | the level alone, by the rule of Section 5.4 |
| Figure 10 | Figure 9 | the number |
| Figure S1 (`fig_pipeline`) | Figure S1 | the names come from the code of the automation, and are no longer typed in the script |
| Figure 4 (`fig_preempt`) | Figure S2 | moved to the supplement |
| Figure S2 (`fig_anomaly`) | -- | left out |
| -- | Table 6 | one workload in four situations |
| -- | Table 9 | the change of each victim inside the VM, and the speed that it keeps on bare metal |
| -- | Tables S2 to S4 | the defects of the conference releases, the unit and source of each metric, and the equivalence of the containers |
| Table S2 | Table S5 | rho over the loads, with its interval |
| Tables S3, S4 | -- | in [docs/ARTICLE-CORRECTIONS.md](docs/ARTICLE-CORRECTIONS.md), part 2; the MB of stress-ng has 2^20 bytes, so every ratio is 5 % lower (`bench/analyze-first-study.py`, D64) |
| -- | Table S6 | the loads that ran on two dates |
| -- | Table 10, Tables S7 to S12 | the experiments of the second host (D63, D65, D70 and D73) |

### The dissertation (December 29, 2026)

It took the figures, the equivalence test, the correlations over the loads, the rule of the
levels and the excluded runs (D62, D64, D66) from the article.

| In the dissertation | Statement | Source |
|---|---|---|
| Section 5.4 | the throughput of the overhead runs of the first study covers 100 s, and the profiler is active in the last 90, so the loss while it is active is 1.1 times the published one | `bench/run-intp-bench.sh` of v0.1.0 (`OVH_WARMUP`, `OVERHEAD_DURATION`); `throughput.tsv` of the 246 runs |
| Section 5.6, Table 5.5 | how much longer the HiBench jobs take with an additional workload | `bench/plot/dissertation/hibench-jobs.py` and its table |
| Section 5.3, Table 10.3 | in the HiBench runs the variants had no target, so they measured the whole system | `bench/hibench/run-hibench-subset.sh` of v0.1.0; `docs/ARTICLE-CORRECTIONS.md` |

## v0.4.0 (D61 to D76): release referenced by the revised manuscript until v0.5.0

The release has the figures and tables of the revision above and the experiments of the second
host. No value of the first host changes.

| Section | Manuscript text | Source |
|---|---|---|
| Data availability, reference list, supplement | code: release v0.4.0, version DOI 10.5281/zenodo.25852726; data: the v0.2.1 record for the first host, and the data file of v0.4.0 for the second | D76 |
| Section 6.3.3 with Figure 5 and Table 10; Section 6.4.1 with Figure 6; Section S8 with Tables S7 to S11 | what each victim loses next to neighbors of several kinds and which metrics respond, in a VM and on bare metal; the cost of the profilers on bare metal, in Docker and in a VM, and with the programs of June | D63, D65 and D69, with the results in D72; `bench/analyze-neighbors.py` on the data file |
| Section 6.4.1; Section S8 with Table S12 | the cost next to a second active cgroup differs in 6 of 24 comparisons, five of them of the network load, and a control of the same day attributes the four in Docker to the second cgroup | D70 and D73, with the results in D74; the same script |
| Section S8 | the rule fixed before the test gave no reason why the disk load stands still in a guest; the other readings point to the flushes of the journal | D71, with the result in D75; `bench/analyze-cause-tests.py` |
| The dissertation, Sections 9.4 and 9.5.2, Appendix A.3.8 | the same experiments | the same |

## v0.5.0 (D78 to D82): release referenced by the revised manuscript

The release answers a third review of the article. No value of v0.4.0 changes.

| Section | Manuscript text | Source |
|---|---|---|
| Data availability, reference list, supplement | code: release v0.5.0, version DOI 10.5281/zenodo.25898713; data: the v0.2.1 record for the first host, and the two data files of v0.5.0 for the second | D82 |
| Section 6.3.3 (Rates and throughput); Section S8 (Rates per completed operation) | in 16 of the 17 cases with degradation inside the VM, `psp` does not increase per second and does not decrease per completed operation; `membw_est` increases per second in 11 of them | D79, with the results in D80; `bench/analyze-neighbors.py --only per_operation` |
| Section 6.3.3 (Disk and network workloads); Section S8 with Table S13 | what each victim loses inside the VM next to a disk-bound and a network-bound workload in another VM, and which metrics respond: no waiting-time metric in any case | D78, with the results in D81; the same script over `d78/vm` of the second data file |

## Not requiring any `.tex` change

- CV-leakage fix (Phase 2.1): implemented, verified, does not move any number the paper currently cites — no text change forced, though a methods-section footnote noting the grouped-CV check would strengthen the reproducibility claim.
- Exemplar-diversity extension (Phase 2.2) and its dependent transfer-gate rerun (2.3): not completed — the required workloads exist only under pre-`--portable-metrics` variant names (v0.2/v1.1/v2/v3.2), not v2.1/v3.3. No paper claim currently depends on this, so no caveat is forced, but note it as unexplored if reviewers ask about exemplar diversity.

## Acceptance checklist cross-reference

- [x] `AUDIT-BASELINE.md` (`bench/iada/AUDIT-BASELINE.md`) — T1/A gate and CV/transfer numbers independently reproduced (within ~1.5%/exact); tier B's pre-fix baseline is the repo's own prior recorded value, not independently re-verified this session (patched before first measured) — gap stated plainly in the file itself.
- [x] Every fix has a dated, file:line-cited log entry (`docs/DECISIONS-container.md` C36-C37; `bench/iada/DECISIONS-sim-experiments.md` S10-S13; `bench/iada/CV-LEAKAGE-FIX.md`; `bench/iada/DENSITY-SWEEP.md`).
- [x] Grouped-CV numbers reported before/after (`CV-LEAKAGE-FIX.md`).
- [x] S8 rebank applied at the canonical config location (`~/iada-tier-rda/B/kmeans.R`, reconciled with the in-repo `bench/iada/tier-b-R/kmeans.R` copy), old number kept as documented history.
- [x] Oracle-scoring **fully implemented and run** (exceeds the brief's minimum bar of "caveat present if not completed"): T1 significantly pessimistic vs. the common yardstick, A slightly but significantly optimistic (paired test), B an exact self-consistency check; T1 and A placements indistinguishable on the common yardstick (S13).
- [x] EVEN run and reported; CIAPA **fixed and run** (not just documented as a gap) after two follow-up rounds (crash, then a silent no-op degeneracy, then a real working result); Segmented's non-existence as code stated plainly (S12).
- [x] Density sweep labeled new/exploratory, not merged into or presented as a rerun of E3/Fig A.1.
- [x] No `[pending ...]` cells left in this table.
- [x] No raw measurement data (`portable.tsv`, `groundtruth.tsv`) modified — only derived artifacts (`*-tagged.tsv`, trainset CSVs, simulation output TSVs, figures).
- [x] Nothing in `.tex` edited.
