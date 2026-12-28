#!/usr/bin/env bash
# busy-cores.sh -- does the clock of this processor fall as more cores become busy, and
# does a limit hold it?
#
#   sudo bench/cause-tests/busy-cores.sh OUTDIR
#
# With turbo, a load can slow down when another one starts only because more cores are
# busy then. On the host of the campaigns it does, and this is a part of what a victim
# loses next to an aggressor (DECISIONS.md D56). The test shows whether a host has this
# effect. One worker runs on the first thread of each of the first cores of a socket, and
# perf counts the cycles of these CPUs. The clock is the cycles for each second in which
# they are busy. A limit that gives the same clock for one core and for all of them is one
# for INTP_BENCH_CPU_MAX_KHZ.
#
# A core at rest leaves turbo to the others only in a deep idle state, such as C6. On a
# host that has these states off, the clock is always that of all cores busy. The table
# has the deepest state that is on.
#
#   LIMITS  more limits of the clock to try, in kHz, after that of the host (its base clock)
#   LOADS   the CPU load of the campaigns (cpu) and their memory load (stream)
#   COUNTS  numbers of busy cores (1, 2, 4 and so on, and all cores of the socket)
#   LENGTH  seconds of counts in each run (3)
#   STRESS_NG  the stress-ng to use
set -eu
[ $# = 1 ] || { echo "usage: sudo $0 OUTDIR (a new directory)" >&2; exit 2; }
[ "$(id -u)" = 0 ] || { echo "$0: needs root" >&2; exit 2; }
HERE=$(cd "$(dirname "$0")" && pwd)
mkdir "$1"
OUT=$(cd "$1" && pwd)
TABLE=$OUT/busy-cores.tsv
STRESS_NG=${STRESS_NG:-stress-ng} LENGTH=${LENGTH:-3}

# the first thread of each core of the first socket
mapfile -t CPUS < <(lscpu -p=SOCKET,CORE,CPU | grep -v '^#' | sort -t, -k1,1n -k2,2n -k3,3n |
	awk -F, 'NR == 1 { socket = $1 } $1 == socket && !($2 in seen) { seen[$2]; print $3 }')
ALL=${#CPUS[@]}
COUNTS=${COUNTS:-$(for ((n = 1; n < ALL; n *= 2)); do echo $n; done; echo "$ALL")}

LIMIT_FILES=(/sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_max_freq)
[ -f "${LIMIT_FILES[0]}" ] || { echo "$0: the host does not show its CPU frequency" >&2; exit 2; }
WAS=$(cat "${LIMIT_FILES[0]}")
limit() { for f in "${LIMIT_FILES[@]}"; do echo "$1" >"$f"; done; }
# Not every frequency driver tells the base clock. The time-stamp counter of server
# processors runs at it.
base_clock() {
	cat /sys/devices/system/cpu/cpu0/cpufreq/base_frequency 2>/dev/null ||
		perf stat -C 0 -x ';' -e msr/tsc/ -- sleep 1 2>&1 |
		awk -F';' '$3 ~ /tsc/ { printf "%d\n", int($1 / 5e7 + 0.5) * 50000 }'
}
LIMITS=${LIMITS-$(base_clock)}
IDLE=$(for s in /sys/devices/system/cpu/cpu0/cpuidle/state*; do
	[ "$(cat "$s/disable" 2>/dev/null)" != 0 ] || cat "$s/name"
done | tail -1)

# ticks in which the CPUs of a list are busy, since the start of the host
busy() { awk -v list="$1" 'BEGIN { n = split(list, a, ","); for (i = 1; i <= n; i++) want["cpu" a[i]] }
	$1 in want { t += $2 + $3 + $4 + $7 + $8 } END { print t }' /proc/stat; }

. "$HERE/clock.sh"
load=''
trap '[ -z "$load" ] || kill "$load" 2>/dev/null; limit "$WAS"; clock_off' EXIT
trap 'exit 1' INT TERM HUP
clock_on
echo "kernel $(uname -r), stress-ng $("$STRESS_NG" --version | awk '{ print $3 }'), $ALL cores in the socket"
printf 'limit_khz\tdeepest_idle\tload\tbusy_cores\tclock_ghz\n' | tee "$TABLE"
for khz in "$WAS" $LIMITS; do
	limit "$khz"
	for what in ${LOADS:-cpu stream}; do
		for n in $COUNTS; do
			list=$(IFS=,; echo "${CPUS[*]:0:n}")
			case $what in
			cpu) stressor=(--cpu "$n" --cpu-method matrixprod) ;;
			stream) stressor=(--stream "$n" --stream-madvise hugepage) ;;
			*) echo "$0: no load $what" >&2; exit 2 ;;
			esac
			taskset -c "$list" "$STRESS_NG" "${stressor[@]}" --timeout $((LENGTH + 4)) >/dev/null 2>&1 &
			load=$!
			sleep 2
			before=$(busy "$list")
			perf stat -C "$list" -x ';' -e cycles -o "$OUT/cycles" -- sleep "$LENGTH"
			ticks=$(($(busy "$list") - before))
			printf '%s\t%s\t%s\t%s\t%s\n' "$khz" "${IDLE:---}" "$what" "$n" "$(awk -F';' -v t="$ticks" -v hz="$(getconf CLK_TCK)" \
				'$3 ~ /cycles/ { printf "%.2f", $1 / (t / hz) / 1e9 }' "$OUT/cycles")" | tee -a "$TABLE"
			wait "$load" || true
			load=
		done
	done
done
rm "$OUT/cycles"
