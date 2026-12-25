#!/bin/bash
# test-live.sh -- V3.1 for some seconds, as root: every script attaches, a busy
# CPU shows in cpu, and nothing is left behind.

set -euo pipefail

RUN="$(cd "$(dirname "$0")/.." && pwd)/run-intp-bpftrace.sh"
fail() { echo "test-live: FAIL -- $*"; exit 1; }

if [[ "$(id -u)" -ne 0 ]]; then
    echo "test-live: needs root"
    exit 1
fi

out="$(mktemp)"
bash -c 'while :; do :; done' &
busy=$!
trap 'kill "$busy" 2>/dev/null || true; rm -f "$out"' EXIT

"$RUN" --interval 0.5 --duration 6 >"$out"
# The scripts need some seconds to attach. llcmr has no value in most VMs.
awk -F'\t' -v one="$((100 / $(nproc)))" '
    NR > 8 { if ($1 $2 $3 $7 ~ /-/ || $7 + 1 < one) bad = 1; n++ }
    END { exit bad || n != 4 }' "$out" || fail "rows:"$'\n'"$(cat "$out")"

"$RUN" --pid "$busy" --duration 2 >"$out" 2>/dev/null
[[ "$(wc -l <"$out")" -eq 2 ]] || fail "not two rows for a process"

if [[ -d /sys/fs/resctrl/mon_groups ]] &&
        compgen -G '/sys/fs/resctrl/mon_groups/intp_v2_rdt_*' >/dev/null; then
    fail "a monitoring group is left"
fi
echo "test-live: OK"
