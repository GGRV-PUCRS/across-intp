#!/usr/bin/env bash
# link-speed.sh -- of which speed is the netp of v3.2 a percentage?
#
#   sudo bench/cause-tests/link-speed.sh OUTDIR
#
# In the first study, v3.2 reads netp at 19 % on a TCP stream between two network
# namespaces (app11b), and v2 at 96 %. The test runs that stream and the UDP one
# (app12b) again, over the same pair of interfaces, which
# bench/setup/setup-netns-pair.sh limits to 1 Gbit/s. Three copies of the v3.2 of
# that study read each stream at the same time, and the counters of the two
# interfaces say how many bytes there were. The copies differ in the speed that
# they divide by:
#
#   found  what the profiler finds by itself: the first interface that is up
#   pair   what the interfaces of the pair report, 10 Gbit/s
#   limit  1 Gbit/s, the limit of the pair
#
#   REF     the release whose v3.2 is measured (v0.1.0)
#   TREE    its source tree, for a copy without the git history
#   REPS    runs of each stream (3)
#   LENGTH  seconds that each run is read for (10)
set -eu
[ $# = 1 ] || { echo "usage: sudo $0 OUTDIR (a new directory)" >&2; exit 2; }
[ "$(id -u)" = 0 ] || { echo "$0: needs root" >&2; exit 2; }
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
! ip netns list | grep -qw intp-net || { echo "$0: there is already a network namespace intp-net" >&2; exit 2; }
mkdir "$1"
OUT=$(cd "$1" && pwd)
TABLE=$OUT/link-speed.tsv
LENGTH=${LENGTH:-10}

mkdir "$OUT/build"
if [ -n "${TREE:-}" ]; then
	tar -C "$TREE" -cf - variants/v3.2-ebpf-core
else
	git -C "$ROOT" archive "${REF:-v0.1.0}" variants/v3.2-ebpf-core
fi | tar -xf - -C "$OUT/build"
V32=$OUT/build/variants/v3.2-ebpf-core/intp-ebpf-core
make -C "$(dirname "$V32")" all >"$OUT/build.log" 2>&1 || { tail -5 "$OUT/build.log" >&2; exit 1; }

trap 'bash "$ROOT/bench/setup/teardown-netns-pair.sh" >/dev/null' EXIT
bash "$ROOT/bench/setup/setup-netns-pair.sh" >"$OUT/pair.txt"
# every interface, in the order in which the profiler finds them
ls -U /sys/class/net | while read -r i; do
	echo "$i $(cat "/sys/class/net/$i/operstate") $(cat "/sys/class/net/$i/speed" 2>/dev/null || true)"
done >"$OUT/interfaces.txt"
read -r found bytes < <("$V32" --list-capabilities 2>&1 | awk '/default iface/ { print $3, substr($4, 2) }')
declare -A interface=([found]=$found [pair]=intp-veth-h [limit]=-)
declare -A speed=([found]=$bytes [pair]=$(($(cat /sys/class/net/intp-veth-h/speed) * 125000)) [limit]=125000000)

# time (ns), and the bytes that the two interfaces of the pair sent and received
counters() {
	{
		date +%s%N
		cat /sys/class/net/intp-veth-h/statistics/{rx,tx}_bytes
		ip netns exec intp-net cat /sys/class/net/intp-veth-g/statistics/{rx,tx}_bytes
	} | awk 'NR == 1 { t = $1 } NR > 1 { b += $1 } END { printf "%s %.0f\n", t, b }'
}

printf 'load\trun\tcase\tinterface\tspeed_mbit_per_s\tseconds\tnetp\tnetp_min\tnetp_max\tpair_mb_per_s\tstream_mbit_per_s\n' >"$TABLE"
for run in $(seq "${REPS:-3}"); do
	for load in tcp udp; do
		f=$OUT/$load-$run
		client=(iperf3 -c 10.42.0.2 -p 23420 -B 10.42.0.1 -i 0 -P 16 -t $((LENGTH + 6)))
		[ $load = tcp ] || client+=(-u -b 0)
		ip netns exec intp-net iperf3 -s -B 10.42.0.2 -p 23420 -1 >"$f.server.txt" 2>&1 &
		sleep 0.5
		"${client[@]}" >"$f.client.txt" 2>&1 &
		pid=$!
		sleep 2
		before=$(counters)
		readers=()
		for c in found pair limit; do
			divisor=(--nic-speed-bps "${speed[$c]}")
			[ $c != found ] || divisor=()
			"$V32" --pids $pid --interval 1 --duration "$LENGTH" --output json --no-resctrl --no-perf-events \
				"${divisor[@]}" >"$f.$c.jsonl" 2>"$f.$c.err" &
			readers+=($!)
		done
		wait "${readers[@]}"
		after=$(counters)
		wait
		rate=$(awk -v b="$before" -v a="$after" 'BEGIN { split(b, x); split(a, y); printf "%.1f", (y[2] - x[2]) / (y[1] - x[1]) * 1e3 }')
		stream=$(awk '/SUM.*receiver/ { for (i = 2; i <= NF; i++) if ($i ~ /bits\/sec/) print $(i - 1) * ($i ~ /^G/ ? 1000 : 1) }' "$f.client.txt" | tail -1)
		for c in found pair limit; do
			grep -o '"netp":[0-9.]*' "$f.$c.jsonl" | cut -d: -f2 |
				awk -v first="$load\t$run\t$c\t${interface[$c]}\t$((speed[$c] / 125000))" -v last="$rate\t$stream" '
					NR == 1 || $1 < least { least = $1 }
					NR == 1 || $1 > most { most = $1 }
					{ sum += $1 }
					END { printf "%s\t%d\t%.2f\t%.2f\t%.2f\t%s\n", first, NR, sum / NR, least, most, last }' | tee -a "$TABLE"
		done
		sleep 1
	done
done
