#!/usr/bin/env bash
# stall-monitor.sh -- how much of the overhead of v0.2 is that of the script that
# watches it?
#
#   sudo bench/cause-tests/stall-monitor.sh OUTDIR
#
# In the overhead runs of the first study, the CPU load does 4.3 % less work next
# to v0.2, and the host is busy for 88 s of CPU time more. Next to v0.2 only, the
# harness ran bench/v0-stall-monitor.sh, which looked at every line of the kernel
# log twice in each of its rounds. The test runs the CPU load and the memory load
# of that study without a profiler, on as many cores as its host had:
#
#   none       alone
#   published  next to the script of the release REF
#   present    next to the script of this tree
#
# The load has one thread of each core, and the script has both. With both of them for
# the load and the cores of two sockets, the kernel at times leaves some cores idle and
# puts two workers on others, and the load is up to 14 % slower without any script.
#
# The script gets a kernel log of LOG_LINES lines from a `dmesg` of the test, about as
# long as that of the study. The kernel counts the CPU time, the context switches
# and the new processes of the whole host. `works_pct` is the share of the time in
# which the script starts processes: it sleeps for 5 s in each of its rounds.
#
# The speed of the load can change by more than the script takes, from run to run and
# within a run. So a second part of the test stops the published script for TURN
# seconds and lets it go on for TURN seconds, in turns, and perf counts the
# instructions of the load every half second. Each time without the script is compared
# with the work just before and just after it. This is the second table.
#
#   REF     the release of the published script (v0.1.0)
#   OLD     that script, for a copy without the git history
#   CORES   cores for the load and the script (24)
#   LOG_LINES  lines in the kernel log (8500)
#   LENGTH  seconds of each run (60)
#   REPS    runs of each case (4)
#   TURN    seconds that the script works, and that it stands still (3)
#   TURN_REPS  runs of the second part (4)
#   STRESS_NG  the stress-ng to use
set -eu
[ $# = 1 ] || { echo "usage: sudo $0 OUTDIR (a new directory)" >&2; exit 2; }
[ "$(id -u)" = 0 ] || { echo "$0: needs root" >&2; exit 2; }
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
mkdir "$1" "$1/bin"
OUT=$(cd "$1" && pwd)
TABLE=$OUT/stall-monitor.tsv
STRESS_NG=${STRESS_NG:-stress-ng} LENGTH=${LENGTH:-60} LOG_LINES=${LOG_LINES:-8500}
CORES=${CORES:-24}
if [ -n "${OLD:-}" ]; then cat "$OLD"; else git -C "$ROOT" show "${REF:-v0.1.0}:bench/v0-stall-monitor.sh"; fi >"$OUT/published.sh"
cp "$ROOT/bench/v0-stall-monitor.sh" "$OUT/present.sh"

# the CPUs of the first $CORES cores, the first one of each core, and how many the CPUs are
read -r CPUS FIRST N < <(lscpu -p=SOCKET,CORE,CPU | grep -v '^#' | sort -t, -k1,1n -k2,2n -k3,3n | awk -F, -v cores="$CORES" '
	!(($1, $2) in seen) { seen[$1, $2]; if (++n <= cores) first = first sep $3 }
	n <= cores { list = list sep $3; sep = ","; cpus++ }
	END { print list, first, cpus }')
[ "$N" -ge $((2 * CORES)) ] || echo "note: $N CPUs for $CORES cores; the host of the study had two for each" >&2

LOG=$OUT/kernel.log
awk -v n="$LOG_LINES" -v t="$(($(date +%s) - 7200))" 'BEGIN {
	for (i = 1; i <= n; i++) printf "%s,%06d+00:00 line %d of a log that is as long as that of the study\n", strftime("%FT%T", t + i / 10), i, i }' >"$LOG"
printf '#!/bin/sh\ncat "%s"\n' "$LOG" >"$OUT/bin/dmesg"
chmod +x "$OUT/bin/dmesg"
# the `date` of the study is that of GNU. Where the system has another one, which
# takes longer to start, GNU's can have this name
[ ! -x /usr/bin/gnudate ] || ln -s /usr/bin/gnudate "$OUT/bin/date"

# the load has a cgroup of its own, for perf to count it alone
GROUP=stall-monitor-test
mkdir "/sys/fs/cgroup/$GROUP"
# run_load LOAD FILE: one run, with the instructions of the load and the new processes
# of the host in each half second
run_load() {
	case $1 in
	cpu) stressor=(--cpu "$CORES" --cpu-method matrixprod) ;;
	stream) stressor=(--stream $((CORES / 2)) --stream-madvise hugepage) ;;
	esac
	perf stat -a -x ';' -I 500 -e instructions -e sched:sched_process_fork -G "$GROUP," -o "$2.perf" -- \
		sh -c 'echo $$ >"/sys/fs/cgroup/$0/cgroup.procs"; exec "$@"' "$GROUP" \
		taskset -c "$FIRST" "$STRESS_NG" "${stressor[@]}" --metrics-brief --timeout "$LENGTH" >"$2.txt" 2>&1
}
works() { awk -F';' '/sched_process_fork/ && $1 + 0 > 2 { n++; w += ($2 >= 100) } END { printf "%.0f", 100 * w / n }' "$1"; }

# CPU time in use (ticks), context switches and new processes, since the start of the host
counts() { awk '/^cpu / { busy = $2 + $3 + $4 + $7 + $8 } /^ctxt/ { c = $2 } /^processes/ { p = $2 } END { print busy, c, p }' /proc/stat; }

monitor='' turns=''
stop() { # the script puts kernel.sysrq back when it ends
	[ -z "$turns" ] || { kill "$turns" || true; turns=; kill -CONT -- "-$monitor"; }
	[ -z "$monitor" ] || { kill -TERM "$monitor"; wait "$monitor" || true; monitor=; }
}
. "$HERE/clock.sh"
trap 'stop; clock_off; rmdir "/sys/fs/cgroup/$GROUP"' EXIT
clock_on

echo "kernel $(uname -r), $("$STRESS_NG" --version | awk '{ print $1, $3 }'), $(awk --version 2>&1 | head -1 | cut -d, -f1), load on CPUs $FIRST, script on $CPUS"
printf 'load\tcase\trun\tseconds\tops_per_s\tbusy_cpu_s\tcontext_switches\tnew_processes\trounds\tworks_pct\n' | tee "$TABLE"
scripts=(none published present)
for run in $(seq "${REPS:-4}"); do
	for load in cpu stream; do
		for i in 0 1 2; do
			c=${scripts[(i + run) % 3]}
			f=$OUT/$load-$c-$run
			if [ "$c" != none ]; then
				OUT_DIR=$f.monitor TARGET_PID=AUTO PATH=$OUT/bin:$PATH taskset -c "$CPUS" bash "$OUT/$c.sh" >"$f.err" 2>&1 &
				monitor=$!
				sleep 1
			fi
			read -r busy switches processes < <(counts)
			start=$(date +%s%N)
			run_load $load "$f"
			read -r busy2 switches2 processes2 < <(counts)
			seconds=$(awk -v a="$start" -v b="$(date +%s%N)" 'BEGIN { printf "%.1f", (b - a) / 1e9 }')
			rounds=$([ "$c" = none ] && echo -- || find "$f.monitor" -name 'heartbeat-*' | wc -l)
			stop
			printf '%s\t%s\t%d\t%s\t%s\t%s\t%d\t%d\t%s\t%s\n' $load "$c" "$run" "$seconds" "$(python3 -I "$HERE/helper.py" ops "$f.txt")" \
				"$(awk -v d=$((busy2 - busy)) -v hz="$(getconf CLK_TCK)" 'BEGIN { printf "%.1f", d / hz }')" \
				$((switches2 - switches)) $((processes2 - processes)) "$rounds" "$(works "$f.perf")" | tee -a "$TABLE"
			sleep 3
		done
	done
done

TABLE=$OUT/stall-monitor-turns.tsv
printf 'load\trun\ttimes_without_it\tload_while_it_works\tload_without_it\tdifference_pct\tsd_pct\n' | tee "$TABLE"
for run in $(seq "${TURN_REPS:-4}"); do
	for load in cpu stream; do
		f=$OUT/$load-turns-$run
		# without its pause between two rounds, and with its processes in a group of their own
		OUT_DIR=$f.monitor TARGET_PID=AUTO POLL_INTERVAL=0 PATH=$OUT/bin:$PATH setsid taskset -c "$CPUS" bash "$OUT/published.sh" >"$f.err" 2>&1 &
		monitor=$!
		while sleep "${TURN:-3}"; do
			kill -STOP -- "-$monitor"
			sleep "${TURN:-3}"
			kill -CONT -- "-$monitor"
		done &
		turns=$!
		run_load $load "$f"
		stop
		printf '%s\t%d\t%s\n' $load "$run" "$(python3 -I "$HERE/helper.py" turns "$f.perf")" | tee -a "$TABLE"
		sleep 3
	done
done
