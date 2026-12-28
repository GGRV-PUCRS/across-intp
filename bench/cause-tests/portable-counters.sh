#!/usr/bin/env bash
# portable-counters.sh -- can common events of the processor stand for what RDT measures?
#
#   sudo bench/cause-tests/portable-counters.sh OUTDIR
#
# IntP takes the occupancy of the last-level cache and the memory bandwidth from RDT,
# which only some processors have. iprof takes its metrics of the cache and of the
# memory from events that perf names on many processors: the misses of the cache, and
# the cycles in which the processor stalls. The test measures both kinds for the same
# load at the same time:
#
#   alone   each load of the first campaign, app01 to app17, on eight cores
#   beside  five of them next to app05, on the other eight cores of the socket
#
# Two questions, with the criteria set before the first run:
#
#   1. Do the two kinds rank the loads in the same way? Spearman's rho over the loads
#      alone, with a bootstrap interval over the loads.
#   2. When the neighbor comes, do both change in the same direction? A change counts
#      if no run beside the neighbor lies among the runs alone.
#
# It needs resctrl mounted, cgroup v2, an Intel processor with the events below, 16
# cores in the first socket, one NUMA node for each socket, 40 GB free on the disk of
# OUTDIR, and no other load on the host.
#
#   LOADS, PAIRS  the loads to run alone, and beside app05 (all, and five)
#   REPS          runs of each (3)
#   WARMUP, T     seconds before and during the counts (8 and 12)
set -euo pipefail
export LC_ALL=C
[ $# = 1 ] || { echo "usage: sudo $0 OUTDIR (a new directory)" >&2; exit 2; }
MON=/sys/fs/resctrl
if [ "$(id -u)" != 0 ] || [ ! -d $MON/mon_groups ] || [ ! -e /sys/fs/cgroup/cgroup.controllers ]; then
	echo "$0: needs root, cgroup v2, and resctrl mounted" >&2; exit 2
fi
REPS=${REPS:-3} WARMUP=${WARMUP:-8} T=${T:-12} STRESS_NG=${STRESS_NG:-stress-ng}
declare -A LOAD=(
	[app01]="--cache 24 --cache-level 3" [app02]="--l1cache 24 --cache 12"
	[app03]="--matrix 12 --matrix-size 1024" [app04]="--stream 12 --stream-madvise hugepage"
	[app05]="--stream 8 --vm 4 --vm-bytes 16G" [app06]="--qsort 16 --qsort-size 1048576"
	[app07]="--malloc 8 --malloc-bytes 16G" [app08]="--vecmath 12 --vm 4 --vm-bytes 8G"
	[app09]="--cpu 12 --cpu-method fft --vm 4 --vm-bytes 16G" [app10]="--cpu 24 --cpu-method matrixprod"
	[app11]="--sock 16 --sock-port 23420" [app12]="--udp 16 --udp-port 23430"
	[app13]="--hdd 8 --hdd-bytes 4G --hdd-write-size 1M" [app14]="--hdd 8 --hdd-bytes 2G --hdd-write-size 4K"
	[app15]="--iomix 8 --iomix-bytes 2G" [app16]="--cpu 96 --cpu-method matrixprod"
	[app17]="--vm 8 --vm-bytes 4G --vm-keep --vm-method all"
)
read -ra LOADS <<<"${LOADS:-$(printf '%s\n' "${!LOAD[@]}" | sort | tr '\n' ' ')}"
read -ra PAIRS <<<"${PAIRS:-app01 app07 app10 app11 app13}"
# The event of iprof for the memory, stalled-cycles-backend, does not exist here: Linux has it
# only for Nehalem, Westmere and Sandy Bridge among the processors of Intel. On these it counts
# the cycles in which nothing is executed, so uops_executed.stalls takes its place
declare -A EVENT=(
	[cycles]=cycles [stall_cycles]=uops_executed.stalls [memory_stall_cycles]=memory_activity.stalls_l3_miss
	[cache_references]=cache-references [cache_misses]=cache-misses
	[cache_reads]=LLC-loads [cache_read_misses]=LLC-load-misses
)
COUNTS=(cycles stall_cycles memory_stall_cycles cache_references cache_misses cache_reads cache_read_misses)
EVENTS=(); for c in "${COUNTS[@]}"; do EVENTS+=("${EVENT[$c]}"); done

mkdir "$1"
OUT=$(cd "$1" && pwd)
TABLE=$OUT/portable-counters.tsv
mkdir "$OUT/files"
UNITS=()
. "$(dirname "$0")/clock.sh"
trap 'for u in "${UNITS[@]}"; do systemctl stop "$u" 2>/dev/null || :; done; for g in $MON/mon_groups/portable-*; do [ ! -d "$g" ] || rmdir "$g"; done; rmdir "$OUT/files" 2>/dev/null || :; clock_off' EXIT
clock_on
mapfile -t cores < <(lscpu -p=SOCKET,CORE,CPU | grep -v '^#' | sort -t, -k1,1n -k2,2n -k3,3n |
	awk -F, 'NR == 1 { s = $1; c = $2; l = $3; next } $1 != s { exit } $2 != c { print l; l = $3; c = $2; next } { l = l "," $3 } END { print l }')
[ ${#cores[@]} -ge 16 ] || { echo "$0: the first socket has ${#cores[@]} cores, and 16 are needed" >&2; exit 2; }
join() { local IFS=,; echo "$*"; }
HERE_CPUS=$(join "${cores[@]:0:8}") BESIDE_CPUS=$(join "${cores[@]:8:8}")
NODE=$(lscpu -p=CPU,NODE | awk -F, -v c="${cores[0]%%,*}" '$1 == c { print $2 }')
CACHE=$(tr -d K <"/sys/devices/system/cpu/cpu${cores[0]%%,*}/cache/index3/size")

cat >"$OUT/in-group.sh" <<'F'
#!/bin/bash
# GROUP COMMAND... -- the command and all that it starts, in a monitoring group
[ "$1" = - ] || echo $$ >"$1/tasks" || exit 1
shift
exec "$@"
F
start() { # UNIT CPUS GROUP ARGUMENTS...
	local u=$1 c=$2 g=$3; shift 3
	systemd-run -q --collect --service-type=exec --unit="$u" -p AllowedCPUs="$c" -p AllowedMemoryNodes="$NODE" \
		-p MemorySwapMax=0 -p TasksMax=20000 -p WorkingDirectory="$OUT/files" \
		bash "$OUT/in-group.sh" "$g" "$STRESS_NG" "$@" --timeout $((WARMUP + T + 20)) --metrics-brief --log-file "$OUT/$u.log"
	UNITS+=("$u")
}
total() { cat "$1"/mon_data/mon_L3_*/"$2" | awk '!/^[0-9]+$/ { print "no count: " $0 >"/dev/stderr"; exit 1 } { s += $1 } END { printf "%.0f\n", s }'; }

run() { # LOAD PLACE RUN
	local u=portable-$1-$2-$3 g=$MON/mon_groups/portable-$1-$2-$3 cg b0 b1 t0 t1 w
	mkdir "$g"
	# shellcheck disable=SC2086 # several arguments
	[ "$2" = alone ] || start "$u-neighbor" "$BESIDE_CPUS" - ${LOAD[app05]}
	# shellcheck disable=SC2086
	start "$u" "$HERE_CPUS" "$g" ${LOAD[$1]}
	sleep "$WARMUP"
	cg=$(systemctl show -p ControlGroup --value "$u"); cg=${cg#/}
	(for _ in $(seq "$T"); do total "$g" llc_occupancy; sleep 0.9; done) >"$OUT/$u.occupancy" &
	w=$!
	b0=$(total "$g" mbm_total_bytes) t0=$(date +%s%N)
	perf stat -a -x';' -o "$OUT/$u.perf" -e "$(join "${EVENTS[@]}")" -G "$(printf "$cg,%.0s" "${EVENTS[@]}" | sed 's/,$//')" -- sleep "$T"
	b1=$(total "$g" mbm_total_bytes) t1=$(date +%s%N)
	wait $w
	systemctl is-active -q "$u" || { echo "$0: $u ended early" >&2; exit 1; }
	systemctl stop "$u"; [ "$2" = alone ] || systemctl stop "$u-neighbor"
	rmdir "$g"
	{
		printf '%s\t%s\t%s\t%s\t' "$1" "$2" "$3" "$T"
		sort -n "$OUT/$u.occupancy" | awk -v c="$CACHE" '{ x[NR] = $1 } END { printf "%.2f\t", (x[int((NR + 1) / 2)] + x[int(NR / 2) + 1]) / 2 / 1024 / c * 100 }'
		awk -v b="$((b1 - b0))" -v t="$((t1 - t0))" 'BEGIN { printf "%.3f", b / t }' # bytes per ns are GB/s
		awk -F';' '!/^#/ && NF > 5 { printf "\t%s", $1; if (m == "" || $6 + 0 < m + 0) m = $6 } END { printf "\t%s\n", m }' "$OUT/$u.perf"
	} | tee -a "$TABLE"
}

{
	printf 'load\tplace\trun\tseconds\toccupancy_pct\tbandwidth_gb_per_s'
	printf '\t%s' "${COUNTS[@]}"
	printf '\tcounters_running_pct\n'
} >"$TABLE"
echo "kernel $(uname -r), $("$STRESS_NG" --version | awk '{ print $1, $3 }'), $(lscpu | sed -n 's/^Model name: *//p'), load on CPUs $HERE_CPUS, neighbor on $BESIDE_CPUS, memory of node $NODE, cache of $CACHE KB"
for r in $(seq "$REPS"); do
	k=$(((r - 1) * 5 % ${#LOADS[@]})) # another load comes first in each round
	for l in "${LOADS[@]:k}" "${LOADS[@]:0:k}"; do run "$l" alone "$r"; done
	[ "${PAIRS[*]}" = none ] || for l in "${PAIRS[@]}"; do run "$l" beside "$r"; done
done
