#!/usr/bin/env bash
# render-jsa-paper-figures.sh -- one-shot reproduction of the JSA paper
# figure PDFs from the consolidated data archive.
#
# Usage:
#   bench/render-jsa-paper-figures.sh [--all-runs] [--raw-llcocc] [DATA_ROOT] [OUT_DIR]
#
# Three corrections are applied in the analysis; the archive itself is not
# modified, and each has a flag that renders the figures without it:
#
#   - The runs listed in provenance/excluded-runs.tsv (profiler attached to
#     the wrong target, C42) are left out of every analysis. The list is
#     checked against the data first, and the render stops if they disagree.
#     --all-runs keeps those runs (INTP_ALL_RUNS=1).
#   - An llcocc that came from the miss-ratio proxy (v2.1 in the KVM guest)
#     is rebuilt from the llcmr of the same row (DECISIONS.md D29 and D31).
#     --raw-llcocc keeps the archived readings (INTP_LLCOCC_RAW=1).
#   - The metrics listed in provenance/unmeasured-metrics.tsv (mbw and llcocc
#     of v2.1 in Incus, C38) are unavailable, not 0. The list is checked
#     against the data first. --raw-unmeasured keeps the archived zeros
#     (INTP_UNMEASURED_RAW=1).
#
# With the three flags the figures are those of the manuscript before the
# corrections, except the netp panels of fig_anomaly, which lacked the KVM
# guest (DECISIONS.md D32).
#
# Defaults:
#   DATA_ROOT = $HOME/IntP-JSA-consolidated-data
#   OUT_DIR   = $HOME/paper/figs
#
# The archive is treated as read-only: renderers whose inputs must sit inside
# the campaign directory (tagged TSVs, aggregate-means.tsv) run against
# symlink farms (cp -rs makes real dirs over symlinked files, so derived files
# land in the farm, not the archive). All other scratch output goes to a
# staging dir and only the final PDFs are copied into OUT_DIR. The farms and
# the staging dir are created under JSASTAGE (default /tmp) as jsa-camp-01,
# jsa-camp-02 and jsa-fig-render, and replaced on every run.
#
# Reference-only validation: regenerated derived TSVs are diffed against the
# old-name reference tree under JSAREF (default ~/results; never used as
# pipeline input). That tree predates both corrections, so it matches only
# with both flags; where it is absent the comparison is skipped.

set -euo pipefail

ALL_RUNS=0
RAW_LLCOCC=0
RAW_UNMEASURED=0
while [[ "${1:-}" == --* ]]; do
    case "$1" in
        --all-runs)   ALL_RUNS=1 ;;
        --raw-llcocc) RAW_LLCOCC=1 ;;
        --raw-unmeasured) RAW_UNMEASURED=1 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done
if [[ $ALL_RUNS -eq 1 ]]; then export INTP_ALL_RUNS=1; else unset INTP_ALL_RUNS; fi
if [[ $RAW_LLCOCC -eq 1 ]]; then export INTP_LLCOCC_RAW=1; else unset INTP_LLCOCC_RAW; fi
if [[ $RAW_UNMEASURED -eq 1 ]]; then export INTP_UNMEASURED_RAW=1; else unset INTP_UNMEASURED_RAW; fi

DATA="${1:-$HOME/IntP-JSA-consolidated-data}"
OUT="${2:-$HOME/paper/figs}"
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
REF="${JSAREF:-$HOME/results}"           # validation reference only
STAGE="${JSASTAGE:-/tmp}"
WORK="$STAGE/jsa-fig-render"             # staging
FARM1="$STAGE/jsa-camp-01"               # 01-tier-a-cross-deployment
FARM2="$STAGE/jsa-camp-02"               # 02-w5-colocation

cd "$REPO"
echo "== excluded runs and unmeasured metrics (provenance/*.tsv)"
python3 bench/check-excluded-runs.py "$DATA/final/01-tier-a-cross-deployment" "$DATA/final/02-w5-colocation" \
    "$DATA/dev-runs/container-solo-5cls-r2" "$DATA/superseded/intp-bench-20260605_130235"
if [[ $ALL_RUNS -eq 1 ]]; then
    echo "--all-runs: the listed runs are KEPT (manuscript version before the correction)"
fi
if [[ $RAW_UNMEASURED -eq 1 ]]; then
    echo "--raw-unmeasured: the zeros of v2.1 mbw and llcocc in Incus are KEPT (manuscript version before the correction)"
fi
if [[ $RAW_LLCOCC -eq 1 ]]; then
    echo "--raw-llcocc: the archived llcocc proxy readings are KEPT (manuscript version before the correction)"
fi
rm -rf "$WORK" "$FARM1" "$FARM2"
mkdir -p "$STAGE" "$WORK" "$OUT"
cp -rs --no-preserve=mode "$DATA/final/01-tier-a-cross-deployment" "$FARM1"
cp -rs --no-preserve=mode "$DATA/final/02-w5-colocation" "$FARM2"
# The analyses write these tables next to the runs. The commands of the README
# leave them in the archive too, and a write would go through the link.
rm -f "$FARM1"/{cross-deployment,cross-deployment-tagged,aggregate-means}.tsv \
      "$FARM2"/w5-victim-delta-tagged.tsv

WARN=()
warn() { WARN+=("$1"); echo "WARN: $1" >&2; }

diff_check() { # diff_check <fresh> <reference> <label>
    if [[ ! -r "$2" ]]; then
        echo "VALIDATION SKIPPED: $3 (no reference at $2)"
    elif diff -q "$2" "$1" >/dev/null 2>&1; then
        echo "VALIDATION OK: $3 matches $2"
    elif [[ -z "$(diff "$1" "$2" | grep '^>')" ]]; then
        local n
        n=$(diff "$1" "$2" | grep -c '^<' || true)
        echo "VALIDATION OK: $3 covers $2 exactly (reference is a strict subset; fresh adds $n lines -- consolidated archive includes the app16/app17 workloads the old tree's TSV predates)"
    else
        warn "$3 DIFFERS from $2 (see: diff $1 $2)"
    fi
}

echo "== [1/9] derived TSVs: cross-deployment plain + tagged (camp 01)"
# Figure 2 reads cross-deployment.tsv. The archive's copy predates the
# app16/app17 rows and the exclusions, so it is regenerated in the farm.
python3 bench/analyze-cross-deployment.py "$FARM1" \
    --out "$WORK/cross-deployment-plain.md" >/dev/null
python3 bench/analyze-cross-deployment.py "$FARM1" --tag-status \
    --out "$WORK/cross-deployment-report.md" >/dev/null
diff_check "$FARM1/cross-deployment-tagged.tsv" \
    "$REF/p2-15metric-xdeploy-1of3/cross-deployment-tagged.tsv" \
    "cross-deployment-tagged.tsv"

echo "== [2/9] Figures 2/3/4/8/14 (availability, psi, membwproxy, claimclass, preempt)"
mkdir -p "$WORK/figset1"
python3 bench/plot/plot-fig2-3-4-6-8-jsa.py "$FARM1" --out "$WORK/figset1" --tag-status
cp "$WORK/figset1/Figure_2.pdf"  "$WORK/fig_availability.pdf"
cp "$WORK/figset1/Figure_8.pdf"  "$WORK/fig_claimclass.pdf"
cp "$WORK/figset1/Figure_3.pdf"  "$WORK/fig_psi.pdf"
cp "$WORK/figset1/Figure_4.pdf"  "$WORK/fig_membwproxy.pdf"
cp "$WORK/figset1/Figure_14.pdf" "$WORK/fig_preempt.pdf"

echo "== [3/9] fig_arch (no data; the attribution path, Figure 1 of the revised manuscript)"
python3 bench/plot/plot-fig-arch.py --attribution-only --out "$WORK/fig_arch.pdf"

echo "== [4/9] fig_cadence (merged: pooled + sensitivity)"
# The fidelity table is regenerated from the sweep, so that the llcocc
# reconstruction reaches the figure; the archive's copy holds the archived
# proxy readings, and with --raw-llcocc the regenerated table must equal it.
python3 bench/analyze-cadence.py "$DATA/final/03-cadence-sweep" \
    --tsv "$WORK/cadence-fidelity.tsv" --out "$WORK/cadence-report.md" >/dev/null
if [[ $RAW_LLCOCC -eq 1 ]]; then      # without column 4, the reliability class, which D62 changed
    cut -f1-3,5- "$WORK/cadence-fidelity.tsv" > "$WORK/cadence-readings.tsv"
    cut -f1-3,5- "$DATA/final/03-cadence-sweep/cadence-fidelity.tsv" > "$WORK/cadence-readings-archive.tsv"
    diff_check "$WORK/cadence-readings.tsv" "$WORK/cadence-readings-archive.tsv" "cadence-fidelity.tsv without its class"
fi
# --out must be passed explicitly: its default mkdir trips over the repo's
# dangling 'results' symlink. No --by-env-tsv: the manuscript's figure has no
# per-environment row.
python3 bench/plot/plot-cadence-curves.py "$WORK/cadence-fidelity.tsv" \
    --out "$WORK/cadence-scratch" --jsa-merged "$WORK/fig_cadence.pdf"

python3 bench/analyze-cadence.py "$DATA/final/03-cadence-sweep" --by-env \
    --tsv "$WORK/cadence-by-env.tsv" --out "$WORK/cadence-by-env.md" >/dev/null

echo "== [5/9] fig_overhead (F9 JSA style; all side outputs redirected)"
python3 bench/analyze-cadence-overhead.py "$DATA/final/06-cadence-overhead-F9" \
    --tsv "$WORK/overhead-vs-cadence.tsv" --out "$WORK/overhead-report.md" \
    --fig "$WORK/overhead-scratch" --jsa-style "$WORK/fig_overhead.pdf"

echo "== [6/9] fig_pipeline (from the code of the automation)"
python3 bench/plot/plot-fig-pipeline.py --out "$WORK/fig_pipeline.pdf"

echo "== [7/9] fig_faithfulness (Figure_6_v2)"
mkdir -p "$WORK/fig6v2"
python3 bench/plot/plot-fig6-v2-jsa.py "$FARM1" \
    --report "$REPO/docs/reports/W4-faithfulness-r2.md" --out "$WORK/fig6v2" \
    | tee "$WORK/fig6v2.log"
cp "$WORK/fig6v2/Figure_6_v2.pdf" "$WORK/fig_faithfulness.pdf"
if [[ $(grep -o "(20, 20)" "$WORK/fig6v2.log" | wc -l) -eq 2 ]]; then
    echo "VALIDATION OK: faithfulness 20/20 cells for both variants"
else
    warn "fig_faithfulness: expected (20, 20) faith cells for both variants, see $WORK/fig6v2.log"
fi

echo "== [8/9] fig_anomaly + figA_anomaly_v33 (Figures 9/A3)"
python3 bench/plot/make-aggregate-means.py "$FARM1" --out "$FARM1/aggregate-means.tsv"
mkdir -p "$WORK/fig9"
python3 bench/plot/plot-fig9-a3-jsa.py "$FARM1" --out "$WORK/fig9"
cp "$WORK/fig9/Figure_9.pdf"  "$WORK/fig_anomaly.pdf"
cp "$WORK/fig9/Figure_A3.pdf" "$WORK/figA_anomaly_v33.pdf"

echo "== [8b/9] fig_truthscore + fig_idi_decomp (S16 sim TSVs, \\figph{S1}/\\figph{S2})"
# Sim-side figures: sources of record are the S16 rerun TSVs (see
# bench/iada/DECISIONS-sim-experiments.md S1/S2 entries). Intervals 2-5 of
# fig_idi_decomp come from s2-intervals.tsv, the tracked extract of the S3
# gate campaign's cloudsim.log "Algorithm: SAO" blocks. Without it they are
# re-parsed from JSAS3WORK (default /tmp/s3-work), and when that tree is gone
# too the renderer draws the s2-decomp.tsv endpoints only and warns.
SIM16="${JSASIM16:-$REPO/bench/iada/results/sim-experiments-20260917-s16}"
S3WORK="${JSAS3WORK:-/tmp/s3-work}"
python3 bench/plot/plot-fig-truthscore-jsa.py --data-root "$SIM16" --out "$WORK"
if [[ -s "$SIM16/s2-intervals.tsv" ]]; then
    python3 bench/plot/plot-fig-idi-decomp-jsa.py --data-root "$SIM16" \
        --out "$WORK" --intervals-tsv "$SIM16/s2-intervals.tsv"
else
    [[ -d "$S3WORK" ]] || warn "fig_idi_decomp: no s2-intervals.tsv and no $S3WORK; rendering intervals 1 and 6 only"
    python3 bench/plot/plot-fig-idi-decomp-jsa.py --data-root "$SIM16" \
        --out "$WORK" --s3-work-root "$S3WORK"
fi

echo "== [8c/9] fig_oracle + fig_oracle_matrix (S16/S6 n=20 oracle matrix)"
# Sim-side oracle figures. S6 re-scored the S1-saved final placements (n=20 per
# configuration) under all three reference classifiers, so the three columns
# share placements (bench/iada/DECISIONS-sim-experiments.md S6 entry). The
# renderer consumes the long-schema s6-oracle-scores.tsv; without it the n=10
# batch TSVs are used instead (flag omitted -> old behaviour).
if [[ -s "$SIM16/s6-oracle-scores.tsv" ]]; then
    mkdir -p "$WORK/figoracle"
    python3 bench/plot/plot-fig-baselines-oracle-jsa.py \
        --data-root "$REPO/bench/iada/results/sim-experiments-20260916" \
        --s15-root "$REPO/bench/iada/results/sim-experiments-20260916-s15" \
        --s6-scores "$SIM16/s6-oracle-scores.tsv" \
        --out "$WORK/figoracle"
    cp "$WORK/figoracle/fig_oracle.pdf" "$WORK/fig_oracle.pdf"
    cp "$WORK/figoracle/fig_oracle_matrix.pdf" "$WORK/fig_oracle_matrix.pdf"
else
    warn "fig_oracle/fig_oracle_matrix: $SIM16/s6-oracle-scores.tsv missing; keeping previous renders"
fi

echo "== [9/9] fig_victim + fig_vmproxy (W5) and Fig-14 fingerprints"
python3 bench/analyze-cross-deployment.py "$FARM2" --w5 --tag-status \
    --out "$WORK/w5-report.md" >/dev/null
diff_check "$FARM2/w5-victim-delta-tagged.tsv" \
    "$REF/p2-15metric-xdeploy-1of3-w5/w5-victim-delta-tagged.tsv" \
    "w5-victim-delta-tagged.tsv"
mkdir -p "$WORK/fig11"
python3 bench/plot/plot-fig11-fig12-jsa.py \
    "$FARM2/w5-victim-delta-tagged.tsv" --out "$WORK/fig11"
cp "$WORK/fig11/Figure_11.pdf" "$WORK/fig_victim.pdf"
cp "$WORK/fig11/Figure_12.pdf" "$WORK/fig_vmproxy.pdf"

echo "== [9b/9] fig_agreement, fig_victims, fig_intervals and fig_levels (DECISIONS.md D62)"
# They take the place of fig_faithfulness, fig_victim, fig_vmproxy, fig_cadence and
# fig_claimclass in the article and, since December 29, 2026, in the dissertation.
python3 bench/plot/plot-validity-figures.py "$DATA" --cross "$FARM1/cross-deployment.tsv" \
    --tagged "$FARM1/cross-deployment-tagged.tsv" --w5 "$FARM2/w5-victim-delta-tagged.tsv" \
    --cadence "$WORK/cadence-by-env.tsv" --out "$WORK"

# Fig 14 (paper) per-variant fingerprints: regenerate both real-app
# fingerprint TSVs, concatenate in the p2-realapps-combined order (tier-b rows
# then tier-c rows), render the combined F12 PDF, then one self-contained
# figure per variant (v0.2.1, D17): v3.3 for the main text, v2.1 with the C38
# pre-fix cells hatched for the appendix. crop-fig14-fingerprint.py is obsolete.
python3 bench/analyze-tierb.py "$DATA/final/04-tier-b-realapps" --tag-status \
    --tsv "$WORK/fingerprints-tierb-tagged.tsv" --out "$WORK/tierb-report.md" >/dev/null
python3 bench/analyze-tierb.py "$DATA/final/05-tier-c-dsb" --tag-status \
    --tsv "$WORK/fingerprints-tierc-tagged.tsv" --out "$WORK/tierc-report.md" >/dev/null
cat "$WORK/fingerprints-tierb-tagged.tsv" \
    <(tail -n +2 "$WORK/fingerprints-tierc-tagged.tsv") \
    > "$WORK/fingerprints-tagged.tsv"
diff_check "$WORK/fingerprints-tagged.tsv" \
    "$REF/p2-realapps-combined/fingerprints-tagged.tsv" \
    "fingerprints-tagged.tsv"
python3 bench/plot/plot-tierb-fingerprint.py "$WORK/fingerprints-tagged.tsv" \
    --out "$WORK/f12" --dataset p2-realapps-combined
F12_PDF="$(echo "$WORK"/f12/pdf/F12-real-applications-stress-several-resource-classes--*.pdf)"
cp "$F12_PDF" "$WORK/fig_fingerprint.pdf"   # banked fig_fingerprint.pdf is
                                            # exactly this uncropped render
python3 bench/plot/plot-tierb-fingerprint.py "$WORK/fingerprints-tagged.tsv" \
    --variants v3.3 --pdf "$WORK/fig_fingerprint_v33.pdf"
python3 bench/plot/plot-tierb-fingerprint.py "$WORK/fingerprints-tagged.tsv" \
    --variants v2.1 --mask c38-prefix --pdf "$WORK/fig_fingerprint_v21_prefix.pdf"

echo "== install into $OUT"
FIGS=(
    fig_availability fig_claimclass fig_psi fig_membwproxy fig_preempt
    fig_arch fig_cadence fig_overhead fig_pipeline fig_faithfulness
    fig_anomaly figA_anomaly_v33 fig_victim fig_vmproxy
    fig_agreement fig_victims fig_intervals fig_levels
    fig_fingerprint fig_fingerprint_v33 fig_fingerprint_v21_prefix
    fig_truthscore fig_idi_decomp
    fig_oracle fig_oracle_matrix
)
fail=0
for f in "${FIGS[@]}"; do
    if [[ -s "$WORK/$f.pdf" ]]; then
        cp "$WORK/$f.pdf" "$OUT/$f.pdf"
    else
        echo "MISSING RENDER: $f.pdf" >&2; fail=1
    fi
done
[[ $fail -eq 0 ]]

echo
echo "== per-figure checklist ($OUT)"
for f in "${FIGS[@]}"; do
    if [[ -s "$OUT/$f.pdf" ]]; then
        sz=$(stat -c%s "$OUT/$f.pdf")
        if [[ $sz -gt 1000 ]]; then st="OK"; else st="SUSPICIOUSLY SMALL"; fail=1; fi
        printf "  [%-18s] %-24s %8d bytes\n" "$st" "$f.pdf" "$sz"
    else
        printf "  [%-18s] %-24s\n" "MISSING" "$f.pdf"; fail=1
    fi
done

echo
echo "== llcocc reconstruction (DECISIONS.md D31) in the derived tables"
python3 - "$FARM1/aggregate-means.tsv" "$WORK/cadence-fidelity.tsv" <<'EOF'
import csv, os, sys
raw = os.environ.get("INTP_LLCOCC_RAW") == "1"
mode = "archived proxy (--raw-llcocc)" if raw else "rebuilt from llcmr"
rows = [r for r in csv.DictReader(open(sys.argv[1]), delimiter="\t")
        if r["env"] == "vm-guest" and r["variant"] == "v2.1"]
same = sum(1 for r in rows if r["llcocc"] == r["llcmr"])
ok = bool(rows) and (same < len(rows) if raw else same == len(rows))
print(f"  aggregate-means.tsv: v2.1 guest llcocc equals llcmr in {same} of "
      f"{len(rows)} rows, {mode}: {'OK' if ok else 'UNEXPECTED -- CHECK'}")
dev = max(abs(float(r["dref"]))
          for r in csv.DictReader(open(sys.argv[2]), delimiter="\t")
          if (r["variant"], r["workload"], r["metric"]) == ("v2.1", "app05_streaming", "llcocc")
          and r["dref"])
want = 0.105 if raw else 0.092
ok = abs(dev - want) < 0.0005
print(f"  cadence-fidelity.tsv: v2.1 streaming llcocc deviates by up to {dev:.3f} "
      f"(expected {want}), {mode}: {'OK' if ok else 'UNEXPECTED -- CHECK'}")
EOF

echo
echo "== in-figure value checks"
python3 - "$OUT" <<'EOF'
import os, shutil, subprocess, sys
try:
    import pymupdf
    def text(pdf):
        return pymupdf.open(pdf)[0].get_text()
except ImportError:
    if not shutil.which("pdftotext"):
        print("  skipped: neither pymupdf nor pdftotext is installed")
        sys.exit(0)
    def text(pdf):
        return subprocess.run(["pdftotext", "-layout", "-l", "1", pdf, "-"],
                              check=True, capture_output=True, text=True).stdout
out = sys.argv[1]
t = text(f"{out}/fig_membwproxy.pdf")
ok = "64 bytes per miss" in t and "ρ" not in t      # single runs of one load are no sample of loads (D62)
print(f"  fig_membwproxy line at 64 bytes per miss, no rho: {'OK' if ok else 'MISSING -- CHECK'}")
t = text(f"{out}/fig_agreement.pdf")
ok = t.count("ρ = 0.82") == 2 and t.count("ρ = 1.00") == t.count("ρ = 0.94") == 1
print(f"  fig_agreement rho of llcmr over the loads, 0.82 and 0.82 on the host, 1.00 and 0.94 in the guest: {'OK' if ok else 'MISSING -- CHECK'}")
t = text(f"{out}/fig_truthscore.pdf")
ok = all(s in t for s in ("6966", "7365", "6495", "6947", "EVEN 8482", "EVEN 8085"))
print(f"  fig_truthscore Y5/Y6 IASA means + EVEN lines: {'OK' if ok else 'MISSING -- CHECK'}")
t = text(f"{out}/fig_idi_decomp.pdf")
ok = all(s in t for s in ("8371", "3348", "6074", "4957", "3378", "3466"))
print(f"  fig_idi_decomp closed-form + final-interval values: {'OK' if ok else 'MISSING -- CHECK'}")
# Incus values that differ with and without provenance/excluded-runs.tsv.
t = text(f"{out}/fig_preempt.pdf").split()
kept, dropped = ("+535", "+994", "+20k", "+695"), ("+540", "+21k", "+705")
want, other = (kept, dropped) if os.environ.get("INTP_ALL_RUNS") == "1" else (dropped, kept)
ok = all(s in t for s in want) and not any(s in t for s in other)
print(f"  fig_preempt Incus column {want}: {'OK' if ok else 'MISSING -- CHECK'}")
# Variant header (jsa_style.py; DECISIONS.md D22) and one legend entry.
sys.path.insert(0, "bench/plot")
from jsa_style import VARIANT_LABEL
for name, header, legend in (("fig_fingerprint_v33", VARIANT_LABEL["v3.3"], "unavailable"),
                             ("fig_fingerprint_v21_prefix", VARIANT_LABEL["v2.1"], "pre-fix, not interpreted")):
    t = text(f"{out}/{name}.pdf")
    ok = set(header.split()) <= set(t.split()) and legend in t
    print(f"  {name} header {header!r}, legend {legend!r}: {'OK' if ok else 'MISSING -- CHECK'}")
EOF

echo
if [[ ${#WARN[@]} -gt 0 ]]; then
    echo "== validation warnings"
    printf '  - %s\n' "${WARN[@]}"
else
    echo "== all derived-TSV validations passed"
fi
[[ $fail -eq 0 ]] && echo "ALL ${#FIGS[@]} FIGURES RENDERED" || { echo "FAILURES PRESENT" >&2; exit 1; }
