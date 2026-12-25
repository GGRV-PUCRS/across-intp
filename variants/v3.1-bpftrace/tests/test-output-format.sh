#!/bin/bash
# test-output-format.sh -- verify aggregator produces IntP-compatible TSV.
#
# Feeds synthetic bpftrace JSON into named pipes and checks that the
# aggregator emits well-formed 7-column rows of zero-padded percentages,
# with "--" for what was not measured.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
PYTHON_BIN="${PYTHON:-python3}"

if ! command -v "$PYTHON_BIN" >/dev/null 2>&1; then
    echo "test-output-format: python3 not installed; skipping"
    exit 0
fi

WORKDIR="$(mktemp -d /tmp/intp-v3.1-test-XXXXXX)"
FEEDERS=()
cleanup() {
    { kill "${FEEDERS[@]}"; wait; } 2>/dev/null || true
    rm -rf "$WORKDIR"
}
trap cleanup EXIT

# feed METRIC SECONDS [LINE...]: what a script writes, and how long it runs
feed() {
    local m=$1 secs=$2
    shift 2
    mkfifo "$WORKDIR/$m.jsonl"
    { printf '%s\n' "{\"metric\":\"$m\",\"ready\":true}" "$@"; exec sleep "$secs"; } \
        >"$WORKDIR/$m.jsonl" &
    FEEDERS+=("$!")
}

# As the scripts write them: per-CPU sums from print(), and then the JSON line
# they belong to. Each record covers 2 s, whatever the interval of the rows.
feed netp 9 '@tx_bytes: 30000000' '@rx_bytes: 20000000' '{"metric":"netp","total_ns":2000000000}'
feed nets 9 '@rx_lat_ns: 300000000' '{"metric":"nets","total_ns":2000000000}'
feed blk 9 '@svctm_sum_ns: 400000000' '{"metric":"blk","total_ns":2000000000}'
feed cpu 9 '@on_cpu_ns: 1000000000' '{"metric":"cpu","total_ns":2000000000}'
feed llcmr 1 '@refs: 1000' '' '@misses: 500' '' '{"metric":"llcmr","total_ns":2000000000}'
echo 'ERROR: no such event' >"$WORKDIR/llcmr.err"

OUTPUT="$WORKDIR/out.tsv"
"$PYTHON_BIN" "$SCRIPT_DIR/orchestrator/aggregator.py" \
    --fifo-dir "$WORKDIR" \
    --interval 0.5 \
    --duration 1.5 \
    --nic-speed-bps 100000000 \
    --output "$OUTPUT" 2>"$WORKDIR/stderr"

if [[ ! -s "$OUTPUT" ]]; then
    echo "test-output-format: FAIL -- no rows emitted"
    exit 1
fi

bad=0
tab=$'\t'
row_re="^([0-9]{2}|--)(${tab}([0-9]{2}|--)){6}$"
while IFS= read -r line; do
    # Each row must be seven tab-separated cells.
    if ! [[ "$line" =~ $row_re ]]; then
        echo "test-output-format: FAIL -- malformed row: $line"
        bad=1
    fi
done <"$OUTPUT"

if (( bad )); then
    exit 1
fi

# The print() sums reach the record, and each record counts by its own time:
# 25 MB/s of 100, 0.15 and 0.2 s in each second, 500 of 1000. There is one
# record, so the rows after it have no value, where they used to repeat it.
if ! awk -F'\t' 'NR == 1 { ok = $1 == "25" && $2 == "15" && $3 == "20" && $5 == "50" && $7 != "--" }
                 NR > 1 && ($1 $2 $3 $5 $7) != "----------" { ok = 0 }
                 END { exit !(ok && NR == 3) }' "$OUTPUT"; then
    echo "test-output-format: FAIL -- not the values of the records"
    cat "$OUTPUT"
    exit 1
fi

if ! grep -q 'warning: llcmr cannot be measured.*no such event' "$WORKDIR/stderr"; then
    echo "test-output-format: FAIL -- nothing said about a script that ended"
    cat "$WORKDIR/stderr"
    exit 1
fi

echo "test-output-format: OK ($(wc -l <"$OUTPUT") rows)"
