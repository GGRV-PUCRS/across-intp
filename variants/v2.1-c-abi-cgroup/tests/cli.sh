#!/bin/bash
#
# cli.sh -- the options and the start of the program, run as a user would.
# Usage: tests/cli.sh ./BINARY. Needs neither root nor a PMU.

set -u
BIN=${1:?usage: cli.sh BINARY}
fails=0
trap 'kill $(jobs -p) 2> /dev/null' EXIT        # also after Ctrl-C

fail()
{
    echo "FAIL cli.sh: $*" >&2
    fails=$((fails + 1))
}

# The counters need more descriptors than the usual soft limit allows (D34).
test_descriptor_limit()
{
    local pid soft hard i
    (
        ulimit -Sn 64
        exec "$BIN" --interval 0.2 --duration 20 > /dev/null 2>&1
    ) &
    pid=$!
    for ((i = 0; i < 100; i++)); do
        read -r soft hard < <(awk '/^Max open files/ {print $4, $5}' "/proc/$pid/limits")
        [ "$soft" = "$hard" ] && break
        sleep 0.05
    done
    kill "$pid"
    wait "$pid"
    [ "$soft" = "$hard" ] || fail "descriptor limit stays at $soft of $hard"
}

# What does not exist is refused, with exit status 1 and no sample. The profiler
# measured the whole host instead, or read 0 (D34).
test_bad_targets()
{
    refuse --pids 999999999
    refuse --pids "$$,x"
    refuse --pids "$(seq -s, 1 4097)"
    refuse --comm no-such-comm
    refuse --cgroup /sys/fs/cgroup/no-such-cgroup
    refuse --cgroup /
    refuse --iface no-such-iface
    refuse --disk no-such-disk
    refuse --disk /dev/null
    if "$BIN" --help 2>&1 | grep -q -e --target-vm; then
        refuse --target-vm no-such-tap
    fi
    [ -n "$("$BIN" --interval 0.05 --duration 0.05 --iface lo --nic-speed-bps 1000 \
            --pids "$$,$$,999999999" 2> /dev/null)" ] || fail "no sample of $$"
}

refuse()
{
    local out rc args="$*"
    out=$("$BIN" --interval 0.05 --duration 0.05 "$@" 2> /dev/null)
    rc=$?
    [ $rc -eq 1 ] && [ -z "$out" ] || fail "exit $rc instead of 1: ${args:0:60}"
}

# The first sample covers one interval, however long the other metrics take to
# start (D34). Here blk counts the time, 10 % of it, and /proc/stat, which cpu
# reads after blk, takes 0.3 s to answer.
test_first_interval()
{
    local first
    if ! unshare -rm true 2> /dev/null; then
        echo "cli.sh: SKIP the first interval (no unprivileged namespaces)"
        return
    fi
    first=$(unshare -rm bash -s "$BIN" << 'EOF'
# None of the disks of this host, one of which can have the name of ours.
mount -t tmpfs none /sys/class/block || exit
disk() { echo "8 0 sda 0 0 0 0 0 0 0 0 0 $((${EPOCHREALTIME/[.,]/} / 10000)) 0"; }
mount -t tmpfs none /mnt && disk > /mnt/disk && mkfifo /mnt/stat &&
    mount --bind /mnt/disk /proc/diskstats && mount --bind /mnt/stat /proc/stat || exit
# In place, and always as long as before.
while :; do disk 1<> /mnt/disk; sleep 0.01; done &
# A reader closes the FIFO before the next one is served.
while :; do
    { sleep 0.3; echo "cpu 1 0 1 1 0 0 0 0 0 0"; } > /mnt/stat
    sleep 0.01
done > /dev/null &
off=()
for m in netp nets mbw llcmr llcocc; do off+=(--disable-metric $m); done
"$1" --interval 0.5 --duration 0.5 --output json "${off[@]}" 2> /dev/null |
    sed -n 's/.*"blk":{"v":\([0-9]*\)\..*/\1/p;q'
kill $(jobs -p)
EOF
    )
    [[ $first = 9 || $first = 1[0-3] ]] || fail "first sample of blk: ${first:-none}, not 10"
}

# The samples that the profiler was held up past are left out. It took them at
# once afterwards, each over a few microseconds (D35).
test_held_up()
{
    local pid out short off=() m
    for m in netp nets mbw llcmr llcocc cpu; do off+=(--disable-metric $m); done
    out=$(mktemp)
    "$BIN" --interval 0.2 --duration 2 --output json "${off[@]}" > "$out" 2> /dev/null &
    pid=$!
    sleep 0.5
    kill -STOP "$pid"
    sleep 0.9
    kill -CONT "$pid"
    wait "$pid"
    # Less than half an interval after the sample before, minus some delay.
    short=$(sed -n 's/.*"t":\([0-9.]*\).*/\1/p' "$out" |
            awk 'NR > 1 && $1 - last < 0.08 {n++} {last = $1} END {print NR < 4 ? "no" : n + 0}')
    [ "$short" = 0 ] || fail "$short samples right after another one"
    rm -f "$out"
}

# After the sample in which the last process of the target ends, its metrics have
# no value, and those of the whole host go on. cpu went on as 0, like that of a
# target at rest (D49).
test_target_ends()
{
    local d busy profiler parent zombie i
    d=$(mktemp -d)
    while :; do :; done &
    busy=$!
    "$BIN" --pids $busy --interval 0.2 --duration 2 --output json \
        > "$d/busy" 2> "$d/busy.err" &
    profiler=$!
    wait_for 3 "$d/busy"
    kill $busy
    wait $profiler
    said_once 'the target has ended' "$d/busy.err"
    [[ $(cells cpu "$d/busy") =~ ^\+{3,}-{3,}$ ]] ||
        fail "cpu of a target that ends: $(cells cpu "$d/busy")"
    [[ $(cells nets "$d/busy") =~ ^[0+]{6,}$ ]] ||
        fail "nets of the host, next to a target that ends: $(cells nets "$d/busy")"
    "$BIN" --interval 0.1 --duration 0.1 2>&1 > /dev/null | grep 'has ended' &&
        fail "said of the whole host"

    # One that ended before the first sample, and that nobody has waited for: when
    # it ends, its parent is not a shell any more.
    (
        exec 2> /dev/null
        me=$BASHPID
        until [ "$(cat /proc/$me/comm)" = sleep ]; do :; done &
        echo $! > "$d/id"
        exec sleep 9
    ) &
    parent=$!
    wait_for 1 "$d/id"
    read -r zombie < "$d/id"
    for ((i = 0; i < 200; i++)); do
        grep -q ') Z ' "/proc/$zombie/stat" && break
        sleep 0.05
    done
    "$BIN" --pids "$zombie" --interval 0.1 --duration 0.3 --output json \
        > "$d/zombie" 2> "$d/zombie.err"
    "$BIN" --pids "$zombie,$$" --interval 0.1 --duration 0.3 --output json \
        > "$d/other" 2> /dev/null
    kill $parent
    [[ $(cells cpu "$d/other") =~ ^[0+]{2,}$ ]] ||
        fail "cpu of a target of which one process goes on: $(cells cpu "$d/other")"
    said_once 'the target has ended' "$d/zombie.err"
    [[ $(cells cpu "$d/zombie") =~ ^-+$ ]] ||
        fail "cpu of a target that had ended: $(cells cpu "$d/zombie")"
    rm -f "$d"/*
    rmdir "$d"
}

# wait_for N FILE: until it has as many lines
wait_for()
{
    local i
    for ((i = 0; i < 200; i++)); do
        [ -e "$2" ] && [ "$(wc -l < "$2")" -ge "$1" ] && return
        sleep 0.05
    done
    fail "no $1 lines in $2"
}

# The values of a metric in the samples: "-" for none, "0", or "+" for more.
cells()
{
    sed -n "s/.*\"$1\":{\"v\":\([^,]*\),.*/\1/p" "$2" |
        sed 's/^null$/-/; t; s/^[0.]*$/0/; t; s/.*/+/' | tr -d '\n'
}

said_once()
{
    [ "$(grep -c "$1" "$2")" = 1 ] || fail "not said once: $1: $(cat "$2")"
}

# What is measured of a cgroup has no value while it is gone (D45), and the
# profiler says so (D49). v2 measures the processes that it has at the start.
test_cgroup_goes()
{
    local d profiler gone='the cgroup of the target is gone'
    "$BIN" --help 2>&1 | grep -q -e --target-vm || return
    d=$(mktemp -d)
    mkdir "$d/cg"
    : > "$d/cg/cgroup.procs"
    "$BIN" --cgroup "$d/cg" --interval 0.1 --duration 1 --output json \
        > "$d/out" 2> "$d/err" &
    profiler=$!
    wait_for 3 "$d/out"
    grep -q "$gone" "$d/err" && fail "said while it was there: $gone"
    mv "$d/cg" "$d/old"
    wait $profiler
    said_once "$gone" "$d/err"
    rm -f "$d"/*/* "$d/out" "$d/err"
    rmdir "$d/old" "$d"
}

test_descriptor_limit
test_bad_targets
test_first_interval
test_held_up
test_target_ends
test_cgroup_goes

[ "$fails" -eq 0 ] || exit 1
echo "cli.sh: OK"
