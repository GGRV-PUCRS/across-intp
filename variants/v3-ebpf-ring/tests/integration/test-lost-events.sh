#!/bin/bash
# test-lost-events.sh -- when the ring buffer was full, the values are too low,
# and the profiler says so once. Here one of two is stopped for a second, while
# other processes wake each other up all the time (D45).

set -u

BIN=${BIN:-./intp-ebpf-ring}

if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (BPF needs privileges)"
    exit 1
fi

out=$(mktemp -d)
started=()
cleanup()
{
    { kill "${started[@]}"; wait; } 2> /dev/null
    rm -f "$out"/{stopped,other} && rmdir "$out"
}
trap cleanup EXIT

for _ in 1 2; do
    yes > >(exec cat > /dev/null) &
    started+=($!)
done

# profile NAME OPTION...: its messages go to the file of that name
profile()
{
    local name=$1
    shift
    "$BIN" --interval 0.5 --duration 3 --no-resctrl --no-perf-events "$@" \
        > /dev/null 2> "$out/$name" &
}
profile other
other=$!
profile stopped --ringbuf-size 1
stopped=$!
sleep 1.5
kill -STOP $stopped
sleep 1
kill -CONT $stopped
wait $other || { echo "FAIL: exit $?"; exit 1; }
wait $stopped || { echo "FAIL: exit $? of the one that was stopped"; exit 1; }

if [ "$(grep -c 'events were lost' "$out/stopped")" -ne 1 ]; then
    echo "FAIL: not one warning about lost events:"
    cat "$out/stopped"
    exit 1
fi
if grep 'events were lost' "$out/other"; then
    echo "FAIL: a warning although the ring buffer was never full"
    exit 1
fi
echo "OK: test-lost-events.sh"
