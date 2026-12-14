#!/bin/bash
# test-no-ctxsw-amplification.sh
#
# V3.3's central acceptance test for the SBAC-PAD 2026 paper hypothesis:
# the in-kernel-aggregation profiler must NOT structurally amplify the
# system-wide context switch rate (paper §V-B documents V3's
# 194-416x amplification driven by the ring-buffer consumer loop). V3.3
# inherits V3.2's in-kernel-aggregation design (no userspace draining loop)
# and adds per-cgroup targeting, so it must clear this gate just like V3.2.
# vmstat stays the ground truth and 1.10 the limit; the statistic and the
# reference load changed in D30, ported from intp (its ADR-0020).
#
# Methodology (the cs column of 'vmstat 1', one sample per second):
#   1. Start one reference workload for the whole test: stress-ng
#      WORKLOAD workers plus a switch pair paced at SWITCH_FREQ Hz.
#   2. Wait WARMUP seconds for it to reach steady state.
#   3. Baseline, first half: sample DUR/2 seconds.
#   4. Start the profiler and wait WARMUP seconds for it to settle.
#   5. With the profiler: sample DUR seconds. The profiler must still
#      be running at the end of the window.
#   6. Stop the profiler and wait COOLDOWN seconds.
#   7. Baseline, second half: sample the other DUR/2 seconds.
#   8. ratio = median(with) / median(both baseline halves).
#      Pass if ratio <= MAX_RATIO (default 1.10). The run is
#      inconclusive if the two baseline halves differ by more than
#      MAX_RATIO or the baseline switches less than SWITCH_FREQ/s.
#
# Why medians, a split baseline and a switch pair (D30):
#   - A burst from outside the test lands in one window. An ssh login
#     to an Ubuntu host runs pam_motd (/etc/update-motd.d), 1,500-4,000
#     switches within 1-3 s. The sum of two back-to-back windows moved
#     to 1.21-1.33 with one login more in the profiler window; the
#     median of 1 s samples ignores it.
#   - Slow drift of the host background cancels in a baseline that
#     brackets the profiler window, and one stress-ng run keeps its
#     workers where they are.
#   - 8 cpu workers hardly switch, so the denominator was the idle
#     background of the host (~150/s on 64 CPUs), and any fixed cost per
#     sample looked like amplification. intp runs this test with its
#     resctrl and perf backends; on kernel >= 6.9 every resctrl counter
#     read is a kworker round trip, about 10 switches per 1 s sample
#     with 2 L3 domains. This copy runs V3.3 without them. The switch
#     pair (about 2,000 switches/s at 500 Hz) makes the reference rate a
#     property of the workload. Amplification grows with the workload's
#     events and still fails by far. SWITCH_FREQ=0 restores the paper's
#     reference load.
#
# V3 amplified 194-416x in the paper's runs. V3.3 should pass within noise.

set -eu

BIN=${BIN:-./intp-ebpf-core-cgroup}
DUR=${DUR:-90}
WARMUP=${WARMUP:-15}
COOLDOWN=${COOLDOWN:-5}
MAX_RATIO=${MAX_RATIO:-1.10}
WORKLOAD=${WORKLOAD:-cpu}       # cpu | disk | stream
SWITCH_FREQ=${SWITCH_FREQ:-500} # Hz of the stress-ng switch pair; 0 = none

if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built -- run 'make' first"
    exit 1
fi
if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (BPF + perf_event need privileges)"
    exit 1
fi
if ! command -v stress-ng >/dev/null 2>&1; then
    echo "SKIP: stress-ng not installed (apt install stress-ng)"
    exit 77      # autotools' standard SKIP code
fi
if ! command -v vmstat >/dev/null 2>&1; then
    echo "ERROR: vmstat not installed (apt install procps)"
    exit 1
fi
case "$DUR$SWITCH_FREQ" in
    *[!0-9]*)
        echo "ERROR: DUR and SWITCH_FREQ must be integers"
        exit 1 ;;
esac
if [ "$DUR" -lt 4 ]; then
    echo "ERROR: DUR=$DUR is too short (at least 4)"
    exit 1
fi

stress_args() {
    case "$WORKLOAD" in
        cpu)    echo "--cpu 8 --cpu-method all --metrics-brief" ;;
        disk)   echo "--hdd 4 --hdd-bytes 1G --metrics-brief" ;;
        stream) echo "--stream 4 --stream-l3-size 4M --metrics-brief" ;;
        *)      echo "ERROR: unknown WORKLOAD=$WORKLOAD" >&2; exit 1 ;;
    esac
}

stress_args > /dev/null

switch_args() {
    if [ "$SWITCH_FREQ" -gt 0 ]; then
        echo "--switch 1 --switch-freq $SWITCH_FREQ"
    fi
}

TMPD=$(mktemp -d /tmp/v33-ampl.XXXXXX)
sp=
pp=
cleanup() {
    for p in $pp $sp; do kill "$p" 2>/dev/null || true; done
    wait 2>/dev/null || true
    rm -rf "$TMPD"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# running PID: the process exists and is not a zombie.
running() {
    local state
    state=$(awk '/^State:/ { print $2 }' /proc/"$1"/status 2>/dev/null) || return 1
    [ -n "$state" ] && [ "$state" != Z ]
}

stress_alive() {
    if ! running "$sp"; then
        echo "ERROR: stress-ng exited early; its last lines:"
        tail -5 "$TMPD/stress-ng.log" | sed 's/^/  /'
        exit 1
    fi
}

# sample_cs N FILE: N one-second samples of vmstat's cs column, one per
# line. The header prints once (-n) and the column is found by name;
# vmstat's first data row covers the time since boot and is dropped.
sample_cs() {
    local got
    vmstat -n 1 "$(($1 + 1))" | awk '
        !c { for (i = 1; i <= NF; i++) if ($i == "cs") c = i; next }
        $c ~ /^[0-9]+$/ { if (n++) print $c }' > "$2"
    got=$(wc -l < "$2")
    if [ "$got" -lt "$1" ]; then
        echo "ERROR: vmstat gave $got of $1 samples"
        exit 1
    fi
}

median() {
    sort -n "$@" | awk '{ v[NR] = $1 }
        END { if (NR == 0) print 0
              else if (NR % 2) print v[(NR + 1) / 2]
              else print (v[NR / 2] + v[NR / 2 + 1]) / 2 }'
}

total() { awk '{ s += $1 } END { print s + 0 }' "$@"; }

# Voluntary plus involuntary context switches of every thread of PID.
own_switches() {
    cat /proc/"$1"/task/*/status 2>/dev/null |
        awk '/^(non)?voluntary_ctxt_switches:/ { s += $2 } END { print s + 0 }'
}

div() {
    awk -v a="$1" -v b="$2" 'BEGIN { if (b <= 0) print "inf"; else printf "%.4f", a / b }'
}

B1=$((DUR / 2))
B2=$((DUR - B1))
echo "=== V3.3 ctxsw amplification test (workload=$WORKLOAD switch-freq=${SWITCH_FREQ}Hz dur=${DUR}s warmup=${WARMUP}s) ==="
echo "reference load: stress-ng $(stress_args) $(switch_args)"
echo

# shellcheck disable=SC2046
stress-ng $(stress_args) $(switch_args) \
    --timeout "$((2 * WARMUP + 2 * DUR + COOLDOWN + 30))s" \
    > "$TMPD/stress-ng.log" 2>&1 &
sp=$!
sleep "$WARMUP"
stress_alive

echo "[1/3] baseline, first half (${B1} s, workload only)"
sample_cs "$B1" "$TMPD/base1"

echo "[2/3] with $BIN running (${DUR} s, after ${WARMUP} s to settle)"
# C13: --no-diag-cols keeps the captured TSV to leading-ts + the 7 canonical
# columns (mirrors v3.2's --no-raw-mbw at every capture site).
"$BIN" --interval 1 --duration "$((WARMUP + DUR + 10))" \
       --no-resctrl --no-perf-events --no-header --no-diag-cols \
       > /tmp/v33-amplification.tsv 2>/tmp/v33-amplification.log &
pp=$!
sleep "$WARMUP"
stress_alive
own0=$(own_switches "$pp")
sample_cs "$DUR" "$TMPD/with"
own1=$(own_switches "$pp")
alive=1
running "$pp" || alive=0
kill "$pp" 2>/dev/null || true
wait "$pp" 2>/dev/null || true
pp=
sleep "$COOLDOWN"

echo "[3/3] baseline, second half (${B2} s, workload only, ${COOLDOWN} s after the profiler stopped)"
stress_alive
sample_cs "$B2" "$TMPD/base2"
kill "$sp" 2>/dev/null || true
wait "$sp" 2>/dev/null || true
sp=

b1=$(median "$TMPD/base1")
b2=$(median "$TMPD/base2")
baseline=$(median "$TMPD/base1" "$TMPD/base2")
withp=$(median "$TMPD/with")
ratio=$(div "$withp" "$baseline")
halves=$(awk -v x="$b1" -v y="$b2" 'BEGIN {
    if (x <= 0 || y <= 0) print "inf"; else printf "%.4f", (x > y ? x / y : y / x) }')
sum_b=$(total "$TMPD/base1" "$TMPD/base2")
sum_w=$(total "$TMPD/with")
own="n/a"
if [ "$alive" = 1 ]; then
    own=$(awk -v a="$own0" -v b="$own1" -v d="$DUR" 'BEGIN { printf "%.1f/s", (b - a) / d }')
fi

echo
echo "  baseline ctxt median = $baseline/s (first half $b1/s, second half $b2/s)"
echo "  with-profiler ctxt median = $withp/s (the profiler's own threads: $own)"
echo "  sums, the paper's statistic: baseline $sum_b, with $sum_w ($(div "$sum_w" "$sum_b"))"
echo
echo "RESULT: baseline=$baseline  with=$withp  ratio=$ratio  (limit=$MAX_RATIO, medians of 1 s samples)"

over() { awk -v r="$1" -v m="$MAX_RATIO" 'BEGIN { print (r == "inf" || r + 0 > m + 0) ? 1 : 0 }'; }
failed=0
if [ "$(over "$ratio")" = 1 ]; then
    echo "FAIL: ctxsw amplification ratio $ratio exceeds limit $MAX_RATIO"
    echo "  (V3 amplified 194-416x in the paper; if V3.3 is failing too, the"
    echo "   in-kernel aggregation is still feeding a userspace draining loop)"
    failed=1
fi
if [ "$(over "$halves")" = 1 ]; then
    echo "INCONCLUSIVE: the baseline halves differ by a factor $halves (limit $MAX_RATIO):"
    echo "  the host's background changed during the test, or the profiler"
    echo "  left work behind when it stopped. Rerun on an idle host."
    failed=1
fi
if [ "$SWITCH_FREQ" -gt 0 ] &&
   awk -v b="$baseline" -v f="$SWITCH_FREQ" 'BEGIN { exit !(b + 0 < f + 0) }'; then
    echo "INCONCLUSIVE: the baseline switched $baseline/s, less than the"
    echo "  ${SWITCH_FREQ} Hz of the switch pair, which did not run. stress-ng:"
    tail -5 "$TMPD/stress-ng.log" | sed 's/^/  /'
    failed=1
fi
if [ "$alive" = 0 ]; then
    echo "FAIL: $BIN was not running at the end of its window"
    echo "  (see /tmp/v33-amplification.log)"
    failed=1
fi
if [ "$failed" = 1 ]; then
    echo "per-second samples:"
    for f in base1 with base2; do
        printf '  %-6s %s\n' "$f" "$(tr '\n' ' ' < "$TMPD/$f")"
    done
    exit 1
fi

echo "PASS: ctxsw ratio within tolerance (V3 amplified 194-416x in the paper)"
