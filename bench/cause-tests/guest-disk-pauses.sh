#!/usr/bin/env bash
# guest-disk-pauses.sh -- what holds the disk load in a guest while v3.3 reads blk at 0?
#
#   sudo bench/cause-tests/guest-disk-pauses.sh OUTDIR
#
# OUTDIR is a new directory on the disk where the guests keep their disk. In a
# guest, v3.3 reads blk of the disk load of the campaign (app13) at 0 in about
# half of the samples and at 100 % in the others, and in the first ones the load
# uses no CPU time either (DECISIONS.md D71). The test runs that load alone in a
# guest under v3.3, through the harness, three times:
#
#   as-run         as the campaign ran it
#   no-flush       the root file system of the guest with barrier=0, so that the
#                  journal asks the disk for no flush
#   io-controller  the cgroup of the load with the io controller
#
# Next to each run, once per second: in the guest, the counters of its disk, the
# CPU time and the I/O pressure of the cgroup of the load, and the kernel stack
# of each of its tasks and of the thread of the journal (OUTDIR/guest-CASE.txt);
# on the host, the system call and the kernel stack of each thread of the process
# of the guest, and the counters of the disk of OUTDIR (OUTDIR/host-CASE.txt).
# helper.py makes one line per second of them (guest-disk-pauses-seconds.tsv), and
# one line per run of what v3.3 read (guest-disk-pauses.tsv).
#
# The test needs root, what the harness needs for a guest (bench/README.md), and
# a host that does nothing else.
#
#   TREE           a checkout with v3.3 built (this one)
#   VM_IMAGE       the image of the guest (bench/setup/build-bench-vm.sh)
#   STRESS_NG_DIR  the directory of a stress-ng 0.17.06, if that of the host is
#                  another one
#   INTP_CPUSET_A, INTP_CPUSET_B, INTP_CPUSET_C  the CPUs of the guest, of a second
#                  guest, and of the harness: without them, those of DECISIONS.md
#                  D63, on a host with two processors of 16 cores
set -u
[ $# = 1 ] || { echo "usage: sudo $0 OUTDIR (a new directory)" >&2; exit 2; }
[ "$(id -u)" = 0 ] || { echo "$0: needs root" >&2; exit 2; }
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
TREE=${TREE:-$(cd "$HERE/../.." && pwd)}
VM_IMAGE=${VM_IMAGE:-/var/lib/intp/intp-bench-vm.qcow2}
LOAD=app13_query_scan__vs__none
LENGTH=85     # seconds that a run is read for: 15 before the samples of the profiler, its 60, and 10 more
[ -f "$VM_IMAGE" ] || { echo "$0: no image of a guest at $VM_IMAGE" >&2; exit 2; }
! pgrep -x 'qemu-system-x86|stress-ng' >/dev/null || { echo "$0: a guest or a load is running on this host" >&2; exit 2; }
mkdir "$1" || exit 2
OUT=$(cd "$1" && pwd)
TABLE=$OUT/guest-disk-pauses.tsv
SECONDS_TABLE=$OUT/guest-disk-pauses-seconds.tsv
helper() { python3 -I "$HERE/helper.py" "$@"; }

# The whole disk of OUTDIR, and not the partition
dev=$(stat -c %d "$OUT")
block=$(readlink -f "/sys/dev/block/$(((dev >> 8) & 0xfff)):$(((dev & 0xff) | ((dev >> 12) & 0xfff00)))")
[ -d "$block" ] || { echo "$0: $1 is not on a disk" >&2; exit 2; }
[ ! -e "$block/partition" ] || block=$(dirname "$block")
DISK=$(basename "$block")

seqp() { seq -s, "$@"; }
: "${INTP_CPUSET_A:=$(seqp 0 2 14),$(seqp 32 2 46)}" "${INTP_CPUSET_B:=$(seqp 16 2 30),$(seqp 48 2 62)}" "${INTP_CPUSET_C:=$(seqp 1 2 63)}"
export INTP_CPUSET_A INTP_CPUSET_B INTP_CPUSET_C

# What runs in the guest, as root, with the cgroup of the load and the number of
# seconds. It waits for the load. A line of the disk has the numbers that
# /proc/diskstats has after the name. The stack of a task has its first 12
# functions, the one in which it sleeps first
guest_sampler() {
	cat <<'EOF'
cg=$1
src=$(df --output=source / | tail -1)
disk=$(lsblk -no PKNAME "$src" | head -1)
disk=${disk:-$(basename "$src")}
journal=$(pgrep -x "jbd2/$(basename "$src")-8" | head -1)
printf '#\tkernel\t%s\n' "$(uname -r)"
printf '#\tmount\t%s\n' "$(awk '$2 == "/" { o = $4 } END { print o }' /proc/mounts)"
printf '#\twrite_cache\t%s\n' "$(cat "/sys/block/$disk/queue/write_cache")"
for _ in $(seq 1500); do [ -n "$(cat "$cg/cgroup.procs" 2>/dev/null)" ] && break; sleep 0.1; done
printf '#\tcontrollers\t%s\n' "$(cat "$cg/cgroup.controllers" 2>/dev/null)"
for _ in $(seq "$2"); do
	now=$(date +%s.%N)
	awk -v now="$now" -v d="$disk" '$3 == d { printf "disk\t%s", now; for (i = 4; i <= NF; i++) printf "\t%s", $i; print "" }' /proc/diskstats
	printf 'cgroup\t%s\t%s\t%s\n' "$now" "$(awk '$1 == "usage_usec" { print $2 }' "$cg/cpu.stat" 2>/dev/null)" \
		"$(sed -n 's/^some .*total=//p' "$cg/io.pressure" 2>/dev/null)"
	for t in $(cat "$cg/cgroup.threads" 2>/dev/null) $journal; do
		read -r comm 2>/dev/null <"/proc/$t/comm" || continue
		read -r stat 2>/dev/null <"/proc/$t/stat" || continue
		stat=${stat##*) }
		stack=
		n=0
		while read -r _ f && [ $n -lt 12 ]; do stack="$stack${stack:+<}${f%%+*}"; n=$((n + 1)); done 2>/dev/null <"/proc/$t/stack"
		printf 'task\t%s\t%s\t%s\t%s\n' "$now" "$comm" "${stat%% *}" "${stack:---}"
	done
	sleep 1
done
EOF
}

# The process of the guest of a case, once it is there: the one whose disk is in
# the directory of the case
guest_process() {
	local pid i
	for i in $(seq 1200); do
		for pid in $(pgrep -x qemu-system-x86); do
			if tr '\0' '\n' 2>/dev/null <"/proc/$pid/cmdline" | grep -qF "file=$OUT/$1/"; then
				echo "$pid"
				return 0
			fi
		done
		sleep 0.5
	done
	return 1
}

# beside CASE BARRIER -- into the guest as soon as it answers, and its sampler
# while the load runs. The first line has the clock of the host before and after
# that of the guest
beside() {
	local dir=$OUT/$1 pid key="" port i before guest after
	pid=$(guest_process "$1") || { printf '#\tno guest\n'; return 1; }
	for i in $(seq 240); do
		key=$(find "$dir/.workdir" -path '*/intp-vm*/key' 2>/dev/null | head -1)
		[ -z "$key" ] || break
		sleep 0.5
	done
	port=$(tr '\0' '\n' <"/proc/$pid/cmdline" | sed -n 's/.*hostfwd=tcp:[0-9.]*:\([0-9]*\)-:22.*/\1/p' | head -1)
	[ -n "$key" ] && [ -n "$port" ] || { printf '#\tno way into the guest\n'; return 1; }
	local in=(ssh -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o ConnectTimeout=3
		-o ServerAliveInterval=5 -o ServerAliveCountMax=3 -o LogLevel=ERROR -i "$key" -p "$port" intp@127.0.0.1)
	for i in $(seq 240); do "${in[@]}" true 2>/dev/null && break; sleep 1; done
	[ "$2" = on ] || "${in[@]}" 'sudo mount -o remount,barrier=0 /' || printf '#\tthe guest refused barrier=0\n'
	before=$(date +%s.%N)
	guest=$("${in[@]}" 'date +%s.%N')
	after=$(date +%s.%N)
	printf '#\tclock\t%s\t%s\t%s\n' "$before" "$guest" "$after"
	guest_sampler | timeout $((LENGTH + 200)) "${in[@]}" "sudo bash -s /sys/fs/cgroup/intp-vmg-wl $LENGTH"
}

# host_sampler CASE -- while the process of the guest is there. The stack of a
# thread has its first 8 functions
host_sampler() {
	local pid now t comm call stack n f
	pid=$(guest_process "$1") || { printf '#\tno guest\n'; return 1; }
	printf '#\tdrive\t%s\n' "$(tr '\0' '\n' <"/proc/$pid/cmdline" | grep -m1 '^file=.*overlay')"
	printf '#\tdirty_ratios\t%s\t%s\n' "$(cat /proc/sys/vm/dirty_background_ratio)" "$(cat /proc/sys/vm/dirty_ratio)"
	while [ -d "/proc/$pid" ]; do
		now=$(date +%s.%N)
		awk -v now="$now" '$1 == "Dirty:" { d = $2 } $1 == "Writeback:" { w = $2 } END { printf "memory\t%s\t%d\t%d\n", now, d, w }' /proc/meminfo
		awk -v now="$now" -v d="$DISK" '$3 == d { printf "disk\t%s", now; for (i = 4; i <= NF; i++) printf "\t%s", $i; print "" }' /proc/diskstats
		for t in "/proc/$pid"/task/*; do
			read -r comm 2>/dev/null <"$t/comm" || continue
			read -r call _ 2>/dev/null <"$t/syscall" || call=--
			stack=
			n=0
			while read -r _ f && [ $n -lt 8 ]; do stack="$stack${stack:+<}${f%%+*}"; n=$((n + 1)); done 2>/dev/null <"$t/stack"
			printf 'thread\t%s\t%s\t%s\t%s\n' "$now" "${comm// /_}" "$call" "${stack:---}"
		done
		sleep 1
	done
}

# run CASE BARRIER IO_CONTROLLER
run() {
	local dir=$OUT/$1
	beside "$1" "$2" >"$OUT/guest-$1.txt" 2>&1 &
	host_sampler "$1" >"$OUT/host-$1.txt" 2>&1 &
	(cd "$TREE" && PATH=${STRESS_NG_DIR:+$STRESS_NG_DIR:}$PATH INTP_BENCH_CPUS=16 INTP_BENCH_MEMS=0 INTP_BENCH_VM_PACKAGES=0 \
		INTP_BENCH_GUEST_IO="$3" taskset -c "$INTP_CPUSET_C" bash bench/run-intp-bench.sh --variants v3.3 --portable-metrics \
		--duration 60 --warmup 15 --cooldown 10 --seed 71 --vm-image "$VM_IMAGE" --skip-build --output-dir "$dir" \
		--stage neighbors --env vm-guest --reps 1 --workloads "$LOAD") >"$OUT/harness-$1.txt" 2>&1 ||
		echo "$0: the harness failed in the case $1, see $OUT/harness-$1.txt" >&2
	wait
	helper pauses "$OUT/guest-$1.txt" "$OUT/host-$1.txt" | sed "s/^/$1\t/" >>"$SECONDS_TABLE"
	printf '%s\t%s\n' "$1" "$(helper pause-run "$OUT/guest-$1.txt" "$dir/vm-guest/v3.3/pairwise/$LOAD/rep1/portable.tsv" | tr '\n' '\t' | sed 's/\t$//')" >>"$TABLE"
}

printf 'case\tbarrier\tio_controller\tblk_samples\tblk_at_90_or_more\tblk_at_5_or_less\n' >"$TABLE"
helper pauses --header | sed 's/^/case\t/' >"$SECONDS_TABLE"
run as-run on 0
run no-flush off 0
run io-controller on 1
cat "$TABLE"
