#!/usr/bin/env bash
# cache-misses.sh -- which variant changes the cache misses of the network load?
#
# In the campaign, app11 has up to 1.5 times as many LLC misses next to v3.3
# as next to v2.1, and there is no run of it without a profiler. The test runs
# it in these cases, or in those that CASES names, on bare metal and in Docker:
#
#   none                   no profiler
#   v2.1, v3.3             as in the campaign
#   v2.1-v0.2.8 and so on  the variant of that release, next to those of REF
#   v3.3-no-sampling       v3.3 without its sampled cache events
#   v3.3-no-network        v3.3 without its programs in the path of the network
#                          (no-network-programs.patch, for v0.2.8 only)
#   v2.1-no-counters       v2.1 without its cache counters (no llcmr, and no
#                          portable metrics, for membw_est)
#   counters-only          no profiler, but the three cache counters that v2.1
#                          opens for the cgroup of the load
#   counters-empty-cgroup  the same three for a cgroup without tasks, where they
#                          count nothing
#   counters-whole-cpu     the same three for the CPUs and no cgroup: the kernel
#                          does not stop them when a CPU goes to another cgroup
#
# Each case runs with the reference of the harness, as in the campaign, and
# without it, as when a profiler is used alone (REFS=with leaves the second out).
# The reference is a "perf stat" that counts the cache misses, among others, on
# every CPU. So the misses are known only next to it. The memory traffic, which
# resctrl counts for the socket of the load, the context switches of the host and
# the operations of the load are known in both.
#
# The profiler and the reference run from the start of the load. The rates are
# those of T seconds, after WARMUP seconds of load as in the campaign, and the
# operations are those of the whole run. The order of the cases rotates. Each
# line says if resctrl was mounted; without it no variant has a monitoring
# group, and the memory traffic is not known.
#
# Usage: sudo bench/cause-tests/cache-misses.sh OUTDIR
# Needs perf, and for the second half Docker with an image that has stress-ng
# (INTP_BENCH_CONTAINER, see bench/setup/README.md). PLACES=bare leaves it out.
. "$(dirname "$0")/common.sh"
REPS=${REPS:-3} WARMUP=${WARMUP:-15} T=${T:-30} IMAGE=${INTP_BENCH_CONTAINER:-ghcr.io/ggrv-intp/intp-bench:24.04}
read -ra CASES <<<"${CASES:-none v2.1 v3.3 v3.3-no-sampling v3.3-no-network v2.1-no-counters counters-only counters-empty-cgroup counters-whole-cpu}"
read -ra PLACES <<<"${PLACES:-bare docker}"
LENGTH=$((WARMUP + T + 2))
EVENTS=(instructions cycles cache-references cache-misses)
first=/sys/devices/system/cpu/cpu${LOAD_CPUS%%[,-]*}
SOCKET=$(cat "$first/topology/physical_package_id") L3=$(cat "$first/cache/index3/id") || exit 1
box="" empty=intptest-empty
trap '[ -z "$box" ] || docker stop -t 0 "$box" >/dev/null; cleanup; rmdir /sys/fs/cgroup/$empty' EXIT
mkdir /sys/fs/cgroup/$empty || exit 1
case " ${CASES[*]} " in
*" v3.3-no-network "*) build "$HERE/no-network-programs.patch" ;; # it fits v0.2.8
*) build ;;
esac
for c in "${CASES[@]}"; do
	[[ $c != v*-v[0-9]* ]] || build_release "${c#*-}" "-${c#*-}"
done

# counters RUN [OPTION...] -- the three cache counters that v2.1 opens
counters() {
	local f=$1; shift
	taskset -c "$PROFILER_CPUS" perf stat -a -e LLC-loads,LLC-load-misses,LLC-load-misses "$@" -- sleep $((LENGTH + 1)) 2>"$f.counters"
}

run() { # run PLACE CASE REFERENCE REP
	local e=$1 m=$2 q=$3 i=$4 p=() reads="-- --" counts="-- -- -- -- --" rates cg g
	local f=$OUT/$e-$m-$q-$i u=intptest-$e-$m-$q-$i
	local held="until [ -e $f.go ]; do sleep 0.05; done; exec"
	local load="--sock 16 --sock-port 23420 --timeout $LENGTH --metrics-brief --log-file $f.log"
	if [ "$e" = bare ]; then
		service "$u" -- bash -c "$held $STRESS_NG $load"
		cg=$(cgroup_of "$u")
	else
		docker run --rm -d --name "$u" --pid=host --cap-add SYS_NICE --network host --cpuset-cpus "$LOAD_CPUS" \
			--cpuset-mems "$NODE" -v "$OUT:$OUT" --entrypoint bash "$IMAGE" -c "$held stress-ng $load" >/dev/null || exit 1
		box=$u cg=/sys/fs/cgroup$(sed -n 's/^0:://p' "/proc/$(docker inspect -f '{{.State.Pid}}' "$u")/cgroup")
	fi
	g=${cg#/sys/fs/cgroup/}
	case $m in
	none) ;;
	counters-only) counters "$f" -G "$g,$g,$g" & p+=($!) ;;
	counters-empty-cgroup) counters "$f" -G "$empty,$empty,$empty" & p+=($!) ;;
	counters-whole-cpu) counters "$f" & p+=($!) ;;
	v2.1-no-counters) taskset -c "$PROFILER_CPUS" "${PROFILER[v2.1]}" --cgroup "$cg" --disable-metric llcmr --interval 1 --duration $((LENGTH + 1)) --output json >"$f.jsonl" 2>"$f.err" & p+=($!) ;;
	v3.3-no-sampling) profile "$f" v3.3 "$cg" $((LENGTH + 1)) 1 --no-perf-events & p+=($!) ;;
	v3.3-no-network) INTP_TEST_NO_NETWORK=1 profile "$f" v3.3 "$cg" $((LENGTH + 1)) 1 & p+=($!) ;;
	*) profile "$f" "$m" "$cg" $((LENGTH + 1)) 1 & p+=($!) ;;
	esac
	# as start_groundtruth in bench/run-intp-bench.sh, but with the counts of each socket
	[ "$q" = without ] || { perf stat -x';' -I 1000 -a --per-socket -e "$(IFS=,; echo "${EVENTS[*]}")" -- sleep $((LENGTH + 1)) >"$f.perf" 2>&1 & p+=($!); }
	sleep 1.2; touch "$f.go"; sleep "$WARMUP"
	rates=$(taskset -c "$PROFILER_CPUS" python3 -I "$HERE/helper.py" rates "$L3" "$T") || exit 1
	if [ "$e" = bare ]; then ended "$u"; else docker wait "$u" >/dev/null 2>&1; box=""; fi
	[ ${#p[@]} = 0 ] || wait "${p[@]}"
	[ "$q" = without ] || counts=$(helper counts "$f.perf" "S$SOCKET" $((WARMUP + 2)) $((WARMUP + T + 1)) "${EVENTS[@]}")
	[ ! -s "$f.jsonl" ] || reads=$(helper median "$f.jsonl" $((WARMUP + 2)) 2 membw_est llcmr)
	# shellcheck disable=SC2046,SC2086 # several cells each
	row "$e" "$RESCTRL" "$q" "$m" "$i" $(helper ops "$f.log") $rates $counts $reads
}

names=("${EVENTS[@]//-/_}")
row environment resctrl reference profiler rep ops_per_s memory_bytes_per_s context_switches_per_s "${names[@]/%/_per_s}" counters_running_pct profiler_membw_est profiler_llcmr
for e in "${PLACES[@]}"; do
	[ "$e" != docker ] || docker image inspect "$IMAGE" >/dev/null 2>&1 || { echo "no image $IMAGE: Docker left out"; continue; }
	for i in $(seq "$REPS"); do
		for k in "${!CASES[@]}"; do
			order=(with without); [ $(((i + k) % 2)) = 0 ] || order=(without with)
			for q in "${order[@]}"; do
				[[ " ${REFS:-with without} " != *" $q "* ]] || run "$e" "${CASES[(i + k) % ${#CASES[@]}]}" "$q" "$i"
			done
		done
	done
done
