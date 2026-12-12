#!/usr/bin/env bash
# harness-dry-run.sh -- run bench/run-intp-bench.sh in --dry-run mode (no root,
# no binaries, no workloads) for every variant and check that each one was
# planned: it either emits profiler command lines or is skipped for a reason
# the harness documents (v0.2 refuses kernels >= 6.0).
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"

VARIANTS=${VARIANTS:-v0.2,v1.1,v2,v2.1,v3,v3.1,v3.2,v3.3}
out=$(mktemp -d)
log="$out/dry-run.log"
trap 'rm -rf "$out"' EXIT

bash bench/run-intp-bench.sh --dry-run --skip-build \
    --variants "$VARIANTS" --workloads app04_streaming \
    --reps 1 --duration 2 --output-dir "$out/results" > "$log" 2>&1 \
    || { cat "$log"; echo "dry run failed" >&2; exit 1; }

fail=0
for v in ${VARIANTS//,/ }; do
    n=$(grep -c "DRY: .*/variants/$v-" "$log" || true)
    if [ "$n" -gt 0 ]; then
        echo "ok    $v ($n profiler command lines)"
    elif grep -q "skip \[bare/$v/.*\]: kernel_too_new_for_$v" "$log"; then
        echo "skip  $v (kernel too new, as documented)"
    else
        echo "FAIL  $v: no profiler command line and no documented skip"
        fail=1
    fi
done
[ "$fail" -eq 0 ] || { echo "--- dry-run log"; cat "$log"; }
exit "$fail"
