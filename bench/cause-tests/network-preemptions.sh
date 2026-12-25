#!/usr/bin/env bash
# network-preemptions.sh -- does the network of a container change how often the
# network load is preempted?
#
# In the campaign, app11 is preempted about twice as often in k3s and Incus,
# where the container has a network stack of its own, as in the other
# environments, which use the network of the host. The test runs app11 in
#
#   host             the network of the host
#   netns            a network namespace of its own, empty
#   netns-conntrack  the same, with connection tracking
#   netns-rules      the same, with a copy of the packet filter of the host
#   host-cookie,     as host and as netns, while a process that sleeps elsewhere
#   netns-cookie     on the host has a core-scheduling cookie
#
# for WARMUP seconds before the profiler and T seconds under it, as in the
# campaign. Incus gives such a cookie to the tasks of each container (see
# incus-preemptions.sh), and one task with a cookie is enough for the kernel to
# choose the tasks of every core in another way. The last two cases show what
# this alone does to a load outside Incus.
#
# Usage: sudo bench/cause-tests/network-preemptions.sh OUTDIR
# Needs iptables. The rules of the host are read and not changed.
. "$(dirname "$0")/common.sh"
REPS=${REPS:-3} WARMUP=${WARMUP:-15} T=${T:-30}
build
iptables-save >"$OUT/host-rules" || exit 1

run() { # run NETWORK REP
	local m=$1 i=$2 u=intptest-net-$1-$2 f=$OUT/$1-$2 private=yes held="" pid in rules
	[ "${m%-cookie}" != host ] || private=no
	service "$u" PrivateNetwork=$private -- bash -c \
		"until [ -e $f.go ]; do sleep 0.05; done; exec $STRESS_NG --sock 16 --sock-port 23420 --timeout $((WARMUP + T + 3)) --metrics-brief --log-file $f.log"
	pid=$(systemctl show -p MainPID --value "$u")
	in=(nsenter -t "$pid" -n)
	if [ $private = yes ] && [ "$(readlink "/proc/$pid/ns/net")" = "$(readlink /proc/self/ns/net)" ]; then
		echo "$u has no network namespace of its own" >&2; exit 1
	fi
	case $m in
	netns-conntrack) "${in[@]}" iptables -A OUTPUT -m conntrack --ctstate NEW -j ACCEPT || exit 1 ;;
	netns-rules) "${in[@]}" iptables-restore <"$OUT/host-rules" || exit 1 ;;
	*-cookie) taskset -c "$PROFILER_CPUS" python3 -I "$HERE/helper.py" hold-cookie $((WARMUP + T + 5)) & held=$! ;;
	esac
	rules=$("${in[@]}" iptables-save | grep -c '^-A')
	sleep 0.5; touch "$f.go"; sleep "$WARMUP"
	profile "$f" v3.3 "$(cgroup_of "$u")" $((T + 1)) 1 --no-resctrl
	ended "$u"
	[ -z "$held" ] || wait "$held" || exit 1
	# shellcheck disable=SC2046 # several cells each
	row "$m" "$i" "$rules" $(helper median "$f.jsonl" 1 0 psp idle_preempt membw_est llcmr) $(helper ops "$f.log")
}

row network rep rules psp idle_preempt membw_est llcmr ops_per_s
for i in $(seq "$REPS"); do
	for m in host netns netns-conntrack netns-rules host-cookie netns-cookie; do run "$m" "$i"; done
done
