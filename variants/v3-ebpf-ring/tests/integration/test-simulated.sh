#!/bin/bash
# test-simulated.sh -- the program as root, on a real kernel but with a
# simulated resctrl tree (simresctrl.c), in a mount namespace of its own. The
# simulated memory bandwidth is half of the ceiling, and so is the CPU use of
# the target. Ported from the fixes of intp 0.11.0 (D34).

set -u

BIN=$(realpath "${BIN:?path of the program}")
SIM=$(realpath "${SIM:-tests/integration/simresctrl.so}")
export BIN SIM
fails=0

if [ "$(id -u)" -ne 0 ]; then
    echo "ERROR: must run as root (BPF needs privileges)"
    exit 1
fi
if [ "${1:-}" != inside ]; then
    exec unshare -m bash "$0" inside
fi

fail()
{
    echo "FAIL test-simulated.sh: $*" >&2
    fails=$((fails + 1))
}

CG=/sys/fs/cgroup/intp-test-$$
RDT=/sys/fs/resctrl
out=$(mktemp)

started=()
cleanup()
{
    { kill "${started[@]}"; wait; } 2> /dev/null
    find "$CG" -depth -type d -exec rmdir {} \;
    rm -f "$out"
}

mount -t tmpfs none /sys/fs || exit 1
mkdir -p /sys/fs/cgroup $RDT/info/L3_MON $RDT/mon_groups $RDT/mon_data/mon_L3_00
mount -t cgroup2 none /sys/fs/cgroup || exit 1
printf 'llc_occupancy\nmbm_total_bytes\nmbm_local_bytes\n' > $RDT/info/L3_MON/mon_features
echo 3000000 > $RDT/mon_data/mon_L3_00/llc_occupancy
: > $RDT/mon_data/mon_L3_00/mbm_total_bytes
: > $RDT/tasks
mkdir -p "$CG"/{busy,idle}/x "$CG/empty" || exit 1
trap cleanup EXIT
# v3.3 measures by cgroup, v3 and v3.2 by process.
by_pid=1
"$BIN" --help | grep -q -e --exact && by_pid=0

# start CGROUP COMMAND...: the command in the background, in that cgroup
start()
{
    local cg=$1
    shift
    "$@" &
    started+=($!)
    echo $! > "$cg/cgroup.procs"
}

# Four samples of half a second to $out; column 4 is mbw, 6 llcocc, 7 cpu.
run()
{
    LD_PRELOAD=$SIM timeout 30 "$BIN" --interval 0.5 --duration 1.8 \
        --no-header --no-perf-events --mem-bw-max-bps 10000000000 \
        --llc-size-bytes 10000000 "$@" > "$out"
}

# between COLUMN MIN MAX: every sample of $out has it there
between()
{
    awk -v c="$1" -v min="$2" -v max="$3" '
        $c !~ /^[0-9]+$/ || $c + 0 < min || $c + 0 > max { bad = 1 }
        END { exit bad || NR < 3 }' "$out"
}

# The first sample used to have no bandwidth.
test_bandwidth_from_the_start()
{
    run
    between 4 45 55 || fail "mbw of the whole host is not 50 at every sample:
$(cat "$out")"
}

# What the target did while the group was made is not of the first interval.
test_slow_start()
{
    run --cgroup "$CG/busy/x"
    { between 4 45 55 && between 6 30 30; } || fail "mbw and llcocc of a cgroup:
$(cat "$out")"
    between 7 25 75 || fail "cpu of a cgroup is not about 50 at every sample:
$(cat "$out")"
}

# A target that does not exist is refused; the whole host was measured instead.
test_bad_targets()
{
    refuse --cgroup "$CG/none"
    refuse --cgroup /tmp
    if [ $by_pid = 1 ]; then
        refuse --cgroup "$CG/empty"
        refuse --pids 999999999
        refuse --pids "$$,x"
    else
        "$BIN" --pids 1 --list-capabilities 2>&1 | grep -q 'no effect' ||
            fail "no word on --pids"
        # A container may start later than its cgroup.
        run --no-resctrl --cgroup "$CG/empty"
        between 7 0 0 || fail "an empty cgroup:
$(cat "$out")"
    fi
}

refuse()
{
    local rc
    run --no-resctrl "$@" 2> /dev/null
    rc=$?
    if [ $rc -ne 1 ] || [ -s "$out" ]; then
        fail "exit $rc instead of 1, or samples: $*"
    fi
}

# Every process of the target counts, and no other: those of the cgroups below
# it, as in a container, and those after the first 64 of a list.
test_every_process()
{
    run --no-resctrl --cgroup "$CG/busy"
    between 7 25 75 || fail "cpu of a cgroup with its processes below it:
$(cat "$out")"
    run --no-resctrl --cgroup "$CG/idle"
    between 7 0 10 || fail "cpu of an idle cgroup next to a busy one:
$(cat "$out")"
    [ $by_pid = 1 ] || return
    run --no-resctrl --pids "$(IFS=,; echo "${idle[*]},${busy[*]}")"
    between 7 25 75 || fail "cpu of a list of ${#idle[@]} idle processes and the busy ones:
$(cat "$out")"
}

# The traffic of a VM crosses its tap. While that could not be read, netp was 0.
test_vm_tap()
{
    local d=/sys/class/net/tap0 t0
    mount -t tmpfs none /sys/class/net || exit 1
    run --no-resctrl --nic-speed-bps 100000000 --target-vm tap0 2> /dev/null
    awk '$1 != "--" { bad = 1 } END { exit bad || NR < 3 }' "$out" ||
        fail "netp of a VM without its tap:
$(cat "$out")"

    # 50 bytes in a microsecond
    mkdir -p $d/statistics
    echo 5 > $d/ifindex
    echo 0 > $d/statistics/rx_bytes
    t0=${EPOCHREALTIME/[.,]/}
    while :; do
        echo $(((${EPOCHREALTIME/[.,]/} - t0) * 50)) > $d/new
        mv $d/new $d/statistics/tx_bytes
        sleep 0.01
    done &
    started+=($!)
    until [ -e $d/statistics/tx_bytes ]; do sleep 0.01; done
    run --no-resctrl --nic-speed-bps 100000000 --target-vm tap0
    between 1 40 60 || fail "netp of a VM is not about 50 at every sample:
$(cat "$out")"
}

for ((i = 0; i < ($(nproc) + 1) / 2; i++)); do
    start "$CG/busy/x" bash -c 'while :; do :; done'
done
busy=("${started[@]}")
for ((i = 0; i < 70; i++)); do start "$CG/idle/x" sleep 100; done
idle=("${started[@]:${#busy[@]}}")

test_bandwidth_from_the_start
test_slow_start
test_bad_targets
test_every_process
[ $by_pid = 1 ] || test_vm_tap

[ "$fails" -eq 0 ] || exit 1
echo "OK: test-simulated.sh"
