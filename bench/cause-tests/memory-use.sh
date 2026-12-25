#!/usr/bin/env bash
# memory-use.sh -- does the use of the memory of the host by other programs
# change the cache misses of the network load that runs after them, and what the
# profilers do to these misses?
#
# Before each round, one of two programs uses the free memory of the node of the
# load:
#
#   file   a file larger than the free memory goes through the cache of the
#          kernel, and is removed
#   pipes  the same, and then GB gigabytes of data go into pipes. Three in four
#          pipes, chosen at random, are closed again, and the others stay open
#          during the round (memory-in-pieces.c)
#
# Then cache-misses.sh runs the load alone and next to each profiler, on bare
# metal and with the reference of the harness. The profilers are those of REF, here
# HEAD, next to v3.3 of v0.2.8. The order of the programs and of the cases changes.
#
# At the end of the round, the load runs alone once more, for memory-use.tsv: how
# many blocks of memory the kernel allocates, nearly all of 32 KiB, and which share
# of the misses it has while it clears a new block and while it copies the data to
# the receiver. free_mb is the memory that the kernel had for its own use at the
# start of the round, in free blocks of 32 KiB or more.
#
# Usage: sudo bench/cause-tests/memory-use.sh OUTDIR
# Writes OUTDIR/memory-use.tsv and OUTDIR/cache-misses-after-memory-use.tsv
. "$(dirname "$0")/common.sh"
REPS=${REPS:-3} GB=${GB:-16} MISSES=$OUT/cache-misses-after-memory-use.tsv
export STRESS_NG REF=${REF:-HEAD} WARMUP=${WARMUP:-8} T=${T:-20} PLACES=bare REFS=with BUILD=$OUT
read -ra CASES <<<"${CASES:-none v2.1 v3.3 v3.3-v0.2.8}"
cc -O2 -o "$OUT/memory-in-pieces" "$HERE/memory-in-pieces.c" || exit 1
trap 'cleanup; rm -f "$OUT/zeros"' EXIT

file() {
	systemctl stop intptest-pipes 2>/dev/null
	# only reserved: it reads as zeros, without the disk
	fallocate -l "$(awk '/MemFree/ { print $4 + 4194304 }' "/sys/devices/system/node/node$NODE/meminfo")KiB" "$OUT/zeros" || exit 1
	service intptest-zeros -- bash -c "cat $OUT/zeros >/dev/null"; ended intptest-zeros
	rm "$OUT/zeros"
}
pipes() {
	file
	rm -f "$OUT/ready"
	service intptest-pipes -- "$OUT/memory-in-pieces" "$GB" "$OUT/ready"
	until [ -e "$OUT/ready" ]; do systemctl is-active -q intptest-pipes || exit 1; sleep 0.2; done
}

where() { # where ROUND PROGRAM FREE_MB
	local f=$OUT/$1.where misses blocks
	service intptest-where -- "$STRESS_NG" --sock 16 --sock-port 23420 --timeout $((WARMUP + 6))
	sleep "$WARMUP"
	perf stat -C "$LOAD_CPUS" -x';' -e cache-misses,kmem:mm_page_alloc -o "$f.stat" -- sleep 2
	perf record -q -C "$LOAD_CPUS" -e cache-misses -c 50021 -o "$f.data" -- sleep 2 >/dev/null 2>&1
	ended intptest-where
	perf report -i "$f.data" --stdio -q --sort symbol >"$f.txt" 2>/dev/null; rm -f "$f.data"
	misses=$(awk -F';' '$3 ~ /cache-misses/ { printf "%.0f", $1 / 2 }' "$f.stat")
	blocks=$(awk -F';' '$3 ~ /mm_page_alloc/ { printf "%.0f", $1 / 2 }' "$f.stat")
	row "$1" "$2" "$3" "${misses:---}" "${blocks:---}" "$(share 'clear_.*page|kernel_init_pages' "$f.txt")" "$(share '_copy_to_iter|copy_user|rep_movs' "$f.txt")"
}
share() { awk -v s="$1" '$3 ~ s { pct += $1 } END { printf "%.1f", pct }' "$2"; } # of the misses, in percent

row round memory_used_by free_mb cache_misses_per_s blocks_allocated_per_s clearing_blocks_pct copying_to_receiver_pct
n=0
for i in $(seq "$REPS"); do
	programs=(file pipes); [ $((i % 2)) = 1 ] || programs=(pipes file)
	k=$((i % ${#CASES[@]}))
	for p in "${programs[@]}"; do
		n=$((n + 1)); "$p"; sleep 2
		free=$(awk -v node="$NODE," '$1 == "Node" && $2 == node && $4 == "Normal," && $6 == "Unmovable" {
			for (i = 10; i <= NF; i++) { sub(/>/, "", $i); mb += $i * 2 ^ (i - 15) } # from order 3 on
		} END { printf "%.0f", mb }' /proc/pagetypeinfo)
		CASES="${CASES[*]:k} ${CASES[*]:0:k}" REPS=1 "$HERE/cache-misses.sh" "$OUT/$n" >"$OUT/$n.log" 2>&1 || { tail -5 "$OUT/$n.log" >&2; exit 1; }
		awk -v n="$n" -v p="$p" 'BEGIN { FS = OFS = "\t" }
			NR > 1 { $5 = n }
			NR > 1 || n == 1 { print $0, NR == 1 ? "memory_used_by" : p }' "$OUT/$n/cache-misses.tsv" >>"$MISSES"
		where "$n" "$p" "$free"
	done
done
