#!/bin/bash
# test-process-tree.sh -- every process that the target starts counts, however
# it starts and ends (forks.c): cpu must be the CPU time that all of them say
# they used (D35).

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

# measure MODE: the target in that mode, with a profiler of its own
measure()
{
    local target profiler i
    "$FORKS" "$1" > "$d/$1.used" 2> "$d/$1.err" &
    target=$!
    "$BIN" --pids $target --interval 0.25 --duration 60 --output json \
        --no-resctrl --no-perf-events > "$d/$1.json" 2>> "$d/$1.err" &
    profiler=$!
    for ((i = 0; i < 200; i++)); do
        [ -s "$d/$1.json" ] && break
        sleep 0.05
    done
    kill -USR1 $target
    wait $target
    sleep 0.6
    kill -INT $profiler
    wait $profiler
}

# The CPU seconds that the profiler saw: cpu is a share of all CPUs.
seen()
{
    sed -n 's/.*"t":\([0-9.]*\).*"cpu":{*"*v*"*:*\([0-9.]*\).*/\1 \2/p' "$d/$1.json" |
        awk -v cpus="$(getconf _NPROCESSORS_ONLN)" \
            '{ s += $2 / 100 * cpus * ($1 - t); t = $1 } END { printf "%.3f", s }'
}

modes=(threads leader exec short many)
for m in "${modes[@]}"; do measure "$m" & done
wait

for m in "${modes[@]}"; do
    used=$(cat "$d/$m.used")
    # The last process of "many" finds the map full, which must be said.
    if [ "$m" = many ]; then
        grep -q 'more than 8192 processes' "$d/$m.err" ||
            fail "no word on the processes that do not fit: $(cat "$d/$m.err")"
        continue
    fi
    awk -v seen="$(seen "$m")" -v used="${used:-0}" 'BEGIN {
        exit !(used > 0.2 && seen > used * 0.85 && seen < used * 1.1) }' ||
        fail "$m: cpu shows $(seen "$m") s of CPU, the target used ${used:-?} s"
done

[ "$fails" -eq 0 ] || exit 1
echo "OK: test-process-tree.sh"
