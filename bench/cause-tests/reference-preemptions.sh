#!/usr/bin/env bash
# reference-preemptions.sh -- does the reference of the harness disturb the load?
#
# Next to the profiler, the harness runs a system-wide "perf stat -I", which
# visits every CPU at each sample. The test runs two loads of the interval
# sweep, app05 (streaming) and app16 (more processes than CPUs), with and
# without it, at the shortest interval and at the one of the other sets.
#
# Usage: sudo bench/cause-tests/reference-preemptions.sh OUTDIR
. "$(dirname "$0")/common.sh"
REPS=${REPS:-3} S=${S:-8}
build

run() { # run LOAD VARIANT INTERVAL_MS REFERENCE REP STRESS_NG_OPTION...
	local n=$1 v=$2 ms=$3 q=$4 i=$5 p="" cg; shift 5
	local f=$OUT/$n-$v-$ms-$q-$i u=intptest-$n-$v-$ms-$q-$i
	service "$u" -- "$STRESS_NG" "$@" --timeout $((S + 3)) --metrics-brief --log-file "$f.log"
	cg=$(cgroup_of "$u"); sleep 2
	# as start_groundtruth in bench/run-intp-bench.sh
	[ "$q" = without ] || { perf stat -x';' -I "$ms" -a -e instructions,cycles,cache-references,cache-misses -- sleep "$S" >"$f.perf" 2>&1 & p=$!; }
	profile "$f" "$v" "$cg" "$S" "$(awk "BEGIN {print $ms / 1000}")"
	[ -z "$p" ] || wait "$p"
	ended "$u"
	# shellcheck disable=SC2046 # several cells each
	row "$n" "$v" "$ms" "$q" "$i" $(helper median "$f.jsonl" 1 0 psp) $(helper mean "$f.jsonl" 1 0 psp) \
		$(helper median "$f.jsonl" 1 0 membw_est cpu) $(helper ops "$f.log")
}

row load variant interval_ms reference rep psp psp_mean membw_est cpu ops_per_s
for i in $(seq "$REPS"); do
	for ms in 100 1000; do for q in without with; do
		run app05 v2.1 $ms $q "$i" --stream 8 --vm 4 --vm-bytes 16G
		run app16 v2.1 $ms $q "$i" --cpu 96 --cpu-method matrixprod
	done; done
	for q in without with; do run app05 v3.3 100 $q "$i" --stream 8 --vm 4 --vm-bytes 16G; done
done
