# shellcheck shell=bash
# common.sh -- what the tests of this directory share; see README.md.
#
# A test takes one argument, a new directory for its results. It writes one
# line per run to OUTDIR/<test>.tsv and leaves the raw output of each run
# next to it.
#
#   LOAD_CPUS, SIBLINGS, PROFILER_CPUS, NODE  where things run (helper.py cpus)
#   STRESS_NG  the stress-ng of the host; the campaign and the readings of
#              this directory have 0.17.06, and other versions load the host
#              differently
#   REF        the release whose profilers are measured
#   TREE       its source tree, for a copy without the git history
#   REPS       repetitions of each case
set -u
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
NAME=$(basename "$0" .sh)
[ $# = 1 ] || { echo "usage: sudo $0 OUTDIR (a new directory)" >&2; exit 2; }
[ "$(id -u)" = 0 ] || { echo "$0: needs root" >&2; exit 2; }
helper() { python3 -I "$HERE/helper.py" "$@"; }
cpus=$(helper cpus) || exit 2
eval "$cpus"
mkdir "$1" || exit 2
OUT=$(cd "$1" && pwd)
TABLE=$OUT/$NAME.tsv
STRESS_NG=${STRESS_NG:-stress-ng}
# With resctrl mounted, as in the campaign, the profilers put the load in a
# monitoring group and read mbw and llcocc from it
RESCTRL=$([ -d /sys/fs/resctrl/mon_groups ] && echo yes || echo no)
SLICE=intptest.slice
UNITS=()
declare -A PROFILER

. "$HERE/clock.sh"
cleanup() {
	local u
	for u in "${UNITS[@]}"; do systemctl stop "$u" 2>/dev/null; done
	[ ${#UNITS[@]} = 0 ] || systemctl stop "$SLICE" 2>/dev/null
	clock_off
}
trap cleanup EXIT
clock_on

# build [PATCH] -- the profilers of $REF, built in OUTDIR from a copy
build() { build_release "${REF:-v0.2.8}" "" "$@"; }

# build_release REF SUFFIX [PATCH] -- those of any release, as the variants
# v2.1SUFFIX and v3.3SUFFIX. Several runs can share what the first one builds,
# in the directory $BUILD
build_release() {
	local b=${BUILD:-$OUT}/build$2 v parts=(shared variants/v2.1-c-abi-cgroup variants/v3.3-ebpf-core-cgroup)
	if mkdir "$b" 2>/dev/null; then
		if [ -n "${TREE:-}" ] && [ -z "$2" ]; then
			tar -C "$TREE" -cf - "${parts[@]}"
		else
			git -C "$ROOT" archive "$1" "${parts[@]}"
		fi | tar -xf - -C "$b" || exit 1
		[ $# = 2 ] || patch -s -p1 -d "$b" <"$3" || exit 1
		for v in v2.1-c-abi-cgroup v3.3-ebpf-core-cgroup; do
			make -C "$b/variants/$v" clean all >>"$OUT/build.log" 2>&1 || { tail -5 "$OUT/build.log" >&2; exit 1; }
		done
	fi
	PROFILER+=(["v2.1$2"]=$b/variants/v2.1-c-abi-cgroup/intp-c-abi-cgroup ["v3.3$2"]=$b/variants/v3.3-ebpf-core-cgroup/intp-ebpf-core-cgroup)
}

# service UNIT [PROPERTY=VALUE...] -- COMMAND... -- a load outside a container.
# It gets no swap: the vm workers of stress-ng (app05) at times ask the kernel to
# page their memory out, which can stop the load for some seconds
service() {
	local u=$1 properties=(); shift
	while [ "$1" != -- ]; do properties+=(-p "$1"); shift; done; shift
	systemd-run -q --collect --service-type=exec --unit="$u" --slice=$SLICE -p AllowedCPUs="$LOAD_CPUS" \
		-p AllowedMemoryNodes="$NODE" -p TasksMax=20000 -p MemorySwapMax=0 "${properties[@]}" "$@" || exit 1
	UNITS+=("$u")
}
cgroup_of() { echo "/sys/fs/cgroup$(systemctl show -p ControlGroup --value "$1")"; }
ended() { while systemctl is-active -q "$1"; do sleep 0.1; done; }

# profile RUN VARIANT CGROUP SECONDS INTERVAL [OPTION...] -- samples in RUN.jsonl
profile() {
	local run=$1 v=$2 cg=$3 s=$4 i=$5; shift 5
	taskset -c "$PROFILER_CPUS" "${PROFILER[$v]}" --cgroup "$cg" --portable-metrics --interval "$i" --duration "$s" --output json "$@" >"$run.jsonl" 2>"$run.err"
}

# row CELL... -- one line of the table, also on the screen
row() { local IFS=$'\t'; echo "$*" | tee -a "$TABLE"; }

echo "kernel $(uname -r), $("$STRESS_NG" --version | awk '{print $1, $3}'), $(lscpu | sed -n 's/^Model name: *//p'), load on CPUs $LOAD_CPUS, profiler on $PROFILER_CPUS, resctrl mounted: $RESCTRL"
