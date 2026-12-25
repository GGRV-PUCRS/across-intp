#!/bin/bash
# test-simulated.sh -- the program as root, on a real kernel but with a
# simulated resctrl tree (simresctrl.c), in a mount namespace of its own. The
# simulated memory bandwidth is half of the ceiling, and so is the CPU use of
# the target. Ported from the fixes of intp 0.11.0 (D34) and 0.12.0 (D45).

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
    exec unshare -m -n bash "$0" inside
fi

fail()
{
    echo "FAIL test-simulated.sh: $*" >&2
    fails=$((fails + 1))
}

CG=/sys/fs/cgroup/intp-test-$$
RDT=/sys/fs/resctrl
out=$(mktemp)
err=$(mktemp)

started=()
loop=
cleanup()
{
    { kill "${started[@]}"; wait; } 2> /dev/null
    [ -z "$loop" ] || losetup --detach "$loop"
    find "$CG" -depth -type d -exec rmdir {} \;
    rm -f "$out" "$err"
}

mount -t tmpfs none /sys/fs || exit 1
mkdir -p /sys/fs/cgroup $RDT/info/L3_MON $RDT/mon_groups $RDT/mon_data/mon_L3_00
mount -t cgroup2 none /sys/fs/cgroup || exit 1
printf 'llc_occupancy\nmbm_total_bytes\nmbm_local_bytes\n' > $RDT/info/L3_MON/mon_features
echo 3000000 > $RDT/mon_data/mon_L3_00/llc_occupancy
: > $RDT/mon_data/mon_L3_00/mbm_total_bytes
: > $RDT/tasks
mkdir -p "$CG"/{busy,idle}/x "$CG"/{empty,disk} || exit 1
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

# loops CGROUP: as many busy loops there as half of the CPUs, in the list `loops`
loops()
{
    local i first=${#started[@]}
    for ((i = 0; i < ($(nproc) + 1) / 2; i++)); do
        start "$1" bash -c 'while :; do :; done'
    done
    loops=("${started[@]:first}")
}

# Four samples of half a second to $out; column 4 is mbw, 6 llcocc, 7 cpu.
run()
{
    LD_PRELOAD=$SIM timeout 30 "$BIN" --interval 0.5 --duration 1.8 \
        --no-header --no-perf-events --mem-bw-max-bps 10000000000 \
        --llc-size-bytes 10000000 "$@" > "$out"
}

# between COLUMN MIN MAX: every sample of $out has it there (3 is blk)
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

# After the sample in which the last process of the target ends, what is of the
# target has no value (3 is blk), and what is of the whole host goes on (2 is
# nets). All of it went on, blk and cpu as 0, like those of a target at rest
# (D49).
test_target_ends()
{
    local profiler i
    mkdir "$CG/ends"
    loops "$CG/ends"
    : > "$out"
    run --duration 5 --pids "$(IFS=,; echo "${loops[*]}")" 2> "$err" &
    profiler=$!
    for ((i = 0; i < 200; i++)); do
        [ "$(wc -l < "$out")" -ge 3 ] && break
        sleep 0.05
    done
    { kill "${loops[@]}"; wait "${loops[@]}"; } 2> /dev/null
    wait $profiler
    awk '
        $2 !~ /^[0-9]+$/ { bad = 1 }
        $7 == "--" { none++; if ($3 $4 $6 != "------") bad = 1; next }
        none || $4 < 45 || $4 > 55 || $6 != 30 { bad = 1 }
        $7 < 25 || $7 > 75 { last++ }       # the one in which it ends
        END { exit bad || last > 1 || none < 3 || NR - none < 3 }' "$out" ||
        fail "a target that ends:
$(cat "$out")"
    said_once "the target has ended"
}

said_once()
{
    [ "$(grep -c "$1" "$err")" = 1 ] || fail "not said once: $1:
$(cat "$err")"
}

# The time of all requests of the disks until now, in ms.
disk_ms()
{
    awk 'FILENAME !~ /\/(loop|dm-|md)/ { ms += $11 } END { print ms + 0 }' /sys/block/*/stat
}

# The requests of a loop device show up again at the disk below it. They are the
# work of who sent them, but the host has them twice. Here the file of the device
# is in memory, so that no disk is busy.
test_loop_device()
{
    truncate --size 64M /sys/fs/file
    loop=$(losetup --find --show /sys/fs/file) || { fail "no loop device"; return; }
    # Not dd: that of uutils cannot read with O_DIRECT.
    start "$CG/disk" python3 -c '
import mmap, os, sys
disk = os.open(sys.argv[1], os.O_RDONLY | os.O_DIRECT)
block = mmap.mmap(-1, 1 << 20)
while True:
    for at in range(0, 64 << 20, 1 << 20):
        os.preadv(disk, [block], at)' "$loop"
    run --no-resctrl --cgroup "$CG/disk"
    between 3 50 100 || fail "blk of a cgroup that reads from a loop device:
$(cat "$out")"
    # The host has the requests of its disks, which other programs use too: not
    # more time than the kernel counts there. Those of the loop device would fill
    # every sample. Disks in use would hide that, so wait for them to be free.
    local before disks
    for _ in 1 2 3 4 5; do
        before=$(disk_ms)
        run --no-resctrl
        disks=$(($(disk_ms) - before))
        [ $disks -ge 400 ] || break
    done
    [ $disks -lt 400 ] || echo "note: the disks are in use, a loop device would not show in blk of the host"
    awk -v disks=$disks '
        $3 !~ /^[0-9]+$/ { bad = 1 }
        { blk += $3 * 5 }   # ms in half a second
        END { exit bad || NR < 3 || blk > disks + 800 }' "$out" ||
        fail "blk of the host, with the requests of a loop device ($disks ms at the disks):
$(cat "$out")"
}

# A service that restarts has another cgroup with the same path. It was never
# measured: the programs and the counters were those of the cgroup before.
test_made_again()
{
    local cg="$CG/again" profiler
    mkdir "$cg"
    loops "$cg"
    run --duration 8 --cgroup "$cg" 2> "$err" &
    profiler=$!
    sleep 3.5
    { kill "${loops[@]}"; wait "${loops[@]}"; } 2> /dev/null
    until rmdir "$cg" 2> /dev/null; do sleep 0.05; done
    sleep 1
    mkdir "$cg"
    loops "$cg"
    wait $profiler
    awk '
        { is = $4 >= 45 && $4 <= 55 && $7 >= 25 && $7 <= 75 }
        NR == 1 { first = is }
        $4 == "--" && $7 == "--" { gone = 1 }
        END { exit !(first && gone && is) }' "$out" ||
        fail "a cgroup that was removed and made again (columns 4 and 7):
$(cat "$out")"
    said_once "the cgroup of the target is gone"
    { kill "${loops[@]}"; wait "${loops[@]}"; } 2> /dev/null
}

# The traffic of a VM crosses its tap. While that could not be read, netp was 0.
test_vm_tap()
{
    run --no-resctrl --nic-speed-bps 100000000 --target-vm tap0 2> /dev/null
    awk '$1 != "--" { bad = 1 } END { exit bad || NR < 3 }' "$out" ||
        fail "netp of a VM without its tap:
$(cat "$out")"

    # What a VM sends: here frames of 10 kB, 50 MB in a second.
    python3 - << 'PY' &
import fcntl, os, socket, struct, time
TUNSETIFF, SIOCSIFFLAGS = 0x400454CA, 0x8914
IFF_UP, IFF_TAP, IFF_NO_PI = 1, 2, 0x1000
tap = os.open("/dev/net/tun", os.O_RDWR)
fcntl.ioctl(tap, TUNSETIFF, struct.pack("16sH22x", b"tap0", IFF_TAP | IFF_NO_PI))
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
    fcntl.ioctl(s, SIOCSIFFLAGS, struct.pack("16sH22x", b"tap0", IFF_UP))
frame = b"\xff" * 6 + b"\x02\0\0\0\0\1" + b"\x88\xb5" + bytes(9986)
start, sent = time.monotonic(), 0
while True:
    while sent < (time.monotonic() - start) * 50e6:
        sent += os.write(tap, frame)
    time.sleep(0.001)
PY
    started+=($!)
    until grep -q tap0: /proc/net/dev; do
        kill -0 $! 2> /dev/null || { echo "SKIP: no tap can be made here"; return; }
        sleep 0.01
    done
    run --no-resctrl --nic-speed-bps 100000000 --target-vm tap0
    between 1 40 60 || fail "netp of a VM is not about 50 at every sample:
$(cat "$out")"
}

loops "$CG/busy/x"
busy=("${loops[@]}")
for ((i = 0; i < 70; i++)); do start "$CG/idle/x" sleep 100; done
idle=("${started[@]:${#busy[@]}}")

test_bandwidth_from_the_start
test_slow_start
test_bad_targets
test_every_process
test_loop_device
# The next ones measure a load of their own.
{ kill "${started[@]}"; wait "${started[@]}"; } 2> /dev/null
started=()
if [ $by_pid = 1 ]; then
    test_target_ends
else
    test_made_again
    test_vm_tap
fi

[ "$fails" -eq 0 ] || exit 1
echo "OK: test-simulated.sh"
