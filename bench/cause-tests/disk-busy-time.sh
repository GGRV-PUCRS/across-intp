#!/usr/bin/env bash
# disk-busy-time.sh -- is the disk busy for as long as the kernel says?
#
#   bench/cause-tests/disk-busy-time.sh OUTDIR
#
# OUTDIR is a new directory on the disk to look at. Once per second, the test
# reads two times of that disk from /proc/diskstats: the one that the kernel
# counts as busy, which v2 reports as blk, and the one that all requests took
# together. A disk cannot be busy for longer than its requests take. The answer
# belongs to the kernel, so run the test on each kernel to compare. It needs
# neither root nor idle CPUs. The two loads, one after the other:
#
#   mixed  app15 of the campaign: many requests at the same time
#   paced  reads of 4 KiB, one at a time. Each is made by a new process, which
#          takes longer to start than the disk to answer
#
#   STRESS_NG  the stress-ng of the host (0.17.06 in the readings)
#   REPS       runs of each load (3)
#   LENGTH     seconds that each run is read for (10)
set -eu
[ $# = 1 ] || { echo "usage: $0 OUTDIR (a new directory)" >&2; exit 2; }
mkdir "$1"
OUT=$(cd "$1" && pwd)
TABLE=$OUT/disk-busy-time.tsv
LENGTH=${LENGTH:-10}

# The whole disk, as v2 reads it, and not the partition
dev=$(stat -c %d "$OUT")
block=$(readlink -f "/sys/dev/block/$(((dev >> 8) & 0xfff)):$(((dev & 0xff) | ((dev >> 12) & 0xfff00)))")
[ -d "$block" ] || { echo "$0: $1 is not on a disk" >&2; exit 2; }
[ ! -e "$block/partition" ] || block=$(dirname "$block")
DISK=$(basename "$block")

mixed() {
	exec "${STRESS_NG:-stress-ng}" --iomix 8 --iomix-bytes 2G --temp-path "$OUT" --timeout $((LENGTH + 8)) --metrics-brief
}
paced() {
	while :; do
		dd if="$OUT/file" of=/dev/null bs=4k count=1 skip=$((RANDOM % 4096)) iflag=direct status=none
	done
}

# now (ns), busy time (ms), time of all requests (ms), requests that ended
counters() {
	awk -v disk="$DISK" -v now="$(date +%s%N)" \
		'$3 == disk { print now, $13, $7 + $11 + $18 + $20, $4 + $8 + $15 + $19 }' /proc/diskstats
}

dd if=/dev/urandom of="$OUT/file" bs=1M count=16 conv=fsync status=none
printf 'kernel\tload\trun\tseconds\tbusy_pct\tbusy_pct_min\trequest_time_pct\trequest_time_pct_max\trequests_per_s\n' >"$TABLE"
for run in $(seq "${REPS:-3}"); do
	for load in mixed paced; do
		$load >"$OUT/$load-$run.txt" 2>&1 &
		pid=$!
		sleep 4
		for _ in $(seq 0 "$LENGTH"); do counters; sleep 1; done >"$OUT/counters-$load-$run.txt"
		[ $load = mixed ] || kill $pid
		wait $pid || [ $load = paced ] || { tail -3 "$OUT/$load-$run.txt" >&2; exit 1; }
		awk -v kernel="$(uname -r)" -v name=$load -v run="$run" '
			NR > 1 {
				ms = ($1 - t) / 1e6; b = 100 * ($2 - busy) / ms; r = 100 * ($3 - all) / ms
				if (NR == 2 || b < least) least = b
				if (r > most) most = r
				n++; sb += b; sr += r; ended += ($4 - requests) / ms * 1000
			}
			{ t = $1; busy = $2; all = $3; requests = $4 }
			END { printf "%s\t%s\t%d\t%d\t%.1f\t%.1f\t%.1f\t%.1f\t%.0f\n", kernel, name, run, n, sb / n, least, sr / n, most, ended / n }
		' "$OUT/counters-$load-$run.txt" >>"$TABLE"
		sleep 1
	done
done
cat "$TABLE"
