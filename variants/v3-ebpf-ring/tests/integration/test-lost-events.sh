#!/bin/bash
# test-lost-events.sh -- when the ring buffer was full, the values are too low,
# and the profiler says so once. Here one of two is stopped until its buffer must
# be full, while other processes wake each other up all the time (D45).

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

# Both processes of a pair are on one CPU, so each has to wait for the other. On
# CPUs of their own they hardly ever do.
cpu=$(sed -n 's/^Cpus_allowed_list:[^0-9]*\([0-9]*\).*/\1/p' /proc/self/status)
for _ in 1 2; do
    taskset -c "$cpu" yes > >(exec taskset -c "$cpu" cat > /dev/null) &
    started+=($!)
done

switches()
{
    awk '$1 == "ctxt" { print $2 }' /proc/stat
}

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
# Each switch takes 48 bytes: three times as many as 1 MiB has room for.
enough=$(($(switches) + 3 * 1048576 / 48))
for _ in {1..200}; do
    [ "$(switches)" -ge $enough ] && break
    sleep 0.1
done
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
