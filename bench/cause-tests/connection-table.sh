#!/usr/bin/env bash
# connection-table.sh -- why do the two loads of the network pair stand still?
#
# In the runs of v0.2 in the first study, the host is almost idle for most of the
# pair net_v_net. The test runs the two loads without a profiler, in a network of
# their own. Each second it reads how many connections the kernel keeps, how many
# messages about a full table its log has, and how busy the loads are.
#
#   pair           both loads, with their 24 ports. The kernel keeps every
#                  connection, as it does on a host with Docker
#   pair-not-kept  the same, but the kernel keeps none
#   one            the larger load alone, with 16 ports; the kernel keeps them
#   pair-later     as pair, with the stress-ng of LATER, if there is one
#
# The table has the size that the host gives it, net.netfilter.nf_conntrack_max,
# and the test does not change it. The answer needs the usual 262144.
#
# Usage: sudo STRESS_NG=FILE [LATER=FILE] bench/cause-tests/connection-table.sh OUTDIR
# STRESS_NG is one that opens a connection for each round of messages, such as
# 0.13.12, of Ubuntu 22.04. LATER uses a connection for many rounds, such as
# 0.17.06, of Ubuntu 24.04. Needs iptables.
. "$(dirname "$0")/common.sh"
REPS=${REPS:-3} T=${T:-60}
modprobe nf_conntrack && SIZE=$(cat /proc/sys/net/netfilter/nf_conntrack_max) || exit 1
CPUS=$(nproc --all)
for program in "$STRESS_NG" ${LATER:+"$LATER"}; do
	"$program" --version >/dev/null || { echo "$0: $program does not run here" >&2; exit 1; }
done

run() { # run CASE REP
	local c=$1 i=$2 u=intptest-table-$1-$2 f=$OUT/$1-$2 program=$STRESS_NG kept=yes pid cg before now loads
	[ "$c" != pair-later ] || program=$LATER
	loads="$program --sock 16 --sock-port 23450 --timeout $T --metrics-brief --log-file $f.log"
	[ "$c" = one ] || loads="$program --sock 8 --sock-port 23440 --timeout $T --log-file $f-smaller.log & $loads"
	# the loads of the study had the whole host
	service "$u" PrivateNetwork=yes AllowedCPUs="0-$((CPUS - 1))" \
		AllowedMemoryNodes="$(cat /sys/devices/system/node/online)" LimitNOFILE=65536 -- bash -c \
		"until [ -e $f.go ]; do sleep 0.05; done; $loads; wait"
	pid=$(systemctl show -p MainPID --value "$u") cg=$(cgroup_of "$u")
	if [ "$(readlink "/proc/$pid/ns/net")" = "$(readlink /proc/self/ns/net)" ]; then
		echo "$u has no network of its own" >&2; exit 1
	fi
	if [ "$c" = pair-not-kept ]; then kept=no; else
		nsenter -t "$pid" -n iptables -A OUTPUT -m conntrack --ctstate NEW -j ACCEPT || exit 1
	fi
	before=$(dmesg | grep -c 'nf_conntrack: table full')
	touch "$f.go"
	SECONDS=0
	while [ $SECONDS -lt $((T - 2)) ]; do
		now=$(dmesg | grep -c 'nf_conntrack: table full')
		echo "$(cut -d' ' -f1 /proc/uptime) $(awk '$1 == "usage_usec" { print $2 }' "$cg/cpu.stat")" \
			"$(nsenter -t "$pid" -n cat /proc/sys/net/netfilter/nf_conntrack_count) $((now - before))"
		sleep 1
	done >"$f.samples"
	ended "$u"
	# shellcheck disable=SC2046 # several cells
	row "$c" "$("$program" --version | awk 'NR == 1 { sub(/,$/, "", $3); print $3 }')" "$kept" "$i" "$SIZE" $(awk -v cpus="$CPUS" '
		NR == 1 { start = $1 }
		NR > 1 {
			busy = 100 * ($2 - usage) / 1e6 / ($1 - time) / cpus
			if ($4 > 0 && full == "") full = $1 - start
			if (full == "") { b += busy; bn++ } else { a += busy; an++; if (busy < 10) still++ }
		}
		{ time = $1; usage = $2; if ($3 > most) most = $3 }
		END {
			printf "%d %s %.1f ", most, full == "" ? "--" : sprintf("%.0f", full), bn ? b / bn : 0
			if (an) printf "%.1f %.0f\n", a / an, 100 * still / an; else print "-- --"
		}' "$f.samples")
}

row case stress_ng kept rep table_size most_connections full_after_s busy_pct busy_when_full_pct still_pct
for i in $(seq "$REPS"); do
	for c in pair pair-not-kept one ${LATER:+pair-later}; do run "$c" "$i"; done
done
