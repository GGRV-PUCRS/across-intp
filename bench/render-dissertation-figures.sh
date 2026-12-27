#!/usr/bin/env bash
# render-dissertation-figures.sh -- draw the figures of the dissertation from
# the two public data archives.
#
# Usage:
#   bench/render-dissertation-figures.sh SBAC_DIR JSA_DIR OUT_DIR
#
#   SBAC_DIR  the directory where across-intp-sbac-results-v0.1.0.tar.gz
#             (release v0.1.0) was extracted: it holds sbac_results-publish/
#             and extra/
#   JSA_DIR   IntP-JSA-consolidated-data/, from
#             IntP-JSA-complete-data-20260918.tar.xz (release v0.2.1)
#   OUT_DIR   receives the 36 files, in first-study/, second-study/ and
#             dissertation/
#
# bench/plot/dissertation/README.md says what each file shows. The plotting
# scripts run in a copy of this repository, into which labels.py puts the
# variant names of the dissertation. The repository and the two archives are
# only read. The copy and the other working files go to WORK, a new directory
# under TMPDIR unless you set it, and stay there. No git and no root needed.

set -euo pipefail

if [[ $# -ne 3 ]]; then
    echo "usage: $0 SBAC_DIR JSA_DIR OUT_DIR" >&2
    exit 2
fi
for d in "$1/sbac_results-publish" "$1/extra" "$2/final"; do
    if [[ ! -d "$d" ]]; then
        echo "$0: not found: $d" >&2
        exit 2
    fi
done
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SBAC="$(cd "$1" && pwd)"
JSA="$(cd "$2" && pwd)"
mkdir -p "$3"/{first-study,second-study,dissertation}
OUT="$(cd "$3" && pwd)"
WORK="${WORK:-$(mktemp -d)}"
mkdir -p "$WORK/tree"
WORK="$(cd "$WORK" && pwd)"

echo "== variant names of the dissertation, in a copy of the scripts"
cp -r "$REPO/bench" "$REPO/docs" "$REPO/provenance" "$WORK/tree/"
cd "$WORK/tree"
python3 bench/plot/dissertation/labels.py .

echo "== figures computed for the dissertation"
python3 bench/plot/dissertation/plot-causes.py "$OUT/dissertation"
python3 bench/plot/dissertation/plot-first-study.py "$SBAC" "$OUT/dissertation"

echo "== figures of the first study"
python3 bench/plot/render-paper-figures.py "$SBAC/sbac_results-publish" --out "$WORK/first"
while read -r from to; do
    cp "$WORK/first/figures/$from--sbac-results-publish.pdf" "$OUT/first-study/$to.pdf"
done <<'FILES'
fig01b-per-variant-workload-fingerprint per-variant-profiles
fig02-pca-and-ward-dendrogram-of-workload-clusters pca-and-dendrogram
fig04-profiler-induced-workload-slowdown overhead-throughput
fig04b-profiler-extra-system-cpu-time overhead-system-time
fig04c-profiler-extra-context-switches overhead-context-switches
fig07-pairwise-colocation-interference-signal-bare pairwise-colocation
fig10-hibench-variant-by-resource-family-heatmap hibench-heatmap
fig11-interference-discrimination-index-by-resource-rep-level-ci discrimination-index
fig13-segmented-loess-interference-trace-c-abi-and-ebpf-core trace-with-changing-load
FILES

echo "== figures of the second study"
JSASTAGE="$WORK/stage" bash bench/render-jsa-paper-figures.sh "$JSA" "$WORK/second"
for name in fig_pipeline fig_arch fig_faithfulness fig_membwproxy fig_psi \
            fig_preempt fig_victim fig_vmproxy fig_overhead fig_cadence \
            fig_claimclass fig_availability fig_fingerprint_v33 \
            fig_fingerprint_v21_prefix fig_anomaly figA_anomaly_v33 \
            fig_truthscore; do
    cp "$WORK/second/$name.pdf" "$OUT/second-study/"
done
R=bench/iada/results/sim-experiments-20260916
python3 bench/plot/plot-iada-sim.py "$R/gate-T1-A-n10.tsv" \
    --tier-b-tsv "$R/gate-B-psp-n20.tsv" --out "$WORK/scheduling"
cp "$WORK/scheduling/pdf/"*.pdf "$OUT/second-study/fig_tiers.pdf"

echo
echo "ALL 36 FILES RENDERED in $OUT"
echo "The working files are in $WORK. You can delete them."
