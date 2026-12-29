#!/usr/bin/env bash
# run-rounds.sh -- the three blocks of DECISIONS.md D63 on the second host, unattended. It is the
# script that ran there, translated, with the paths of the host as variables.
#   smoke  one short run of each new path, with the proofs that a first smoke test did not ask for:
#          throughput in every environment, the disk of the guest on a disk, no worker killed for lack
#          of memory, and going on without doing again or losing anything. If it fails, the queue ends
#   A      neighbors in the VM: 5 victims x 6 neighbors x 2 variants per round
#   B      cost of the profilers: bare metal, Docker and VM x 4 loads x {none, C, eBPF} per round
#   C      neighbors on bare metal: 5 victims x 5 neighbors x 2 variants per round
# Order: 6 rounds of each block, then A up to 10, B up to 12 and C up to 8, and at the end one more pass
# for the runs that did not count. What is done is skipped, so the queue can go on where it stopped (same
# output, same seed).
# Deadline: at $DEADLINE (epoch) a file STOP appears in each output, and a block ends after its round.
# Place: the victim on 8 cores of socket 0, the neighbor on the other 8 (shared cache and memory, no shared
# core), the memory of both on node 0 only outside the VM (with both nodes, the cache load asks for twice the
# cache that it has), and the harness, the counters and the profiler of the host on socket 1. The guests install
# and update nothing. For the cost, the profiler covers the whole load. Timers, snaps and engines stop
# before the first run and come back at the end.
# Usage (root): TREE=... VM_IMAGE=... setsid nohup bash run-rounds.sh <output> &      (SMOKE_ONLY=1: only the smoke test)
set -uo pipefail
D=$(cd "$(dirname "$0")" && pwd)
OUT=${1:?output directory}; F=$OUT/queue
TREE=${TREE:-$(cd "$D/../.." && pwd)}                      # a checkout with v2.1 and v3.3 built
VM_IMAGE=${VM_IMAGE:-/var/lib/intp/intp-bench-vm.qcow2}    # bench/setup/build-bench-vm.sh
STRESS_NG_DIR=${STRESS_NG_DIR:-}                           # directory of a stress-ng 0.17.06, if that of the host is another one
WORK_DISK=${WORK_DISK:-$(basename "$(df --output=source "$(dirname "$OUT")" | tail -1)")}
SEED=63; DEADLINE=${DEADLINE:-$(($(date +%s) + 82 * 3600))}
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
    ( cd "$TREE" && PATH=${STRESS_NG_DIR:+$STRESS_NG_DIR:}$PATH INTP_BENCH_CPUS=16 INTP_BENCH_MEMS=0 INTP_BENCH_VM_PACKAGES=0 taskset -c "$INTP_CPUSET_C" bash bench/run-intp-bench.sh --variants "${VAR:-v2.1,v3.3}" --portable-metrics \
        --duration "${DUR:-60}" --warmup "${WARM:-15}" --cooldown "${COOL:-10}" --overhead-duration "${DUR:-60}" --overhead-warmup 0 \
        --seed $SEED --container-image intp-bench:latest --vm-image "$VM_IMAGE" --skip-build --output-dir "$o" "$@" )
    rc=$?
    SEQ=$((SEQ + 1)); cp "$o/metadata.txt" "$o/metadata-$(printf %02d $SEQ)-$(date +%H%M%S).txt" 2>/dev/null
    [ $rc = 0 ] || echo "harness rc=$rc: $o $*"
    return $rc
}
over() { [ "$(date +%s)" -ge "$DEADLINE" ]; }
start_docker() { systemctl start docker || return 1; [ -z "$(docker ps -aq)" ] || { echo "there are old containers"; return 1; }; sleep 15; }

neighbors_vm()   { place; h "$OUT/vm" --stage neighbors --env vm-guest --reps "$1" || return 1; check_neighbors "$OUT/vm" $((60 * $1)); }
neighbors_bare() { place; h "$OUT/bare" --stage neighbors --env bare --reps "$1" || return 1; check_neighbors "$OUT/bare" $((50 * $1)); }
cost()           { place; start_docker || return 1; h "$OUT/cost" --stage overhead --env bare,container,vm-guest --reps "$1" || return 1
                   check_cost "$OUT/cost" $((36 * $1)); }
cost_counts() {   # cost_counts <run> [samples]: it has a throughput; with a profiler, that one covered the window, in the cgroup of the load; in a container, with the limits
    grep -qs '^bogo_ops_per_s_real[[:space:]][0-9]' "$1/throughput.tsv" && [ -s "$1/elapsed_s" ] || return 1
    case "$1" in */container/*) [ "$(cat "$1/.caps-applied" 2>/dev/null)" = yes ] || return 1 ;; esac
    case "$1" in */_baseline/*) return 0 ;; esac
    [ "$(cat "$1/profiler.tsv.samples" 2>/dev/null || echo 0)" -ge "${2:-55}" ] || return 1
    case "$1" in */bare/*) head -1 "$1/profiler.tsv" | grep -q 'scope=cgroup=/sys/fs/cgroup/intp-bench-' || return 1 ;; esac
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
counts() {   # counts <run> [samples]: it counts for D63, with 55 samples, the throughput of the victim and that of a loaded neighbor
    [ "$(cat "$1/portable.tsv.samples" 2>/dev/null || echo 0)" -ge "${2:-55}" ] &&
        grep -aqs 'metrc:.*[0-9]\.[0-9]' "$1/workload-guest.log" "$1/workload.log" || return 1     # no cat: with pipefail, a missing file is an error
    case "$1" in *__vs__none/*|*__vs__idle/*) return 0 ;; esac
    grep -aqs 'metrc:.*[0-9]\.[0-9]' "$1/antagonist-guest.log" "$1/antagonist.log"
}
check_neighbors() {   # check_neighbors <dir> <expected> [samples]: what counts, what does not, and the workers killed for lack of memory
    local n=0 bad=0 killed=0 f
    for f in "$1"/*/v*/pairwise/*/rep*; do
        case "$f" in *failed*) continue ;; esac
        [ -d "$f" ] || continue
        if [ -s "$f/run.json" ] && counts "$f" "${3:-55}"; then n=$((n + 1)); else bad=$((bad + 1)); echo "  does not count: $f"; continue; fi
        case "$f" in */vm-guest/*) ;; *) continue ;; esac
        grep -aqs 'Out of memory' "$f/workload.log" && { killed=$((killed + 1)); echo "  killed for lack of memory: $f"; }
        grep -q '"workdir_fstype": "ext4"' "$f/run.json" || { echo "  disk of the VM not on ext4: $f"; bad=$((bad + 1)); }
    done
    echo "  $n runs count (expected $2), $bad do not; with workers killed for lack of memory: $killed"
    [ $bad = 0 ] && [ $killed = 0 ] && [ "$n" -ge "$2" ]
}
set_aside() {   # sets aside what does not count, so that the next pass repeats it in its round; says how many they were
    local f d n=0      # only between two blocks: no run is going on here
    for f in "$OUT"/vm/*/v*/pairwise/*/rep* "$OUT"/bare/*/v*/pairwise/*/rep*; do
        case "$f" in *failed*) continue ;; esac
        [ -d "$f" ] || continue                       # without run.json, the run was cut short
        [ -s "$f/run.json" ] && counts "$f" || { log "  again: $f ($(cat "$f/portable.tsv.samples" 2>/dev/null || echo 0) samples)"; mv "$f" "$f.failed-$(date +%H%M%S)"; n=$((n + 1)); }
    done
    for d in "$OUT"/cost/overhead/*/*/*/rep*; do
        case "$d" in *failed*) continue ;; esac
        [ -d "$d" ] || continue
        cost_counts "$d" || { log "  again: $d"; mv "$d" "$d.failed-$(date +%H%M%S)"; n=$((n + 1)); }
    done
    ASIDE=$n
}

written() { awk -v d="$WORK_DISK" '$3 == d { printf "%.1f", $10 * 512 / 1e9 }' /proc/diskstats; }   # GB written to the work disk since the boot

smoke() {   # about 9 minutes; each line "missing:" fails it
    local o=$OUT/smoke rc=0 a z n f
    missing() { echo "  missing: $*"; rc=1; }
    PATH=${STRESS_NG_DIR:+$STRESS_NG_DIR:}$PATH stress-ng --version | grep -q ' 0\.17\.06 ' || { echo "no stress-ng 0.17.06 on the host"; return 1; }
    place
    local DUR=20 WARM=5 COOL=3
    echo "== VM: the memory victim next to the full aggressor, the disk victim alone, the cache victim next to the idle VM"
    a=$(written)
    VAR=v2.1 h "$o/vm" --stage neighbors --env vm-guest --reps 1 --workloads app07_ordering__vs__app05_membw,app13_query_scan__vs__none || rc=1
    sync; z=$(written); echo "  written to the disk of the host: $(awk -v a="$a" -v z="$z" 'BEGIN { printf "%.1f", z - a }') GB"
    awk -v a="$a" -v z="$z" 'BEGIN { exit !(z - a > 2) }' || missing "the VM does not write to the disk"
    VAR=v3.3 h "$o/vm" --stage neighbors --env vm-guest --reps 1 --workloads app01_ml_llc__vs__idle || rc=1
    for f in "$o"/vm/vm-guest/v*/pairwise/*__vs__[ai]*/rep1/host-rdt.tsv; do [ "$(awk 'NR == 1 { print NF }' "$f")" = 7 ] || missing "RDT of both sides in $f"; done
    n=$(cat "$o"/vm/vm-guest/v*/pairwise/*/rep1/{workload,antagonist}.log 2>/dev/null | grep -acE 'cloud-init.*Get:|Starting apt-daily'); [ "$n" = 0 ] || missing "a quiet VM ($n lines about packages)"
    echo "== going on: nothing is done again, and the log of the neighbor stays"
    a=$(cat "$o"/vm/vm-guest/v*/pairwise/*/rep1/antagonist-guest.log | md5sum)
    VAR=v2.1 h "$o/vm" --stage neighbors --env vm-guest --reps 1 --workloads app07_ordering__vs__app05_membw,app13_query_scan__vs__none > "$F/resume.log" 2>&1 || rc=1
    z=$(cat "$o"/vm/vm-guest/v*/pairwise/*/rep1/antagonist-guest.log | md5sum)
    [ "$a" = "$z" ] && [ "$(grep -c already_done "$F/resume.log")" = 2 ] && ! grep -q 'antagonist up' "$F/resume.log" || missing "going on without doing it again"
    echo "== bare metal: the cache victim next to a memory neighbor; memory on node 0 only, loads on socket 0"
    ( for f in $(seq 60); do sleep 1; pgrep -x stress-ng >/dev/null && break; done; sleep 8
      for f in $(pgrep -x 'stress-ng|stress-ng-cache|stress-ng-strea'); do awk '/^(Cpus|Mems)_allowed_list/ { printf "%s ", $2 } END { print "" }' /proc/$f/status; done | sort | uniq -c > "$F/place.txt" ) &
    VAR=v3.3 h "$o/bare" --stage neighbors --env bare --reps 1 --workloads app01_ml_llc__vs__membw1,app07_ordering__vs__none || rc=1
    wait $!; sed 's/^/  processes, CPUs, nodes: /' "$F/place.txt"
    [ -s "$F/place.txt" ] && ! awk '{ split($2, c, /[-,]/); if (c[1] % 2 || $3 != "0") bad = 1 } END { exit !bad }' "$F/place.txt" || missing "loads on socket 0 with the memory of node 0"
    f=$(cat "$o"/bare/bare/v3.3/pairwise/app01*/rep1/antagonist.log); grep -q 'Using cache size of 30720K' <<< "$f" || missing "a neighbor with the cache of one processor"
    echo "== cost: container, VM and bare metal, the three arms"
    start_docker || return 1
    h "$o/cost" --stage overhead --env bare --reps 1 --workloads ref_cpu || rc=1
    h "$o/cost" --stage overhead --env container --reps 1 --workloads ref_stream || rc=1
    h "$o/cost" --stage overhead --env vm-guest --reps 1 --workloads ref_net || rc=1
    check_neighbors "$o/vm" 3 18 || rc=1
    check_neighbors "$o/bare" 2 18 || rc=1
    check_cost "$o/cost" 9 18 || rc=1
    f=$(cat "$o"/cost/overhead/container/v3.3/ref_stream/rep1/workload-container.log); grep -q 'Using cache size of 30720K' <<< "$f" || missing "a container with the cache of one processor"
    for f in "$o"/cost/overhead/*/*/*/rep1/throughput.tsv; do echo "$f $(awk '$1 == "bogo_ops_per_s_real" { print $2 }' "$f")"; done | sed "s#$o/cost/overhead/##"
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

step smoke smoke || { log "the smoke test failed: the queue ends here"; exit 4; }
[ -z "${SMOKE_ONLY:-}" ] || { log "only the smoke test was asked for"; exit 0; }
mkdir -p "$OUT/vm" "$OUT/bare" "$OUT/cost"
over || rm -f "${OUT:?}/vm/STOP" "${OUT:?}/bare/STOP" "${OUT:?}/cost/STOP"      # of an earlier queue with another deadline
(   while ! over; do      # and, every minute: 20 minutes without a new run and an ssh to a VM still open is an ssh that hangs
        sleep 60
        u=$(stat -c %Y "$OUT"/vm/index.tsv "$OUT"/bare/index.tsv "$OUT"/cost/index.tsv 2>/dev/null | sort -n | tail -1)
        [ $(($(date +%s) - ${u:-$(date +%s)})) -lt 1200 ] || { pkill -f '[i]ntp@127.0.0.1' && log "20 minutes without a new run: ended an ssh that hangs"; }
    done
    touch "$OUT/vm/STOP" "$OUT/bare/STOP" "$OUT/cost/STOP"; log "deadline: STOP in the three outputs" ) &
DEADLINE_PID=$!
for next in "A6 neighbors_vm 6" "B6 cost 6" "C6 neighbors_bare 6" "A10 neighbors_vm 10" "B12 cost 12" "C8 neighbors_bare 8"; do
    read -r name f n <<< "$next"
    over && { log "the deadline has passed: $name does not start"; break; }
    set_aside
    step "$name" "$f" "$n"
done
set_aside
if ! over; then      # always: a block that ended early leaves runs without any directory, which nobody has counted
    log "last pass: $ASIDE runs did not count"
    for next in "A10b neighbors_vm 10" "B12b cost 12" "C8b neighbors_bare 8"; do read -r name f n <<< "$next"; step "$name" "$f" "$n"; done
fi
exit 0
