#!/usr/bin/env bash
# run-second-cgroup-rounds.sh -- the set of DECISIONS.md D70 on the second host, unattended: the cost of the
# profilers next to a second active cgroup, and before it the first test of the disk reading of v3.3 in a
# guest (D71). It is the script that ran there, translated, with the paths of the host as variables. It was
# made from run-rounds.sh and has its functions for the preparation, the checks and the end.
#   smoke  one short run of each new path: Docker with the second container on the CPUs of the measured load
#          and on the others, and a VM with the second cgroup in the same guest. If it fails twice, the queue ends
#   blk    the disk victim alone in the VM under v3.3: 2 runs as in D63 and 2 with the io controller on the
#          cgroup of the load (INTP_BENCH_GUEST_IO=1). It is no measure of the article: it tests a cause (D71)
#   J      shared: Docker and VM x 4 loads x {none, C, eBPF} per round, the second cgroup on the CPUs of the
#          measured load
#   S      apart: Docker x 4 loads x {none, C, eBPF} per round, the second container on the other 8 cores of
#          the processor
# Order: 6 rounds of J, 6 of S, J up to 12, S up to 12, and at the end one more pass for the runs that did not
# count. J and S are the names that the two blocks had on the host.
# Deadline: at $DEADLINE (epoch) a file STOP appears in each output, and a block ends after its round.
# Place, timers, snaps and engines: as in run-rounds.sh, and everything comes back at the end.
# Usage (root): TREE=... VM_IMAGE=... setsid nohup bash run-second-cgroup-rounds.sh <output> &      (SMOKE_ONLY=1: only the smoke test)
set -uo pipefail
D=$(cd "$(dirname "$0")" && pwd)
OUT=${1:?output directory}; F=$OUT/queue
TREE=${TREE:-$(cd "$D/../.." && pwd)}                      # a checkout with v2.1 and v3.3 built
VM_IMAGE=${VM_IMAGE:-/var/lib/intp/intp-bench-vm.qcow2}    # bench/setup/build-bench-vm.sh
STRESS_NG_DIR=${STRESS_NG_DIR:-}                           # directory of a stress-ng 0.17.06, if that of the host is another one
SEED=70; DEADLINE=${DEADLINE:-$(($(date +%s) + 27 * 3600))}
TIMERS="sysstat-collect sysstat-summary sysstat-rotate logrotate fwupd-refresh update-notifier-download
        update-notifier-motd man-db motd-news dpkg-db-backup systemd-tmpfiles-clean fstrim e2scrub_all xfs_scrub_all"
ENGINES="docker containerd incus k3s libvirtd"   # those that are active at the start come back at the end (ENGINES_BEFORE forces the list)
mkdir -p "$F"
exec >>"$F/stdout.log" 2>&1
case "$DEADLINE" in ""|*[!0-9]*) echo "not a deadline: '$DEADLINE'"; exit 2 ;; esac
log() { printf '[%(%F %T)T] %s\n' -1 "$*" >> "$F/queue.log"; }
seqp() { seq -s, "$@"; }

stop_engines() {
    if systemctl is-active -q k3s || pgrep -f '[/]var/lib/rancher/k3s' >/dev/null; then
        /usr/local/bin/k3s-killall.sh >/dev/null 2>&1 || systemctl stop k3s
    fi
    systemctl stop docker.socket docker containerd incus.socket incus-user.socket incus 2>/dev/null
    systemctl stop libvirtd.socket libvirtd-ro.socket libvirtd-admin.socket libvirtd 2>/dev/null   # the harness starts qemu itself
    return 0
}
leftovers() {   # what the steps before should not have left behind
    local s=""
    pgrep -x stress-ng >/dev/null && s="$s stress-ng"
    pgrep -x iperf3 >/dev/null && s="$s iperf3"
    pgrep -x qemu-system-x86 >/dev/null && s="$s qemu"      # by the name of the process (15 letters): -f also finds those that only name it
    pgrep -f 'intp-(c-abi|ebpf)' >/dev/null && s="$s profiler"
    [ -n "$(ls /sys/fs/resctrl/mon_groups 2>/dev/null)" ] && s="$s resctrl:$(ls /sys/fs/resctrl/mon_groups | paste -sd,)"
    local v; v=$(ls -d /tmp/intp-vm* "$OUT"/.workdir/intp-vm* "$OUT"/*/.workdir/intp-vm* "$OUT"/*/*/.workdir/intp-vm* 2>/dev/null | wc -l)
    [ "$v" = 0 ] || s="$s vm-overlays:$v"
    echo "${s# }"
}
quiet() {   # quiet <step>: engines stopped, nothing left over, a low load, and the host idle for 10 s
    local e=$1 i s l
    stop_engines
    s=$(leftovers)
    if [ -n "$s" ]; then
        log "  leftovers before $e: $s"
        pkill -x stress-ng; pkill -x iperf3; pkill -f 'intp-(c-abi|ebpf)'; sleep 3
        case "$s" in *qemu*|*overlays*)      # of a harness that died: ends only the VMs whose disk is in this output, and keeps their directories
            pkill -f "file=$OUT/.*/intp-vm"; sleep 10; pkill -9 -f "file=$OUT/.*/intp-vm"; sleep 2
            for i in "$OUT"/.workdir/intp-vm* "$OUT"/*/.workdir/intp-vm* "$OUT"/*/*/.workdir/intp-vm*; do
                [ -d "$i" ] && mkdir -p "$OUT/leftovers" && mv "$i" "$OUT/leftovers/$(date +%d%H%M%S)-${i##*/}"
            done
            case "$(leftovers)" in *qemu*|*overlays*) log "  a VM or an overlay is still there: not going on"; return 1 ;; esac ;;
        esac
    fi
    for i in $(seq 40); do
        l=$(cut -d' ' -f1 /proc/loadavg)
        awk -v l="$l" 'BEGIN { exit !(l < 0.5) }' && break
        sleep 15
    done
    for i in $(seq 30); do
        s=$(python3 -I "$D/watch-host.py" --once 10 "$OUT") && { log "  host before $e: $s"; return 0; }
        log "  the host is busy before $e (try $i): $s"
        sleep 60
    done
    return 1
}
step() {   # step <name> <function>
    local n=${1:?}; shift
    [ -e "$F/$n.ok" ] && { log "skip $n (done)"; return 0; }
    quiet "$n" || { log "ABORTED before $n: the host did not become idle"; exit 3; }
    rm -f "${F:?}/${n:?}.failed"
    log "start $n"
    if "$@" > "$F/$n.log" 2>&1; then touch "$F/$n.ok"; log "end $n: ok"; return 0; fi
    touch "$F/$n.failed"; log "end $n: FAILED (see queue/$n.log)"; return 1
}
place() { export INTP_CPUSET_A="$(seqp 0 2 14),$(seqp 32 2 46)" INTP_CPUSET_B="$(seqp 16 2 30),$(seqp 48 2 62)" INTP_CPUSET_C="$(seqp 1 2 63)"; }
SEQ=0
h() {   # h <output> <arguments of the harness>
    local o=$1 rc; shift
    ( cd "$TREE" && PATH=${STRESS_NG_DIR:+$STRESS_NG_DIR:}$PATH INTP_BENCH_CPUS=16 INTP_BENCH_MEMS=0 INTP_BENCH_VM_PACKAGES=0 INTP_BENCH_GUEST_IO="${GUEST_IO:-0}" taskset -c "$INTP_CPUSET_C" bash bench/run-intp-bench.sh --variants "${VAR:-v2.1,v3.3}" --portable-metrics \
        --duration "${DUR:-60}" --warmup "${WARM:-15}" --cooldown "${COOL:-10}" --overhead-duration "${DUR:-60}" --overhead-warmup 0 \
        --seed $SEED --container-image intp-bench:latest --vm-image "$VM_IMAGE" --skip-build --output-dir "$o" "$@" )
    rc=$?
    SEQ=$((SEQ + 1)); cp "$o/metadata.txt" "$o/metadata-$(printf %02d $SEQ)-$(date +%H%M%S).txt" 2>/dev/null
    [ $rc = 0 ] || echo "harness rc=$rc: $o $*"
    return $rc
}
over() { [ "$(date +%s)" -ge "$DEADLINE" ]; }
start_docker() { systemctl start docker || return 1; [ -z "$(docker ps -aq)" ] || { echo "there are old containers"; return 1; }; sleep 15; }

shared() { place; start_docker || return 1; h "$OUT/shared" --stage overhead --env container,vm-guest --overhead-second shared --reps "$1" || return 1
           check_cost "$OUT/shared" $((24 * $1)); }
apart()  { place; start_docker || return 1; h "$OUT/apart" --stage overhead --env container --overhead-second apart --reps "$1" || return 1
           check_cost "$OUT/apart" $((12 * $1)); }
cost_counts() {   # cost_counts <run> [samples]: as in D63, and the second cgroup worked from before the start to the end of the measured load
    grep -qs '^bogo_ops_per_s_real[[:space:]][0-9]' "$1/throughput.tsv" && [ -s "$1/elapsed_s" ] || return 1
    case "$1" in */container/*) [ "$(cat "$1/.caps-applied" 2>/dev/null)" = yes ] || return 1 ;; esac
    [ "$(awk -F'\t' '($1 == "ran_before" || $1 == "alive_at_end") && $2 == "yes" { n++ } END { print n + 0 }' "$1/second.tsv" 2>/dev/null)" = 2 ] || return 1
    grep -qs '^bogo_ops_per_s_real[[:space:]][0-9]' "$1/second.tsv" || return 1
    case "$1" in */_baseline/*) return 0 ;; esac
    [ "$(cat "$1/profiler.tsv.samples" 2>/dev/null || echo 0)" -ge "${2:-55}" ] || return 1
    case "$1" in */container/*) head -1 "$1/profiler.tsv" | grep -q 'scope=cgroup=/sys/fs/cgroup/system.slice/docker-' || return 1 ;; esac
}
check_cost() {   # check_cost <dir> <expected> [samples]
    local n=0 bad=0 d
    for d in "$1"/overhead/*/*/*/rep*; do
        case "$d" in *failed*) continue ;; esac
        [ -d "$d" ] || continue
        if cost_counts "$d" "${3:-55}"; then n=$((n + 1)); else bad=$((bad + 1)); echo "  does not count: $d"; fi
    done
    echo "  cost: $n runs count (expected $2), $bad do not"
    [ $bad = 0 ] && [ "$n" -ge "$2" ]
}
set_aside() {   # sets aside what does not count, so that the next pass repeats it in its round; says how many they were
    local d n=0      # only between two blocks: no run is going on here
    for d in "$OUT"/shared/overhead/*/*/*/rep* "$OUT"/apart/overhead/*/*/*/rep*; do
        case "$d" in *failed*) continue ;; esac
        [ -d "$d" ] || continue
        cost_counts "$d" || { log "  again: $d"; mv "$d" "$d.failed-$(date +%H%M%S)"; n=$((n + 1)); }
    done
    ASIDE=$n
}
series() {   # series <portable.tsv>: how many samples of the disk reading (3rd column) are at 90 % or more and at 5 % or less, and the note of the profiler
    awk -F'\t' '/^note: blk: without/ { note = "yes" } /^[0-9]/ { n++; if ($3 + 0 >= 90) a++; else if ($3 + 0 <= 5) z++ }
        END { printf "samples %d, at 90 %% or more %d, at 5 %% or less %d, note that the cgroup has no io controller: %s\n", n, a, z, note ? note : "no" }' "$1"
}
blk() {   # about 12 minutes: the disk victim alone in the VM under v3.3, as in D63 and with the io controller on the cgroup of the load
    local rc=0 f
    place
    VAR=v3.3 h "$OUT/blk/without" --stage neighbors --env vm-guest --reps 2 --workloads app13_query_scan__vs__none || rc=1
    GUEST_IO=1 VAR=v3.3 h "$OUT/blk/with" --stage neighbors --env vm-guest --reps 2 --workloads app13_query_scan__vs__none || rc=1
    for f in "$OUT"/blk/*/vm-guest/v3.3/pairwise/app13_query_scan__vs__none/rep*/portable.tsv; do
        echo "  ${f#"$OUT"/blk/}: $(series "$f"); throughput $(grep -a 'metrc:.*hdd' "$(dirname "$f")/workload-guest.log" | awk '{ print $(NF - 1) }' | tail -1)"
    done
    [ "$(ls "$OUT"/blk/*/vm-guest/v3.3/pairwise/app13_query_scan__vs__none/rep*/portable.tsv 2>/dev/null | wc -l)" = 4 ] || rc=1
    return $rc
}

where() {   # where <file>: as soon as there are two containers, writes down the CPUs allowed to the processes of each
    local i c p
    for i in $(seq 90); do sleep 1; [ "$(docker ps -q 2>/dev/null | wc -l)" -ge 2 ] && break; done
    sleep 6
    for c in $(docker ps --format '{{.Names}}' 2>/dev/null); do
        for p in $(docker top "$c" -o pid 2>/dev/null | tail -n +2); do
            awk -v c="$c" '/^Cpus_allowed_list/ { sub(/-[0-9]+-[0-9]+$/, "", c); print c, $2 }' "/proc/$p/status" 2>/dev/null
        done
    done | sort | uniq -c > "$1"
}
smoke() {   # about 15 minutes; each line "missing:" fails it
    local o=$OUT/smoke rc=0 f a b
    missing() { echo "  missing: $*"; rc=1; }
    PATH=${STRESS_NG_DIR:+$STRESS_NG_DIR:}$PATH stress-ng --version | grep -q ' 0\.17\.06 ' || { echo "no stress-ng 0.17.06 on the host"; return 1; }
    place
    local DUR=20
    [ ! -e "$o" ] || mv "$o" "$o-before-$(date +%d%H%M%S)"      # or else the harness would skip the runs of the try that failed
    a="$(seqp 0 2 14),$(seqp 32 2 46)"; b="$(seqp 16 2 30),$(seqp 48 2 62)"
    echo "== Docker, the second container on the CPUs of the measured load: CPU and network, the three arms"
    start_docker || return 1
    where "$F/place-shared.txt" &
    h "$o/shared" --stage overhead --env container --overhead-second shared --reps 1 --workloads ref_cpu,ref_net || rc=1
    wait $!; sed 's/^/  processes, container, CPUs: /' "$F/place-shared.txt"
    [ "$(wc -l < "$F/place-shared.txt")" -ge 2 ] && ! awk -v a="$a" '$3 != a { bad = 1 } END { exit !bad }' "$F/place-shared.txt" || missing "both containers on the CPUs of the measured load"
    echo "== Docker, the second container on the other cores: disk, the three arms"
    where "$F/place-apart.txt" &
    h "$o/apart" --stage overhead --env container --overhead-second apart --reps 1 --workloads ref_disk || rc=1
    wait $!; sed 's/^/  processes, container, CPUs: /' "$F/place-apart.txt"
    grep -q "ovh2.* $b\$" "$F/place-apart.txt" && grep -v ovh2 "$F/place-apart.txt" | grep -q " $a\$" || missing "the second container on the other cores and the measured load on its own"
    echo "== VM, the second cgroup in the same guest: streaming, the three arms"
    h "$o/shared" --stage overhead --env vm-guest --overhead-second shared --reps 1 --workloads ref_stream || rc=1
    check_cost "$o/shared" 9 18 || rc=1
    check_cost "$o/apart" 3 18 || rc=1
    for f in "$o"/*/overhead/*/*/*/rep1; do
        echo "${f#"$o"/} throughput $(awk '$1 == "bogo_ops_per_s_real" { print $2 }' "$f/throughput.tsv") second: $(awk -F'\t' '$1 != "args" && $1 != "lead_s" { printf "%s=%s ", $1, $2 }' "$f/second.tsv" 2>/dev/null)"
    done
    echo "after: leftovers='$(leftovers)'"
    [ -z "$(leftovers)" ] || rc=1
    return $rc
}
finish() {
    local rc=$?
    [ -n "${WATCH_PID:-}" ] && kill "$WATCH_PID" 2>/dev/null
    [ -n "${DEADLINE_PID:-}" ] && kill "$DEADLINE_PID" 2>/dev/null
    stop_engines
    for t in $ACTIVE_TIMERS; do systemctl start "$t.timer" 2>/dev/null; done
    [ -n "${SNAPS_HELD:-}" ] && snap refresh --unhold >/dev/null 2>&1
    for m in $ACTIVE_ENGINES; do systemctl start "$m" 2>/dev/null; done
    log "timers started again: ${ACTIVE_TIMERS:-none}; engines started again: ${ACTIVE_ENGINES:-none}"
    log "leftovers at the end: '$(leftovers)'; /tmp $(df --output=pcent /tmp | tail -1); swap $(free -m | awk '/^Swap/{print $3}') MiB"
    log "QUEUE ENDED rc=$rc: $(ls "$F" | grep -c '\.ok$') steps ok, $(ls "$F" | grep -c '\.failed$') failed"
}
ACTIVE_TIMERS=""; ACTIVE_ENGINES=""; SNAPS_HELD=""
trap finish EXIT

log "clean run: tree $TREE, output $OUT, pid $$"
log "host: $(uname -r), up for $(awk '{printf "%.1f h", $1 / 3600}' /proc/uptime), load $(cut -d' ' -f1-3 /proc/loadavg), clock $(chronyc tracking 2>/dev/null | awk -F': *' '/System time/{print $2}')"
for s in nfsdcld nfs-server rpcbind; do systemctl is-active -q $s && { log "the service $s is active: not going on"; exit 2; }; done
s=$(leftovers); [ -z "$s" ] || { log "leftovers at the start: $s; not going on"; exit 2; }
[ -x "$TREE/variants/v2.1-c-abi-cgroup/intp-c-abi-cgroup" ] && [ -x "$TREE/variants/v3.3-ebpf-core-cgroup/intp-ebpf-core-cgroup" ] || { log "no binaries in $TREE"; exit 2; }
[ "$(df --output=pcent /tmp | tail -1 | tr -dc 0-9)" -le 5 ] || { log "/tmp above 5 %: not going on"; exit 2; }
for m in $ENGINES; do systemctl is-active -q $m && ACTIVE_ENGINES="$ACTIVE_ENGINES $m"; done
ACTIVE_ENGINES=${ENGINES_BEFORE:-$ACTIVE_ENGINES}
for t in $TIMERS; do systemctl is-active -q $t.timer && { ACTIVE_TIMERS="$ACTIVE_TIMERS $t"; systemctl stop $t.timer; }; done
snap refresh --hold=96h >/dev/null 2>&1 && SNAPS_HELD=1   # an automatic update of the snaps would fall into the queue
log "timers stopped:${ACTIVE_TIMERS:- none}; engines active at the start:${ACTIVE_ENGINES:- none}; updates of the snaps held: ${SNAPS_HELD:-no}"
stop_engines
if [ "$(free -m | awk '/^Swap/{print $3}')" -gt 0 ]; then swapoff -a && swapon -a; fi
sync; echo 3 > /proc/sys/vm/drop_caches
log "swap in use $(free -m | awk '/^Swap/{print $3}') MiB after swapoff/swapon; page cache dropped"
taskset -c 63 nice -n 19 python3 -I "$D/watch-host.py" "$F/host.tsv" 60 "$OUT" &
WATCH_PID=$!

step smoke smoke || { cp "$F/smoke.log" "$F/smoke-1.log"; log "the smoke test failed: one more try"; step smoke smoke; } || { log "the smoke test failed: the queue ends here"; exit 4; }
[ -z "${SMOKE_ONLY:-}" ] || { log "only the smoke test was asked for"; exit 0; }
mkdir -p "$OUT/shared" "$OUT/apart"
over || rm -f "${OUT:?}/shared/STOP" "${OUT:?}/apart/STOP"      # of an earlier queue with another deadline
(   while ! over; do      # and, every minute: 20 minutes without a new run and an ssh to a VM still open is an ssh that hangs
        sleep 60
        u=$(stat -c %Y "$OUT"/shared/index.tsv "$OUT"/apart/index.tsv "$OUT"/blk/*/index.tsv 2>/dev/null | sort -n | tail -1)
        [ $(($(date +%s) - ${u:-$(date +%s)})) -lt 1200 ] || { pkill -f '[i]ntp@127.0.0.1' && log "20 minutes without a new run: ended an ssh that hangs"; }
    done
    touch "$OUT/shared/STOP" "$OUT/apart/STOP"; log "deadline: STOP in the two outputs" ) &
DEADLINE_PID=$!
step blk blk || log "the test of the disk reading failed: the queue goes on"
for next in "J6 shared 6" "S6 apart 6" "J12 shared 12" "S12 apart 12"; do
    read -r name f n <<< "$next"
    over && { log "the deadline has passed: $name does not start"; break; }
    set_aside
    step "$name" "$f" "$n"
done
set_aside
if ! over; then      # always: a block that ended early leaves runs without any directory, which nobody has counted
    log "last pass: $ASIDE runs did not count"
    for next in "J12b shared 12" "S12b apart 12"; do read -r name f n <<< "$next"; step "$name" "$f" "$n"; done
fi
exit 0
