#!/usr/bin/env bash
# incus-preemptions.sh -- why a load is preempted more often in Incus
#
# Incus gives the tasks of each container a core-scheduling cookie: the kernel
# then runs on the two threads of a core, at the same time, only tasks with
# the same cookie. A task of the host that wakes up on one thread therefore
# stops the container on the other. The test puts the same load in
#
#   host             a service, outside any container
#   incus            a container as Incus creates it
#   incus-no-cookie  an equal container without the cookie
#
# on one thread of each core, while a small program wakes up 100 times a
# second on the other threads. It repeats the network load of the campaign
# without these wake-ups, with the times of network-preemptions.sh, and also in
# a network namespace of its own (netns).
#
# Usage: sudo bench/cause-tests/incus-preemptions.sh OUTDIR
# Needs Incus and an image with stress-ng (INTP_BENCH_LXC_IMAGE, see
# bench/setup/README.md), with no other container on the host. Incus goes back
# to the state it was found in.
. "$(dirname "$0")/common.sh"
REPS=${REPS:-2} WARMUP=${WARMUP:-15} T=${T:-30} IMAGE=${INTP_BENCH_LXC_IMAGE:-intp-bench} LAUNCHED=()
was=$(systemctl is-active incus.service)
restore() {
	[ ${#LAUNCHED[@]} = 0 ] || incus delete --force "${LAUNCHED[@]}"
	[ "$was" = active ] || systemctl stop incus.service incus.socket 2>/dev/null
	cleanup
}
trap restore EXIT
systemctl start incus.service || exit 1
[ -z "$(incus list --all-projects -f csv -c n)" ] || { echo "there are other containers on this host" >&2; exit 1; }

build
cc -O2 -pthread -o "$OUT/wake-cpus" "$HERE/wake-cpus.c" || exit 1
for m in incus incus-no-cookie; do
	incus launch "$IMAGE" "intptest-$m" -c limits.cpu="$LOAD_CPUS" </dev/null >"$OUT/launch-$m.log" 2>&1 || { cat "$OUT/launch-$m.log" >&2; exit 1; }
	LAUNCHED+=("intptest-$m")
done
sleep 3
helper cookies /sys/fs/cgroup/lxc.payload.intptest-incus-no-cookie --clear >/dev/null || exit 1
echo "incus $(incus version | awk '/Server/ {print $3}'), stress-ng of the image $(incus exec intptest-incus -- stress-ng --version </dev/null | awk '{print $3}')"

run() { # run LOAD PLACE WAKEUPS REP WARMUP SECONDS STRESS_NG_OPTION...
	local n=$1 m=$2 hz=$3 i=$4 before=$5 s=$6 p="" w="" cg k="-- --"; shift 6
	local f=$OUT/$n-$m-$i u=intptest-$n-$m-$i length=$((before + s + 2))
	# shellcheck disable=SC2086 # one argument per CPU
	[ "$hz" = 0 ] || { "$OUT/wake-cpus" "$hz" 50 "$length" $SIBLINGS & w=$!; }
	case $m in
	incus*)
		incus exec "intptest-$m" -- stress-ng "$@" --timeout "$length" --metrics-brief </dev/null >"$f.log" 2>&1 & p=$!
		cg=/sys/fs/cgroup/lxc.payload.intptest-$m ;;
	*)
		service "$u" PrivateNetwork="$([ "$m" = netns ] && echo yes || echo no)" -- \
			"$STRESS_NG" "$@" --timeout "$length" --metrics-brief --log-file "$f.log"
		cg=$(cgroup_of "$u") ;;
	esac
	sleep "$before"
	[ -z "$p" ] || k=$(helper cookies "$cg" | cut -f1,2)
	profile "$f" v3.3 "$cg" $((s + 1)) 1 --no-resctrl
	# shellcheck disable=SC2086 # empty when there is none
	[ -z "$p$w" ] || wait $p $w
	ended "$u"
	# shellcheck disable=SC2046,SC2086 # several cells each
	row "$n" "$m" "$hz" "$i" $(helper median "$f.jsonl" 1 0 psp idle_preempt cpu) $(helper ops "$f.log") $k
}

row load place wakeups_per_s rep psp idle_preempt cpu ops_per_s tasks tasks_with_cookie
for i in $(seq "$REPS"); do
	for m in host incus incus-no-cookie; do run cpu12 $m 100 "$i" 1 4 --cpu 12 --cpu-method matrixprod; done
	for m in host incus incus-no-cookie; do run app10 $m 100 "$i" 1 4 --cpu 24 --cpu-method matrixprod; done
	for m in host netns incus incus-no-cookie; do run app11 $m 0 "$i" "$WARMUP" "$T" --sock 16 --sock-port 23420; done
done
