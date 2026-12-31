#!/usr/bin/env bash
# run-release-rounds.sh -- the test of DECISIONS.md D65 on the second host, unattended: is the cost of the
# profilers of v0.3.2 that of the programs that measured it in June 2026 (the v2.1 of v0.2.0 and a v3.3 built
# from commit 607e868)? It is the script that ran there, translated, with the paths of the host as variables.
# It was made from run-rounds.sh and has its functions for the preparation, the checks and the end.
#   smoke  one short round of the 4 loads x 5 arms, with the proof that the two profilers of June load on this
#          kernel and read something. If it fails twice, the queue ends
#   V      bare metal: 4 loads x {none, C and eBPF of now, C and eBPF of June} per round, in a new random
#          order: 6 rounds, then up to 12, and at the end one more pass for the runs that did not count
# Deadline: at $DEADLINE (epoch) a file STOP appears in the output, and the block ends after its round.
# Place: the load on 8 cores of socket 0, its memory on node 0, the harness and the profiler on socket 1, as
# for the cost of D63. Timers, snaps and engines stop before the first run and come back at the end.
# Usage (root): TREE=... JUNE=... setsid nohup bash run-release-rounds.sh <output> &      (SMOKE_ONLY=1: only the smoke test)
set -uo pipefail
D=$(cd "$(dirname "$0")" && pwd)
OUT=${1:?output directory}; F=$OUT/queue
TREE=${TREE:-$(cd "$D/../.." && pwd)}                      # a checkout with v2.1 and v3.3 built
JUNE=${JUNE:?a checkout with the v2.1 and the v3.3 of June built}
STRESS_NG_DIR=${STRESS_NG_DIR:-}                           # directory of a stress-ng 0.17.06, if that of the host is another one
SEED=65; DEADLINE=${DEADLINE:-$(($(date +%s) + 41 * 3600))}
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
    ( cd "$TREE" && PATH=${STRESS_NG_DIR:+$STRESS_NG_DIR:}$PATH INTP_BENCH_CPUS=16 INTP_BENCH_MEMS=0 taskset -c "$INTP_CPUSET_C" bash bench/run-intp-bench.sh --variants "${VAR:-v2.1,v3.3}" --portable-metrics \
        --duration "${DUR:-60}" --warmup "${WARM:-15}" --cooldown "${COOL:-10}" --overhead-duration "${DUR:-60}" --overhead-warmup 0 \
        --seed $SEED --overhead-release "June=$JUNE" --skip-build --output-dir "$o" "$@" )
    rc=$?
    SEQ=$((SEQ + 1)); cp "$o/metadata.txt" "$o/metadata-$(printf %02d $SEQ)-$(date +%H%M%S).txt" 2>/dev/null
    [ $rc = 0 ] || echo "harness rc=$rc: $o $*"
    return $rc
}
# The limit of samples per second of the kernel: the v3.3 of June samples the cache events, and the kernel lowers the limit by
# itself when the interrupts take long. The queue writes the value down every minute (queue/limit.tsv) and puts it back at the end.
samples() { cat /proc/sys/kernel/perf_event_max_sample_rate; }
over() { [ "$(date +%s)" -ge "$DEADLINE" ]; }
cost() { place; h "$OUT/cost" --stage overhead --env bare --reps "$1" || return 1; check_cost "$OUT/cost" $((20 * $1)); }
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
set_aside() {   # sets aside what does not count, so that the next pass repeats it in its round; says how many they were
    local d n=0      # only between two blocks: no run is going on here
    for d in "$OUT"/cost/overhead/*/*/*/rep*; do
        case "$d" in *failed*) continue ;; esac
        [ -d "$d" ] || continue
        cost_counts "$d" || { log "  again: $d"; mv "$d" "$d.failed-$(date +%H%M%S)"; n=$((n + 1)); }
    done
    ASIDE=$n
}
reads() {   # reads <run> <metric...>: the mean of one of them is above zero (the header does not have the column of the time)
    local d=$1; shift
    awk -v want="$*" '/^#/ { next } /^netp/ { k = split(want, q); for (i = 1; i <= NF; i++) col[$i] = i + 1; next }
        { for (j = 1; j <= k; j++) s[j] += $col[q[j]]; n++ }
        END { for (j = 1; j <= k; j++) { printf " %s=%.1f", q[j], n ? s[j] / n : 0; if (s[j] > 0) ok = 1 }; exit !ok }' "$d/profiler.tsv"
}
smoke() {   # about 10 minutes; each line "missing:" fails it
    local o=$OUT/smoke rc=0 v x load
    missing() { echo "  missing: $*"; rc=1; }
    PATH=${STRESS_NG_DIR:+$STRESS_NG_DIR:}$PATH stress-ng --version | grep -q ' 0\.17\.06 ' || { echo "no stress-ng 0.17.06 on the host"; return 1; }
    place
    local DUR=20
    [ ! -e "$o" ] || mv "$o" "$o-before-$(date +%d%H%M%S)"      # or else the harness would skip the runs of the try that failed
    h "$o" --stage overhead --env bare --reps 1 || rc=1
    check_cost "$o" 20 18 || rc=1
    [ "$(awk '$1 ~ /^v(2.1|3.3)(@June)?$/ { print $3 }' "$o/variants.manifest" | sort -u | grep -c '^[0-9a-f]\{64\}$')" = 4 ] || missing "four different binaries"
    for x in "ref_cpu cpu" "ref_stream mbw" "ref_disk blk" "ref_net netp nets"; do
        load=${x%% *}
        for v in v2.1 v2.1@June v3.3 v3.3@June; do
            # shellcheck disable=SC2086
            printf '  %-10s %-12s' "$load" "$v"; reads "$o/overhead/bare/$v/$load/rep1" ${x#* } || missing "a reading of $v on $load"; echo
        done
    done
    for x in "$o"/overhead/bare/*/*/rep1/throughput.tsv; do echo "$x $(awk '$1 == "bogo_ops_per_s_real" { print $2 }' "$x")"; done | sed "s#$o/overhead/bare/##"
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
    if [ -n "${LIMIT_AT_START:-}" ] && [ "$(samples)" != "$LIMIT_AT_START" ]; then
        log "limit of samples of the kernel: $(samples), put back to $LIMIT_AT_START"; echo "$LIMIT_AT_START" > /proc/sys/kernel/perf_event_max_sample_rate
    fi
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
[ -x "$JUNE/variants/v2.1-c-abi-cgroup/intp-c-abi-cgroup" ] && [ -x "$JUNE/variants/v3.3-ebpf-core-cgroup/intp-ebpf-core-cgroup" ] || { log "no binaries of June in $JUNE"; exit 2; }
[ "$(df --output=pcent /tmp | tail -1 | tr -dc 0-9)" -le 5 ] || { log "/tmp above 5 %: not going on"; exit 2; }
LIMIT_AT_START=$(samples); log "limit of samples of the kernel at the start: $LIMIT_AT_START per second"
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
mkdir -p "$OUT/cost"
over || rm -f "${OUT:?}/cost/STOP"      # of an earlier queue with another deadline
(   while ! over; do printf '%s\t%s\n' "$(date +%s)" "$(samples)" >> "$F/limit.tsv"; sleep 60; done; touch "$OUT/cost/STOP"; log "deadline: STOP in the output" ) &
DEADLINE_PID=$!
for next in "V6 cost 6" "V12 cost 12"; do
    read -r name f n <<< "$next"
    over && { log "the deadline has passed: $name does not start"; break; }
    set_aside
    step "$name" "$f" "$n"
done
set_aside
if ! over; then      # always: a block that ended early leaves runs without any directory, which nobody has counted
    log "last pass: $ASIDE runs did not count"
    step V12b cost 12
fi
exit 0
