#!/usr/bin/env bash
# render-dissertation-figures.sh -- draw the figures of the dissertation from
# the public data archives.
#
# Usage:
#   bench/render-dissertation-figures.sh SBAC_DIR JSA_DIR OUT_DIR [RUNS_DIR]
#
#   SBAC_DIR  the directory where across-intp-sbac-results-v0.1.0.tar.gz
#             (release v0.1.0) was extracted: it holds sbac_results-publish/
#             and extra/
#   JSA_DIR   IntP-JSA-consolidated-data/, from
#             IntP-JSA-complete-data-20260918.tar.xz (release v0.2.1)
#   OUT_DIR   receives the 35 files, in first-study/, second-study/ and
#             dissertation/
#   RUNS_DIR  optional: the directory with d63/, from the data file of the runs
#             on the second host (release v0.4.0). With it, second-study/ also
#             gets the two figures of those runs: 37 files
#
# bench/plot/dissertation/README.md says what each file shows. The plotting
# scripts run in a copy of this repository, into which labels.py puts the
# variant names of the dissertation. The repository and the archives are
# only read. The copy and the other working files go to WORK, a new directory
# under TMPDIR unless you set it, and stay there. No git and no root needed.

set -euo pipefail

if [[ $# -lt 3 || $# -gt 4 ]]; then
    echo "usage: $0 SBAC_DIR JSA_DIR OUT_DIR [RUNS_DIR]" >&2
    exit 2
fi
for d in "$1/sbac_results-publish" "$1/extra" "$2/final" \
         ${4:+"$4/d63/vm" "$4/d63/bare" "$4/d63/cost"}; do
    if [[ ! -d "$d" ]]; then
        echo "$0: not found: $d" >&2
        exit 2
    fi
done
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SBAC="$(cd "$1" && pwd)"
JSA="$(cd "$2" && pwd)"
RUNS="${4:+$(cd "$4" && pwd)}"
mkdir -p "$3"/{first-study,second-study,dissertation}
OUT="$(cd "$3" && pwd)"
WORK="${WORK:-$(mktemp -d)}"
mkdir -p "$WORK/tree"
WORK="$(cd "$WORK" && pwd)"

echo "== variant names of the dissertation, in a copy of the scripts"
# The scripts of the top directory: the diagram of the automation is drawn from them and from bench/
cp -r "$REPO/bench" "$REPO/docs" "$REPO/provenance" "$REPO"/*.sh "$WORK/tree/"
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
for name in fig_pipeline fig_arch fig_agreement fig_membwproxy fig_psi \
            fig_preempt fig_victims fig_overhead fig_intervals fig_levels \
            fig_availability fig_fingerprint_v33 \
            fig_fingerprint_v21_prefix fig_anomaly figA_anomaly_v33 \
            fig_truthscore; do
    cp "$WORK/second/$name.pdf" "$OUT/second-study/"
done
R=bench/iada/results/sim-experiments-20260916
python3 bench/plot/plot-iada-sim.py "$R/gate-T1-A-n10.tsv" \
    --tier-b-tsv "$R/gate-B-psp-n20.tsv" --out "$WORK/scheduling"
cp "$WORK/scheduling/pdf/"*.pdf "$OUT/second-study/fig_tiers.pdf"

N=35
if [[ -n "$RUNS" ]]; then
    echo "== figures of the runs on the second host"
    python3 bench/analyze-neighbors.py --vm "$RUNS/d63/vm" --bare "$RUNS/d63/bare" \
        --cost "$RUNS/d63/cost" --only loss,response,cost --tsv "$WORK/runs" > "$WORK/runs.md"
    python3 bench/plot/plot-neighbors.py "$WORK/runs" --out "$OUT/second-study/fig_neighbors.pdf"
    python3 bench/plot/plot-cost.py "$WORK/runs" --out "$OUT/second-study/fig_cost.pdf"
    N=37
fi

echo
echo "ALL $N FILES RENDERED in $OUT"
echo "The working files are in $WORK. You can delete them."
