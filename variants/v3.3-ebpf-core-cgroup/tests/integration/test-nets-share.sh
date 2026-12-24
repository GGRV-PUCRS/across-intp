#!/bin/bash
# test-nets-share.sh -- nets of a cgroup is its part of the softirq time of the
# host, that of loopback traffic included (D42).
#
# Two connections over loopback send as fast as they can. A target with both
# ends has nearly all the traffic of the host and has to read as much as
# nets_sys, one with the sending end half of it, and an idle one nothing. No link
# carries the traffic, so netp is 0 (D45). The three are measured at the same
# time.

set -u

BIN=$(realpath "${BIN:-./intp-ebpf-core-cgroup}")
[ -x "$BIN" ] || { echo "ERROR: $BIN not built -- run 'make' first"; exit 1; }
[ "$(id -u)" -eq 0 ] || { echo "ERROR: must run as root (BPF needs privileges)"; exit 1; }

CG=/sys/fs/cgroup/intp-test-nets-$$
out=$(mktemp -d)
cleanup()
{
    { kill "$traffic"; wait; } 2> /dev/null
    sleep 0.2
    rmdir "$CG"/{send,receive,idle} "$CG"
    rm -f "$out"/{both,send,idle}
    rmdir "$out"
}
traffic=
trap cleanup EXIT
mkdir -p "$CG"/{send,receive,idle} || exit 1

# A socket belongs to the cgroup of the process that makes it.
python3 - "$CG" << 'PY' &
import os, socket, sys, threading
cgroup = sys.argv[1]


def join(name):
    with open(f"{cgroup}/{name}/cgroup.procs", "w") as f:
        f.write(str(os.getpid()))


def each(sockets, work):
    threads = [threading.Thread(target=work, args=(s,)) for s in sockets]
    [t.start() for t in threads]
    [t.join() for t in threads]


def receive(s):
    while s.recv(1 << 18):
        pass


def send(s):
    data = bytes(1 << 18)
    while True:
        s.sendall(data)


ready, other = os.pipe()
if os.fork() == 0:
    join("receive")
    listener = socket.create_server(("127.0.0.1", 0))
    os.write(other, str(listener.getsockname()[1]).encode())
    each([listener.accept()[0] for _ in range(2)], receive)
    os._exit(0)
join("send")
port = int(os.read(ready, 16))
each([socket.create_connection(("127.0.0.1", port)) for _ in range(2)], send)
PY
traffic=$!
sleep 1

run()
{
    timeout 30 "$BIN" --cgroup "$1" --interval 1 --duration 4 --no-header \
        --no-resctrl --no-perf-events > "$out/$2" 2> /dev/null
}
run "$CG" both & a=$!
run "$CG/send" send & b=$!
run "$CG/idle" idle & c=$!
wait $a $b $c

fails=0
# check NAME MIN MAX: nets (column 2) over nets_sys (column 9), and no netp
# (column 1), at every sample
check()
{
    awk -v min="$2" -v max="$3" '
        $1 > 1 || $9 < 5 || $2 < min * $9 - 1 || $2 > max * $9 + 1 { bad = 1 }
        END { exit bad || NR < 3 }' "$out/$1" && return
    echo "FAIL test-nets-share.sh: $1: nets is not $2 to $3 of nets_sys, or" \
         "netp is not 0 (columns 2, 9 and 1):" >&2
    cat "$out/$1" >&2
    fails=$((fails + 1))
}
check both 0.9 1
check send 0.4 0.6
check idle 0 0
[ $fails -eq 0 ] || exit 1
echo "OK: test-nets-share.sh ($(awk '{ printf "%s%s of %s", (NR > 1 ? ", " : ""), $2, $9 }' "$out/send") with one end)"
