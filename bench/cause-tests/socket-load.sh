#!/usr/bin/env bash
# socket-load.sh -- does a load hold as much of the cache on every kernel?
#
#   sudo bench/cause-tests/socket-load.sh OUTDIR KERNEL_IMAGE...
#
# OUTDIR is a new directory, and each KERNEL_IMAGE a file such as
# /boot/vmlinuz-VERSION. The test boots each kernel in a virtual machine on the
# CPUs of one socket, with only the socket load (app11) in it. Meanwhile the
# host reads how much of its last-level cache the virtual machine holds, from a
# monitoring group of resctrl. The profilers report that share as llcocc. It
# needs KVM, qemu-system-x86_64, cpio and a static busybox.
#
#   PROGRAMS  the stress-ng programs to compare, as a list of files ("stress-ng")
#   LIBS      a directory with the libraries of theirs that the host does not have
#   WORKERS   workers of the load. The campaign ran 16 in a cache of 45 MB, so
#             the default is for one of 30 MB (10)
#   REPS      runs of each case (2)
#   SYSCTL    a setting for the kernels, such as net.core.skb_defer_max=0 (none)
#   NODE      the socket, as a NUMA node. Two sockets can run at the same time (0)
set -eu
export LC_ALL=C
[ $# -ge 2 ] || { echo "usage: sudo $0 OUTDIR KERNEL_IMAGE..." >&2; exit 2; }
GROUP=/sys/fs/resctrl/mon_groups/socket-load-${NODE:=0}
[ -d "${GROUP%/*}" ] || { echo "$0: needs root, and resctrl mounted" >&2; exit 2; }
CPUS=$(cat "/sys/devices/system/node/node$NODE/cpulist")
CACHE=$(tr -d K <"/sys/devices/system/cpu/cpu${CPUS%%[,-]*}/cache/index3/size")
mkdir "$1"
OUT=$(cd "$1" && pwd); shift
TABLE=$OUT/socket-load.tsv
trap 'kill $(jobs -p) 2>/dev/null || :; wait; rmdir "$GROUP" 2>/dev/null || :' EXIT

# The files of the virtual machine: busybox, the programs and their libraries.
# The kernel gives $program and $workers to init, from its command line.
root=$OUT/guest
mkdir -p "$root"/{bin,dev,lib64,proc,sys,tmp}
cp -L "$(command -v busybox)" "$root/bin/busybox"
n=0
for p in ${PROGRAMS:-stress-ng}; do
	n=$((n + 1))
	cp -L "$(command -v "$p")" "$root/bin/stress-ng-$n"
	LD_LIBRARY_PATH=${LIBS:-} ldd "$root/bin/stress-ng-$n" | grep -o '/[^ ]*' | xargs -I{} cp -L {} "$root/lib64/"
done
cat >"$root/init" <<'INIT'
#!/bin/busybox sh
/bin/busybox --install -s /bin
export PATH=/bin HOME=/tmp LD_LIBRARY_PATH=/lib64
mount -t proc p /proc; mount -t sysfs s /sys; mount -t devtmpfs d /dev
ip link set lo up
echo "@@ version $(uname -r) $(stress-ng-$program --version | grep -o '0\.[0-9.]*' | head -1)"
echo "@@ start"
stress-ng-$program --sock $workers --sock-port 23420 --timeout 13 --metrics-brief 2>&1 | sed 's/^/@@ /'
poweroff -f
INIT
chmod +x "$root/init"
(cd "$root" && find . | cpio -o -H newc --quiet | gzip -1) >"$OUT/guest.gz"

run() { # IMAGE PROGRAM REPETITION
	local log=$OUT/${1##*/}-$2-$3
	mkdir "$GROUP"
	(echo $BASHPID >"$GROUP/tasks"
	exec timeout 60 taskset -c "$CPUS" qemu-system-x86_64 -enable-kvm -cpu host -smp "$(taskset -c "$CPUS" nproc)" -m 6000 \
		-nographic -no-reboot -nic none -kernel "$1" -initrd "$OUT/guest.gz" \
		-append "console=ttyS0 quiet panic=-1 rdinit=/init program=$2 workers=${WORKERS:-10} ${SYSCTL:+sysctl.$SYSCTL}") </dev/null >"$log.log" 2>&1 &
	until grep -q "@@ start" "$log.log"; do kill -0 $!; sleep 0.2; done
	sleep 4
	for _ in 1 2 3 4 5 6 7 8; do
		awk -v cache="$CACHE" '{ s += $1 } END { printf "%.1f\n", 100 * s / 1024 / cache }' "$GROUP"/mon_data/mon_L3_*/llc_occupancy
		sleep 1
	done >"$log.samples"
	wait $!
	rmdir "$GROUP"
	tr -d '\r' <"$log.log" | awk -v setting="${SYSCTL:---}" -v node="$NODE" -v run="$3" -v samples="$log.samples" '
		sub(/.*@@ version /, "") { kernel = $1; program = $2 }
		/@@ .* sock +[0-9]/ { for (i = 1; $i != "sock"; i++); ops = $(i + 5) }
		END {
			while ((getline x <samples) > 0) { s += x; if (!n++ || x + 0 < lo) lo = x + 0; if (x + 0 > hi) hi = x + 0 }
			printf "%s\t%s\t%s\t%d\t%d\t%d\t%.1f\t%.1f\t%.1f\t%d\n", kernel, setting, program, node, run, n, s / n, lo, hi, ops
		}' >>"$TABLE"
}

printf 'kernel\tsysctl\tstress_ng\tnode\trun\tseconds\tllc_occupancy_pct\tllc_occupancy_pct_min\tllc_occupancy_pct_max\tops_per_s\n' >"$TABLE"
for r in $(seq "${REPS:-2}"); do
	for image in "$@"; do
		for p in $(seq $n); do run "$image" "$p" "$r"; done
	done
done
cat "$TABLE"
