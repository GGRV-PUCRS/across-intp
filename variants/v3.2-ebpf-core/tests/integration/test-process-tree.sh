#!/bin/bash
# test-process-tree.sh -- every process that the target starts counts, however
# it starts and ends (forks.c): cpu must be the CPU time that all of them say
# they used (D35). After the last one has ended it has no value (D49).

set -u

BIN=$(realpath "${BIN:?path of the program}")
FORKS=$(realpath "${FORKS:-tests/integration/forks}")
fails=0

if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (BPF needs privileges)"
    exit 1
fi

d=$(mktemp -d)
cleanup()
{
    { kill $(jobs -p); wait; } 2> /dev/null
    rm -f "$d"/*
    rmdir "$d"
}
trap cleanup EXIT

fail()
{
    echo "FAIL test-process-tree.sh: $*" >&2
    fails=$((fails + 1))
}

# measure MODE INTERVAL [COMMAND...]: the target in that mode, started by this
# command, with a profiler of its own
measure()
{
    local target profiler
    "${@:3}" "$FORKS" "$1" > "$d/$1.used" 2> "$d/$1.err" &
    target=$!
    "$BIN" --pids $target --interval "$2" --duration 60 --output json \
        --no-resctrl --no-perf-events > "$d/$1.json" 2>> "$d/$1.err" &
    profiler=$!
    wait_until [ -s "$d/$1.json" ]
    kill -USR1 $target
    wait $target
    wait_until [ -s "$d/$1.used" ]
    wait_until ends_without_value "$d/$1.json"
    kill -INT $profiler
    wait $profiler
}

# wait_until COMMAND...: for ten seconds at most
wait_until()
{
    local i
    for ((i = 0; i < 200; i++)); do
        "$@" && return
        sleep 0.05
    done
}

ends_without_value()
{
    tail -n 1 "$1" | grep -q '"cpu":null'
}

# The CPU seconds that the profiler saw: cpu is a share of all CPUs.
seen()
{
    sed -n 's/.*"t":\([0-9.]*\).*"cpu":{*"*v*"*:*\([0-9.]*\).*/\1 \2/p' "$d/$1.json" |
        awk -v cpus="$(getconf _NPROCESSORS_ONLN)" \
            '{ s += $2 / 100 * cpus * ($1 - t); t = $1 } END { printf "%.3f", s }'
}

modes=(threads leader exec short many)
for m in "${modes[@]}"; do measure "$m" 0.25 & done
wait

# Look often whether the last one of "relay" has ended.
modes+=(relay)
measure relay 0.01

# "urgent" takes the CPU away from a program that starts processes, too. Since
# Linux 7.0 the kernel then left out some of the target, and all that these
# started (D50).
if chrt -f 1 true 2> /dev/null; then
    modes+=(urgent)
    cpu=$(taskset -cp $$ | sed 's/.*[^0-9]//')
    taskset -c "$cpu" "$FORKS" storm & storm=$!
    measure urgent 0.25 taskset -c "$cpu"
    { kill $storm; wait $storm; } 2> /dev/null
else
    echo "SKIP: this kernel does not let a test take the CPU from others"
fi

for m in "${modes[@]}"; do
    used=$(cat "$d/$m.used")
    { ends_without_value "$d/$m.json" &&
        [ "$(grep -c 'the target has ended' "$d/$m.err")" = 1 ]; } ||
        fail "$m: cpu after the end: $(tail -n 1 "$d/$m.json" "$d/$m.err")"
    # The last process of "many" finds the map full, which must be said.
    if [ "$m" = many ]; then
        grep -q 'more than 8192 processes' "$d/$m.err" ||
            fail "no word on the processes that do not fit: $(cat "$d/$m.err")"
        continue
    fi
    # "urgent" is a real-time task, whose CPU time Linux reports from 5.16 on.
    [ "$m" = urgent ] && grep -q 'without real-time tasks' "$d/$m.err" && continue
    # What these three say is without the end of each thread or process, and they
    # have thousands. The kernel charges it to their cgroup, and cpu has it too.
    awk -v seen="$(seen "$m")" -v used="${used:-0}" -v m="$m" 'BEGIN {
        exit !(used > 0.1 && seen > used * 0.85 &&
               seen < used * (m ~ /threads|relay|urgent/ ? 2 : 1.1)) }' ||
        fail "$m: cpu shows $(seen "$m") s of CPU, the target used ${used:-?} s"
done

# A target that had ended before the first sample has no value in any.
test_ended_before()
{
    local parent
    "$FORKS" ended > "$d/id" & parent=$!
    wait_until [ -s "$d/id" ]
    "$BIN" --pids "$(cat "$d/id")" --interval 0.1 --duration 0.3 --output json \
        --no-resctrl --no-perf-events > "$d/before.json" 2> /dev/null
    kill $parent
    { [ -s "$d/before.json" ] && ! grep -v '"cpu":null' "$d/before.json"; } ||
        fail "cpu of a target that had ended: $(cat "$d/before.json")"
}
test_ended_before

# Another program can get the ID of a process of the target that has ended. It
# counted as well (D49).
test_other_with_same_id()
{
    local last=/proc/sys/kernel/ns_last_pid first second other profiler i
    if ! [ -w $last ]; then
        echo "SKIP: this kernel does not let a test choose an ID"
        return
    fi
    sleep 100 & first=$!
    sleep 100 & second=$!
    "$BIN" --pids $first,$second --interval 0.25 --duration 60 --output json \
        --no-resctrl --no-perf-events > "$d/other.json" 2> "$d/other.err" &
    profiler=$!
    wait_until [ -s "$d/other.json" ]
    { kill $first; wait $first; } 2> /dev/null
    for ((i = 0; i < 50; i++)); do
        sleep 0.05
        echo $((first - 1)) > $last
        timeout 2 "$FORKS" work & other=$!
        [ $other = $first ] && break
        { kill $other; wait $other; } 2> /dev/null
    done
    wait $other
    kill -INT $profiler
    wait $profiler
    kill $second
    if [ $other != $first ]; then
        echo "SKIP: other programs took the ID"
        return
    fi
    awk -v seen="$(seen other)" 'BEGIN { exit !(seen < 0.1) }' ||
        fail "cpu shows $(seen other) s of another program with the ID of a process that ended"
}
test_other_with_same_id

[ "$fails" -eq 0 ] || exit 1
echo "OK: test-process-tree.sh"
