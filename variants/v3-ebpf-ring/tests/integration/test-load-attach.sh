#!/bin/bash
# test-load-attach.sh -- smoke test: launch intp-ebpf-ring, verify programs
# load and attach, let it run briefly, check no programs leak.

set -eu

BIN=${BIN:-./intp-ebpf-ring}
DURATION=${DURATION:-3}

if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built -- run 'make' first"
    exit 1
fi
if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (BPF + perf_event need privileges)"
    exit 1
fi

# Count this program's own BPF programs, not all those of the host (D12), by
# their names in intp.bpf.c, cut to the 15 characters that the kernel keeps.
INTP_PROG_RE='tp_net_dev_|tp_netif_receiv|tp_block_rq|tp_cpu_runtime|tp_sched_proces|tp_sched_wakeup|tp_softirq_|kr?p_dev_queue_|kr?p_napi_poll'

count_intp_progs() {
    bpftool prog show 2>/dev/null | grep -cE "name ($INTP_PROG_RE)" |
        tr -d '[:space:]'
}

pre_count="$(count_intp_progs)"
pre_count="${pre_count:-0}"
echo "pre-run intp BPF programs: $pre_count"

out=$(mktemp)
trap 'rm -f "$out"' EXIT

echo "running $BIN --duration $DURATION --interval 1 --no-resctrl --no-perf-events"
timeout $((DURATION + 5)) "$BIN" --duration "$DURATION" --interval 1 \
    --no-resctrl --no-perf-events > "$out" 2>&1 || true

# The kernel frees tp_btf programs a little after the process that loaded them
# has ended, so the count may take a moment to go back (D12).
settle_deadline=$(($(date +%s) + 5))
while :; do
    post_count="$(count_intp_progs)"
    post_count="${post_count:-0}"
    [ "$post_count" -le "$pre_count" ] && break
    [ "$(date +%s)" -ge "$settle_deadline" ] && break
    sleep 0.25
done
echo "post-run intp BPF programs: $post_count"

if [ "$post_count" -gt "$pre_count" ]; then
    echo "FAIL: leaked BPF programs (pre=$pre_count post=$post_count, did not drain in 5s)"
    bpftool prog show 2>&1 | grep -E "name ($INTP_PROG_RE)" | head -20
    exit 1
fi

lines="$(awk -F '\t' '/^[0-9]+\t/{c++} END{print c+0}' "$out")"
if [ "$lines" -lt 1 ]; then
    echo "FAIL: no TSV lines produced (output follows)"
    cat "$out"
    exit 1
fi

echo "OK: produced $lines TSV samples, no leaked programs"
