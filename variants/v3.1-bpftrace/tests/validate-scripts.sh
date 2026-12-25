#!/bin/bash
# validate-scripts.sh -- dry-run compile every bpftrace script.
#
# Compiles each script with the dry run of the installed bpftrace. Most
# versions need root for it, and without root the check is then skipped.
# Exits non-zero when a script fails.

set -euo pipefail

BPFTRACE_BIN="${1:-bpftrace}"
shift || true

if ! command -v "$BPFTRACE_BIN" >/dev/null 2>&1; then
    echo "validate-scripts: $BPFTRACE_BIN not installed; skipping"
    exit 0
fi

if [[ $# -eq 0 ]]; then
    SCRIPT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
    set -- \
        "$SCRIPT_DIR/scripts/netp.bt" \
        "$SCRIPT_DIR/scripts/nets.bt" \
        "$SCRIPT_DIR/scripts/blk.bt" \
        "$SCRIPT_DIR/scripts/cpu.bt" \
        "$SCRIPT_DIR/scripts/llcmr.bt"
fi

bt_version="$("$BPFTRACE_BIN" --version 2>/dev/null | head -1)"

# The parameters of the scripts: the interval in milliseconds, and for blk.bt
# the major number of the device mapper.
params=(1000 252)

# A dry run is -d in older versions, with the stage as its argument in the
# oldest. In newer ones -d only prints, and the script then runs until it is
# stopped; they have --dry-run.
if "$BPFTRACE_BIN" --help 2>&1 | grep -q -e '--dry-run'; then
    options=(--dry-run)
else
    options=("-d ast" -d)
fi
dryrun() {
    local option
    for option in "${options[@]}"; do
        # shellcheck disable=SC2086 # an option with its argument
        timeout 60 "$BPFTRACE_BIN" $option "$@" && return 0
    done
    return 1
}

if [[ "$(id -u)" -ne 0 ]]; then
    if ! dryrun -e 'BEGIN { printf("x\n"); }' >/dev/null 2>&1; then
        echo "validate-scripts: $bt_version requires root for dry-run; skipping"
        exit 0
    fi
fi

failed=0
for script in "$@"; do
    printf 'validate-scripts: %s ... ' "$script"
    if output="$(dryrun "$script" "${params[@]}" 2>&1)"; then
        echo OK
    else
        echo FAIL
        printf '%s\n' "$output" | sed 's/^/  /'
        failed=1
    fi
done

if (( failed )); then
    exit 1
fi

echo "validate-scripts: all scripts parsed cleanly"
