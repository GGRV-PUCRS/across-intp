#!/usr/bin/env bash
# disk-reads.sh -- who has the last-level cache while a program reads from a disk?
#
#   sudo bench/cause-tests/disk-reads.sh OUTDIR
#
# OUTDIR is a new directory on the disk to look at, with 6 GB free. The profilers
# take llcocc from the monitoring groups of resctrl. This test adds up all groups,
# so what is missing here is missing for every program. It fills the cache of a
# socket and starts one of these cases on it:
#
#   alone         no other program
#   read          a program reads files from the disk, through the page cache
#   read-far      as read, with the page cache in the memory of another socket
#   read-direct   as read, without the page cache. No CPU looks at the data
#   read-and-use  as read-direct, but the program goes through the data
#   read-memory   as read, but the page cache already has the files
#   write         a program writes files to the disk, through the page cache
#
# Next to it, the test reads ten times in one second what all groups have in the
# cache. Then it starts a neighbor on the socket, walk-and-rest.c, which fills half
# of the cache with its data, rests for 0.4 s, and goes through them again, five
# times. The time of one access tells if the data were still in the cache.
#
# It needs resctrl mounted, cgroup v2, one NUMA node for each socket, and no other
# load on the host.
#
#   CASES  the cases to run (all)
#   NODES  the sockets to look at, as NUMA nodes (all)
#   REPS   runs of each case (3)
set -euo pipefail
export LC_ALL=C
shopt -s nullglob
[ $# = 1 ] || { echo "usage: sudo $0 OUTDIR (a new directory)" >&2; exit 2; }
HERE=$(cd "$(dirname "$0")" && pwd)
MON=/sys/fs/resctrl
counts=("$MON"/mon_data/mon_L3_*/llc_occupancy)
if [ ${#counts[@]} = 0 ] || [ "$(id -u)" != 0 ] || [ ! -e /sys/fs/cgroup/cgroup.controllers ]; then
	echo "$0: needs root, cgroup v2, and resctrl mounted with the occupancy of the cache" >&2; exit 2
fi
ALL_NODES=$(lscpu -p=NODE | grep -v '^#' | sort -un)
read -ra CASES <<<"${CASES:-alone read read-far read-direct read-and-use read-memory write}"
mkdir "$1"
OUT=$(cd "$1" && pwd)
TABLE=$OUT/disk-reads.tsv
UNIT=cause-test-disk-reads
export FILES=$OUT/files
mkdir "$FILES"
. "$HERE/clock.sh"
trap 'kill $(jobs -p) 2>/dev/null || :; systemctl stop $UNIT.scope 2>/dev/null || :; wait
	rm -f "$FILES"/[1-4] "$FILES/written"; rmdir "$FILES"; clock_off' EXIT
clock_on
cc -O2 -o "$OUT/walk-and-rest" "$HERE/walk-and-rest.c"

# The disk of OUTDIR, whole and not the partition: MB read from it, MB written to it
dev=$(stat -c %d "$OUT")
block=$(readlink -f "/sys/dev/block/$(((dev >> 8) & 0xfff)):$(((dev & 0xff) | ((dev >> 12) & 0xfff00)))")
[ -d "$block" ] || { echo "$0: cannot tell on which disk $1 is" >&2; exit 2; }
[ ! -e "$block/partition" ] || block=$(dirname "$block")
disk() { awk '{ printf "%d %d\n", $3 / 2048, $7 / 2048 }' "$block/stat"; }

for i in 1 2 3 4; do dd if=/dev/urandom of="$FILES/$i" bs=1M count=1024 conv=fsync status=none; done

forget() { dd if="$1" iflag=nocache count=0 status=none; } # the page cache drops the file
use() { # CASE -- one file of 1 GB after another, until the test stops it
	while :; do
		for f in "$FILES"/[1-4]; do
			case $1 in
			alone) sleep 1 ;;
			read | read-far) forget "$f"; dd if="$f" of=/dev/null bs=1M status=none ;;
			read-direct) dd if="$f" of=/dev/null bs=64M iflag=direct status=none ;;
			read-and-use) dd if="$f" of=/dev/null bs=64M iflag=direct conv=swab status=none ;;
			read-memory) dd if="$f" of=/dev/null bs=1M status=none ;;
			write) dd if=/dev/zero of="$FILES/written" bs=1M count=1024 conv=fsync status=none ;;
			*) echo "no such case: $1" >&2; exit 2 ;;
			esac
		done
	done
}
export -f forget use

# What all groups together have in the cache of the socket, in MB. The count of a
# group has those of the monitoring groups below it
counted() {
	cat $MON/mon_data/"$L3"/llc_occupancy $MON/*/mon_data/"$L3"/llc_occupancy |
		awk '!/^[0-9]+$/ { print "no count: " $0 >"/dev/stderr"; exit 1 } { s += $1 } END { printf "%.1f\n", s / 1048576 }'
}

run() { # CASE RUN
	local before log=$OUT/$NODE-$1-$2 disk0 disk1 pid
	for f in "$FILES"/[1-4]; do
		forget "$f"
		[ "$1" != read-memory ] || taskset -c "$OTHER" cat "$f" >/dev/null
	done
	taskset -c "$NEIGHBOR" "$OUT/walk-and-rest" $((2 * CACHE)) 1 0 >/dev/null
	before=$(counted)
	disk0=$(disk)
	systemd-run -q --scope --collect --unit=$UNIT -p AllowedCPUs="$OTHER" -p AllowedMemoryNodes="$MEMORY" bash -ec "use $1" &
	pid=$!
	sleep 0.5
	for _ in 1 2 3 4 5 6 7 8 9 10; do counted; sleep 0.1; done >"$log.counts"
	taskset -c "$NEIGHBOR" "$OUT/walk-and-rest" $((CACHE / 2)) 5 400 >"$log.neighbor"
	kill -0 $pid 2>/dev/null || { echo "$0: the program of case $1 did not run to the end" >&2; exit 1; }
	disk1=$(disk)
	systemctl stop $UNIT.scope
	wait $pid || :
	{
		printf '%s\t%d\t%s\t%s\t%s\t%s\t' "$(uname -r)" $((CACHE / 1024)) "$NODE" "$1" "$2" "$before"
		middle <"$log.counts"
		cut -d' ' -f2- "$log.neighbor" | tr ' ' '\n' | middle
		cut -d' ' -f1 "$log.neighbor" | tr '\n' '\t'
		echo "$disk0 $disk1" | awk '{ printf "%d\t%d\n", $3 - $1, $4 - $2 }'
	} >>"$TABLE"
}
middle() { sort -n | awk '{ x[NR] = $1 } END { printf "%s\t%s\t%s\t", (x[int((NR + 1) / 2)] + x[int(NR / 2) + 1]) / 2, x[1], x[NR] }'; }

printf 'kernel\tcache_mb\tnode\tcase\trun\tcounted_before_mb\tcounted_mb\tcounted_mb_min\tcounted_mb_max\t' >"$TABLE"
printf 'access_ns\taccess_ns_min\taccess_ns_max\tnot_in_cache_ns\tdisk_read_mb\tdisk_written_mb\n' >>"$TABLE"
for r in $(seq "${REPS:-3}"); do
	k=$(((r - 1) % ${#CASES[@]})) # another case comes first in each round
	for NODE in ${NODES:-$ALL_NODES}; do
		# the last two cores of the socket, one for each program
		mapfile -t cpus < <(lscpu -p=NODE,CORE,CPU | awk -F, -v node="$NODE" '$1 == node && !seen[$2]++ { print $3 }')
		NEIGHBOR=${cpus[-2]} OTHER=${cpus[-1]}
		CACHE=$(tr -d K <"/sys/devices/system/cpu/cpu$OTHER/cache/index3/size")
		L3=$(printf 'mon_L3_%02d' "$(cat "/sys/devices/system/cpu/cpu$OTHER/cache/index3/id")")
		for c in "${CASES[@]:k}" "${CASES[@]:0:k}"; do
			MEMORY=$NODE
			if [ "$c" = read-far ]; then
				MEMORY=$(grep -vxm1 "$NODE" <<<"$ALL_NODES") || continue # there is no other socket
			fi
			run "$c" "$r"
		done
	done
done
cat "$TABLE"
