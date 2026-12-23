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

test_descriptor_limit

[ "$fails" -eq 0 ] || exit 1
echo "cli.sh: OK"
