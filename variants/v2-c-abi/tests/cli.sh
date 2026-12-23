#!/bin/bash
#
# cli.sh -- the options and the start of the program, run as a user would.
# Usage: tests/cli.sh ./BINARY. Needs neither root nor a PMU.

set -u
BIN=${1:?usage: cli.sh BINARY}
fails=0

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

test_descriptor_limit
test_bad_targets

[ "$fails" -eq 0 ] || exit 1
echo "cli.sh: OK"
