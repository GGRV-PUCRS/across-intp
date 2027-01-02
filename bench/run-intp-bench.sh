#!/usr/bin/env bash
# -----------------------------------------------------------------------------
# run-intp-bench.sh -- Comprehensive IntP benchmark orchestrator.
#
# Reproduces the SBAC-PAD 2022 (Xavier & De Rose) experimental methodology
# across all seven IntP variants in this repository and across the three
# execution environments described in the dissertation Phase 3 plan
# (bare-metal, containerised, virtualised).
#
# Stages (each can be run in isolation via --stage NAME, multiple stages can
# be requested as a comma-separated list, default is "all"):
#
#   detect      Hardware capability detection + version manifest. Always run.
#   build       Build v2 / v3.1 / v3 binaries that are missing.
#   solo        SBAC-PAD "1-after-1" methodology -- single workload, no
#               co-runner. Reproduces Fig.3 (time series), Fig.4 (per-app bars),
#               Fig.5 (PCA + k-means).
#   pairwise    Antagonist + victim co-located -- ground truth for
#               cross-application interference, complementing Fig.8 of the
#               original paper. Captures both the profiler reading AND the victim's
#               throughput delta vs. its solo baseline.
#   overhead   Profiler runtime overhead (system-wide impact of running the
#               IntP profiler in real time on top of a deterministic workload).
#               Three layers of measurement, all on the same workload run with
#               and without each profiler attached:
#                 (A) workload throughput delta -- bogo ops/s parsed from
#                     stress-ng --metrics-brief.
#                 (B) profiler self-cost -- system-wide CPU jiffies delta from
#                     /proc/stat plus per-arm cgroup cpu.stat (when cgroup
#                     targeting is on).
#                 (C) Volpert-flavoured scheduler perturbation -- system-wide
#                     perf stat counts of context-switches, cpu-migrations and
#                     sched:sched_{wakeup,switch}, gated behind the
#                     --overhead-volpert flag.
#               Each rep shuffles the (ref x arm) order deterministically
#               from --seed so thermal/cache drift is averaged out across
#               reps. The first OVH_WARMUP seconds of every workload run are
#               head-start (profiler and gauges only sample the steady-state
#               window); both arms include the same warm-up so the delta
#               itself is unbiased.
#   timeseries  Long capture (default 10 min) per variant for a fixed mixed
#               workload, used for time-series figures.
#   report      Consolidate every run into TSVs ready for plot-intp-bench.py.
#
# All stages may be replayed inside containers or virtual machines via
# --env=bare,container,vm (default: bare). Environments with missing
# tooling are skipped and recorded in the run index; the script never lies
# about a result it could not produce.
#
# Designed for the Xeon Gold 5412U-class (Sapphire Rapids, 24C/48T,
# ~45 MB L3, 8 x DDR5-4800 ECC, 2 x 1.92 TB NVMe, 1 GbE) but does NOT assume
# specific device names -- everything is autodetected via shared/intp-detect.sh.
#
# Usage:
#   sudo ./run-intp-bench.sh                           # default full run
#   sudo ./run-intp-bench.sh --stage solo,report
#   sudo ./run-intp-bench.sh --variants v1,v2,v3 --env bare,container
#   sudo ./run-intp-bench.sh --duration 90 --reps 3
#   sudo ./run-intp-bench.sh --dry-run
#
# Output layout:
#   results/intp-bench-<ts>/
#       metadata.txt                # host/kernel/cpu/memory snapshot
#       capabilities.env            # eval'd output of intp-detect.sh
#       index.tsv                   # one row per (env,variant,stage,workload,rep)
#       <env>/<variant>/<stage>/<workload>/rep<R>/
#           profiler.tsv            # profiler output (7 metrics + ts)
#           groundtruth.tsv         # perf stat + resctrl + diskstat + netdev
#           workload.log            # workload stdout/err
#           run.json                # per-run metadata (durations, rc, samples)
# -----------------------------------------------------------------------------

set -euo pipefail

# -----------------------------------------------------------------------------
# 1. Paths and defaults
# -----------------------------------------------------------------------------

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
SHARED_DIR="$REPO_ROOT/shared"
DETECT_SH="$SHARED_DIR/intp-detect.sh"
RESCTRL_HELPER="$SHARED_DIR/intp-resctrl-helper.sh"

V0_STP="$REPO_ROOT/variants/v0-stap-2022/intp.stp"
V0_TEMPLATE="$REPO_ROOT/variants/v0-stap-2022/intp.stp.template"
V0_GENERATOR="$REPO_ROOT/variants/v0-stap-2022/generate-stp.sh"
V0_RECAL_STP="$REPO_ROOT/variants/v0-stap-2022/intp.recal.stp"
V0_1_STP="$REPO_ROOT/variants/v0.1-stap-nollc/intp-6.8.stp"
V0_2_TEMPLATE="$REPO_ROOT/variants/v0.2-legacy-intp-baseline/intp.stp.template"
V0_2_GENERATOR="$REPO_ROOT/variants/v0.2-legacy-intp-baseline/generate-stp.sh"
V0_2_RECAL_STP="$REPO_ROOT/variants/v0.2-legacy-intp-baseline/intp.recal.stp"
V0_2_HELPER="$REPO_ROOT/variants/v0.2-legacy-intp-baseline/intp-helper"
V1_STP="$REPO_ROOT/variants/v1-stap-nohelper/intp-resctrl.stp"
V1_1_STP="$REPO_ROOT/variants/v1.1-stap-modern/intp-v1.1.stp"
V1_1_HELPER="$REPO_ROOT/variants/v1.1-stap-modern/intp-helper"
V2_BIN="$REPO_ROOT/variants/v2-c-abi/intp-c-abi"
V2_1_BIN="$REPO_ROOT/variants/v2.1-c-abi-cgroup/intp-c-abi-cgroup"
V3_1_RUNNER="$REPO_ROOT/variants/v3.1-bpftrace/run-intp-bpftrace.sh"
V3_BIN="$REPO_ROOT/variants/v3-ebpf-ring/intp-ebpf-ring"
V3_2_BIN="$REPO_ROOT/variants/v3.2-ebpf-core/intp-ebpf-core"
V3_3_BIN="$REPO_ROOT/variants/v3.3-ebpf-core-cgroup/intp-ebpf-core-cgroup"

DEFAULT_STAGES="detect,build,solo,pairwise,overhead,timeseries,report"
DEFAULT_VARIANTS="v0,v0.1,v0.2,v1,v1.1,v2,v2.1,v3.1,v3,v3.2"
# Seven execution environments form three nested axes:
#   • where the WORKLOAD runs (host / container / VM)
#   • where the PROFILER runs (host-observer or in-guest)
#   • where the SUPPORTING STACK runs (HDFS+Spark on host vs in-container/VM)
#
#   bare              workload + profiler on host (HDFS + Spark on host)
#   container         workload in Docker, profiler on host (--pid=host)
#   container-podman  workload in rootful Podman (daemonless, OCI), profiler on
#                     host (--pid=host); host-visible cgroups => attributed like
#                     the docker env. No daemon to start or keep alive.
#   container-k8s     workload in a Kubernetes Pod (k3s), profiler on host; the
#                     DEEPEST cgroup nesting (kubepods.slice/.../cri-containerd-
#                     <id>.scope). Launcher resolves the in-pod stress-ng host
#                     PID via crictl; C17 self-resolves the deep cgroup. k3s is
#                     opt-in heavy (setup-host.sh --with-k8s) and DAEMON-FUL.
#   container-lxc     workload in an LXC/LXD (Incus) system container, profiler
#                     on host attached to the container CGROUP (the c-abi-cgroup
#                     path v2.1 / future v3.3 are built for); HDFS+Spark on host
#   container-guest   workload + profiler inside container (own PID namespace);
#                     HDFS + Spark still on host
#   container-full    workload + profiler + HDFS + Spark all inside one image
#                     (intp-full:latest); host-side HDFS/YARN MUST be paused
#                     via bench/deploy/host-services.sh pause
#   vm                workload in VM, profiler on host (measures qemu PID)
#   vm-guest          workload + profiler inside VM, results scp'd back;
#                     HDFS + Spark still on host
#   vm-full           workload + profiler + HDFS + Spark inside the VM;
#                     host-side HDFS/YARN MUST be paused
DEFAULT_ENVS="bare,container,vm"

STAGES_CSV="$DEFAULT_STAGES"
VARIANTS_CSV="$DEFAULT_VARIANTS"
ENVS_CSV="bare"   # bare only by default; user opts in to container/vm explicitly
WORKLOAD_FILTER=""
# Defaults are the SBAC-PAD campaign parameters (paper §IV): 12 reps, 90 s
# steady-state, 15 s warmup, 10 s cooldown, 600 s timeseries, 90 s overhead.
# run-big-batch.sh passes these explicitly; keeping them as the standalone
# defaults means a direct invocation reproduces the campaign setup.
DURATION=90
WARMUP=15
COOLDOWN=10
INTERVAL=1
REPS=12
TIMESERIES_DURATION=600
OVERHEAD_DURATION=90
# Head-start applied at the beginning of every overhead-stage workload run
# before any gauge starts sampling. Both baseline and with-profiler arms get
# the same head-start, so the steady-state delta is unbiased; the absolute
# bogo ops/s figure is conservative (averages over warm-up + steady-state).
OVH_WARMUP="${INTP_BENCH_OVH_WARMUP:-10}"
# Volpert-flavoured perf stat measurement (context-switches, cpu-migrations,
# sched:sched_{wakeup,switch}) is opt-in: it adds one perf process per arm.
OVERHEAD_VOLPERT=0
# Other releases of v2.1 and v3.3 in the overhead stage, as NAME=CHECKOUT (--overhead-release).
OVERHEAD_RELEASES=()
# A second cgroup that works during every run of the overhead stage, the runs without a
# profiler included (--overhead-second, D70): the CPU-bound neighbor of D63 in a cgroup of
# its own. `shared` puts it on the CPUs of the measured load, `apart` on CPU set B. It starts
# OVERHEAD_SECOND_LEAD seconds before the measured load and would run OVERHEAD_SECOND_TAIL
# seconds longer than it: the harness ends it when the measured load is over.
OVERHEAD_SECOND=""
OVERHEAD_SECOND_ARGS="--cpu 16 --cpu-method matrixprod"
OVERHEAD_SECOND_LEAD=3
OVERHEAD_SECOND_TAIL=60
# Seed for reproducible per-rep shuffle of (ref x arm) order. Empty -> filled
# from $(date +%s) at start; persisted to metadata.txt for replay.
RUN_SEED="${INTP_BENCH_SEED:-}"
DRY_RUN=0
SKIP_BUILD=0
ALLOW_V0_ON_NEW_KERNEL=0
OUTPUT_DIR=""
# --portable-metrics (C26 / DESIGN §10): a SEPARATE benchmark that captures the
# 8 portable and regime metrics (schedlat psi_mem membw_est psi_io schedthr steal
# psp idle_preempt) into
# portable.tsv (instead of profiler.tsv) and aggregates them, header-aware, into
# aggregate-portable-means.tsv. The canonical 7-metric capture is untouched;
# only v2.1 and v3.3 implement --portable-metrics, so pair this with
# `--variants v2.1,v3.3`. Analyze with bench/analyze-portable.py.
PORTABLE_METRICS=0
W5=0

CONTAINER_IMAGE="${INTP_BENCH_CONTAINER:-ubuntu:24.04}"
# Podman (rootful, daemonless) engine for the container-podman env. PODMAN_BIN
# is the client (`podman`); PODMAN_IMAGE mirrors CONTAINER_IMAGE. Run as root
# (the harness runs as root) podman places containers in HOST-VISIBLE cgroup v2
# cgroups, so the host-side profiler attributes them exactly like docker.
PODMAN_BIN="${INTP_BENCH_PODMAN_BIN:-podman}"
PODMAN_IMAGE="${INTP_BENCH_PODMAN_IMAGE:-ubuntu:24.04}"
# Kubernetes (k3s) engine for the container-k8s env. KUBECTL is the API client
# (`kubectl`; on a k3s-only host `k3s kubectl` works as a fallback). CRICTL is
# the CRI client (`crictl`, bundled with k3s) used to resolve the in-pod
# stress-ng host-PID-namespace PID via `crictl inspect .info.pid`. K8S_IMAGE is
# the pod image; K8S_NS the namespace. This is the DEEPEST cgroup nesting
# (kubepods.slice/kubepods-<qos>.slice/kubepods-<qos>-pod<uid>.slice/
# cri-containerd-<id>.scope) -- C17's resolve_pid_cgroup() reads /proc/<pid>/
# cgroup so it self-resolves that deep path from the returned PID exactly as it
# does for docker/podman. k3s is opt-in heavy (see setup-host.sh --with-k8s);
# never installed by default.
KUBECTL="${INTP_BENCH_KUBECTL:-kubectl}"
CRICTL="${INTP_BENCH_CRICTL:-crictl}"
K8S_IMAGE="${INTP_BENCH_K8S_IMAGE:-docker.io/library/ubuntu:24.04}"
K8S_NS="${INTP_BENCH_K8S_NS:-intp-bench}"
# LXC/LXD (Incus) engine for the container-lxc env. Prefer incus (the modern,
# apt-installable LXD continuation) over the /usr/sbin/lxc LXD-snap shim: on
# Ubuntu 24.04 LXD is snap-only/bloated and frequently uninitialized (empty
# storage pool => instance creation fails "No root device could be found"),
# while incus ships via apt with the same client CLI. incus uses the 'images:'
# remote (LXD's 'ubuntu:' alias is absent), so pick the matching image. The
# launcher resolves the workload cgroup from /proc/<initpid>/cgroup, so it is
# agnostic to the engine's cgroup layout (lxc.payload.* etc.). Override with
# INTP_BENCH_LXC_BIN / INTP_BENCH_LXC_IMAGE.
# Resolve the engine FIRST (explicit override > prefer incus > lxc), THEN pick the
# default image off the RESOLVED engine, so an explicit INTP_BENCH_LXC_BIN=incus
# (without INTP_BENCH_LXC_IMAGE) still gets incus's 'images:' remote rather than
# LXD's absent 'ubuntu:' alias (which would fail to resolve).
if [ -n "${INTP_BENCH_LXC_BIN:-}" ]; then
    LXC_BIN="$INTP_BENCH_LXC_BIN"
elif command -v incus >/dev/null 2>&1; then
    LXC_BIN="incus"
else
    LXC_BIN="lxc"
fi
case "$LXC_BIN" in
    *incus*) LXC_IMAGE="${INTP_BENCH_LXC_IMAGE:-images:ubuntu/24.04}" ;;
    *)       LXC_IMAGE="${INTP_BENCH_LXC_IMAGE:-ubuntu:24.04}" ;;
esac
VM_IMAGE="${INTP_BENCH_VM_IMAGE:-}"           # qcow2 path, optional
# VM_CPUS / VM_MEM remain back-compat knobs; if unset they inherit
# BENCH_CPUS / BENCH_MEM (computed by _compute_default_resources). The
# env-var-defaulting form below preserves explicit overrides from the
# operator (INTP_BENCH_VM_CPUS=...) without trampling the cross-env
# parity values for the bare/container envs.
VM_MEM="${INTP_BENCH_VM_MEM:-}"
VM_CPUS="${INTP_BENCH_VM_CPUS:-}"
# Cross-env resource parity knobs. Defaults intentionally leave
# ~1/3 of host resources for the profiler, kernel, qemu/docker
# daemons, and IO buffers. Override per campaign as needed; the
# computed values flow into bare cgroups, container --cpus/--memory,
# and qemu -smp/-m so the three envs see the same theoretical
# resource pool.
BENCH_CPUS="${INTP_BENCH_CPUS:-}"     # vCPU count (all envs)
BENCH_MEM="${INTP_BENCH_MEM:-}"       # memory size, e.g. 192G (all envs)
# Where stressors write their files, the filesystem it must be on, and the swap
# limit next to BENCH_MEM; see "Work directory and swap" below and C43.
WORKDIR_HOST="${INTP_BENCH_WORKDIR:-}"         # default <output-dir>/.workdir; "engine" = each engine's own storage
WORKDIR_FS="${INTP_BENCH_WORKDIR_FS:-ext4}"    # required filesystem type of the work directory; "any" accepts any
SWAP_PARITY="${INTP_BENCH_SWAP_PARITY:-1}"     # 1: swap limit = BENCH_MEM in every engine; 0: each engine's default
WORKDIR_FSTYPE=""
WORKDIR_SOURCE=""
# All-in-one image for env=container-full / vm-full (HDFS+Spark+IntP baked).
# Built via bench/deploy/build-full-image.sh.
INTP_FULL_IMAGE="${INTP_BENCH_FULL_IMAGE:-intp-full:latest}"
INTP_FULL_VM_IMAGE="${INTP_BENCH_FULL_VM_IMAGE:-}"  # qcow2 with full stack baked
# v2/v3 PID filtering against launcher PID tends to miss child workers and
# softirq-context activity; default to system-wide for representative samples.
V_USE_PID_FILTER="${INTP_BENCH_V_PID_FILTER:-0}"
# Run bare-metal workloads inside a dedicated cgroup and point v2/v3 to it.
# This improves attribution for child workers and resctrl-backed metrics.
USE_CGROUP_TARGETING="${INTP_BENCH_USE_CGROUP_TARGETING:-1}"
# Pin the CPU governor to 'performance' for every run by default -- frequency
# scaling is a top source of cross-rep variance, and run-hibench-subset.sh
# already does this unconditionally. setup_cpu_env saves the original
# governors and restore_cpu_env puts them back on exit. Set
# INTP_BENCH_SET_CPU_GOVERNOR=0 to disable on the rare Intel pstate host where
# sysfs governor writes can stall under load / RCU pressure.
SET_CPU_GOVERNOR="${INTP_BENCH_SET_CPU_GOVERNOR:-1}"
# Highest clock of the CPUs for the runs, in kHz. Empty = turbo as the host has
# it, as in every published campaign. With turbo, the clock falls as more CPUs
# become busy, so a load alone and next to an aggressor differ in the clock
# too. A limit that the processor keeps with all CPUs busy, such as its base
# clock, removes that difference (DECISIONS.md D56). Put back on exit.
CPU_MAX_KHZ="${INTP_BENCH_CPU_MAX_KHZ:-}"
case "$CPU_MAX_KHZ" in *[!0-9]*) echo "INTP_BENCH_CPU_MAX_KHZ must be a number of kHz (got '$CPU_MAX_KHZ')" >&2; exit 2 ;; esac
WAIT_TIMEOUT_S="${INTP_BENCH_WAIT_TIMEOUT_S:-45}"
SYSTEMTAP_READ_TIMEOUT_S="${INTP_BENCH_SYSTEMTAP_READ_TIMEOUT_S:-2}"
# Memory-bandwidth ceiling (bytes/sec) handed to every variant that reads mbw,
# so they normalise it on one scale: to the binaries (v2, v2.1, v3, v3.1, v3.2,
# v3.3) via --mem-bw-max-bps, and to the SystemTap variants (v0, v0.2, v1.1)
# via intp-detect.sh (preflight_mem_bw_ceiling). Empty = derive from
# capabilities.env / shared/intp-detect.sh at first use
# (resolve_mem_bw_max_bps). The binaries do
# NOT convert units: --mem-bw-max-bps is bytes/sec while intp-detect.sh reports
# INTP_MEM_BW_MBPS in MB/s, so the ×1e6 conversion is done here, in the script.
MEM_BW_MAX_BPS="${INTP_BENCH_MEM_BW_MAX_BPS:-}"
if [ -n "$MEM_BW_MAX_BPS" ] && ! [ "$MEM_BW_MAX_BPS" -ge 1000000000 ] 2>/dev/null; then
    echo "INTP_BENCH_MEM_BW_MAX_BPS takes bytes per second, 1000000000 or more (got '$MEM_BW_MAX_BPS')" >&2; exit 2
fi
NIC_SPEED_BPS="${INTP_BENCH_NIC_SPEED_BPS:-}"
_MEM_BW_MAX_BPS_RESOLVED=""
_MEM_BW_SOURCE=""
# Set to 1 to accept intp-detect.sh's placeholder ceiling (INTP_MEM_BW_FALLBACK=1)
# instead of aborting. Only for smoke tests: absolute mbw values are then wrong.
ALLOW_MBW_FALLBACK="${INTP_BENCH_ALLOW_MBW_FALLBACK:-0}"
# cpu normalization for the c-abi-cgroup variants (v2.1, v3.3): 'online' keeps
# the canonical IntP divisor (interval x online CPUs, all published campaigns);
# 'cgroup' divides by the target cgroup's CPU capacity (cpuset.cpus.effective
# capped by cpu.max). Only passed to the binaries when != online, so default
# command lines are unchanged.
CPU_NORM="${INTP_BENCH_CPU_NORM:-online}"
case "$CPU_NORM" in online|cgroup) ;; *) echo "INTP_BENCH_CPU_NORM must be online or cgroup (got '$CPU_NORM')" >&2; exit 2 ;; esac

ACTIVE_RESCTRL_HELPER=0
CURRENT_WORKLOAD_CGROUP=""
# Set to the host tap interface name (intp-tap-<name>) while a VM workload is
# running under the optional tap-netdev path (INTP_BENCH_VM_TAP=1). Empty when
# the default SLIRP user-net is in use, in which case v3.3/v2.1 VM netp degrades
# to a system-wide observation.
CURRENT_VM_TAP_IFACE=""
# V1-specific: count stap runs and do a deep kernel-module cleanup every N
# runs to prevent stap_ module accumulation from draining the systemd DBus
# session budget (pam_systemd creates a scope per SSH login; if stap_ modules
# keep the previous session scope alive, DBus object counts grow unboundedly
# over a long campaign and eventually stall all new logins).
V3_RUN_COUNT=0
V3_DEEP_CLEANUP_EVERY="${INTP_BENCH_V3_DEEP_CLEANUP_EVERY:-5}"
# V0 (legacy classic stap) is at least as fragile as V1 — module accumulation
# and stapio orphans destabilise systemd-logind faster on 5.15 GA. Default to
# the periodic deep pause every rep (override with INTP_BENCH_V0_DEEP_CLEANUP_EVERY).
V0_RUN_COUNT=0
V0_DEEP_CLEANUP_EVERY="${INTP_BENCH_V0_DEEP_CLEANUP_EVERY:-1}"
_ORIG_GOVERNORS=""
_ORIG_MAX_KHZ=""
_ORIG_AUTOGROUP=""
_ORIG_THROTTLE=""

# -----------------------------------------------------------------------------
# 2. Workload matrix -- 15 workloads aligned with SBAC-PAD Table II.
#
# Format: id|category|stress-ng args
#
# Workers are sized for 24 physical cores. Stream and matrix workers are
# capped at 12 because each saturates a memory channel; cache_l3 and
# cpu_compute are scaled to 24 to drive full LLC and core pressure.
# -----------------------------------------------------------------------------

WORKLOADS=(
    "app01_ml_llc|LLC|--cache 24 --cache-level 3"
    "app02_ml_llc|LLC|--l1cache 24 --cache 12"
    "app03_ml_llc|LLC|--matrix 12 --matrix-size 1024"
    "app04_streaming|LLC/memory|--stream 12 --stream-madvise hugepage"
    "app05_streaming|LLC/memory|--stream 8 --vm 4 --vm-bytes 16G"
    "app06_ordering|memory|--qsort 16 --qsort-size 1048576"
    "app07_ordering|memory|--malloc 8 --malloc-bytes 16G"
    "app08_classification|CPU/memory|--vecmath 12 --vm 4 --vm-bytes 8G"
    "app09_classification|CPU/memory|--cpu 12 --cpu-method fft --vm 4 --vm-bytes 16G"
    "app10_search|CPU|--cpu 24 --cpu-method matrixprod"
    "app11_sort_net|network|--sock 16 --sock-port 23420"
    "app12_sort_net|network|--udp 16 --udp-port 23430"
    "app13_query_scan|disk|--hdd 8 --hdd-bytes 4G --hdd-write-size 1M"
    "app14_query_join|disk|--hdd 8 --hdd-bytes 2G --hdd-write-size 4K"
    "app15_query_merge|disk|--iomix 8 --iomix-bytes 2G"

    # ── scheduling-regime + memory-pressure profiles (C32): exercise the new
    #    dimensions of the 15-metric extended set that the resource-class spine
    #    under-drives. app16 OVERSUBSCRIBES the cores (96 >> 48 logical) so tasks
    #    are forced off while runnable -> psp / schedlat / idle_preempt fire in
    #    SOLO (not only under W5 colocation). app17 sustains a large anon
    #    footprint -> psi_mem reclaim WHEN run under a cgroup memory cap
    #    (container / colocation legs); ~0 uncapped on a 256G host (expected).
    "app16_cpu_oversub|CPU/sched|--cpu 96 --cpu-method matrixprod"
    "app17_mem_pressure|memory/psi|--vm 8 --vm-bytes 4G --vm-keep --vm-method all"

    # ── veth-routed network workloads (require setup-netns-pair.sh active) ──
    # Args format: VETH:<proto>:<port>:<extra iperf3 client args>
    # The launcher starts iperf3 server inside netns intp-net (10.42.0.2:<port>,
    # -1 = auto-exit on first client disconnect), then runs iperf3 client on
    # the host targeting 10.42.0.2. Traffic crosses intp-veth-h, generating
    # nonzero netp/nets in V2/V3/V3.1 (which filter `lo` but not `intp-veth-h`).
    "app11b_tcp_veth|network|VETH:tcp:23420:-P 16"
    "app12b_udp_veth|network|VETH:udp:23430:-P 16 -b 0"

    # ── Tier-B real-world: Redis key-value store (C32). Profiled = redis-server
    #    (the victim whose 15-metric fingerprint we measure); load = redis-benchmark
    #    driving it continuously (the noisy client, NOT profiled). apt-native on
    #    bare/container/vm-guest (no docker), so it runs in all three deployment
    #    classes. Exercises schedlat/psp/idle_preempt (request-driven wakeups +
    #    preemption) + netp/nets + cpu -- the IADA latency-sensitive narrative.
    #    Deps auto-provisioned by bench/setup/setup-redis-workload.sh.
    #    Format: REDIS:<port>:<redis-benchmark extra args>.
    "app18_redis_kv|kv-store|REDIS:7000:-c 50 -d 64 -t get,set,incr -P 8"

    # ── Tier-B CloudSuite subset + Tier-C DeathStarBench (C32/C33). Compose-
    #    based multi-container suites: the WHOLE app is profiled as one cgroup
    #    subtree (parent slice/dir injected via a generated override), the load
    #    generator runs unprofiled on the host third (CPUSET_C). 3 deployment
    #    classes only (bare = compose-on-host, container, vm-guest); driver
    #    dirs under bench/workloads/compose/, deps provisioned by
    #    bench/setup/setup-{cloudsuite,dsb}-workload.sh.
    #    Format: COMPOSE:<suite-dir>:<load-profile>:<extra load args>.
    "app19_cs_datacaching|kv-cache|COMPOSE:cloudsuite-data-caching:default:"
    "app20_cs_websearch|search|COMPOSE:cloudsuite-web-search:default:"
    "app21_cs_imanalytics|analytics|COMPOSE:cloudsuite-in-memory-analytics:batch:"
    "app22_dsb_socialnet|microservice|COMPOSE:dsb-social-network:mixed-workload:-t 8 -c 256 -R 4000"
)

# Pairwise victim+antagonist pairs (id|victim_args|antagonist_args|expected_pressure)
# Victim is the lighter workload whose throughput we measure; antagonist
# saturates a specific resource so we can compute the resulting interference.
PAIRWISE=(
    "cpu_v_cache|--cpu 8 --cpu-method matrixprod|--cache 16 --cache-level 3|llc"
    "stream_v_stream|--stream 6|--stream 12|mbw"
    "disk_v_disk|--hdd 4 --hdd-bytes 2G --hdd-write-size 4K|--hdd 12 --hdd-bytes 4G --hdd-write-size 1M|blk"
    "net_v_net|--sock 8 --sock-port 23440|--sock 16 --sock-port 23450|netp"
    "cpu_v_mixed|--cpu 4 --cpu-method matrixprod|--cpu 8 --vm 4 --vm-bytes 16G --hdd 4 --hdd-bytes 2G|mixed"

    # Veth-routed pairwise: victim and antagonist hit different ports so they
    # coexist on the same veth without colliding. Both produce real NIC-side
    # traffic the V2+ probes can observe.
    "tcp_v_tcp_veth|VETH:tcp:23440:-P 8|VETH:tcp:23441:-P 16|netp"
)

# W5 colocation matrix (C29, --w5). Each spine VICTIM is co-located with the
# app05_streaming MEM-BANDWIDTH aggressor (the universal noisy neighbour). The
# pair id is `<victim_wl>__vs__<aggressor>` and the victim_args are IDENTICAL to
# that victim's solo WORKLOADS entry, so analyze-cross-deployment.py --w5 pairs
# pairwise/<id> against solo/<victim_wl> and reports victim-delta = pairwise-solo
# per metric (schedlat/psi_*/membw_est = primary contention signals). Run with
# `--w5 --stages pairwise --env bare,container,vm-guest` (portable metrics auto-on).
W5_PAIRWISE=(
    "app01_ml_llc__vs__app05_membw|--cache 24 --cache-level 3|--stream 8 --vm 4 --vm-bytes 16G|mbw"
    "app07_ordering__vs__app05_membw|--malloc 8 --malloc-bytes 16G|--stream 8 --vm 4 --vm-bytes 16G|mbw"
    "app10_search__vs__app05_membw|--cpu 24 --cpu-method matrixprod|--stream 8 --vm 4 --vm-bytes 16G|mbw"
    "app11_sort_net__vs__app05_membw|--sock 16 --sock-port 23420|--stream 8 --vm 4 --vm-bytes 16G|mbw"
    "app13_query_scan__vs__app05_membw|--hdd 8 --hdd-bytes 4G --hdd-write-size 1M|--stream 8 --vm 4 --vm-bytes 16G|mbw"
)

# Neighbor campaign (--stage neighbors, DECISIONS.md D63): every victim of W5 runs
# alone and next to neighbors that differ in what they share with it. `none` starts
# nothing, `idle` a second VM that runs only its kernel, `cpu` keeps all CPUs of its
# set busy and hardly uses cache or memory, and the last three use memory bandwidth in
# three steps, up to the aggressor of W5. The app07 of W5 fills the memory of a guest,
# whose kernel then kills its workers. The one here makes the same allocations and keeps
# an eighth as many of them (--malloc-max; the default is 65536 per worker): 16 GB in all.
NEIGHBOR_VICTIMS=(
    "app01_ml_llc|--cache 24 --cache-level 3"
    "app07_ordering|--malloc 8 --malloc-bytes 16G --malloc-max 8192"
    "app10_search|--cpu 24 --cpu-method matrixprod"
    "app11_sort_net|--sock 16 --sock-port 23420"
    "app13_query_scan|--hdd 8 --hdd-bytes 4G --hdd-write-size 1M"
)
NEIGHBORS=(
    "none|NONE"
    "idle|IDLE"
    "cpu|--cpu 16 --cpu-method matrixprod"
    "membw1|--stream 1"
    "membw3|--stream 3"
    "app05_membw|--stream 8 --vm 4 --vm-bytes 16G"
)
# Neighbors that run only when --workloads names their pair (D78), so that the stage without
# --workloads stays the design of D63: one that writes to the disk (the load of app13) and one
# that sends data over its own loopback (the load of app11, on other ports).
NEIGHBORS_BY_NAME=(
    "app13_disk|--hdd 8 --hdd-bytes 4G --hdd-write-size 1M"
    "app11_net|--sock 16 --sock-port 23520"
)

# Reference workloads for overhead measurement. These are deterministic, time-
# bounded, and produce a "throughput" number (op rate or MB/s) we can compare
# with vs. without the profiler attached.
OVERHEAD_REFS=(
    "ref_cpu|--cpu 24 --cpu-method matrixprod --metrics-brief"
    "ref_stream|--stream 12 --stream-madvise hugepage --metrics-brief"
    "ref_disk|--hdd 8 --hdd-bytes 1G --hdd-write-size 1M --metrics-brief"
    "ref_net|--sock 16 --sock-port 23420 --metrics-brief"
)

# -----------------------------------------------------------------------------
# 3. Logging helpers
# -----------------------------------------------------------------------------

log()  { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*"; }
warn() { log "WARN: $*" >&2; }
die()  { log "FATAL: $*" >&2; exit 1; }

run_or_dry() {
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: $*"
    else
        "$@"
    fi
}

wait_pid_timeout() {
    # $1 pid, $2 timeout_s, $3 label
    local pid="$1" timeout_s="$2" label="${3:-process}"
    [ "$DRY_RUN" -eq 1 ] && return 0
    case "$pid" in
        ''|0|*[!0-9]*) return 0 ;;
    esac

    local end=$((SECONDS + timeout_s))
    while kill -0 "$pid" 2>/dev/null; do
        if [ "$SECONDS" -ge "$end" ]; then
            warn "[$label] timeout waiting for pid=$pid after ${timeout_s}s"
            return 1
        fi
        sleep 1
    done
    wait "$pid" 2>/dev/null || true
    return 0
}

terminate_pid_gracefully() {
    # $1 pid, $2 label
    local pid="$1" label="${2:-process}"
    [ "$DRY_RUN" -eq 1 ] && return 0
    case "$pid" in
        ''|0|*[!0-9]*) return 0 ;;
    esac

    kill -TERM "$pid" 2>/dev/null || true
    if wait_pid_timeout "$pid" "$WAIT_TIMEOUT_S" "$label/term"; then
        return 0
    fi

    warn "[$label] escalating to SIGKILL pid=$pid"
    kill -KILL "$pid" 2>/dev/null || true
    if wait_pid_timeout "$pid" 10 "$label/kill"; then
        return 2
    fi

    warn "[$label] could not reap pid=$pid after SIGKILL"
    return 3
}

# -----------------------------------------------------------------------------
# 4. CLI parsing
# -----------------------------------------------------------------------------

usage() {
    cat <<EOF
Usage: sudo $0 [options]

Stages (--stage CSV, default: $DEFAULT_STAGES):
  detect, build, solo, pairwise, neighbors, overhead, timeseries, report
  (neighbors, D63: the W5 victims alone and next to neighbors of several kinds, in
  random rounds; needs --portable-metrics, and --seed to resume. A file named STOP in
  the output directory ends it after the round that is running)

Selection:
  --variants CSV           Variants to run (default: $DEFAULT_VARIANTS)
  --env CSV                Execution environments (default: bare;
                           allowed: bare,container,container-podman,container-k8s,container-lxc,vm,...)
  --workloads CSV          Workload IDs (default: all)

Timing:
  --duration SECONDS       Per-workload sampling duration (default: $DURATION)
  --warmup SECONDS         Warmup before sampling (default: $WARMUP)
  --cooldown SECONDS       Cooldown between runs (default: $COOLDOWN)
  --interval SECONDS       Sampling interval, fractional allowed e.g. 0.5 (default: $INTERVAL)
  --reps N                 Repetitions per (env,variant,workload) (default: $REPS)
  --timeseries-duration S  Long-trace duration (default: $TIMESERIES_DURATION)
  --overhead-duration S    Overhead-microbench steady-state window (default: $OVERHEAD_DURATION)
  --overhead-warmup S      Head-start before sampling (default: $OVH_WARMUP)
  --overhead-volpert       Enable Volpert-flavoured perf stat (context-switches,
                           cpu-migrations, sched:sched_{wakeup,switch}) per arm
  --overhead-release N=DIR Measure in the same rounds v2.1 and v3.3 of the release N, whose
                           built checkout is DIR (arms v2.1@N and v3.3@N; not in a VM)
  --overhead-second WHERE  A second cgroup with a CPU-bound load works during every run of the
                           stage: 'shared' on the CPUs of the measured load (in a guest, a
                           second cgroup of the guest), 'apart' on CPU set B (not in a VM)
  --seed N                 Seed for per-rep shuffle of (ref x arm) order
                           (default: \$INTP_BENCH_SEED or wall clock)

Other:
  --output-dir DIR         Override output dir
  --container-image IMG    Container image (default: $CONTAINER_IMAGE)
  --vm-image PATH          qcow2 image for VM env (required when env=vm)
  --vm-mem SIZE            VM memory (default: inherits --bench-mem)
  --vm-cpus N              VM CPU count (default: inherits --bench-cpus)
  --bench-cpus N           Parity knob: vCPUs visible to bare (cgroup cpu.max),
                           container (--cpus), and VM (-smp). Defaults to
                           floor(nproc * 2/3). Honors INTP_BENCH_CPUS env.
  --bench-mem SIZE         Parity knob: memory cap for bare (cgroup memory.max),
                           container (--memory), and VM (-m). Defaults to
                           floor(MemTotal * 2/3). Honors INTP_BENCH_MEM env.
                           Swap is capped at the same size in every engine
                           (docker's default); INTP_BENCH_SWAP_PARITY=0 leaves
                           each engine's own swap policy (C43).
    env INTP_BENCH_WORKDIR=DIR   Where stressors write their files, in every env:
                           one host directory (default <output-dir>/.workdir),
                           bind-mounted into containers at /intp-work, a fresh
                           subdirectory per run. "engine" keeps each engine's own
                           storage (overlay, storage pool) to study storage drivers.
    env INTP_BENCH_WORKDIR_FS=TYPE
                           Filesystem the work directory must be on (default
                           ext4; "any" accepts any). The preflight stops otherwise:
                           ext4 and btrfs give a file-writing stressor opposite
                           disk/memory profiles (C43). run.json records both.
    env INTP_BENCH_SET_CPU_GOVERNOR=0
                                                    Disable governor pinning (default: on -> 'performance')
    env INTP_BENCH_VM_PACKAGES=0
                           The image of vm-guest has stress-ng and sshd: the guest
                           fetches no list of packages when it boots, and upgrades
                           nothing while it runs (D63).
    env INTP_BENCH_MEMS=NODES
                           Memory nodes of the loads on bare metal, in Docker and
                           in Podman (default: all of the host). With the CPUs of
                           one socket, give its node (D63).
  --skip-build             Do not auto-build missing variants
  --allow-v0               Allow V0 on kernel >= 4.14 (it does not compile there)
  --portable-metrics       SEPARATE VM-portable benchmark (C26): capture the 6
                           portable metrics (schedlat psi_mem membw_est psi_io
                           schedthr steal) into portable.tsv + aggregate-portable-
                           means.tsv. Canonical 7-metric capture untouched. Only
                           v2.1 / v3.3 implement it -> use --variants v2.1,v3.3.
                           Analyze with bench/analyze-portable.py.
  --w5                     W5 colocation campaign (C29): replace the pairwise matrix
                           with each spine victim co-located against the app05_streaming
                           mem-bandwidth aggressor (pairs <victim>__vs__app05_membw);
                           implies --portable-metrics. Run into the SOLO campaign dir
                           with '--w5 --stages pairwise --env bare,container,vm-guest
                           --variants v2.1,v3.3'. Analyze with
                           bench/analyze-cross-deployment.py --w5 (victim-delta vs solo).
  --dry-run                Print actions without executing
  -h, --help               Show this help

Examples:
  sudo $0
  sudo $0 --stage solo,report --variants v2,v3.1,v3
  sudo $0 --env bare,container --workloads app01_ml_llc,app10_search
  sudo $0 --stage overhead --reps 5
  sudo $0 --portable-metrics --variants v2.1,v3.3 --env bare,container,vm-guest \\
          --stage solo,report
EOF
}

split_csv() {
    local csv="$1"
    local -n out_ref="$2"
    local IFS_BAK="$IFS"
    IFS=',' read -r -a out_ref <<< "$csv"
    IFS="$IFS_BAK"
}

validate_positive_int() {
    local name="$1" value="$2"
    case "$value" in
        ''|*[!0-9]*)
            die "Invalid --$name value: '$value' (must be a positive integer, e.g. --$name 30)"
            ;;
        0)
            die "Invalid --$name value: '$value' (must be >= 1)"
            ;;
    esac
}

# Like validate_positive_int but accepts a positive DECIMAL (e.g. 0.1, 0.25, 1.5)
# as well as integers. Used for --interval so the cadence sweep can request
# sub-second sampling; the profiler binaries take a fractional interval_sec, and
# sleep / the ms conversion both handle floats.
validate_positive_number() {
    local name="$1" value="$2"
    awk -v v="$value" 'BEGIN { if (v ~ /^[0-9]+(\.[0-9]+)?$/ && v+0 > 0) exit 0; exit 1 }' \
        || die "Invalid --$name value: '$value' (must be a positive number, e.g. --$name 0.5 or 30)"
}

parse_args() {
    while [ $# -gt 0 ]; do
        case "$1" in
            --stage|--stages)        STAGES_CSV="$2"; shift 2 ;;
            --variants)              VARIANTS_CSV="$2"; shift 2 ;;
            --env|--envs)            ENVS_CSV="$2"; shift 2 ;;
            --workloads)             WORKLOAD_FILTER="$2"; shift 2 ;;
            --duration)              DURATION="$2"; shift 2 ;;
            --warmup)                WARMUP="$2"; shift 2 ;;
            --cooldown)              COOLDOWN="$2"; shift 2 ;;
            --interval)              INTERVAL="$2"; shift 2 ;;
            --reps)                  REPS="$2"; shift 2 ;;
            --timeseries-duration)   TIMESERIES_DURATION="$2"; shift 2 ;;
            --overhead-duration)     OVERHEAD_DURATION="$2"; shift 2 ;;
            --overhead-warmup)       OVH_WARMUP="$2"; shift 2 ;;
            --overhead-volpert)      OVERHEAD_VOLPERT=1; shift ;;
            --overhead-release)      OVERHEAD_RELEASES+=("$2"); shift 2 ;;
            --overhead-second)       OVERHEAD_SECOND="$2"; shift 2 ;;
            --seed)                  RUN_SEED="$2"; shift 2 ;;
            --output-dir)            OUTPUT_DIR="$2"; shift 2 ;;
            --container-image)       CONTAINER_IMAGE="$2"; shift 2 ;;
            --vm-image)              VM_IMAGE="$2"; shift 2 ;;
            --vm-mem)                VM_MEM="$2"; shift 2 ;;
            --vm-cpus)               VM_CPUS="$2"; shift 2 ;;
            --bench-cpus)            BENCH_CPUS="$2"; shift 2 ;;
            --bench-mem)             BENCH_MEM="$2"; shift 2 ;;
            --skip-build)            SKIP_BUILD=1; shift ;;
            --allow-v0)              ALLOW_V0_ON_NEW_KERNEL=1; shift ;;
            --portable-metrics)      PORTABLE_METRICS=1; shift ;;
            --w5)                    W5=1; PORTABLE_METRICS=1; shift ;;
            --dry-run)               DRY_RUN=1; shift ;;
            -h|--help)               usage; exit 0 ;;
            *) die "Unknown option: $1" ;;
        esac
    done

    if [ "$W5" = "1" ]; then
        PAIRWISE=( "${W5_PAIRWISE[@]}" )
        log "W5 colocation mode: ${#PAIRWISE[@]} victim-vs-aggressor pairs (mem-bandwidth neighbour), portable metrics ON"
    fi

    validate_positive_int duration "$DURATION"
    validate_positive_int warmup "$WARMUP"
    validate_positive_int cooldown "$COOLDOWN"
    validate_positive_number interval "$INTERVAL"
    validate_positive_int reps "$REPS"
    validate_positive_int timeseries-duration "$TIMESERIES_DURATION"
    validate_positive_int overhead-duration "$OVERHEAD_DURATION"
    case "$OVH_WARMUP" in
        ''|*[!0-9]*) die "Invalid --overhead-warmup value: '$OVH_WARMUP' (non-negative integer)" ;;
    esac
    # VM_CPUS may be empty here; it is resolved to BENCH_CPUS by
    # _compute_default_resources before any launcher reads it. Validate the
    # explicit-override path only.
    if [ -n "$VM_CPUS" ]; then validate_positive_int vm-cpus "$VM_CPUS"; fi
    if [ -n "$BENCH_CPUS" ]; then validate_positive_int bench-cpus "$BENCH_CPUS"; fi
    if [ -z "$RUN_SEED" ]; then RUN_SEED="$(date +%s)"; fi
    case "$RUN_SEED" in
        ''|*[!0-9]*) die "Invalid --seed value: '$RUN_SEED' (must be a non-negative integer)" ;;
    esac

    split_csv "$STAGES_CSV" STAGES
    split_csv "$VARIANTS_CSV" VARIANTS
    split_csv "$ENVS_CSV" ENVS
    if [ -n "$WORKLOAD_FILTER" ]; then
        split_csv "$WORKLOAD_FILTER" WORKLOAD_NAMES
    else
        WORKLOAD_NAMES=()
    fi
    check_overhead_releases
    check_overhead_second
}

# The binary of a variant (v2.1 or v3.3) in the checkout of another release.
release_bin() {
    case "$2" in
        v2.1) echo "$1/variants/v2.1-c-abi-cgroup/intp-c-abi-cgroup" ;;
        v3.3) echo "$1/variants/v3.3-ebpf-core-cgroup/intp-ebpf-core-cgroup" ;;
    esac
}

check_overhead_releases() {
    local rel v bin
    for rel in "${OVERHEAD_RELEASES[@]}"; do
        [[ "$rel" =~ ^[A-Za-z0-9._-]+=/ ]] || die "--overhead-release wants NAME=/PATH, not '$rel'"
        case ",$ENVS_CSV," in *,vm*) die "--overhead-release: a guest gets the checkout of this harness only" ;; esac
        for v in v2.1 v3.3; do
            bin=$(release_bin "${rel#*=}" "$v")
            ! variant_selected "$v" || [ -x "$bin" ] || die "--overhead-release: no binary at $bin"
        done
    done
}

# --overhead-second: where the second cgroup can be, and in which environments the harness
# knows how to start it, to see that it still runs and to end it.
check_overhead_second() {
    local e
    case "$OVERHEAD_SECOND" in
        "") return 0 ;;
        shared) ;;
        apart) case ",$ENVS_CSV," in *,vm*) die "--overhead-second apart: a guest has no CPUs apart from those of its load" ;; esac ;;
        *) die "--overhead-second wants shared or apart, not '$OVERHEAD_SECOND'" ;;
    esac
    for e in ${ENVS_CSV//,/ }; do
        case "$e" in
            bare) [ "$USE_CGROUP_TARGETING" = 1 ] || die "--overhead-second: on bare metal the loads need cgroups of their own (INTP_BENCH_USE_CGROUP_TARGETING=1)" ;;
            container|vm-guest) ;;
            *) die "--overhead-second: only in bare, container and vm-guest, not in '$e'" ;;
        esac
    done
}

stage_enabled() {
    local s
    for s in "${STAGES[@]}"; do
        [ "$s" = "$1" ] && return 0
        [ "$s" = "all" ] && return 0
    done
    return 1
}

variant_selected() {
    local v
    for v in "${VARIANTS[@]}"; do
        [ "$v" = "$1" ] && return 0
    done
    return 1
}

workload_selected() {
    [ ${#WORKLOAD_NAMES[@]} -eq 0 ] && return 0
    local w
    for w in "${WORKLOAD_NAMES[@]}"; do
        [ "$w" = "$1" ] && return 0
    done
    return 1
}

# -----------------------------------------------------------------------------
# 5. Preflight
# -----------------------------------------------------------------------------

ensure_root() {
    [ "$DRY_RUN" -eq 1 ] && return 0
    [ "$(id -u)" = "0" ] || die "Must be run as root (profilers need PMU/resctrl/perf access)"
}

ensure_basic_deps() {
    [ "$DRY_RUN" -eq 1 ] && return 0
    for cmd in stress-ng awk grep sed jq; do
        command -v "$cmd" >/dev/null 2>&1 || die "Missing dependency: $cmd"
    done
    command -v perf >/dev/null 2>&1 || warn "perf not found -- groundtruth.tsv will be partial"
    command -v iostat >/dev/null 2>&1 || warn "sysstat (iostat) not found -- some side-channel data will be missing"
}

ensure_perf_paranoid() {
    [ "$DRY_RUN" -eq 1 ] && return 0
    local p
    p=$(cat /proc/sys/kernel/perf_event_paranoid 2>/dev/null || echo 4)
    if [ "$p" -gt -1 ]; then
        log "Lowering perf_event_paranoid from $p to -1 (required for IMC uncore counters)"
        echo -1 > /proc/sys/kernel/perf_event_paranoid
    fi
}

# Disjoint host-core ranges of ~1/3 each, for HARD CPU pinning so a pairwise
# victim+aggressor each get dedicated cores and the host+profiler keep their own:
#   A = solo / pairwise victim   B = pairwise aggressor   C = host + profiler
# A workload instance is pinned to A (or B, set per-launch via INTP_CPUSET); this
# removes vCPU-oversubscription as a confound so the victim-delta reflects shared
# LLC / memory-bandwidth contention. Honors per-set operator overrides
# (INTP_CPUSET_A/B/C); disabled (empty -> no pinning) via INTP_BENCH_PIN=0 or when
# the host has <3 cores. Pinning changes only WHERE work runs, never the metric
# code -> the canonical-7 + portable values are measured identically.
CPUSET_A=""; CPUSET_B=""; CPUSET_C=""
_compute_cpusets() {
    local n="$1"
    CPUSET_A="${INTP_CPUSET_A:-}"; CPUSET_B="${INTP_CPUSET_B:-}"; CPUSET_C="${INTP_CPUSET_C:-}"
    [ "${INTP_BENCH_PIN:-1}" = 1 ] || { log "[resources] CPU pinning disabled (INTP_BENCH_PIN=0)"; return 0; }
    local k=$(( n / 3 ))
    if [ "$k" -lt 1 ]; then
        warn "[resources] host has <3 cores ($n); CPU pinning disabled"
        CPUSET_A=""; CPUSET_B=""; CPUSET_C=""; return 0
    fi
    [ -z "$CPUSET_A" ] && CPUSET_A="0-$((k-1))"
    [ -z "$CPUSET_B" ] && CPUSET_B="$((k))-$((2*k-1))"
    [ -z "$CPUSET_C" ] && CPUSET_C="$((2*k))-$((n-1))"
    return 0   # an operator-set INTP_CPUSET_C would otherwise end the run silently under set -e
}

# Resolve the core-set for the CURRENT instance: pairwise aggressor launches set
# INTP_CPUSET=$CPUSET_B; everything else (solo, pairwise victim) gets A.
_current_cpuset() { printf '%s' "${INTP_CPUSET:-$CPUSET_A}"; }
# The memory nodes of the loads: all of the host, or INTP_BENCH_MEMS. stress-ng multiplies
# the size of the cache by the nodes that a process may use. With the CPUs of one socket and
# the memory of two, the cache workload asks for twice the cache that it has (D63).
_bench_mems() { printf '%s' "${INTP_BENCH_MEMS:-$(cat /sys/devices/system/node/online 2>/dev/null || echo 0)}"; }

# Best-effort hard CPU pin: write this instance's core-set (cpuset.cpus) to the
# cgroup v2 dir that owns $pid. For engines with no native cpuset flag (k8s pod):
# resolve the deepest cgroup from /proc/<pid>/cgroup and pin it (covers current +
# future forked tasks). cpuset.mems = all online nodes, or INTP_BENCH_MEMS.
_pin_cgroup_of_pid() {
    local pid="$1"
    local cpuset; cpuset="$(_current_cpuset)"
    { [ -n "$cpuset" ] && [ -n "$pid" ]; } || return 0
    local rel; rel="$(sed -n 's/^0:://p' "/proc/$pid/cgroup" 2>/dev/null | head -1)"
    [ -n "$rel" ] || return 0
    local cg="/sys/fs/cgroup${rel}"
    [ -d "$cg" ] || return 0
    if [ -f "$cg/cpuset.cpus" ]; then
        local mems; mems="$(_bench_mems)"
        printf '%s\n' "$mems"   > "$cg/cpuset.mems" 2>/dev/null || true
        printf '%s\n' "$cpuset" > "$cg/cpuset.cpus" 2>/dev/null \
            && log "  [parity] pinned cgroup $cg -> cpus $cpuset" \
            || warn "[parity] cpuset.cpus write failed for $cg"
    else
        warn "[parity] cpuset.cpus absent for $cg (cpuset controller not enabled; NOT pinned to $cpuset)"
    fi
}

# Compute cross-env CPU / memory budget and pipe it through to the bare,
# container, and VM launchers. Honors operator overrides (CLI flag,
# INTP_BENCH_CPUS / INTP_BENCH_MEM env, INTP_BENCH_VM_CPUS / VM_MEM env).
# Footprint (INTP_BENCH_FOOTPRINT): 'third' (DEFAULT) sizes one instance at 1/3
# of the host so a pairwise victim+aggressor each get 1/3 and the host keeps 1/3
# (and a solo baseline at 1/3 matches the pairwise victim -> clean victim-delta);
# 'two-thirds' is the legacy single-tenant default (1/3 left for profiler/kernel/
# qemu/docker). The 1/3 core COUNT pairs with the 1/3 core-SET pin above.
_compute_default_resources() {
    local nproc_total
    nproc_total=$(nproc 2>/dev/null || echo 1)
    local footprint="${INTP_BENCH_FOOTPRINT:-third}"
    local num den
    case "$footprint" in
        third)      num=1; den=3 ;;
        two-thirds) num=2; den=3 ;;
        *) die "INTP_BENCH_FOOTPRINT must be 'third' or 'two-thirds' (got '$footprint')" ;;
    esac
    if [ -z "$BENCH_CPUS" ]; then
        BENCH_CPUS=$(( nproc_total * num / den ))
        [ "$BENCH_CPUS" -lt 1 ] && BENCH_CPUS=1
    fi
    if [ -z "$BENCH_MEM" ]; then
        local mem_kb mem_gb
        mem_kb=$(awk '/^MemTotal:/ {print $2; exit}' /proc/meminfo 2>/dev/null || echo 0)
        mem_gb=$(( mem_kb / 1024 / 1024 ))
        local budget_gb=$(( mem_gb * num / den ))
        [ "$budget_gb" -lt 2 ] && budget_gb=2
        BENCH_MEM="${budget_gb}G"
    fi
    # Validate BENCH_CPUS as positive int; BENCH_MEM is forwarded verbatim
    # to docker --memory / qemu -m so we let those tools validate the suffix.
    case "$BENCH_CPUS" in
        ''|*[!0-9]*) die "BENCH_CPUS must be a positive integer (got '$BENCH_CPUS')" ;;
        0)           die "BENCH_CPUS must be >= 1" ;;
    esac
    # Back-compat alias: VM_CPUS / VM_MEM inherit BENCH_* unless the operator
    # set them explicitly via --vm-cpus / --vm-mem / INTP_BENCH_VM_*.
    [ -z "$VM_CPUS" ] && VM_CPUS="$BENCH_CPUS"
    [ -z "$VM_MEM" ]  && VM_MEM="$BENCH_MEM"
    case "$VM_CPUS" in
        ''|*[!0-9]*) die "VM_CPUS must be a positive integer (got '$VM_CPUS')" ;;
        0)           die "VM_CPUS must be >= 1" ;;
    esac
    _compute_cpusets "$nproc_total"
    log "[resources] footprint=$footprint BENCH_CPUS=$BENCH_CPUS BENCH_MEM=$BENCH_MEM (VM_CPUS=$VM_CPUS VM_MEM=$VM_MEM)"
    log "[resources] cpuset A(solo/victim)='${CPUSET_A:-none}' B(aggressor)='${CPUSET_B:-none}' C(host/profiler)='${CPUSET_C:-none}'"
}

# on, off, or unknown where the frequency driver has no switch for it
turbo_state() {
    local d=/sys/devices/system/cpu
    if [ -f "$d/intel_pstate/no_turbo" ]; then
        [ "$(cat "$d/intel_pstate/no_turbo")" = 1 ] && echo off || echo on
    elif [ -f "$d/cpufreq/boost" ]; then
        [ "$(cat "$d/cpufreq/boost")" = 1 ] && echo on || echo off
    else
        echo unknown
    fi
}

# The deepest idle state that is on. A core at rest leaves turbo to the others only in
# a deep one, such as C6: without it, the clock is always that of all cores busy (D56).
deepest_idle() {
    local s found=unknown
    for s in /sys/devices/system/cpu/cpu0/cpuidle/state*; do
        [ "$(cat "$s/disable" 2>/dev/null)" != 0 ] || found=$(cat "$s/name")
    done
    echo "$found"
}

# How often the CPUs slowed down because of heat, since the start of the host. Each
# CPU counts for itself, so one event of the whole package counts many times.
# Unknown where the kernel does not count it (AMD, VMs).
throttle_events() {
    # a virtual machine, or a processor of another maker, has no such files, and
    # the error of cat would end the harness under pipefail (D58)
    { cat /sys/devices/system/cpu/cpu[0-9]*/thermal_throttle/{core,package}_throttle_count 2>/dev/null || true; } |
        awk '{ n += $1 } END { print NR ? n : "unknown" }'
}

setup_cpu_env() {
    [ "$DRY_RUN" -eq 1 ] && return 0
    _ORIG_THROTTLE=$(throttle_events)
    if [ "$SET_CPU_GOVERNOR" != "1" ]; then
        log "[cpu_env] governor pinning disabled via INTP_BENCH_SET_CPU_GOVERNOR=0 (default is on -> performance)"
    else
    local gov_path gov count=0
    for gov_path in /sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_governor; do
        [ -f "$gov_path" ] || continue
        gov=$(cat "$gov_path" 2>/dev/null || echo unknown)
        _ORIG_GOVERNORS="${_ORIG_GOVERNORS}${gov_path}=${gov}
"
        echo performance > "$gov_path" 2>/dev/null || true
        count=$((count+1))
    done
    if [ "$count" -gt 0 ]; then
        local first_gov
        first_gov=$(printf '%s\n' "$_ORIG_GOVERNORS" | head -1 | cut -d= -f2)
        log "[cpu_env] governor → performance (was: $first_gov on $count cpus)"
    else
        log "[cpu_env] no cpufreq sysfs — governor unchanged"
    fi
    fi
    if [ -n "$CPU_MAX_KHZ" ]; then
        local max_path wrong=0
        for max_path in /sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_max_freq; do
            [ -f "$max_path" ] || continue
            _ORIG_MAX_KHZ="${_ORIG_MAX_KHZ}${max_path}=$(cat "$max_path")
"
            echo "$CPU_MAX_KHZ" > "$max_path" 2>/dev/null || true
            [ "$(cat "$max_path")" = "$CPU_MAX_KHZ" ] || wrong=$((wrong+1))
        done
        if [ -z "$_ORIG_MAX_KHZ" ] || [ "$wrong" -gt 0 ]; then
            die "this host does not take INTP_BENCH_CPU_MAX_KHZ=$CPU_MAX_KHZ as a limit of its clock"
        fi
        log "[cpu_env] clock limited to $CPU_MAX_KHZ kHz"
    fi
    _ORIG_AUTOGROUP=$(cat /proc/sys/kernel/sched_autogroup_enabled 2>/dev/null || echo 1)
    if [ "$_ORIG_AUTOGROUP" = "1" ]; then
        echo 0 > /proc/sys/kernel/sched_autogroup_enabled 2>/dev/null || true
        log "[cpu_env] sched_autogroup_enabled → 0"
    fi
}

restore_cpu_env() {
    [ "$DRY_RUN" -eq 1 ] && return 0
    # With turbo, a host that gets too hot lowers its clock during the runs
    if [ -n "$_ORIG_THROTTLE" ]; then
        local hot=unknown
        [ "$_ORIG_THROTTLE" = unknown ] || hot=$(( $(throttle_events) - _ORIG_THROTTLE ))
        _ORIG_THROTTLE=""  # the trap can come here twice
        [ ! -f "$OUTPUT_DIR/metadata.txt" ] || echo "cpu_throttle_events=$hot" >> "$OUTPUT_DIR/metadata.txt"
        case "$hot" in
            0|unknown) log "[cpu_env] thermal throttle events during the runs: $hot" ;;
            *) warn "[cpu_env] the CPUs counted $hot slowdowns because of heat; cool the host or limit its clock (INTP_BENCH_CPU_MAX_KHZ), and repeat" ;;
        esac
    fi
    local entry gov_path gov
    while IFS= read -r entry; do
        [ -z "$entry" ] && continue
        gov_path="${entry%%=*}"
        gov="${entry#*=}"
        [ -f "$gov_path" ] && echo "$gov" > "$gov_path" 2>/dev/null || true
    done <<< "$_ORIG_MAX_KHZ$_ORIG_GOVERNORS"
    [ -n "$_ORIG_GOVERNORS" ] && log "[cpu_env] governor restored"
    [ -n "$_ORIG_AUTOGROUP" ] && echo "$_ORIG_AUTOGROUP" > /proc/sys/kernel/sched_autogroup_enabled 2>/dev/null || true
}

prepare_output_dir() {
    if [ -z "$OUTPUT_DIR" ]; then
        OUTPUT_DIR="$REPO_ROOT/results/intp-bench-$(date +%Y%m%d_%H%M%S)"
    fi
    mkdir -p "$OUTPUT_DIR"
    INDEX="$OUTPUT_DIR/index.tsv"
    if [ ! -f "$INDEX" ]; then
        printf 'env\tvariant\tstage\tworkload\trep\tstart_iso\tduration_s\trc\tsamples\tprofiler_path\tgroundtruth_path\tnotes\ttarget_scope\n' > "$INDEX"
    fi
}

write_metadata() {
    {
        echo "# intp-bench metadata"
        echo "date=$(date -Iseconds)"
        echo "host=$(hostname)"
        echo "kernel=$(uname -r)"
        echo "os=$(. /etc/os-release 2>/dev/null && echo "${PRETTY_NAME:-unknown}")"
        echo "cpu=$(lscpu 2>/dev/null | awk -F: '/Model name/{print $2}' | xargs | head -1)"
        echo "sockets=$(lscpu 2>/dev/null | awk -F: '/^Socket/{print $2}' | xargs)"
        echo "cores_online=$(nproc)"
        echo "mem_total_gb=$(awk '/MemTotal/{printf "%.0f\n",$2/1024/1024}' /proc/meminfo)"
        echo "stress_ng_version=$(stress-ng --version 2>/dev/null | head -1 || echo missing)"
        echo "workdir=${WORKDIR_HOST:-unset}"
        echo "workdir_fstype=${WORKDIR_FSTYPE:-}"
        echo "workdir_source=${WORKDIR_SOURCE:-}"
        echo "swap_parity=$SWAP_PARITY"
        echo "swap_total_kb=$(awk '/^SwapTotal:/{print $2}' /proc/meminfo)"
        echo "host_busy_cores=${HOST_BUSY_CORES}"
        echo "host_top_cpu=${HOST_TOP_CPU}"
        echo "host_disk=${HOST_DISK}"
        echo "host_disk_util_pct=${HOST_DISK_UTIL}"
        echo "connection_table_max=$(cat /proc/sys/net/netfilter/nf_conntrack_max 2>/dev/null || echo "not in use")"
        echo "stages=$STAGES_CSV"
        echo "variants=$VARIANTS_CSV"
        echo "envs=$ENVS_CSV"
        echo "workloads=${WORKLOAD_FILTER:-all}"
        echo "duration=$DURATION warmup=$WARMUP cooldown=$COOLDOWN interval=$INTERVAL reps=$REPS"
        echo "timeseries_duration=$TIMESERIES_DURATION overhead_duration=$OVERHEAD_DURATION"
        echo "overhead_warmup=$OVH_WARMUP overhead_volpert=$OVERHEAD_VOLPERT run_seed=$RUN_SEED"
        echo "overhead_releases=${OVERHEAD_RELEASES[*]:-none}"
        echo "overhead_second=${OVERHEAD_SECOND:-none} overhead_second_args=${OVERHEAD_SECOND:+$OVERHEAD_SECOND_ARGS}"
        echo "guest_io=${INTP_BENCH_GUEST_IO:-0}"
        echo "container_image=$CONTAINER_IMAGE"
        echo "vm_image=${VM_IMAGE:-none} vm_mem=$VM_MEM vm_cpus=$VM_CPUS"
        echo "set_cpu_governor=$SET_CPU_GOVERNOR"
        echo "cpu_turbo=$(turbo_state)"
        echo "cpu_deepest_idle=$(deepest_idle)"
        echo "cpu_max_khz=${CPU_MAX_KHZ:-not limited}"
    } > "$OUTPUT_DIR/metadata.txt"

    if [ -x "$DETECT_SH" ]; then
        "$DETECT_SH" > "$OUTPUT_DIR/capabilities.env" || true
        # Surface the ceiling and whether it is a placeholder in the metadata
        # snapshot too, so a campaign directory documents its own mbw scale.
        awk -F= '/^INTP_MEM_BW_(MBPS|SOURCE|FALLBACK)=/{print tolower(substr($1,6)) "=" $2}' \
            "$OUTPUT_DIR/capabilities.env" >> "$OUTPUT_DIR/metadata.txt" 2>/dev/null || true
    fi

    # Per-variant version manifest (helps detect tooling drift across runs)
    {
        printf '# variant manifest\n'
        printf 'variant\tpath\tsha256\tmtime\n'
        for v in v0 v0.1 v0.2 v1 v1.1 v2 v2.1 v3.1 v3 v3.2 v3.3; do
            local p
            case "$v" in
                v0) p="$V0_STP" ;;
                v0.1) p="$V0_1_STP" ;;
                v0.2) p="$V0_2_TEMPLATE" ;;
                v1) p="$V1_STP" ;;
                v1.1) p="$V1_1_STP" ;;
                v2) p="$V2_BIN" ;;
                v2.1) p="$V2_1_BIN" ;;
                v3.1) p="$V3_1_RUNNER" ;;
                v3) p="$V3_BIN" ;;
                v3.2) p="$V3_2_BIN" ;;
                v3.3) p="$V3_3_BIN" ;;
            esac
            if [ -f "$p" ] || [ -x "$p" ]; then
                printf '%s\t%s\t%s\t%s\n' "$v" "$p" \
                    "$(sha256sum "$p" 2>/dev/null | awk '{print $1}')" \
                    "$(stat -c %y "$p" 2>/dev/null)"
            else
                printf '%s\t%s\t-\t-\n' "$v" "$p"
            fi
        done
        local rel
        for rel in "${OVERHEAD_RELEASES[@]}"; do
            for v in v2.1 v3.3; do
                p=$(release_bin "${rel#*=}" "$v")
                [ -x "$p" ] || continue
                printf '%s\t%s\t%s\t%s\n' "$v@${rel%%=*}" "$p" "$(sha256sum "$p" | awk '{print $1}')" "$(stat -c %y "$p")"
            done
        done
    } > "$OUTPUT_DIR/variants.manifest"
}

# -----------------------------------------------------------------------------
# 6. Build stage
# -----------------------------------------------------------------------------

stage_build() {
    log "== build =="
    if [ "$SKIP_BUILD" -eq 1 ]; then
        log "  --skip-build set; nothing to do"
        return 0
    fi
    if variant_selected v2 && [ ! -x "$V2_BIN" ]; then
        log "Building v2..."
        run_or_dry make -C "$REPO_ROOT/variants/v2-c-abi"
    fi
    if variant_selected v2.1 && [ ! -x "$V2_1_BIN" ]; then
        log "Building v2.1 (c-abi-cgroup)..."
        run_or_dry make -C "$REPO_ROOT/variants/v2.1-c-abi-cgroup"
    fi
    if variant_selected v3.2 && [ ! -x "$V3_2_BIN" ]; then
        log "Building v3.2 (eBPF in-kernel aggregating)…"
        run_or_dry make -C "$REPO_ROOT/variants/v3.2-ebpf-core"
    fi
    if variant_selected v3.3 && [ ! -x "$V3_3_BIN" ]; then
        log "Building v3.3 (eBPF c-abi-cgroup)…"
        run_or_dry make -C "$REPO_ROOT/variants/v3.3-ebpf-core-cgroup"
    fi
    if variant_selected v3 && [ ! -x "$V3_BIN" ]; then
        log "Building v3..."
        run_or_dry make -C "$REPO_ROOT/variants/v3-ebpf-ring"
    fi
    if variant_selected v1.1 && [ ! -x "$V1_1_HELPER" ]; then
        log "Building v1.1 helper..."
        run_or_dry make -C "$REPO_ROOT/variants/v1.1-stap-modern"
    fi
    if variant_selected v0.2 && [ ! -x "$V0_2_HELPER" ]; then
        log "Building v0.2 helper..."
        run_or_dry make -C "$REPO_ROOT/variants/v0.2-legacy-intp-baseline"
    fi
    if variant_selected v0 && [ ! -f "$V0_STP" ]; then warn "v0 selected but $V0_STP missing"; fi
    if variant_selected v0 && [ ! -f "$V0_TEMPLATE" ]; then warn "v0 selected but $V0_TEMPLATE missing"; fi
    if variant_selected v0 && [ ! -x "$V0_GENERATOR" ]; then warn "v0 selected but $V0_GENERATOR not executable"; fi
    if variant_selected v0.1 && [ ! -f "$V0_1_STP" ]; then warn "v0.1 selected but $V0_1_STP missing"; fi
    if variant_selected v0.2 && [ ! -f "$V0_2_TEMPLATE" ]; then warn "v0.2 selected but $V0_2_TEMPLATE missing"; fi
    if variant_selected v0.2 && [ ! -x "$V0_2_GENERATOR" ]; then warn "v0.2 selected but $V0_2_GENERATOR not executable"; fi
    if variant_selected v1 && [ ! -f "$V1_STP" ]; then warn "v1 selected but $V1_STP missing"; fi
    if variant_selected v1.1 && [ ! -f "$V1_1_STP" ]; then warn "v1.1 selected but $V1_1_STP missing"; fi
    if variant_selected v3.1 && [ ! -x "$V3_1_RUNNER" ]; then warn "v3.1 selected but runner $V3_1_RUNNER not executable"; fi
    if variant_selected v3.3 && [ ! -x "$V3_3_BIN" ]; then warn "v3.3 selected but $V3_3_BIN missing (build failed or not built)"; fi
    local v
    for v in v0.1 v0.2 v1 v1.1; do
        if variant_selected "$v" && variant_kernel_ok "$v"; then stap_build_ahead "$v"; fi
    done
}

# -----------------------------------------------------------------------------
# 7. Variant gating -- which kernel/env combinations are valid
# -----------------------------------------------------------------------------

_kernel_ge() {
    # _kernel_ge MAJOR MINOR  →  return 0 if running kernel ≥ MAJOR.MINOR
    local want_maj="$1" want_min="$2"
    local k cur_maj cur_min
    k=$(uname -r | cut -d. -f1-2)
    cur_maj=${k%.*}; cur_min=${k#*.}
    [ "$cur_maj" -gt "$want_maj" ] && return 0
    [ "$cur_maj" -eq "$want_maj" ] && [ "$cur_min" -ge "$want_min" ] && return 0
    return 1
}

_kernel_lt() {
    # _kernel_lt MAJOR MINOR  →  return 0 if running kernel < MAJOR.MINOR
    ! _kernel_ge "$@"
}

variant_kernel_ok() {
    # Per-variant kernel-version compatibility gate. Returns 0 (OK) or 1 (skip).
    # Floor and ceiling reflect tested support; degraded operation outside the
    # window is possible but not promised.
    local variant="$1"
    local k; k=$(uname -r)
    case "$variant" in
        v0)
            # The script of 2022 reads cqm_rmid, which Linux 4.14 took out of
            # struct hw_perf_event. It does not compile on 5.15 either (D58).
            if [ "$ALLOW_V0_ON_NEW_KERNEL" -eq 1 ]; then return 0; fi
            if _kernel_ge 4 14; then warn "v0 does not compile on kernel ≥4.14 (have $k); use v0.2 on 5.15, v0.1 or v1.1 on 6.8"; return 1; fi
            ;;
        v0.1)
            # Kernel-6.8 port of v0; same 4.19 floor.
            if _kernel_lt 4 19; then warn "v0.1 needs kernel ≥4.19 (have $k)"; return 1; fi
            ;;
        v0.2)
            # V0 semantics with userspace helper for the RCU-unsafe IMC/RDT
            # operations. Target kernel is 5.15 GA (Ubuntu 22.04). v0.2 reads
            # the occupancy from resctrl via the helper and not from cqm_rmid,
            # so technically it could run on newer kernels too. Cap at
            # <6.0 anyway: the entire point of v0.2 is to be the U22/5.15 leg
            # of the experiment; on 6.x v1.1 is the right variant.
            if _kernel_lt 5 10; then warn "v0.2 needs kernel ≥5.10 (have $k)"; return 1; fi
            if _kernel_ge 6 0;  then warn "v0.2 targets U22/5.15 GA; on kernel ≥6.0 use v1.1"; return 1; fi
            ;;
        v1)
            # Native SystemTap module; same floor as v0, same ceiling.
            if _kernel_lt 4 19; then warn "v1 needs kernel ≥4.19 (have $k)"; return 1; fi
            if _kernel_ge 6 8;  then warn "v1 incompatible with kernel ≥6.8 (have $k); use v1.1"; return 1; fi
            ;;
        v1.1)
            # Helper-bridged stap; perf_event_open via userspace helper avoids
            # the kernel-≥6.8 RCU stall path. Floor still 4.19 for SystemTap.
            if _kernel_lt 4 19; then warn "v1.1 needs kernel ≥4.19 (have $k)"; return 1; fi
            ;;
        v2)
            # Hybrid procfs+resctrl+perf_event_open. Floor 5.8 because
            # CAP_PERFMON (and unprivileged perf_event_open) were introduced
            # in 5.8 — earlier kernels need root or paranoid≤1.
            if _kernel_lt 5 8;  then warn "v2 needs kernel ≥5.8 (CAP_PERFMON)"; return 1; fi
            ;;
        v2.1)
            # V2 + continuous c-abi-cgroup attribution (cpu.stat, io.stat,
            # perf cgroup mode). Same 5.8 floor as v2 (CAP_PERFMON), and needs
            # the cgroup v2 unified hierarchy for cpu.stat / io.stat.
            if _kernel_lt 5 8;  then warn "v2.1 needs kernel ≥5.8 (CAP_PERFMON + cgroup v2)"; return 1; fi
            ;;
        v3)
            # libbpf + CO-RE eBPF with BTF. Practical floor 5.10 for stable
            # libbpf + reliable kfunc/tp_btf attach.
            if _kernel_lt 5 10; then warn "v3 needs kernel ≥5.10 (libbpf+CO-RE)"; return 1; fi
            if [ ! -f /sys/kernel/btf/vmlinux ]; then
                warn "v3 needs CONFIG_DEBUG_INFO_BTF=y (no /sys/kernel/btf/vmlinux)"
                return 1
            fi
            ;;
        v3.1)
            # bpftrace ≥0.13 over kernel ≥5.4 (tracepoints + BPF maps stable).
            if _kernel_lt 5 4;  then warn "v3.1 needs kernel ≥5.4 (bpftrace tracepoints)"; return 1; fi
            ;;
        v3.2)
            # Same kernel constraints as v3: libbpf + CO-RE eBPF with BTF.
            # The in-kernel aggregation maps (PERCPU_ARRAY, HASH with
            # __sync_fetch_and_add) have been available since 5.4; we
            # keep the 5.10 floor for consistency with v3.
            if _kernel_lt 5 10; then warn "v3.2 needs kernel ≥5.10 (libbpf+CO-RE)"; return 1; fi
            if [ ! -f /sys/kernel/btf/vmlinux ]; then
                warn "v3.2 needs CONFIG_DEBUG_INFO_BTF=y (no /sys/kernel/btf/vmlinux)"
                return 1
            fi
            ;;
        v3.3)
            # eBPF c-abi-cgroup. cgroup/skb + cgroup BPF attach is stable from
            # 5.8 (matching the v2.1 cgroup-v2 floor); CO-RE needs BTF. The
            # per-cgroup netp tap attach wants CAP_NET_ADMIN, but that is a
            # soft requirement: without it netp degrades, so warn (don't fail).
            if _kernel_lt 5 8;  then warn "v3.3 needs kernel ≥5.8 (cgroup-BPF + cgroup v2)"; return 1; fi
            if [ ! -f /sys/kernel/btf/vmlinux ]; then
                warn "v3.3 needs CONFIG_DEBUG_INFO_BTF=y (no /sys/kernel/btf/vmlinux)"
                return 1
            fi
            if command -v capsh >/dev/null 2>&1; then
                if ! capsh --print 2>/dev/null | grep -q 'cap_net_admin'; then
                    warn "v3.3: CAP_NET_ADMIN not present; per-cgroup netp tap attach may degrade"
                fi
            elif [ "$(id -u)" -ne 0 ]; then
                warn "v3.3: not root and capsh unavailable; CAP_NET_ADMIN unverified, netp may degrade"
            fi
            ;;
    esac
    return 0
}

variant_env_ok() {
    local variant="$1" env="$2"
    case "$env" in
        vm|container|container-podman|container-k8s|container-lxc)
            # Host-observer modes: profiler runs on host attached to qemu /
            # container PID or cgroup. Any variant works (container-lxc is
            # cgroup-first: c-abi-cgroup variants attach to the container
            # cgroup, --pids-only variants to the container init PID).
            # container-podman is the docker analog on a daemonless, OCI runtime:
            # rootful podman puts the container in host-visible cgroups, so the
            # profiler attributes its PID/cgroup exactly like the docker env.
            # container-k8s is a k3s Pod: the deepest cgroup nesting (kubepods
            # .slice/.../cri-containerd-<id>.scope). The launcher resolves the
            # in-pod stress-ng host PID via crictl; C17's resolve_pid_cgroup
            # self-resolves that deep cgroup for v3.3, v2.1/v3.2 use --pids.
            return 0
            ;;
        container-guest)
            # In-container profiler: needs CAP_BPF/CAP_PERFMON for v2/v3,
            # CAP_SYS_ADMIN + host kernel modules for stap. Already plumbed
            # in launch_workload_container_guest. Allow all variants and
            # let the run fail if the host kernel doesn't expose what's
            # needed (already filtered upstream by variant_kernel_ok).
            return 0
            ;;
        vm-guest)
            # In-guest profiler runs inside the VM. RDT (mbw, llcocc) is
            # typically unavailable to the guest unless the host configures
            # vRDT pass-through, so v2 metrics may degrade. v3 requires the
            # qcow2 to expose BTF (most cloud images do). v0/v0.1/v1 stap
            # need kernel-headers in guest -- skip unless explicitly opted
            # via INTP_VMG_ALLOW_STAP=1.
            case "$variant" in
                v0|v0.1|v0.2|v1)
                    if [ "${INTP_VMG_ALLOW_STAP:-0}" != "1" ]; then
                        warn "$variant on vm-guest needs guest-side stap+headers; "\
"set INTP_VMG_ALLOW_STAP=1 if your qcow2 has them"
                        return 1
                    fi
                    ;;
            esac
            return 0
            ;;
    esac
    return 0
}

# -----------------------------------------------------------------------------
# 8. Ground-truth side-channel capture
#
# For each profiler sample window we also collect the reference signals the
# profiler is meant to estimate. Plot script computes per-metric absolute
# error and Pearson correlation against this ground truth.
# -----------------------------------------------------------------------------

start_groundtruth() {
    # $1 outdir, $2 duration, $3 target_pid (0 = system-wide)
    local outdir="$1" duration="$2" target_pid="${3:-0}"
    local gt="$outdir/groundtruth.tsv"
    mkdir -p "$outdir"

    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: groundtruth capture in $outdir for ${duration}s (pid=$target_pid)"
        : > "$gt"
        printf '0\n' > "$outdir/.gt.pid"
        return 0
    fi

    {
        printf 'ts\tcpu_busy_pct\tdisk_read_mb\tdisk_write_mb\tnet_rx_mb\tnet_tx_mb\tinstr\tcycles\tllc_ref\tllc_miss\tresctrl_mbw_bps\tresctrl_llcocc_bytes\n'
        local prev_d_r=0 prev_d_w=0 prev_n_r=0 prev_n_t=0 prev_cpu_idle=0 prev_cpu_total=0
        local end=$(($(date +%s) + duration))
        while [ "$(date +%s)" -lt "$end" ]; do
            local ts; ts=$(date +%s.%N)

            # /proc/stat -- cpu busy fraction
            read -r _ user nice system idle iowait irq softirq steal _ < /proc/stat
            local total=$((user+nice+system+idle+iowait+irq+softirq+steal))
            local idle_now=$((idle+iowait))
            local d_total=$((total-prev_cpu_total))
            local d_idle=$((idle_now-prev_cpu_idle))
            local cpu_busy="--"
            if [ "$d_total" -gt 0 ]; then
                cpu_busy=$(awk -v t=$d_total -v i=$d_idle 'BEGIN{printf "%.2f",100*(t-i)/t}')
            fi
            prev_cpu_total=$total; prev_cpu_idle=$idle_now

            # /proc/diskstats -- delta MB read/written by the disks. A partition, or a
            # device on top of a disk, has the same bytes again (D51)
            local d_r=0 d_w=0
            while read -r _ _ name r_ios _ r_sec _ w_ios _ w_sec _; do
                case "$name" in sr*|fd*) continue ;; esac
                [ -e "/sys/block/$name/device" ] || continue
                # nvme0n1 has the bytes of its paths (nvme0c0n1) again, if it has any
                [ ! -e "/sys/block/$name/device/iopolicy" ] || continue
                d_r=$((d_r + r_sec)); d_w=$((d_w + w_sec))
            done < <(awk '{print $1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11}' /proc/diskstats)
            local mb_r mb_w
            mb_r=$(awk -v c=$d_r -v p=$prev_d_r 'BEGIN{printf "%.2f",(c-p)*512/1048576}')
            mb_w=$(awk -v c=$d_w -v p=$prev_d_w 'BEGIN{printf "%.2f",(c-p)*512/1048576}')
            prev_d_r=$d_r; prev_d_w=$d_w

            # /proc/net/dev -- rx/tx bytes over all non-lo ifaces
            local n_r=0 n_t=0
            while read -r line; do
                local iface bytes_r bytes_t
                iface=$(echo "$line" | awk -F: '{print $1}' | xargs)
                [ "$iface" = "lo" ] && continue
                bytes_r=$(echo "$line" | awk -F: '{print $2}' | awk '{print $1}')
                bytes_t=$(echo "$line" | awk -F: '{print $2}' | awk '{print $9}')
                n_r=$((n_r + bytes_r)); n_t=$((n_t + bytes_t))
            done < <(grep ':' /proc/net/dev | tail -n +3)
            local mb_n_r mb_n_t
            mb_n_r=$(awk -v c=$n_r -v p=$prev_n_r 'BEGIN{printf "%.2f",(c-p)/1048576}')
            mb_n_t=$(awk -v c=$n_t -v p=$prev_n_t 'BEGIN{printf "%.2f",(c-p)/1048576}')
            prev_n_r=$n_r; prev_n_t=$n_t

            # resctrl direct counters (the ground truth for mbw and llcocc)
            local mbw_bps="--" llcocc_bytes="--"
            if [ -d /sys/fs/resctrl/intp-bench/mon_data ]; then
                # Sum across L3 monitoring domains
                mbw_bps=$(cat /sys/fs/resctrl/intp-bench/mon_data/mon_L3_*/mbm_total_bytes 2>/dev/null | awk '{s+=$1}END{printf "%d",s}')
                llcocc_bytes=$(cat /sys/fs/resctrl/intp-bench/mon_data/mon_L3_*/llc_occupancy 2>/dev/null | awk '{s+=$1}END{printf "%d",s}')
            fi

            # perf counters: filled in at end via perf stat -- empty here
            printf '%s\t%s\t%s\t%s\t%s\t%s\t--\t--\t--\t--\t%s\t%s\n' \
                "$ts" "$cpu_busy" "$mb_r" "$mb_w" "$mb_n_r" "$mb_n_t" "$mbw_bps" "$llcocc_bytes"
            sleep "$INTERVAL"
        done
    } > "$gt" 2>/dev/null &
    echo $! > "$outdir/.gt.pid"

    # Interval-mode, system-wide perf for the per-interval GT perf columns
    # (instr/cycles/llc_ref/llc_miss). System-wide (-a) so it captures the
    # tenant's forked workers; for SOLO runs the tenant is the only significant
    # load, so this is its ground truth (like cpu_busy_pct, it is system-wide).
    # '-x; -I <ms>' emits one CSV line per (interval, event); merged into
    # groundtruth.tsv afterward by merge_perf_into_groundtruth (stop_groundtruth).
    if command -v perf >/dev/null 2>&1; then
        local iv_ms; iv_ms=$(awk -v s="$INTERVAL" 'BEGIN{v=s*1000; printf "%d", (v<100?100:v)}')
        perf stat -x';' -I "$iv_ms" -a \
            -e instructions,cycles,cache-references,cache-misses \
            -- sleep "$duration" > "$outdir/perf-stat.txt" 2>&1 &
        echo $! > "$outdir/.perf.pid"
    fi
}

# Merge interval-mode perf counts (perf-stat.txt) into the groundtruth.tsv perf
# columns (instr/cycles/llc_ref/llc_miss), which start_groundtruth wrote as '--'
# (perf runs as a separate process, so its counters must be folded in here). perf
# '-x; -I' emits one CSV line per (interval,event): time;value;unit;event;...
# Group by interval (time-ordered) and fill GT data rows by index; this makes the
# llcmr ground truth (llc_miss/llc_ref) adjudicable. resctrl_mbw_bps/
# resctrl_llcocc_bytes stay as-is: resctrl CMT is exclusive per-task, so while the
# profiler-under-test holds the tenant's RMID an independent occupancy read is not
# possible -- the profiler's own direct resctrl read is the occupancy GT.
merge_perf_into_groundtruth() {
    local outdir="$1"
    local gt="$outdir/groundtruth.tsv" pf="$outdir/perf-stat.txt"
    [ -f "$gt" ] && [ -f "$pf" ] && command -v python3 >/dev/null 2>&1 || return 0
    python3 - "$gt" "$pf" <<'PY' 2>/dev/null || true
import sys, collections
gt, pf = sys.argv[1], sys.argv[2]
ev = {"instructions": 0, "cycles": 1, "cache-references": 2, "cache-misses": 3}
per = collections.OrderedDict()           # interval-time -> [instr,cycles,ref,miss]
for line in open(pf):
    s = line.strip()
    if not s or s[0] == '#':
        continue
    f = s.split(';')
    if len(f) < 4:
        continue
    name = f[3].strip()
    if name not in ev:
        continue
    try:
        val = float(f[1])
    except ValueError:
        continue
    per.setdefault(f[0].strip(), [None, None, None, None])[ev[name]] = val
rows = list(per.values())
lines = open(gt).read().splitlines()
if not lines:
    sys.exit(0)
out, di = [lines[0]], 0
def fmt(x): return ("%d" % x) if x is not None else "--"
for ln in lines[1:]:
    c = ln.split('\t')
    if len(c) >= 12 and di < len(rows):
        r = rows[di]
        c[6], c[7], c[8], c[9] = fmt(r[0]), fmt(r[1]), fmt(r[2]), fmt(r[3])
        ln = '\t'.join(c); di += 1
    out.append(ln)
open(gt, 'w').write('\n'.join(out) + '\n')
PY
}

stop_groundtruth() {
    local outdir="$1"
    [ "$DRY_RUN" -eq 1 ] && return 0
    [ -f "$outdir/.gt.pid" ] && {
        terminate_pid_gracefully "$(cat "$outdir/.gt.pid")" "groundtruth/collector" || true
        rm -f "$outdir/.gt.pid"
    }
    [ -f "$outdir/.perf.pid" ] && {
        wait_pid_timeout "$(cat "$outdir/.perf.pid")" "$WAIT_TIMEOUT_S" "groundtruth/perf" || true
        rm -f "$outdir/.perf.pid"
    }
    merge_perf_into_groundtruth "$outdir"
}

# -----------------------------------------------------------------------------
# 9. Workload launcher (env-aware: bare/container/vm)
#
# Returns the PID of the *target process* the profiler should attach to.
# For container env, this is the PID of the container root process on the
# host (PID namespace is shared with host because we use --pid=host so
# SystemTap and eBPF can see the workload). For VM env, it is the qemu PID.
# -----------------------------------------------------------------------------

launch_veth_workload() {
    # VETH:<proto>:<port>:<extra_iperf3_client_args>
    # Starts iperf3 server in netns intp-net (10.42.0.2:<port>, -1 = auto-exit
    # on first client disconnect), then runs the iperf3 client on the host
    # bound to 10.42.0.1, targeting 10.42.0.2. All traffic crosses intp-veth-h
    # so V3/V3.1 (filter `lo` only) and V2 (softirq counts veth) observe it.
    #
    # Returns the iperf3 client wrapper PID (cgroup-targeted when enabled).
    local logfile="$1" duration="$2" veth_spec="$3" name="$4"
    local netns="${INTP_NETNS_NAME:-intp-net}"
    local guest_ip="${INTP_NETNS_GUEST_IP:-10.42.0.2}"
    local host_ip="${INTP_NETNS_HOST_IP:-10.42.0.1}"

    # Parse VETH:<proto>:<port>:<extra>
    local proto port extra
    IFS=':' read -r _ proto port extra <<< "$veth_spec"
    local proto_flag=""
    case "$proto" in
        tcp) proto_flag="" ;;
        udp) proto_flag="-u" ;;
        *) die "launch_veth_workload: unknown proto '$proto' (use tcp or udp)" ;;
    esac
    [[ "$port" =~ ^[0-9]+$ ]] || die "launch_veth_workload: bad port '$port'"

    # Verify netns is up before we waste a duration window on it.
    if ! ip netns list 2>/dev/null | awk '{print $1}' | grep -qx "$netns"; then
        warn "launch_veth_workload: netns '$netns' missing; run bench/setup/setup-netns-pair.sh"
        echo 0; return 1
    fi

    # Server in netns, auto-exits after first client done.
    ip netns exec "$netns" iperf3 -s -B "$guest_ip" -p "$port" -1 \
        > "${logfile%.log}.server.log" 2>&1 &
    local srv_pid=$!

    # Brief settle for bind. iperf3 binds in <100ms typically.
    sleep 0.5
    if ! kill -0 "$srv_pid" 2>/dev/null; then
        warn "launch_veth_workload: iperf3 server in netns failed to start (see ${logfile%.log}.server.log)"
        echo 0; return 1
    fi

    # Client args: -c target, -p port, -t duration, -B host_ip to bind, $proto_flag, $extra
    local cli_args=( -c "$guest_ip" -p "$port" -t "$duration" -B "$host_ip" -i 0 --connect-timeout 2000 )
    [ -n "$proto_flag" ] && cli_args+=( "$proto_flag" )
    # Append user extras (e.g. "-P 16", "-b 100M")
    # shellcheck disable=SC2206
    local extra_arr=( $extra )
    cli_args+=( "${extra_arr[@]}" )

    # Wrap in cgroup so the profiler tracks the whole client subtree.
    if [ "$USE_CGROUP_TARGETING" = "1" ] && [ -d /sys/fs/cgroup ] && [ -w /sys/fs/cgroup ]; then
        local cg="/sys/fs/cgroup/intp-bench-$name"
        mkdir -p "$cg"
        CURRENT_WORKLOAD_CGROUP="$cg"
        _apply_bench_caps_to_cgroup "$cg"
        bash -c "echo \$\$ > '$cg/cgroup.procs'; exec iperf3 ${cli_args[*]}" \
            > "$logfile" 2>&1 &
        echo $!
        return 0
    fi
    iperf3 "${cli_args[@]}" > "$logfile" 2>&1 &
    echo $!
}

# Apply BENCH_CPUS/BENCH_MEM caps to a bare-metal cgroup. Best-effort:
# if cpu/memory controllers are not delegated to this cgroup, log a warn
# (do NOT die) — the experiment still runs, it just lacks parity for
# this rep, which is far better than silently aborting a long campaign.
_apply_bench_caps_to_cgroup() {
    local cg="$1"
    [ -z "$cg" ] && return 0
    [ -d "$cg" ] || return 0
    # No parity caps requested -> leave CURRENT_CAPS_APPLIED unset (run_one
    # records "n/a").
    [ -n "$BENCH_CPUS$BENCH_MEM" ] || return 0
    # Track whether the caps actually landed. A missing controller file means
    # the controller was not delegated to this cgroup => the cap silently
    # would NOT apply; record that as caps not applied (P2 audit), do not die.
    local ok=1
    if [ -n "$BENCH_CPUS" ]; then
        if [ -f "$cg/cpu.max" ]; then
            # cpu.max format: "<quota> <period>"; quota = N * period gives N cpus.
            printf '%d 100000\n' "$(( BENCH_CPUS * 100000 ))" \
                > "$cg/cpu.max" 2>/dev/null \
                || { warn "[parity/bare] cpu.max write failed for $cg"; ok=0; }
        else
            warn "[parity/bare] cpu.max absent for $cg (cpu controller not delegated)"
            ok=0
        fi
    fi
    if [ -n "$BENCH_MEM" ]; then
        if [ -f "$cg/memory.max" ]; then
            local bytes
            bytes=$(numfmt --from=iec "$BENCH_MEM" 2>/dev/null || echo "")
            if [ -n "$bytes" ]; then
                printf '%s\n' "$bytes" > "$cg/memory.max" 2>/dev/null \
                    || { warn "[parity/bare] memory.max write failed for $cg"; ok=0; }
                # Swap as docker allows it (C43); a host without swap
                # accounting has no memory.swap.max and nothing to set.
                local swap; swap="$(_swap_bytes)"
                if [ -n "$swap" ] && [ -f "$cg/memory.swap.max" ]; then
                    printf '%s\n' "$swap" > "$cg/memory.swap.max" 2>/dev/null \
                        || { warn "[parity/bare] memory.swap.max write failed for $cg"; ok=0; }
                fi
            else
                warn "[parity/bare] could not parse BENCH_MEM='$BENCH_MEM' as IEC size"
                ok=0
            fi
        else
            warn "[parity/bare] memory.max absent for $cg (memory controller not delegated)"
            ok=0
        fi
    fi
    # Hard CPU pinning to this instance's core-set (1/3 footprint). cpuset.mems
    # must be set for the cpuset to take effect (_bench_mems). Best-effort like
    # cpu.max: warn (do not die) if the cpuset controller is not delegated to this
    # cgroup.
    local cpuset; cpuset="$(_current_cpuset)"
    if [ -n "$cpuset" ]; then
        if [ -f "$cg/cpuset.cpus" ]; then
            local mems
            mems="$(_bench_mems)"
            printf '%s\n' "$mems"   > "$cg/cpuset.mems" 2>/dev/null || true
            printf '%s\n' "$cpuset" > "$cg/cpuset.cpus" 2>/dev/null \
                || { warn "[parity/bare] cpuset.cpus write failed for $cg"; ok=0; }
        else
            warn "[parity/bare] cpuset.cpus absent for $cg (cpuset controller not delegated; workload NOT pinned to $cpuset)"
            ok=0
        fi
    fi
    [ "$ok" = 1 ] && CURRENT_CAPS_APPLIED="yes" || CURRENT_CAPS_APPLIED="no"
}

launch_redis_workload() {
    # REDIS:<port>:<redis-benchmark extra args>. Profiled process = redis-server
    # (placed in the bench cgroup when cgroup-targeting is on, so v2.1/v3.3 scope
    # it); the load = redis-benchmark run continuously for the whole window (warmup
    # + measure + cooldown + slack), NOT profiled. Returns the redis-server PID.
    # Deps (redis-server + redis-benchmark) are provisioned on demand via
    # bench/setup/setup-redis-workload.sh (reproducibility automation, C32).
    local logfile="$1" duration="$2" spec="$3" name="$4"
    local port rb_extra
    IFS=':' read -r _ port rb_extra <<< "$spec"
    [[ "$port" =~ ^[0-9]+$ ]] || die "launch_redis_workload: bad port '$port'"

    if ! command -v redis-server >/dev/null 2>&1 || ! command -v redis-benchmark >/dev/null 2>&1; then
        bash "$SCRIPT_DIR/setup/setup-redis-workload.sh" >> "${logfile%.log}.setup.log" 2>&1 \
            || { warn "launch_redis_workload: dep install failed (see ${logfile%.log}.setup.log)"; echo 0; return 1; }
    fi

    local redis_pid
    if [ "$USE_CGROUP_TARGETING" = "1" ] && [ -d /sys/fs/cgroup ] && [ -w /sys/fs/cgroup ]; then
        local cg="/sys/fs/cgroup/intp-bench-$name"
        mkdir -p "$cg"
        CURRENT_WORKLOAD_CGROUP="$cg"
        _apply_bench_caps_to_cgroup "$cg"
        _publish_caps_applied "$logfile" "${CURRENT_CAPS_APPLIED:-n/a}"
        bash -c "echo \$\$ > '$cg/cgroup.procs'; exec redis-server --port $port --save '' --appendonly no --protected-mode no --maxmemory 2gb --maxmemory-policy allkeys-lru" > "$logfile" 2>&1 &
        redis_pid=$!
    else
        redis-server --port "$port" --save '' --appendonly no --protected-mode no \
            --maxmemory 2gb --maxmemory-policy allkeys-lru > "$logfile" 2>&1 &
        redis_pid=$!
        _publish_caps_applied "$logfile" "n/a"
    fi

    local i ready=0
    for i in $(seq 1 50); do
        if redis-cli -p "$port" ping 2>/dev/null | grep -q PONG; then ready=1; break; fi
        sleep 0.1
    done
    if [ "$ready" != "1" ]; then
        warn "launch_redis_workload: redis-server not ready on :$port (see $logfile)"
        kill "$redis_pid" 2>/dev/null; echo 0; return 1
    fi

    # Continuous load (not profiled); exits when redis dies (stop_workload kills
    # redis_pid -> the `while redis-cli ping` loop breaks) or the slack timeout.
    local total=$(( duration + WARMUP + COOLDOWN + 10 ))
    # shellcheck disable=SC2086
    setsid timeout "$total" sh -c \
        "while redis-cli -p $port ping >/dev/null 2>&1; do redis-benchmark -p $port -q -n 1000000 $rb_extra >/dev/null 2>&1 || break; done" \
        > "${logfile%.log}.load.log" 2>&1 < /dev/null &

    echo "$redis_pid"
}

# ── Compose-based multi-container suites (Tier-B CloudSuite / Tier-C DSB, C33) ──
# Spec: COMPOSE:<suite>:<load-profile>:<extra load args>. The suite driver lives
# in bench/workloads/compose/<suite>/ (meta.env + compose file(s) + ready.sh +
# load.sh; see the README there). ALL services are parented under ONE cgroup
# (a systemd slice, or a raw cgroup dir under the cgroupfs driver), so the
# cgroup-scoped profilers see the whole microservice tree as ONE workload:
# v2.1 enumerates the parent's cgroup.procs subtree recursively and v3.3 gates
# on the ancestor cgroup-id, so per-service scopes (and restarts -- e.g. the
# in-memory-analytics batch loop under restart:always) are covered without any
# profiler change. The load generator runs OUTSIDE the profiled cgroup, pinned
# to the host third (CPUSET_C), so the fingerprint is the served application,
# never the client. Resource caps (the instance third) are applied to the
# PARENT cgroup -- the whole app shares one 1/3 footprint, matching the
# bare/stress-ng resource model -- not per-service.

# Deterministic project name from the per-rep container name, shared by the
# launcher and stop_workload (mirrors _lxc_instance_name). Compose project
# names must match [a-z0-9][a-z0-9_-]*.
_compose_project_name() {
    printf '%s' "$1" | tr '[:upper:]' '[:lower:]' | tr -c 'a-z0-9-' '-' | tr -s '-' | sed 's/-$//'
}

# systemd slice unit for the suite. Dashes in slice names denote NESTING
# (intp-foo.slice lives under intp.slice/), so the unit name uses underscores
# to stay a single leaf slice; dots in the variant ('v2.1') are also mapped.
_compose_slice_name() {
    printf 'intpsuite_%s.slice' "$(printf '%s' "$1" | tr -c 'a-zA-Z0-9' '_' | tr -s '_')"
}

# cgroup_parent value for the generated override: a slice unit under the
# systemd cgroup driver (Ubuntu 24.04 docker default), a raw path otherwise.
_compose_cgroup_parent() {
    local name="$1" drv
    drv=$(docker info --format '{{.CgroupDriver}}' 2>/dev/null || echo systemd)
    if [ "$drv" = "systemd" ]; then
        _compose_slice_name "$name"
    else
        printf '/intpsuite-%s' "$(_compose_project_name "$name")"
    fi
}

# Emit an override compose file assigning cgroup_parent to EVERY service of the
# suite (service list resolved from the suite's own compose file(s), so wrapped
# third-party files -- DSB's socialNetwork compose -- need no hand-kept list).
# CONVENTION: services named `load*` are in-project LOAD GENERATORS (CloudSuite
# client images): they are left OUTSIDE the profiled parent and pinned to the
# host third instead, so the fingerprint never includes the client.
_compose_generate_override() {
    local ovr="$1" cgparent="$2"; shift 2
    local services s
    services=$(docker compose "$@" config --services 2>/dev/null) || return 1
    [ -n "$services" ] || return 1
    local load_cpuset="${CPUSET_C:-}"
    {
        echo "services:"
        while IFS= read -r s; do
            [ -n "$s" ] || continue
            case "$s" in
                load*)
                    [ -n "$load_cpuset" ] \
                        && printf '  %s:\n    cpuset: "%s"\n' "$s" "$load_cpuset"
                    ;;
                *)
                    printf '  %s:\n    cgroup_parent: "%s"\n' "$s" "$cgparent"
                    ;;
            esac
        done <<< "$services"
    } > "$ovr"
}

# Resolve the shared parent cgroup directory after `up`: anchor container PID
# -> /proc/<pid>/cgroup -> the scope's parent dir (works for both drivers and
# for slice nesting, no path reconstruction from unit names).
_compose_resolve_parent_cgroup() {
    local proj="$1" anchor="$2" cid pid rel
    cid=$(docker compose -p "$proj" ps -q "$anchor" 2>/dev/null | head -1)
    [ -n "$cid" ] || cid=$(docker ps -q --filter "label=com.docker.compose.project=$proj" 2>/dev/null | head -1)
    [ -n "$cid" ] || return 1
    pid=$(docker inspect -f '{{.State.Pid}}' "$cid" 2>/dev/null) || return 1
    [ -n "$pid" ] && [ "$pid" != "0" ] || return 1
    rel=$(awk -F: '$1=="0"{print $3}' "/proc/$pid/cgroup" 2>/dev/null)
    [ -n "$rel" ] || return 1
    dirname "/sys/fs/cgroup$rel"
}

# Cap the WHOLE app subtree to the instance third: systemd properties on the
# slice (runtime, engine-owned cgroups must not be written directly), raw
# cgroup-file writes under the cgroupfs driver (reuses the bare-path helper).
# Echoes the caps_applied status (yes|no|n/a) for the P2 parity audit.
_compose_apply_caps() {
    local cgparent="$1" parent_dir="$2"
    local _cpuset; _cpuset="$(_current_cpuset)"
    [ -n "$BENCH_CPUS$BENCH_MEM$_cpuset" ] || { echo "n/a"; return 0; }
    case "$cgparent" in
        *.slice)
            local ok=1 props=()
            [ -n "$_cpuset" ]    && props+=( "AllowedCPUs=$_cpuset" )
            [ -n "$BENCH_MEM" ]  && props+=( "MemoryMax=$BENCH_MEM" )
            [ -n "$BENCH_CPUS" ] && props+=( "CPUQuota=$(( BENCH_CPUS * 100 ))%" )
            systemctl set-property --runtime "$cgparent" "${props[@]}" 2>/dev/null || ok=0
            # Trust the KERNEL, not the systemctl rc: verify the slice cgroup
            # actually carries the caps (a systemd-less context can appear to
            # succeed while applying nothing -- P2 parity audit must be honest).
            if [ "$ok" = 1 ] && [ -n "$parent_dir" ] && [ -d "$parent_dir" ]; then
                if [ -n "$_cpuset" ] && \
                   [ "$(cat "$parent_dir/cpuset.cpus" 2>/dev/null)" != "$_cpuset" ]; then
                    ok=0
                fi
                if [ -n "$BENCH_MEM" ]; then
                    local want; want=$(numfmt --from=iec "$BENCH_MEM" 2>/dev/null || echo "")
                    [ -n "$want" ] && \
                    [ "$(cat "$parent_dir/memory.max" 2>/dev/null)" != "$want" ] && ok=0
                fi
            fi
            if [ "$ok" = 1 ]; then
                echo "yes"
            else
                warn "[parity/compose] slice caps not verifiably applied for $cgparent"
                echo "no"
            fi
            ;;
        *)
            if [ -n "$parent_dir" ] && [ -d "$parent_dir" ]; then
                CURRENT_CAPS_APPLIED=""
                _apply_bench_caps_to_cgroup "$parent_dir"
                echo "${CURRENT_CAPS_APPLIED:-n/a}"
            else
                warn "[parity/compose] no parent cgroup dir to cap"
                echo "no"
            fi
            ;;
    esac
}

launch_compose_workload() {
    # COMPOSE:<suite>:<load-profile>:<extra>. Profiled = the whole compose app
    # under one parent cgroup; load.sh = the unprofiled client on CPUSET_C.
    # Echoes the anchor service's host PID (liveness + --pids fallback).
    local logfile="$1" duration="$2" spec="$3" name="$4"
    local _c suite profile extra
    IFS=':' read -r _c suite profile extra <<< "$spec"
    local sdir="$SCRIPT_DIR/workloads/compose/$suite"
    [ -d "$sdir" ] || { warn "compose: suite driver missing: $sdir"; echo 0; return 1; }
    [ -f "$sdir/meta.env" ] || { warn "compose: $sdir/meta.env missing"; echo 0; return 1; }

    # Driver metadata: COMPOSE_FILES (relative to the driver dir, or absolute
    # for wrapped clones like DSB), ANCHOR_SERVICE, READY_TIMEOUT, SETUP_HINT.
    local COMPOSE_FILES="" ANCHOR_SERVICE="" READY_TIMEOUT=180 SETUP_HINT=""
    # shellcheck disable=SC1091
    . "$sdir/meta.env"
    [ -n "$COMPOSE_FILES" ] && [ -n "$ANCHOR_SERVICE" ] \
        || { warn "compose: meta.env incomplete for $suite (need COMPOSE_FILES + ANCHOR_SERVICE)"; echo 0; return 1; }

    if ! command -v docker >/dev/null 2>&1 || ! docker compose version >/dev/null 2>&1; then
        warn "compose: docker compose v2 not available"
        echo 0; return 1
    fi

    local fargs=() f
    for f in $COMPOSE_FILES; do
        case "$f" in /*) ;; *) f="$sdir/$f" ;; esac
        [ -f "$f" ] || { warn "compose: file missing: $f (run ${SETUP_HINT:-the suite installer in bench/setup/})"; echo 0; return 1; }
        fargs+=( -f "$f" )
    done

    local proj cgparent ovr
    proj="$(_compose_project_name "$name")"
    cgparent="$(_compose_cgroup_parent "$name")"
    ovr="$(dirname "$logfile")/compose.override.yml"
    _compose_generate_override "$ovr" "$cgparent" "${fargs[@]}" \
        || { warn "compose: override generation failed for $suite (compose config error?)"; echo 0; return 1; }
    fargs+=( -f "$ovr" )

    docker compose -p "$proj" down -v -t 5 --remove-orphans >/dev/null 2>&1 || true

    log "  compose up [$suite proj=$proj cgparent=$cgparent]"
    if ! docker compose -p "$proj" "${fargs[@]}" up -d --wait --quiet-pull > "$logfile" 2>&1; then
        # --wait needs every service to reach running/healthy; fall back to a
        # plain up + the suite's ready probe before declaring failure.
        warn "compose: up --wait failed for $suite; retrying plain up + ready probe"
        docker compose -p "$proj" "${fargs[@]}" up -d --quiet-pull >> "$logfile" 2>&1 \
            || { warn "compose: up failed for $suite (see $logfile)"; echo 0; return 1; }
    fi

    if [ -f "$sdir/ready.sh" ]; then
        local t=0 ok=0
        while [ "$t" -lt "$READY_TIMEOUT" ]; do
            if PROJECT="$proj" SUITE_DIR="$sdir" bash "$sdir/ready.sh" >/dev/null 2>&1; then ok=1; break; fi
            sleep 3; t=$(( t + 3 ))
        done
        if [ "$ok" != 1 ]; then
            warn "compose: $suite not ready after ${READY_TIMEOUT}s (see $logfile)"
            docker compose -p "$proj" down -v -t 5 >/dev/null 2>&1 || true
            echo 0; return 1
        fi
    fi

    # Shared parent cgroup -> profiler scope (published via the sidecar; the
    # bare precompute is skipped for COMPOSE specs in run_one).
    local parent_dir
    parent_dir=$(_compose_resolve_parent_cgroup "$proj" "$ANCHOR_SERVICE") || parent_dir=""
    if [ -n "$parent_dir" ] && [ -d "$parent_dir" ]; then
        CURRENT_WORKLOAD_CGROUP="$parent_dir"
        _lxc_publish_cgroup "$logfile"
    else
        warn "compose: parent cgroup unresolved for $proj -- profiler falls back to PID scope"
    fi

    local caps; caps="$(_compose_apply_caps "$cgparent" "$parent_dir")"
    _publish_caps_applied "$logfile" "$caps"

    # Load generator (continuous, unprofiled, host third). Same lifetime model
    # as the redis-benchmark loop: setsid + timeout over the whole window.
    local total=$(( duration + WARMUP + COOLDOWN + 15 ))
    if [ -f "$sdir/load.sh" ]; then
        setsid timeout "$total" env \
            PROJECT="$proj" SUITE_DIR="$sdir" DURATION="$total" \
            CPUSET_LOAD="${CPUSET_C:-}" LOAD_PROFILE="$profile" LOAD_EXTRA="$extra" \
            NETWORK="${proj}_default" \
            bash "$sdir/load.sh" > "${logfile%.log}.load.log" 2>&1 < /dev/null &
    fi

    local cid apid
    cid=$(docker compose -p "$proj" ps -q "$ANCHOR_SERVICE" 2>/dev/null | head -1)
    apid=$(docker inspect -f '{{.State.Pid}}' "$cid" 2>/dev/null || echo 0)
    [ -n "$apid" ] || apid=0
    echo "$apid"
}

launch_workload_bare() {
    local logfile="$1" duration="$2" args="$3" name="$4"
    CURRENT_WORKLOAD_CGROUP=""

    # Redis KV workload (args starts with REDIS:<port>:...)
    if [[ "$args" == REDIS:* ]]; then
        if [ "$DRY_RUN" -eq 1 ]; then
            log "DRY: redis-server + redis-benchmark load for $name spec=$args duration=${duration}s -> $logfile"
            [ "$USE_CGROUP_TARGETING" = "1" ] && CURRENT_WORKLOAD_CGROUP="/sys/fs/cgroup/intp-bench-$name"
            echo $$
            return 0
        fi
        launch_redis_workload "$logfile" "$duration" "$args" "$name"
        return $?
    fi

    # Compose suite (Tier-B/C, C33). The bare LABEL runs compose-on-host --
    # container-native apps have no truer bare form; run_one stamps
    # notes=compose_on_host so the leg is honest in run.json.
    if [[ "$args" == COMPOSE:* ]]; then
        if [ "$DRY_RUN" -eq 1 ]; then
            log "DRY: docker compose suite (bare label = compose-on-host) $name spec=$args duration=${duration}s -> $logfile"
            echo $$
            return 0
        fi
        launch_compose_workload "$logfile" "$duration" "$args" "$name"
        return $?
    fi

    # Veth-routed network workload (args starts with VETH:<proto>:<port>:...)
    if [[ "$args" == VETH:* ]]; then
        if [ "$DRY_RUN" -eq 1 ]; then
            log "DRY: veth workload $name spec=$args duration=${duration}s -> $logfile"
            [ "$USE_CGROUP_TARGETING" = "1" ] && CURRENT_WORKLOAD_CGROUP="/sys/fs/cgroup/intp-bench-$name"
            echo $$
            return 0
        fi
        launch_veth_workload "$logfile" "$duration" "$args" "$name"
        return $?
    fi

    local wd wd_opt
    wd="$(_workdir_for "$name")"
    wd_opt="$(_workdir_arg "$wd")"
    if [ "$DRY_RUN" -eq 1 ]; then
        if [ "$USE_CGROUP_TARGETING" = "1" ]; then
            CURRENT_WORKLOAD_CGROUP="/sys/fs/cgroup/intp-bench-$name"
        fi
        if [ "$USE_CGROUP_TARGETING" = "1" ]; then
            log "DRY: stress-ng in dedicated cgroup for $name: $wd_opt$args --timeout ${duration}s > $logfile"
        else
            log "DRY: stress-ng $wd_opt$args --timeout ${duration}s > $logfile"
        fi
        echo $$
        return 0
    fi

    if [ "$USE_CGROUP_TARGETING" = "1" ] && [ -d /sys/fs/cgroup ] && [ -w /sys/fs/cgroup ]; then
        local cg="/sys/fs/cgroup/intp-bench-$name"
        mkdir -p "$cg"
        CURRENT_WORKLOAD_CGROUP="$cg"
        _apply_bench_caps_to_cgroup "$cg"
        _publish_caps_applied "$logfile" "${CURRENT_CAPS_APPLIED:-n/a}"
        # shellcheck disable=SC2086
        bash -c "echo \$\$ > '$cg/cgroup.procs'; exec stress-ng $wd_opt$args --timeout '${duration}s' --metrics-brief" > "$logfile" 2>&1 &
        echo $!
        return 0
    fi

    # shellcheck disable=SC2086
    stress-ng $wd_opt$args --timeout "${duration}s" --metrics-brief > "$logfile" 2>&1 &
    echo $!
}

# ── Work directory and swap (C43) ────────────────────────────────────────────
# stress-ng writes its files (the --hdd stressor of app13, and any stressor that
# needs a file) under --temp-path, by default its current directory: the
# harness's cwd on bare metal and the engine's own storage (overlay, storage
# pool) in a container. Those can be different filesystems, and the reading
# depends on it: ext4 writes back an unlinked file truncated to zero when it is
# closed (auto_da_alloc), btrfs keeps it in the page cache, so app13 is
# disk-bound on one and memory-bound on the other. Every environment therefore
# writes to one host directory, WORKDIR_HOST, bind-mounted into containers at
# WORKDIR_MOUNT, with a fresh subdirectory per run that stop_workload removes.
# The preflight requires its filesystem to be WORKDIR_FS (ext4 unless set);
# INTP_BENCH_WORKDIR=engine keeps each engine's own storage, to study storage
# drivers. VM guests write to their own disk, an image in the same work directory
# (_vm_mktemp). run.json records what was used.
WORKDIR_MOUNT=/intp-work

_workdir_common() { [ -n "$WORKDIR_HOST" ] && [ "$WORKDIR_HOST" != "engine" ]; }

# _workdir_for NAME: the host directory of run NAME, created world-writable
# (an unprivileged container's root maps to an unprivileged host uid), or ""
# when every engine keeps its own storage.
_workdir_for() {
    _workdir_common || return 0
    local d="$WORKDIR_HOST/$1"
    if [ "$DRY_RUN" -eq 0 ]; then
        mkdir -p "$d" && chmod 1777 "$d"
    fi
    printf '%s' "$d"
}

# _vm_mktemp PREFIX: the directory of one VM, with the image that holds what its guest
# writes. It used to be in /tmp, which many systems keep in memory (tmpfs): the disk
# workload of a guest then wrote to memory, and no disk of the host worked (D63).
_vm_mktemp() {
    if _workdir_common; then mktemp -d "$WORKDIR_HOST/$1-XXXXXX"; else mktemp -d -t "$1-XXXXXX"; fi
}

# _workdir_remove NAME: delete the run's directory (stressors leave nothing
# behind when they finish, but a killed run can).
_workdir_remove() {
    _workdir_common || return 0
    case "$1" in ""|*/*|.|..) return 0 ;; esac
    [ -d "$WORKDIR_HOST/$1" ] && rm -rf -- "${WORKDIR_HOST:?}/$1"
    return 0
}

# _workdir_arg DIR: the stress-ng option that puts its files in DIR ("" if none).
_workdir_arg() { [ -n "$1" ] && printf -- '--temp-path %s ' "$1"; return 0; }

preflight_workdir() {
    if [ "$WORKDIR_HOST" = "engine" ]; then
        WORKDIR_FSTYPE="engine"
        log "work directory: each engine's own storage (INTP_BENCH_WORKDIR=engine)"
        return 0
    fi
    [ -n "$WORKDIR_HOST" ] || WORKDIR_HOST="$OUTPUT_DIR/.workdir"
    mkdir -p "$WORKDIR_HOST" || die "cannot create the work directory $WORKDIR_HOST"
    WORKDIR_HOST="$(cd "$WORKDIR_HOST" && pwd -P)"
    WORKDIR_FSTYPE=$(findmnt -no FSTYPE -T "$WORKDIR_HOST" 2>/dev/null || stat -f -c %T "$WORKDIR_HOST")
    WORKDIR_SOURCE=$(findmnt -no SOURCE -T "$WORKDIR_HOST" 2>/dev/null || echo "")
    log "work directory: $WORKDIR_HOST ($WORKDIR_FSTYPE on ${WORKDIR_SOURCE:-unknown})"
    if [ "$WORKDIR_FS" != "any" ] && [ "$WORKDIR_FSTYPE" != "$WORKDIR_FS" ]; then
        local msg="work directory $WORKDIR_HOST is on $WORKDIR_FSTYPE, not $WORKDIR_FS: set INTP_BENCH_WORKDIR to a directory on $WORKDIR_FS, or INTP_BENCH_WORKDIR_FS=$WORKDIR_FSTYPE (or any) to measure on this filesystem (C43)"
        [ "$DRY_RUN" -eq 1 ] && { warn "$msg"; return 0; }
        die "$msg"
    fi
}

# Swap parity holds while the host's swap device has room. Past memory plus
# the swap that is left, an Incus tenant's own init and daemons re-read their
# executables from disk while a docker tenant is OOM-killed (C43), so say when
# the device is smaller than the limit.
preflight_swap() {
    local want; want="$(_swap_bytes)"
    [ -n "$want" ] || return 0
    local have; have=$(( $(awk '/^SwapTotal:/{print $2}' /proc/meminfo) * 1024 ))
    if [ "$have" -lt "$want" ]; then
        warn "host swap ($(numfmt --to=iec "$have")) is smaller than the per-tenant swap limit ($BENCH_MEM): engines behave alike only until it fills; a memory-bound workload that outgrows memory plus swap reads differently per engine (C43)"
    fi
}

# The kernel keeps an entry for every connection, also for two minutes after it
# is closed, when something on the host asks for it, as Docker does. When this
# table is full, the kernel drops new connections, and a load that needs them
# stands still without an error (D57). stress-ng 0.13.12, of Ubuntu 22.04, opens
# a connection for every round of messages, from 14,116 source ports. The two
# loads of net_v_net have 24 ports, so up to 338,784 entries; most hosts have
# 262,144. stress-ng 0.17.06 uses a connection for thousands of rounds.
preflight_connection_table() {
    local max version
    max=$(cat /proc/sys/net/netfilter/nf_conntrack_max 2>/dev/null) || return 0
    stage_enabled pairwise && [[ " ${PAIRWISE[*]}" == *" net_v_net|"* ]] && workload_selected net_v_net || return 0
    [ "$max" -lt 338784 ] || return 0
    version=$(stress-ng --version 2>/dev/null | awk 'NR == 1 { sub(/,$/, "", $3); print $3 }')
    [ "$(printf '%s\n0.17.06\n' "$version" | sort -V | awk 'NR == 1')" != 0.17.06 ] || return 0
    warn "the kernel tracks up to $max connections, and with stress-ng ${version:-(unknown)} the loads of net_v_net can fill this table and stand still (D57). To avoid it: sysctl -w net.netfilter.nf_conntrack_max=1048576"
}

# The last message of the kernel about a full table, with its time: a run during
# which it changes had one. Nothing when there is none.
_connection_table_message() {
    dmesg 2>/dev/null | awk '/nf_conntrack: table full/ { l = $0 } END { print l }'
}

# preflight_idle: is the host quiet before the campaign? Two seconds of
# /proc/stat, /proc/<pid>/stat and the work directory's disk in
# /proc/diskstats: busy cores, the three busiest processes and the disk's
# utilization go to metadata.txt, with a warning past INTP_BENCH_IDLE_MAX_CORES
# (default 0.5) or 5 % disk. A daemon left spinning by an earlier test (an
# NFS client tracker at 0.8 cores and the journal it flooded at 1.5 cores,
# writing to the same disk) went unnoticed through a day of runs.
HOST_BUSY_CORES="" HOST_TOP_CPU="" HOST_DISK="" HOST_DISK_UTIL=""
_proc_ticks() {  # "pid comm ticks" for every process. One that ends while awk reads makes awk fail, which is no reason to stop
    awk '{ c = $0; sub(/^[^(]*\(/, "", c); sub(/\) .*/, "", c); gsub(/ /, "_", c)
           r = $0; sub(/.*\) /, "", r); split(r, f, " "); print substr(FILENAME, 7, index(substr(FILENAME, 7), "/") - 1), c, f[12] + f[13] }' \
        /proc/[0-9]*/stat 2>/dev/null || true
}
preflight_idle() {
    [ "$DRY_RUN" -eq 1 ] && return 0
    local hz; hz="$(getconf CLK_TCK 2>/dev/null || echo 100)"
    HOST_DISK=""
    if [ -n "${WORKDIR_SOURCE:-}" ] && [ -b "$WORKDIR_SOURCE" ]; then
        HOST_DISK="$(lsblk -no PKNAME "$WORKDIR_SOURCE" 2>/dev/null | head -1)"
        [ -n "$HOST_DISK" ] || HOST_DISK="$(basename "$WORKDIR_SOURCE")"
    fi
    local s0 s1 p0 p1 d0="" d1=""
    s0="$(head -1 /proc/stat)"; p0="$(_proc_ticks)"
    [ -n "$HOST_DISK" ] && d0="$(awk -v d="$HOST_DISK" '$3 == d {print $13}' /proc/diskstats)"
    sleep 2
    s1="$(head -1 /proc/stat)"; p1="$(_proc_ticks)"
    [ -n "$HOST_DISK" ] && d1="$(awk -v d="$HOST_DISK" '$3 == d {print $13}' /proc/diskstats)"
    HOST_BUSY_CORES="$(printf '%s\n%s\n' "$s0" "$s1" | awk -v hz="$hz" \
        'NR == 1 { for (i = 2; i <= 9; i++) a += $i; ai = $5 + $6 }
         NR == 2 { for (i = 2; i <= 9; i++) b += $i; bi = $6 + $5
                   printf "%.2f", ((b - bi) - (a - ai)) / hz / 2 }')"
    HOST_TOP_CPU="$(awk -v hz="$hz" 'NR == FNR { t[$1] = $3; next }
        ($1 in t) && $3 > t[$1] { printf "%.2f %s:%s\n", ($3 - t[$1]) / hz / 2, $2, $1 }' \
        <(printf '%s\n' "$p0") <(printf '%s\n' "$p1") | sort -rn | head -3 \
        | awk '{ printf "%s%s=%s", (NR > 1 ? "," : ""), $2, $1 }')"
    if [ -n "$d0" ] && [ -n "$d1" ]; then
        HOST_DISK_UTIL="$(awk -v a="$d0" -v b="$d1" 'BEGIN { printf "%.1f", (b - a) / 20 }')"
    fi
    local max="${INTP_BENCH_IDLE_MAX_CORES:-0.5}"
    if awk -v b="$HOST_BUSY_CORES" -v m="$max" 'BEGIN { exit !(b > m) }'; then
        warn "host not idle before the campaign: $HOST_BUSY_CORES cores busy (busiest: $HOST_TOP_CPU); background load reaches every tenant's measurement"
    fi
    if [ -n "$HOST_DISK_UTIL" ] && awk -v u="$HOST_DISK_UTIL" 'BEGIN { exit !(u > 5) }'; then
        warn "work-directory disk $HOST_DISK is ${HOST_DISK_UTIL}% busy before the campaign; its blk and PSI io readings include that load"
    fi
    log "host before the campaign: ${HOST_BUSY_CORES} cores busy (${HOST_TOP_CPU:-none}), disk ${HOST_DISK:-?} ${HOST_DISK_UTIL:-?}% busy"
}

# _swap_bytes: the swap limit next to BENCH_MEM (docker's default: as much swap
# as memory), or "" when unset or SWAP_PARITY=0.
_swap_bytes() {
    [ "$SWAP_PARITY" = "1" ] && [ -n "$BENCH_MEM" ] || return 0
    numfmt --from=iec "$BENCH_MEM" 2>/dev/null || true
}

# _cgroup_limits CGROUP_DIR PID: "memory.max swap.max oom.group" of the run's
# cgroup (from the PID when the directory is unknown), for run.json.
_cgroup_limits() {
    local cg="$1" pid="$2"
    if [ -z "$cg" ] && [ -n "$pid" ] && [ "$pid" != "0" ] && [ -r "/proc/$pid/cgroup" ]; then
        cg="/sys/fs/cgroup$(awk -F: '/^0::/{print $3; exit}' "/proc/$pid/cgroup" 2>/dev/null)"
    fi
    [ -n "$cg" ] && [ -d "$cg" ] || { echo "- - -"; return 0; }
    local f v out=""
    for f in memory.max memory.swap.max memory.oom.group; do
        v="$(cat "$cg/$f" 2>/dev/null)"; out="$out ${v:--}"
    done
    printf '%s' "${out# }"
}

# _k8s_match_engines_cgroup PID: give the pod's container cgroup what the other
# engines get (C44). The kubelet sets memory.oom.group=1, so the first OOM kills
# the whole pod where docker, podman, Incus and bare lose one stress-ng worker,
# which stress-ng replaces; and with the kubelet's default NoSwap, swap.max=0,
# where the others get as much swap as memory. LimitedSwap does not help: it
# gives no swap to Guaranteed pods, and a pod with only limits is Guaranteed.
# The kubelet does not rewrite these files after the container starts. Written
# from the host like the cpuset pin above, so no cluster setting is needed.
_k8s_match_engines_cgroup() {
    local pid="$1" rel cg sw
    rel="$(sed -n 's/^0:://p' "/proc/$pid/cgroup" 2>/dev/null | head -1)"
    cg="/sys/fs/cgroup${rel}"
    { [ -n "$rel" ] && [ -d "$cg" ]; } || { warn "[parity/k8s] no cgroup for PID $pid; OOM group and swap left as the kubelet set them"; return 0; }
    printf '0\n' > "$cg/memory.oom.group" 2>/dev/null \
        || warn "[parity/k8s] memory.oom.group write failed for $cg"
    sw="$(_swap_bytes)"
    if [ -n "$sw" ]; then
        printf '%s\n' "$sw" > "$cg/memory.swap.max" 2>/dev/null \
            || warn "[parity/k8s] memory.swap.max write failed for $cg"
    fi
    log "  [parity] $cg: memory.oom.group=$(cat "$cg/memory.oom.group" 2>/dev/null) memory.swap.max=$(cat "$cg/memory.swap.max" 2>/dev/null)"
}

# _workdir_of_run ENV NAME [PID]: "path<TAB>fstype<TAB>source" of where the
# run's stressors write. With INTP_BENCH_WORKDIR=engine it describes the
# engine's own storage (driver and the filesystem under it; the driver falls
# back to the type of the workload's root mount); VM guests use their disk.
_workdir_of_run() {
    local env="$1" name="$2" pid="${3:-}"
    case "$env" in
        bare|container|container-podman|container-lxc|container-k8s) ;;
        *)  # the guest's own disk, and the filesystem of the host that holds it
            local at="$WORKDIR_HOST"; _workdir_common || at="${TMPDIR:-/tmp}"
            printf 'guest\t%s\t%s' "$(findmnt -no FSTYPE -T "$at" 2>/dev/null)" "$(findmnt -no SOURCE -T "$at" 2>/dev/null)"
            return 0 ;;
    esac
    if _workdir_common; then
        printf '%s\t%s\t%s' "$WORKDIR_HOST/$name" "$WORKDIR_FSTYPE" "$WORKDIR_SOURCE"
        return 0
    fi
    local dir="" drv=""
    case "$env" in
        bare) dir="$(pwd -P)" ;;
        container)
            dir=$(docker info -f '{{.DockerRootDir}}' 2>/dev/null)
            drv=$(docker info -f '{{.Driver}}' 2>/dev/null) ;;
        container-podman)
            dir=$("$PODMAN_BIN" info -f '{{.Store.GraphRoot}}' 2>/dev/null)
            drv=$("$PODMAN_BIN" info -f '{{.Store.GraphDriverName}}' 2>/dev/null) ;;
        container-lxc)
            local pool; pool=$("$LXC_BIN" profile device get default root pool 2>/dev/null)
            if [ -n "$pool" ]; then
                drv="pool $pool: $("$LXC_BIN" storage show "$pool" 2>/dev/null | awk '/^driver:/{print $2}')"
                dir=$("$LXC_BIN" storage get "$pool" source 2>/dev/null)
            fi ;;
        container-k8s)
            local ci; ci=$("$CRICTL" info 2>/dev/null)
            dir=$(printf '%s' "$ci" | grep -oE '"containerdRootDir": *"[^"]*"' | head -1 | sed -E 's/.*"([^"]*)"$/\1/')
            drv=$(printf '%s' "$ci" | grep -oE '"snapshotter": *"[^"]*"' | head -1 | sed -E 's/.*"([^"]*)"$/\1/') ;;
    esac
    if [ -z "$drv" ] && [ "$env" != "bare" ] && [ -n "$pid" ] && [ "$pid" != "0" ]; then
        drv=$(findmnt -N "$pid" -no FSTYPE / 2>/dev/null)
    fi
    local fs="" src=""
    if [ -n "$dir" ] && [ -e "$dir" ]; then
        fs=$(findmnt -no FSTYPE -T "$dir" 2>/dev/null)
        src=$(findmnt -no SOURCE -T "$dir" 2>/dev/null)
    fi
    printf 'engine\t%s\t%s' "${drv:+$drv on }${fs:-unknown}" "$src"
}

# Prefix for a container command: install PKG from the distro mirror only when
# the image lacks BIN. The bench image (bench/setup/Dockerfile.bench) already
# ships stress-ng and iperf3; on a host that could not reach a mirror the
# unconditional `apt-get update` never returned and the workload never started.
_ensure_cmd() {
    local bin="$1" pkg="${2:-$1}"
    printf 'command -v %s >/dev/null 2>&1 || { apt-get update -qq && apt-get install -y -qq %s >/dev/null; } && ' "$bin" "$pkg"
}

launch_workload_container() {
    local logfile="$1" duration="$2" args="$3" name="$4"
    CURRENT_WORKLOAD_CGROUP=""
    if [ "$DRY_RUN" -eq 1 ]; then
        if [[ "$args" == VETH:* ]]; then
            log "DRY: docker veth $name spec=$args -> in-container iperf3 client (--network host) + host netns server"
        elif [[ "$args" == COMPOSE:* ]]; then
            log "DRY: docker compose suite $name spec=$args duration=${duration}s -> $logfile"
        else
            log "DRY: docker run ... stress-ng $args (work dir: ${WORKDIR_HOST:-engine})"
        fi
        echo $$
        return 0
    fi
    if ! command -v docker >/dev/null 2>&1; then
        warn "docker not installed -- container launch failed"
        echo 0; return 1
    fi

    # Compose suite (Tier-B/C, C33): same host-compose path as the bare label.
    if [[ "$args" == COMPOSE:* ]]; then
        launch_compose_workload "$logfile" "$duration" "$args" "$name"
        return $?
    fi

    docker rm -f "$name" >/dev/null 2>&1 || true

    # Veth-routed network workload IN a container. With --network host the
    # container shares the host root netns, so an in-container iperf3 client
    # reaches the netns server (10.42.0.2) over intp-veth-h exactly as the bare
    # host client does (launch_veth_workload) -> real-NIC netp/nets inside the
    # container, not loopback. Server runs on the host in netns intp-net; the
    # host-side profiler (--pid=host) attributes the container's iperf3 PID
    # (cgroup self-resolved, C17). Mirrors launch_workload_bare's VETH branch.
    if [[ "$args" == VETH:* ]]; then
        local netns="${INTP_NETNS_NAME:-intp-net}"
        local guest_ip="${INTP_NETNS_GUEST_IP:-10.42.0.2}"
        local host_ip="${INTP_NETNS_HOST_IP:-10.42.0.1}"
        local _p proto port extra
        IFS=':' read -r _p proto port extra <<< "$args"
        local proto_flag=""
        [ "$proto" = "udp" ] && proto_flag="-u"
        if ! ip netns list 2>/dev/null | awk '{print $1}' | grep -qx "$netns"; then
            warn "container veth: netns '$netns' missing; run bench/setup/setup-netns-pair.sh"
            echo 0; return 1
        fi
        ip netns exec "$netns" iperf3 -s -B "$guest_ip" -p "$port" -1 \
            > "${logfile%.log}.server.log" 2>&1 &
        local srv_pid=$!
        sleep 0.5
        if ! kill -0 "$srv_pid" 2>/dev/null; then
            warn "container veth: iperf3 server in netns failed (see ${logfile%.log}.server.log)"
            echo 0; return 1
        fi
        docker run --rm -d --name "$name" --pid=host --network host \
            "$CONTAINER_IMAGE" \
            bash -c "$(_ensure_cmd iperf3)iperf3 -c $guest_ip -p $port -t $duration -B $host_ip $proto_flag -i 0 --connect-timeout 2000 $extra" \
            > "$logfile" 2>&1 \
            || { warn "container veth: docker run (iperf3 client) failed"; echo 0; return 1; }
        _publish_caps_applied "$logfile" "n/a"
        local cpid
        cpid=$(docker inspect -f '{{.State.Pid}}' "$name" 2>/dev/null || echo 0)
        echo "$cpid"
        return 0
    fi

    # Capability matrix:
    #   --pid=host       so the host-side profiler can see the workload PID
    #   --network=host   so net traffic counters reflect the same NIC the host sees
    #   SYS_NICE         stress-ng affinity / nice() calls
    # When INTP_CONTAINER_INGUEST_PROFILER=1 (future in-guest profiler hook),
    # the container also needs perf/BPF capabilities. Defaults stay minimal so
    # the current host-attached path doesn't request privileges it doesn't use.
    local extra_caps=()
    if [ "${INTP_CONTAINER_INGUEST_PROFILER:-0}" = "1" ]; then
        extra_caps+=(--cap-add CAP_PERFMON --cap-add CAP_BPF --cap-add CAP_SYS_RESOURCE)
        # resctrl bind mount is required for v2/v3/v3.1 RDT metrics in-container
        if [ -d /sys/fs/resctrl ]; then
            extra_caps+=(-v /sys/fs/resctrl:/sys/fs/resctrl)
        fi
    fi

    # Parity caps. If --cpus / --memory are rejected (e.g. unsupported
    # cgroup mode on a legacy host) docker exits non-zero; warn and retry
    # without the caps so the rep still produces a measurement.
    local parity_args=()
    [ -n "$BENCH_CPUS" ] && parity_args+=( --cpus="$BENCH_CPUS" )
    [ -n "$BENCH_MEM" ]  && parity_args+=( --memory="$BENCH_MEM" )
    # Swap next to the memory limit, written out rather than left to the
    # engine's default (C43).
    local _swap; _swap="$(_swap_bytes)"
    [ -n "$_swap" ] && parity_args+=( --memory-swap="$(( $(numfmt --from=iec "$BENCH_MEM") + _swap ))" )
    # Hard CPU pinning: confine the container to this instance's disjoint core-set
    # (1/3 footprint; pairwise aggressor gets set B via INTP_CPUSET).
    local _cpuset; _cpuset="$(_current_cpuset)"
    [ -n "$_cpuset" ] && parity_args+=( --cpuset-cpus="$_cpuset" )
    [ -n "${INTP_BENCH_MEMS:-}" ] && parity_args+=( --cpuset-mems="$INTP_BENCH_MEMS" )

    local caps_status="n/a"
    [ -n "$BENCH_CPUS$BENCH_MEM" ] && caps_status="yes"

    # Redis KV workload IN a container (Tier B, C32). Profiled = the container's
    # redis-server (--pid=host + cgroup self-resolve, like the stress-ng path); the
    # load (redis-benchmark) runs on the HOST against host:<port> -- the container
    # is --network host -- and is NOT profiled. Mirrors launch_workload_bare's
    # REDIS branch. Host-side redis-tools provisioned via setup-redis-workload.sh.
    if [[ "$args" == REDIS:* ]]; then
        local _r rport rb_extra
        IFS=':' read -r _r rport rb_extra <<< "$args"
        if ! command -v redis-benchmark >/dev/null 2>&1; then
            bash "$SCRIPT_DIR/setup/setup-redis-workload.sh" >> "${logfile%.log}.setup.log" 2>&1 || true
        fi
        docker run --rm -d --name "$name" --pid=host --network host \
            "${parity_args[@]}" "${extra_caps[@]}" "$CONTAINER_IMAGE" \
            bash -c "$(_ensure_cmd redis-server)exec redis-server --port $rport --save '' --appendonly no --protected-mode no --maxmemory 2gb --maxmemory-policy allkeys-lru" \
            > "$logfile" 2>&1 \
            || { warn "container redis: docker run failed"; echo 0; return 1; }
        _publish_caps_applied "$logfile" "$caps_status"
        local i ready=0
        for i in $(seq 1 60); do
            if redis-cli -p "$rport" ping 2>/dev/null | grep -q PONG; then ready=1; break; fi
            sleep 0.3
        done
        [ "$ready" = "1" ] || warn "container redis: not ready on :$rport (load may be light; see $logfile)"
        local total=$(( duration + WARMUP + COOLDOWN + 10 ))
        # shellcheck disable=SC2086
        setsid timeout "$total" sh -c \
            "while redis-cli -p $rport ping >/dev/null 2>&1; do redis-benchmark -p $rport -q -n 1000000 $rb_extra >/dev/null 2>&1 || break; done" \
            > "${logfile%.log}.load.log" 2>&1 < /dev/null &
        local cpid
        cpid=$(docker inspect -f '{{.State.Pid}}' "$name" 2>/dev/null || echo 0)
        echo "$cpid"
        return 0
    fi

    # One work directory for every engine (C43): bind-mount the run's host
    # directory and point stress-ng at it.
    local wd wd_args=() wd_opt=""
    wd="$(_workdir_for "$name")"
    [ -n "$wd" ] && { wd_args=( -v "$wd:$WORKDIR_MOUNT" ); wd_opt="$(_workdir_arg "$WORKDIR_MOUNT")"; }
    docker run --rm -d --name "$name" \
        --pid=host --cap-add SYS_NICE \
        --network host \
        "${parity_args[@]}" \
        "${extra_caps[@]}" \
        "${wd_args[@]}" \
        "$CONTAINER_IMAGE" \
        bash -c "$(_ensure_cmd stress-ng)stress-ng ${wd_opt}$args --timeout ${duration}s --metrics-brief" \
        > "$logfile" 2>&1 \
        || {
            warn "[parity/container] docker run with --cpus/--memory failed; retrying without parity caps"
            [ -n "$BENCH_CPUS$BENCH_MEM" ] && caps_status="no"
            docker run --rm -d --name "$name" \
                --pid=host --cap-add SYS_NICE \
                --network host \
                "${extra_caps[@]}" \
                "${wd_args[@]}" \
                "$CONTAINER_IMAGE" \
                bash -c "$(_ensure_cmd stress-ng)stress-ng ${wd_opt}$args --timeout ${duration}s --metrics-brief" \
                > "$logfile" 2>&1
        }
    _publish_caps_applied "$logfile" "$caps_status"
    # The log goes away with the container (--rm), and stress-ng writes its operations
    # per second when it ends: follow the log from the start.
    docker logs -f "$name" > "${logfile%.log}-container.log" 2>&1 < /dev/null &
    # Get the PID of the in-container stress-ng on the host PID namespace
    local cpid
    cpid=$(docker inspect -f '{{.State.Pid}}' "$name" 2>/dev/null || echo 0)
    echo "$cpid"
}

# Workload in a rootful Podman container, profiler on host (--pid=host). Podman
# is DAEMONLESS and OCI-compatible: there is no daemon to start, and run as root
# it places the container in HOST-VISIBLE cgroup v2 cgroups, so the host-side
# profiler attributes it EXACTLY like docker. This is a verbatim clone of
# launch_workload_container (the docker env) with `docker` -> `$PODMAN_BIN` and
# CONTAINER_IMAGE -> PODMAN_IMAGE: same parity caps, same apt-install+stress-ng
# inside, same dry-run branch, same logfile, and the in-container stress-ng host
# PID returned via `inspect -f {{.State.Pid}}`. No profiler change is needed:
# C17's run_profiler_v3_3 self-resolves the cgroup from the returned PID, and
# v2.1/v2/v3.2 take the PID via --pids -- identical to the docker path.
#
# Quiesce note: because podman has no persistent daemon, a container-podman
# campaign keeps NO runtime daemon alive. run-big-batch.sh's keep-set only adds
# `docker` for container/-guest/-full and `lxd incus` for container-lxc;
# container-podman matches neither => empty keep-set => docker+lxd+incus all get
# quiesced and nothing is kept (correct -- there is no podman daemon to keep).
launch_workload_container_podman() {
    local logfile="$1" duration="$2" args="$3" name="$4"
    CURRENT_WORKLOAD_CGROUP=""
    # Tier-B/C suites run on the 3 deployment classes only (C32/C33).
    if [[ "$args" == COMPOSE:* ]]; then
        warn "compose suites unsupported in container-podman (3-class coverage: bare/container/vm-guest)"
        echo 0; return 1
    fi
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: $PODMAN_BIN run ... stress-ng $args (work dir: ${WORKDIR_HOST:-engine})"
        echo $$
        return 0
    fi
    if ! command -v "$PODMAN_BIN" >/dev/null 2>&1; then
        warn "podman not installed -- container-podman launch failed"
        echo 0; return 1
    fi
    "$PODMAN_BIN" rm -f "$name" >/dev/null 2>&1 || true

    # Capability matrix (mirrors the docker launcher):
    #   --pid=host       so the host-side profiler can see the workload PID
    #   --network=host   so net traffic counters reflect the same NIC the host sees
    #   SYS_NICE         stress-ng affinity / nice() calls
    # When INTP_CONTAINER_INGUEST_PROFILER=1 (future in-guest profiler hook),
    # the container also needs perf/BPF capabilities. Defaults stay minimal so
    # the current host-attached path doesn't request privileges it doesn't use.
    local extra_caps=()
    if [ "${INTP_CONTAINER_INGUEST_PROFILER:-0}" = "1" ]; then
        extra_caps+=(--cap-add CAP_PERFMON --cap-add CAP_BPF --cap-add CAP_SYS_RESOURCE)
        # resctrl bind mount is required for v2/v3/v3.1 RDT metrics in-container
        if [ -d /sys/fs/resctrl ]; then
            extra_caps+=(-v /sys/fs/resctrl:/sys/fs/resctrl)
        fi
    fi

    # Parity caps. If --cpus / --memory are rejected (e.g. unsupported
    # cgroup mode on a legacy host) podman exits non-zero; warn and retry
    # without the caps so the rep still produces a measurement.
    local parity_args=()
    [ -n "$BENCH_CPUS" ] && parity_args+=( --cpus="$BENCH_CPUS" )
    [ -n "$BENCH_MEM" ]  && parity_args+=( --memory="$BENCH_MEM" )
    # Swap next to the memory limit, written out rather than left to the
    # engine's default (C43).
    local _swap; _swap="$(_swap_bytes)"
    [ -n "$_swap" ] && parity_args+=( --memory-swap="$(( $(numfmt --from=iec "$BENCH_MEM") + _swap ))" )
    # Hard CPU pinning: confine the container to this instance's disjoint core-set
    # (1/3 footprint; pairwise aggressor gets set B via INTP_CPUSET).
    local _cpuset; _cpuset="$(_current_cpuset)"
    [ -n "$_cpuset" ] && parity_args+=( --cpuset-cpus="$_cpuset" )
    [ -n "${INTP_BENCH_MEMS:-}" ] && parity_args+=( --cpuset-mems="$INTP_BENCH_MEMS" )

    local caps_status="n/a"
    [ -n "$BENCH_CPUS$BENCH_MEM" ] && caps_status="yes"
    # One work directory for every engine (C43): bind-mount the run's host
    # directory and point stress-ng at it.
    local wd wd_args=() wd_opt=""
    wd="$(_workdir_for "$name")"
    [ -n "$wd" ] && { wd_args=( -v "$wd:$WORKDIR_MOUNT" ); wd_opt="$(_workdir_arg "$WORKDIR_MOUNT")"; }
    "$PODMAN_BIN" run --rm -d --name "$name" \
        --pid=host --cap-add SYS_NICE \
        --network host \
        "${parity_args[@]}" \
        "${extra_caps[@]}" \
        "${wd_args[@]}" \
        "$PODMAN_IMAGE" \
        bash -c "$(_ensure_cmd stress-ng)stress-ng ${wd_opt}$args --timeout ${duration}s --metrics-brief" \
        > "$logfile" 2>&1 \
        || {
            warn "[parity/container-podman] $PODMAN_BIN run with --cpus/--memory failed; retrying without parity caps"
            [ -n "$BENCH_CPUS$BENCH_MEM" ] && caps_status="no"
            "$PODMAN_BIN" run --rm -d --name "$name" \
                --pid=host --cap-add SYS_NICE \
                --network host \
                "${extra_caps[@]}" \
                "${wd_args[@]}" \
                "$PODMAN_IMAGE" \
                bash -c "$(_ensure_cmd stress-ng)stress-ng ${wd_opt}$args --timeout ${duration}s --metrics-brief" \
                > "$logfile" 2>&1
        }
    _publish_caps_applied "$logfile" "$caps_status"
    # Get the PID of the in-container stress-ng on the host PID namespace
    local cpid
    cpid=$("$PODMAN_BIN" inspect -f '{{.State.Pid}}' "$name" 2>/dev/null || echo 0)
    echo "$cpid"
}

# Workload in a Kubernetes Pod (backed by k3s), profiler on host. This is the
# DEEPEST cgroup nesting of any env: the stress-ng process lands in
# kubepods.slice/kubepods-<qos>.slice/kubepods-<qos>-pod<uid>.slice/
# cri-containerd-<id>.scope. It is the hardest test of v3.3's ancestor-cgid
# gate + target_level, yet needs NO profiler change: we resolve the in-pod
# stress-ng HOST-PID-namespace PID via crictl and echo it (same stdout contract
# as docker/podman). C17's resolve_pid_cgroup() reads the unified line of
# /proc/<pid>/cgroup, so it self-resolves that deep kubepods path; v2.1/v3.2
# take the PID via --pids. Mirrors launch_workload_container's shape: dry-run
# branch, `command -v` guards, stale-pod pre-clean, parity caps from
# BENCH_CPUS/BENCH_MEM (like docker --cpus/--memory), on-the-fly apt install of
# stress-ng inside the pod (importing bench/setup/Dockerfile.bench into k3s via
# `k3s ctr image import`, or pulling from ghcr.io via bench/.../publish-images.sh,
# avoids the per-run install -- point INTP_BENCH_K8S_IMAGE at the pre-baked
# image then drop the apt-get prefix). On any failure echo 0 + warn, like docker.
#
# Quiesce note: k3s.service is DAEMON-FUL (kubelet + containerd + control plane);
# for non-k8s campaigns it is heavy idle interference and MUST be stopped
# (host-services.sh quiesce), and a container-k8s campaign keeps it
# (run-big-batch.sh keep-set).
# k8s object names must be RFC 1123 labels (lowercase alnum + '-', <=63 chars,
# start/end alnum). The bench run name contains '_' (app10_search) and '.'
# (v2.1) which are invalid, so sanitize: lowercase, map any non-[a-z0-9-] to
# '-', collapse/trim dashes, and cap length keeping the unique tail. The
# launcher and stop_workload must both use this, or the delete misses the pod.
_k8s_pod_name() {
    local pod
    pod=$(printf 'intp-k8s-%s' "$1" | tr '[:upper:]' '[:lower:]' \
            | tr -c 'a-z0-9-' '-' | sed -E 's/-+/-/g; s/^-+//; s/-+$//')
    # Cap to the 63-char RFC 1123 limit (keep the unique tail) ONLY if over.
    # Avoid bash "${x: -n}", which empties strings shorter than n on bash 5.2.
    [ "${#pod}" -gt 63 ] && pod=$(printf '%s' "$pod" | tail -c 63 | sed -E 's/^-+//')
    printf '%s\n' "$pod"
}

launch_workload_container_k8s() {
    local logfile="$1" duration="$2" args="$3" name="$4"
    CURRENT_WORKLOAD_CGROUP=""
    # Tier-B/C suites run on the 3 deployment classes only (C32/C33).
    if [[ "$args" == COMPOSE:* ]]; then
        warn "compose suites unsupported in container-k8s (3-class coverage: bare/container/vm-guest)"
        echo 0; return 1
    fi
    local pod
    pod="$(_k8s_pod_name "$name")"
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: $KUBECTL apply -f - (Pod/$pod ns=$K8S_NS image=$K8S_IMAGE) stress-ng $args --timeout ${duration}s"
        log "DRY:   resolve host PID via $CRICTL inspect (.info.pid)"
        log "DRY:   container cgroup: memory.oom.group=0 memory.swap.max=$(_swap_bytes)"
        echo $$
        return 0
    fi
    if ! command -v "$KUBECTL" >/dev/null 2>&1; then
        warn "kubectl not installed -- container-k8s launch failed (try INTP_BENCH_KUBECTL='k3s kubectl')"
        echo 0; return 1
    fi
    if ! command -v "$CRICTL" >/dev/null 2>&1; then
        warn "crictl not installed -- container-k8s launch failed (bundled with k3s)"
        echo 0; return 1
    fi

    # Pre-clean any stale pod from a prior aborted rep (mirrors docker rm -f).
    "$KUBECTL" delete pod "$pod" -n "$K8S_NS" --force --grace-period=0 \
        >/dev/null 2>&1 || true

    # Create the namespace if absent (idempotent; ignore "already exists").
    "$KUBECTL" get namespace "$K8S_NS" >/dev/null 2>&1 \
        || "$KUBECTL" create namespace "$K8S_NS" >/dev/null 2>&1 || true

    # Parity caps from BENCH_CPUS/BENCH_MEM -> resources.limits, like docker's
    # --cpus / --memory. Omit the resources block entirely when both are unset
    # (an empty limits map is rejected by the API server). Built as indented
    # YAML lines so the heredoc below stays a valid Pod manifest either way.
    local limits_yaml=""
    if [ -n "$BENCH_CPUS" ] || [ -n "$BENCH_MEM" ]; then
        limits_yaml="      resources:
        limits:"
        [ -n "$BENCH_CPUS" ] && limits_yaml="$limits_yaml
          cpu: \"$BENCH_CPUS\""
        # In bytes: Kubernetes reads "41G" as 41e9 (G = 10^9), where docker,
        # podman, Incus and qemu read 41 GiB; the pod got 7 % less memory.
        [ -n "$BENCH_MEM" ]  && limits_yaml="$limits_yaml
          memory: \"$(numfmt --from=iec "$BENCH_MEM")\""
    fi

    # In-pod command mirrors the docker on-the-fly install: try stress-ng, else
    # apt-get install it, then exec it. exec replaces the shell so the host PID
    # we resolve below is stress-ng itself (the profiler's target).
    # The common work directory (C43) as a hostPath volume. The swap limit and
    # the OOM group are set on the container's cgroup after it starts (C44).
    local wd wd_opt="" vol_mount_yaml="" vol_yaml=""
    wd="$(_workdir_for "$name")"
    if [ -n "$wd" ]; then
        wd_opt="$(_workdir_arg "$WORKDIR_MOUNT")"
        vol_mount_yaml="      volumeMounts:
        - name: intp-work
          mountPath: $WORKDIR_MOUNT"
        vol_yaml="  volumes:
    - name: intp-work
      hostPath:
        path: $wd
        type: Directory"
    fi

    local podcmd="command -v stress-ng || (apt-get update -qq && apt-get install -y -qq stress-ng); exec stress-ng $wd_opt$args --timeout ${duration}s --metrics-brief"

    # Single-container Pod, restartPolicy Never (one-shot like docker --rm).
    if ! "$KUBECTL" apply -f - >>"$logfile" 2>&1 <<YAML
apiVersion: v1
kind: Pod
metadata:
  name: $pod
  namespace: $K8S_NS
  labels:
    app: intp-bench
    intp-pod: $pod
spec:
  restartPolicy: Never
  containers:
    - name: stress-ng
      image: $K8S_IMAGE
      command: ["sh", "-c"]
      args:
        - |
          $podcmd
$limits_yaml
$vol_mount_yaml
$vol_yaml
YAML
    then
        warn "container-k8s: '$KUBECTL apply' failed for $pod (see $logfile)"
        echo 0; return 1
    fi

    # Wait for the pod container to be running. kubectl wait for Ready is the
    # primary path; fall back to a Running-phase poll because a one-shot pod
    # may never report Ready (no readiness probe) yet still be Running.
    "$KUBECTL" wait --for=condition=Ready "pod/$pod" -n "$K8S_NS" \
        --timeout=120s >>"$logfile" 2>&1 || {
        local phase
        for _ in $(seq 1 60); do
            phase=$("$KUBECTL" get "pod/$pod" -n "$K8S_NS" \
                -o jsonpath='{.status.phase}' 2>/dev/null || echo "")
            [ "$phase" = "Running" ] && break
            sleep 2
        done
    }

    # Resolve the in-pod stress-ng HOST-PID-namespace PID via crictl:
    #   1. crictl ps -q --label/--name to get the container id for this pod
    #   2. crictl inspect <id> | .info.pid  (the host-visible PID)
    # crictl talks to k3s's containerd over CRI; the same socket the kubelet
    # uses. The pod label set above (intp-pod=$pod) scopes the lookup.
    local cid hostpid=""
    for _ in $(seq 1 30); do
        cid=$("$CRICTL" ps -q --state Running --label "intp-pod=$pod" 2>/dev/null \
            | head -1)
        [ -z "$cid" ] && cid=$("$CRICTL" ps -q --state Running --name stress-ng 2>/dev/null \
            | head -1)
        if [ -n "$cid" ]; then
            # .info.pid is the container init PID in the HOST pid namespace.
            # Prefer jq (a bench dependency) for a precise .info.pid path -- the
            # crictl JSON also contains runtimeSpec namespaces with {"type":"pid"}
            # entries, so a naive grep '"pid"' can match the wrong line if the
            # field order ever changes. Fall back to grep+sed only if jq is absent.
            if command -v jq >/dev/null 2>&1; then
                hostpid=$("$CRICTL" inspect "$cid" 2>/dev/null \
                    | jq -r '.info.pid // empty' 2>/dev/null)
            else
                hostpid=$("$CRICTL" inspect "$cid" 2>/dev/null \
                    | grep -m1 '"pid"' | sed -E 's/[^0-9]//g')
            fi
            [ -n "$hostpid" ] && [ "$hostpid" != "0" ] && break
        fi
        sleep 2
    done

    if [ -z "$hostpid" ] || [ "$hostpid" = "0" ]; then
        warn "container-k8s: could not resolve in-pod stress-ng host PID for $pod (see $logfile)"
        echo 0; return 1
    fi
    # Hard-pin the pod to this instance's core-set: k8s has no native cpuset flag
    # we pass at apply time, so write cpuset.cpus to the pod container's cgroup
    # (resolved from the in-pod host PID). Best-effort (1/3 footprint).
    _pin_cgroup_of_pid "$hostpid"
    _k8s_match_engines_cgroup "$hostpid"
    # Echo the host-PID-namespace PID. C17's resolve_pid_cgroup self-resolves the
    # deep kubepods cgroup from it for v3.3; v2.1/v3.2 use it via --pids.
    echo "$hostpid"
}

# launch_workload runs in a $( ... | tail -1 ) subshell, so a global it sets
# (the cgroup it resolves only after launch) cannot reach run_one. Hand it back
# through a per-rep sidecar in the workload's output dir (dirname of logfile);
# run_one reads and removes it. Only container-lxc needs this -- the bare env
# precomputes its predictable cgroup path in the parent shell.
_lxc_publish_cgroup() {
    local logfile="$1"
    [ -n "${CURRENT_WORKLOAD_CGROUP:-}" ] || return 0
    printf '%s\n' "$CURRENT_WORKLOAD_CGROUP" \
        > "$(dirname "$logfile")/.workload-cgroup" 2>/dev/null || true
}

# Publish whether the parity CPU/RAM caps actually applied for this rep (P2
# audit). Same subshell rationale as _lxc_publish_cgroup: launch_workload runs
# in a $(... | tail -1) subshell, so the launcher writes a sidecar that run_one
# folds into run.json. Status: yes|no (bare/docker/podman, verified) or n/a (no
# caps requested). lxc/k8s/vm leave no sidecar => run_one records "engine"
# (caps requested + passed to the engine, not independently verified here).
_publish_caps_applied() {
    local logfile="$1" status="$2"
    [ -n "$status" ] || return 0
    printf '%s\n' "$status" \
        > "$(dirname "$logfile")/.caps-applied" 2>/dev/null || true
}

# Publish vm-guest SSH connection state for run_one -> run_profiler_inguest_vm.
# launch_workload runs in a $(... | tail -1) subshell, so the launcher's
# `export INTP_VMG_*` is lost to run_one and the in-guest profiler was skipped
# ("vm-guest state not exported"). Hand it back via a per-rep sidecar that
# run_one sources before dispatching the profiler.
_vmg_publish_state() {
    local logfile="$1" tmpdir="$2" sshport="$3" gpid="$4" guest_cg="${5:-}"
    { printf 'INTP_VMG_TMPDIR=%q\n'      "$tmpdir"
      printf 'INTP_VMG_SSHPORT=%q\n'     "$sshport"
      printf 'INTP_VMG_GUEST_PID=%q\n'   "$gpid"
      printf 'INTP_VMG_GUEST_CGROUP=%q\n' "$guest_cg"
    } > "$(dirname "$logfile")/.vmg-state" 2>/dev/null || true
}

# Start the in-guest workload over SSH into an ALREADY-BOOTED vm-guest.
# SPLIT from the boot (vs the old inline start) so the pairwise path can boot both
# VMs idle and start the aggressor's attack ONLY AFTER the victim is up + measuring
# -- a saturating aggressor started at its own boot starves the victim VM's boot
# (sshd refused, no data; the documented vm-guest pairwise failure). Echoes the
# in-guest workload PID. guest_cg scopes the in-guest profiler (T1).
#
# Dispatches on the spec prefix like the bare/container launchers (C33):
#   default      -> stress-ng (the original path, unchanged)
#   REDIS:*      -> in-guest redis-server in guest_cg + redis-benchmark load
#                   OUTSIDE it (closes the vm-guest Tier-B Redis gap)
#   COMPOSE:*    -> in-guest docker compose from the baked /opt/intp-suites/
#                   driver dir (suites VM image, build-bench-vm.sh
#                   WITH_SUITES=1); all services parented under the guest
#                   slice guest_cg, load.sh outside it (unpinned -- the whole
#                   VM is already the instance third)
_vmg_start_workload() {
    local tmpdir="$1" sshport="$2" guest_cg="$3" args="$4" duration="$5"
    local _ssh=(ssh "${VMG_SSH_OPTS[@]}" -i "$tmpdir/key" -p "$sshport" intp@127.0.0.1)
    local pid_wait=10

    if [[ "$args" == REDIS:* ]]; then
        local _r rport rb_extra
        IFS=':' read -r _r rport rb_extra <<< "$args"
        pid_wait=90   # may apt-install redis on the lean image first
        "${_ssh[@]}" "cat > /tmp/intp-wl-launch.sh" <<EOF || warn "vm-guest: staging workload launcher failed"
#!/bin/sh
# Tier-B Redis in-guest: server profiled in $guest_cg, redis-benchmark load
# outside it (mirrors the bare/container REDIS paths).
command -v redis-server >/dev/null 2>&1 || \
  sudo sh -c 'DEBIAN_FRONTEND=noninteractive apt-get update -qq && apt-get install -y -qq redis-server redis-tools' >/dev/null 2>&1
sudo systemctl disable --now redis-server >/dev/null 2>&1
sudo mkdir -p $guest_cg 2>/dev/null
sudo sh -c 'echo \$\$ > $guest_cg/cgroup.procs 2>/dev/null; exec redis-server --port $rport --save "" --appendonly no --protected-mode no --maxmemory 2gb --maxmemory-policy allkeys-lru' > /tmp/wl.log 2>&1 &
i=0; while [ \$i -lt 50 ]; do redis-cli -p $rport ping 2>/dev/null | grep -q PONG && break; i=\$((i+1)); sleep 0.2; done
pgrep -x redis-server | head -1 > /tmp/intp-wl.pid
nohup sh -c 'while redis-cli -p $rport ping >/dev/null 2>&1; do redis-benchmark -p $rport -q -n 1000000 $rb_extra >/dev/null 2>&1 || break; done' > /tmp/wl-load.log 2>&1 &
EOF
    elif [[ "$args" == COMPOSE:* ]]; then
        local _c suite profile extra
        IFS=':' read -r _c suite profile extra <<< "$args"
        local slice_unit="${guest_cg##*/}"   # /sys/fs/cgroup/<unit> -> <unit>
        pid_wait=300  # compose up + readiness can take minutes
        "${_ssh[@]}" "cat > /tmp/intp-wl-launch.sh" <<EOF || warn "vm-guest: staging workload launcher failed"
#!/bin/bash
# Tier-B/C compose suite in-guest (suites VM image: docker + /opt/intp-suites
# baked). Same scoping convention as the host launcher: every non-load*
# service parented under $slice_unit, load.sh outside it.
set -u
cd /opt/intp-suites/$suite || { echo "suite dir missing in guest (need the WITH_SUITES image)" > /tmp/wl.log; echo 0 > /tmp/intp-wl.pid; exit 1; }
# Pre-create the scoping slice so the in-guest profiler ALWAYS finds a real
# cgroup to attach to, even if the suite's service containers flap/restart
# (heavy suites like web-search/Solr do). Without it, v3.3 stats a missing
# $slice_unit at attach time and SILENTLY falls back to system-wide -- the
# app20 web-search symptom (12/12 reps idle, system-wide). A tiny idle holder
# keeps the slice alive for the whole window; docker parents the services under
# the same slice, so the profiler's subtree scope catches them.
# holder must outlive compose-up + readiness (up to READY_TIMEOUT ~420s) + the
# profiling window, so size it from the duration plus generous setup slack.
sudo systemd-run --slice=$slice_unit --unit=intp-wl-holder --collect sleep $(( duration + 600 )) >/dev/null 2>&1 \
  || sudo mkdir -p /sys/fs/cgroup/$slice_unit 2>/dev/null || true
COMPOSE_FILES="compose.yml"; ANCHOR_SERVICE=""; READY_TIMEOUT=240
. ./meta.env
fargs=""
for f in \$COMPOSE_FILES; do case "\$f" in /*) ;; *) f="\$PWD/\$f" ;; esac; fargs="\$fargs -f \$f"; done
services=\$(sudo docker compose \$fargs config --services 2>/dev/null)
[ -n "\$services" ] || { echo "compose config failed" > /tmp/wl.log; echo 0 > /tmp/intp-wl.pid; exit 1; }
{ echo "services:"; for s in \$services; do case "\$s" in load*) ;; *) printf '  %s:\n    cgroup_parent: "%s"\n' "\$s" "$slice_unit" ;; esac; done; } > /tmp/intp-ovr.yml
sudo docker compose -p intpwl \$fargs -f /tmp/intp-ovr.yml up -d --wait --quiet-pull > /tmp/wl.log 2>&1 \
  || sudo docker compose -p intpwl \$fargs -f /tmp/intp-ovr.yml up -d --quiet-pull >> /tmp/wl.log 2>&1 \
  || { echo 0 > /tmp/intp-wl.pid; exit 1; }
ready_ok=1
if [ -f ./ready.sh ]; then
  ready_ok=0; t=0; while [ \$t -lt \$READY_TIMEOUT ]; do
    sudo env PROJECT=intpwl SUITE_DIR=\$PWD bash ./ready.sh >/dev/null 2>&1 && { ready_ok=1; break; }
    sleep 3; t=\$(( t + 3 ))
  done
fi
echo \$ready_ok > /tmp/intp-wl.ready
[ \$ready_ok = 1 ] || echo "WARN: $suite not ready after \${READY_TIMEOUT}s -- cell scoped (pre-created slice) but may be idle/degraded" >> /tmp/wl.log
cid=\$(sudo docker compose -p intpwl ps -q "\$ANCHOR_SERVICE" 2>/dev/null | head -1)
sudo docker inspect -f '{{.State.Pid}}' "\$cid" 2>/dev/null > /tmp/intp-wl.pid || echo 0 > /tmp/intp-wl.pid
if [ -f ./load.sh ]; then
  nohup sudo env PROJECT=intpwl SUITE_DIR=\$PWD DURATION=$duration CPUSET_LOAD= LOAD_PROFILE="$profile" LOAD_EXTRA="$extra" NETWORK=intpwl_default bash ./load.sh > /tmp/wl-load.log 2>&1 &
fi
EOF
    else
        # The root of a guest does not hand the io controller down by itself, so the cgroup of the
        # load has none: v3.3 then cannot count what the kernel writes back later for the cgroup
        # (D25) and says so in a note. INTP_BENCH_GUEST_IO=1 hands it down. The campaigns ran
        # without it (D71).
        local io_line=":"
        [ "${INTP_BENCH_GUEST_IO:-0}" != 1 ] || io_line="sudo sh -c 'echo +io > /sys/fs/cgroup/cgroup.subtree_control'"
        "${_ssh[@]}" "cat > /tmp/intp-wl-launch.sh" <<EOF || warn "vm-guest: staging workload launcher failed"
#!/bin/sh
$io_line
sudo mkdir -p $guest_cg 2>/dev/null
sudo sh -c 'echo \$\$ > $guest_cg/cgroup.procs 2>/dev/null; exec stress-ng $args --timeout ${duration}s --metrics-brief' > /tmp/wl.log 2>&1 &
echo \$! > /tmp/intp-wl.pid
EOF
    fi

    "${_ssh[@]}" "rm -f /tmp/intp-wl.pid /tmp/intp-wl.ready; nohup sh /tmp/intp-wl-launch.sh >/dev/null 2>&1 &" \
        || warn "ssh workload dispatch failed"
    # The pid file lands when the launcher finishes starting the workload --
    # ~1 s for stress-ng, minutes for a compose up; poll instead of sleeping.
    local waited=0 gpid=""
    while [ "$waited" -lt "$pid_wait" ]; do
        gpid=$("${_ssh[@]}" 'cat /tmp/intp-wl.pid 2>/dev/null' 2>/dev/null) && [ -n "$gpid" ] && break
        sleep 2; waited=$(( waited + 2 ))
    done
    # Surface a compose suite that never reached readiness. The cell is still
    # scoped correctly (the slice was pre-created), so this is a data-quality
    # warning, not a scope failure -- the analyzer's low-drive flag catches it.
    if [[ "$args" == COMPOSE:* ]]; then
        local rdy; rdy=$("${_ssh[@]}" 'cat /tmp/intp-wl.ready 2>/dev/null' 2>/dev/null)
        [ "$rdy" = "1" ] || warn "vm-guest compose suite '$suite' not ready (ready=${rdy:-?}) -- cell may be idle/degraded"
    fi
    echo "${gpid:-0}"
}

# The stress-ng of a guest writes its operations per second inside the guest, where the
# archive never got them (D63). Ends it, if it still runs, so that it prints them.
_vmg_collect_log() {
    local tmpdir="$1" sshport="$2" dest="$3"
    [ -n "$tmpdir" ] && [ -f "$tmpdir/key" ] && [ -n "$sshport" ] || return 0
    ssh "${VMG_SSH_OPTS[@]}" -i "$tmpdir/key" -p "$sshport" intp@127.0.0.1 \
        'i=0; while pgrep -x stress-ng >/dev/null && [ $i -lt 100 ]; do [ $i -eq 40 ] && sudo pkill -INT -x stress-ng; sleep 0.2; i=$((i + 1)); done; cat /tmp/wl.log' \
        > "$dest" 2>/dev/null || { warn "vm-guest: no workload log from the guest"; rm -f "$dest"; }
}

# The second cgroup of the overhead stage inside a guest (D70): a cgroup of the guest's own
# kernel, next to that of the measured load. _vmg_start_second <tmpdir> <port> <cgroup> <args>
# <seconds> starts its load.
_vmg_start_second() {
    local tmpdir="$1" sshport="$2" guest_cg="$3" args="$4" duration="$5"
    local _ssh=(ssh "${VMG_SSH_OPTS[@]}" -i "$tmpdir/key" -p "$sshport" intp@127.0.0.1)
    "${_ssh[@]}" "cat > /tmp/intp-second-launch.sh" <<EOF || { warn "vm-guest: staging the launcher of the second load failed"; return 1; }
#!/bin/sh
sudo mkdir -p $guest_cg 2>/dev/null
sudo sh -c 'echo \$\$ > $guest_cg/cgroup.procs 2>/dev/null; exec stress-ng $args --timeout ${duration}s --metrics-brief' > /tmp/second.log 2>&1 &
EOF
    "${_ssh[@]}" "nohup sh /tmp/intp-second-launch.sh >/dev/null 2>&1 &" || { warn "vm-guest: the second load did not start"; return 1; }
}

# What the two functions below run in the guest. main_of <cgroup> prints the pid of the
# stress-ng that started the workers of a cgroup: the workers have other names.
VMG_MAIN_OF='main_of() { for p in $(cat "$1/cgroup.procs" 2>/dev/null); do [ "$(cat /proc/$p/comm 2>/dev/null)" = stress-ng ] && echo $p; done; }'

# _vmg_second_runs <tmpdir> <port> <cgroup>: the second load of the guest runs in its cgroup.
_vmg_second_runs() {
    ssh "${VMG_SSH_OPTS[@]}" -i "$1/key" -p "$2" intp@127.0.0.1 \
        "$VMG_MAIN_OF; i=0; while [ -z \"\$(main_of $3)\" ] && [ \$i -lt 25 ]; do sleep 0.2; i=\$((i + 1)); done; [ -n \"\$(main_of $3)\" ]" 2>/dev/null
}

# _vmg_collect_with_second <tmpdir> <port> <cgroup> <cgroup of the second> <log> <log of the
# second>: what _vmg_collect_log does, for a guest with two loads. It waits for the measured
# one by its cgroup, because pgrep would find both; then it says whether the second one still
# ran (yes or no), ends it by SIGINT, and fetches both logs.
_vmg_collect_with_second() {
    local tmpdir="$1" sshport="$2" cg="$3" cg2="$4" dest="$5" dest2="$6" alive=""
    [ -n "$tmpdir" ] && [ -f "$tmpdir/key" ] && [ -n "$sshport" ] || { echo no; return 0; }
    local _ssh=(ssh "${VMG_SSH_OPTS[@]}" -i "$tmpdir/key" -p "$sshport" intp@127.0.0.1)
    alive=$("${_ssh[@]}" "$VMG_MAIN_OF
        i=0; while [ -n \"\$(main_of $cg)\" ] && [ \$i -lt 100 ]; do [ \$i -eq 40 ] && sudo kill -INT \$(main_of $cg); sleep 0.2; i=\$((i + 1)); done
        s=\$(main_of $cg2); if [ -n \"\$s\" ]; then echo yes; sudo kill -INT \$s; else echo no; fi
        i=0; while [ -n \"\$(main_of $cg2)\" ] && [ \$i -lt 75 ]; do sleep 0.2; i=\$((i + 1)); done" 2>/dev/null) || alive=no
    "${_ssh[@]}" 'cat /tmp/wl.log' > "$dest" 2>/dev/null || { warn "vm-guest: no workload log from the guest"; rm -f "$dest"; }
    "${_ssh[@]}" 'cat /tmp/second.log' > "$dest2" 2>/dev/null || rm -f "$dest2"
    echo "${alive:-no}"
}

# What RDT counts on the host for each VM as a whole: the traffic and the cache of the
# victim's VM and of its neighbor's. Only for guests, where no profiler on the host uses
# a monitoring group. One line per interval; the mbm columns only ever grow.
_host_rdt_group() {   # _host_rdt_group <name> <pid>: puts all threads of a process in a new group
    local g="/sys/fs/resctrl/mon_groups/$1" t
    [ -d "$g" ] || mkdir "$g" 2>/dev/null || return 1
    for t in /proc/"$2"/task/[0-9]*; do echo "${t##*/}" > "$g/tasks" 2>/dev/null; done
    return 0
}
_host_rdt_read() {    # _host_rdt_read <name> <file>: summed over the caches of the host
    cat /sys/fs/resctrl/mon_groups/"$1"/mon_data/mon_L3_*/"$2" 2>/dev/null \
        | awk '/^[0-9]+$/ { s += $1; n++ } END { if (n) printf "%.0f", s; else printf "--" }'
}
start_host_rdt() {    # start_host_rdt <outdir> <duration> <victim pid> [neighbor pid]
    local outdir="$1" duration="$2" victim="$3" neighbor="${4:-0}" groups=()
    [ "$DRY_RUN" -eq 0 ] && [ -d /sys/fs/resctrl/mon_groups ] || return 0
    _host_rdt_group intp-victim "$victim" && groups+=(intp-victim)
    [ "$neighbor" != 0 ] && _host_rdt_group intp-neighbor "$neighbor" && groups+=(intp-neighbor)
    [ ${#groups[@]} -gt 0 ] || { warn "no monitoring group for the VMs"; return 0; }
    {
        printf 'ts'; local g f
        for g in "${groups[@]}"; do for f in mbm_total_bytes mbm_local_bytes llc_occupancy; do printf '\t%s_%s' "${g#intp-}" "$f"; done; done
        printf '\n'
        local end=$(( $(date +%s) + duration ))
        while [ "$(date +%s)" -lt "$end" ]; do
            date +%s.%N | tr -d '\n'
            for g in "${groups[@]}"; do for f in mbm_total_bytes mbm_local_bytes llc_occupancy; do printf '\t%s' "$(_host_rdt_read "$g" "$f")"; done; done
            printf '\n'
            sleep "$INTERVAL"
        done
    } > "$outdir/host-rdt.tsv" 2>/dev/null &
    echo $! > "$outdir/.rdt.pid"
}
stop_host_rdt() {
    local outdir="$1"
    [ -f "$outdir/.rdt.pid" ] || return 0
    terminate_pid_gracefully "$(cat "$outdir/.rdt.pid")" "groundtruth/rdt" || true
    rm -f "$outdir/.rdt.pid"
    _host_rdt_cleanup
}
_host_rdt_cleanup() { rmdir /sys/fs/resctrl/mon_groups/intp-victim /sys/fs/resctrl/mon_groups/intp-neighbor 2>/dev/null || true; }

# Incus/LXD instance names allow only [a-zA-Z0-9-] (NO '.'/'_', unlike docker),
# must start with a letter, and are <=63 chars. The per-run name carries the
# variant ('v2.1' -> '.') and workload ('app10_search' -> '_'), which incus
# rejects ("Invalid instance name ... can only contain alphanumeric and hyphen"),
# silently dropping container-lxc to system-wide profiling (llcocc pinned, GT
# host-idle). Sanitize like the k8s pod-name fix (C21): map invalid chars to '-',
# collapse repeats, cap with `tail -c 63` (NOT `${x: -63}`, which empties short
# names on bash 5.2), and guarantee a leading letter. Used by BOTH the launcher
# and stop_workload so they delete/exec the same name.
_lxc_instance_name() {
    local n
    n=$(printf '%s' "$1" | tr -c 'a-zA-Z0-9-' '-' | tr -s '-' | tail -c 63)
    # Drop leading non-letters rather than prefixing one: a cut that starts at a
    # '-' plus an 'x' came to 64 chars, and incus refused every W5 pair whose id
    # cut there (app01, app10), so those pairs were skipped.
    n=$(printf '%s' "$n" | sed -E 's/^[^a-zA-Z]+//; s/-+$//')
    printf '%s' "${n:-x}"
}

# Workload in an LXC/LXD (Incus) system container; the profiler stays on the
# host and attaches to the container's CGROUP -- the c-abi-cgroup attribution
# path v2.1 (and future v3.3) are designed for ("a container is a cgroup").
# CURRENT_WORKLOAD_CGROUP is set to the container's unified cgroup, resolved
# from /proc/<initpid>/cgroup so we don't hardcode LXD's layout. Echoes the
# container init PID on the host as a liveness signal and a --pids fallback for
# the older PID-only variants. Mirrors launch_workload_container's dry-run,
# parity-cap, and best-effort semantics.
#
# Caveat: cpu.stat and perf cgroup-mode aggregate descendants, so targeting the
# container's top cgroup attributes the whole container; io.stat is per-cgroup
# (non-recursive) in cgroup v2, so blk reflects I/O charged at the container
# cgroup itself -- adequate for stress-ng workloads charged at that level.
launch_workload_container_lxc() {
    local logfile="$1" duration="$2" args="$3" name="$4"
    local wd; wd="$(_workdir_for "$name")"   # by run name, as stop_workload removes it
    name="$(_lxc_instance_name "$name")"   # incus name rules (see _lxc_instance_name)
    CURRENT_WORKLOAD_CGROUP=""
    # Tier-B/C suites run on the 3 deployment classes only (C32/C33).
    if [[ "$args" == COMPOSE:* ]]; then
        warn "compose suites unsupported in container-lxc (3-class coverage: bare/container/vm-guest)"
        echo 0; return 1
    fi
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: $LXC_BIN launch $LXC_IMAGE $name && $LXC_BIN exec $name -- stress-ng $args --timeout ${duration}s"
        [ "$USE_CGROUP_TARGETING" = "1" ] && CURRENT_WORKLOAD_CGROUP="/sys/fs/cgroup/lxc.payload.$name"
        _lxc_publish_cgroup "$logfile"
        echo $$
        return 0
    fi
    if ! command -v "$LXC_BIN" >/dev/null 2>&1; then
        warn "$LXC_BIN (LXD/Incus client) not installed -- container-lxc launch failed"
        echo 0; return 1
    fi
    "$LXC_BIN" delete --force "$name" >/dev/null 2>&1 || true

    # Parity caps -> LXD limits.cpu (integer vCPU count) / limits.memory (bytes;
    # LXD accepts a raw integer). Retry without them if the host rejects the
    # limit, mirroring the Docker launcher, so the rep still yields a sample.
    local parity_args=()
    # incus limits.cpu accepts a pinned core SET ("0-15") -> sizes AND hard-pins
    # in one; fall back to the integer count if pinning is disabled.
    local _cpuset; _cpuset="$(_current_cpuset)"
    if [ -n "$_cpuset" ]; then
        parity_args+=( -c "limits.cpu=$_cpuset" )
    elif [ -n "$BENCH_CPUS" ]; then
        parity_args+=( -c "limits.cpu=$BENCH_CPUS" )
    fi
    if [ -n "$BENCH_MEM" ]; then
        local membytes; membytes=$(numfmt --from=iec "$BENCH_MEM" 2>/dev/null || echo "")
        [ -n "$membytes" ] && parity_args+=( -c "limits.memory=$membytes" )
    fi
    # Incus writes memory.swap.max = 0 even with limits.memory.swap=true, so an
    # LXC tenant at its limit thrashes its file pages where docker swaps. Give
    # it docker's swap through liblxc (C43).
    local _swap; _swap="$(_swap_bytes)"
    [ -n "$_swap" ] && parity_args+=( -c "raw.lxc=lxc.cgroup2.memory.swap.max = $_swap" )

    # </dev/null: when stdin is not a terminal, `incus launch` reads instance
    # YAML from it until EOF, so an open pipe (ssh from a script) hangs it.
    if ! "$LXC_BIN" launch "$LXC_IMAGE" "$name" "${parity_args[@]}" </dev/null >>"$logfile" 2>&1; then
        warn "[parity/container-lxc] launch with limits failed; retrying without parity caps"
        "$LXC_BIN" launch "$LXC_IMAGE" "$name" </dev/null >>"$logfile" 2>&1 \
            || { warn "container-lxc: '$LXC_BIN launch' failed (see $logfile)"; echo 0; return 1; }
    fi

    # Wait for init to obtain a host PID.
    local initpid="" tries
    for tries in 1 2 3 4 5 6 7 8 9 10; do
        # `|| true`: awk's early `exit` SIGPIPEs `lxc info`, fatal under pipefail.
        initpid=$("$LXC_BIN" info "$name" 2>/dev/null | awk 'tolower($1)=="pid:"{print $2; exit}') || true
        [ -n "$initpid" ] && [ "$initpid" != "0" ] && break
        sleep 0.5
    done
    if [ -z "$initpid" ] || [ "$initpid" = "0" ]; then
        warn "container-lxc: could not resolve init PID for $name"
        "$LXC_BIN" delete --force "$name" >/dev/null 2>&1 || true
        echo 0; return 1
    fi

    # Resolve the container's unified (cgroup v2) cgroup from the host view.
    if [ "$USE_CGROUP_TARGETING" = "1" ]; then
        local cgrel
        cgrel=$(awk -F: '/^0::/{print $3; exit}' "/proc/$initpid/cgroup" 2>/dev/null)
        # systemd moves itself into <payload>/init.scope while the container boots,
        # so a late read targeted init alone (15 of 168 LXC reps in the JSA archive,
        # where every metric read the idle init). Keep the container's top cgroup.
        cgrel=$(printf '%s' "$cgrel" | sed -E 's#(/lxc\.payload\.[^/]+).*#\1#; s#/init\.scope$##')
        if [ -n "$cgrel" ] && [ -d "/sys/fs/cgroup$cgrel" ]; then
            CURRENT_WORKLOAD_CGROUP="/sys/fs/cgroup$cgrel"
        else
            warn "container-lxc: could not resolve cgroup for $name (initpid=$initpid); profiler falls back to --pids/system-wide"
        fi
    fi
    _lxc_publish_cgroup "$logfile"

    # The common work directory (C43), as a disk device of the running instance.
    # A run that cannot have it fails rather than measure the storage pool.
    local wd_opt=""
    if [ -n "$wd" ]; then
        if ! "$LXC_BIN" config device add "$name" intp-work disk source="$wd" path="$WORKDIR_MOUNT" >>"$logfile" 2>&1; then
            warn "container-lxc: could not attach the work directory $wd to $name (see $logfile)"
            "$LXC_BIN" delete --force "$name" >/dev/null 2>&1 || true
            echo 0; return 1
        fi
        wd_opt="$(_workdir_arg "$WORKDIR_MOUNT")"
    fi

    # Ensure stress-ng is present, then run the workload inside the container.
    # Backgrounded: the launcher returns once the workload is running and the
    # container cgroup already scopes it for the host-side profiler.
    "$LXC_BIN" exec "$name" -- bash -c \
        "command -v stress-ng >/dev/null 2>&1 || { apt-get update -qq && apt-get install -y -qq stress-ng >/dev/null 2>&1; }; exec stress-ng $wd_opt$args --timeout ${duration}s --metrics-brief" \
        >>"$logfile" 2>&1 &

    echo "$initpid"
}

# Tracks tmpdirs created by launch_workload_vm so they can be reaped.
# Cleaned by _vm_cleanup_tmpdirs (registered as EXIT trap by parse_args).
VM_TMPDIRS=()

# Tracks host-side qemu PIDs spawned by launch_workload_vm*.
# Drained by stop_workload (normal path) and reaped by
# _vm_kill_orphan_qpids on EXIT/INT/TERM (safety net).
# OPERATOR: validate trap under real SIGINT mid-rep
VM_HOST_PIDS=()

_vm_cleanup_tmpdirs() {
    local d
    for d in "${VM_TMPDIRS[@]:-}"; do
        [ -n "$d" ] && [ -d "$d" ] && rm -rf "$d" 2>/dev/null
    done
    VM_TMPDIRS=()
}

# The VM launchers run inside $(...), so the VM_TMPDIRS entry they add never
# reaches this shell and the EXIT trap removed nothing: every VM run left its
# overlay (up to several GB) behind. On a tmpfs /tmp that ate host RAM and then
# filled the filesystem, and qemu paused the next guests on ENOSPC. stop_workload
# now reaps a VM's tmpdir, found from the overlay on its qemu command line.
_vm_tmpdir_of_pid() {
    local pid="$1"
    case "$pid" in ''|0|*[!0-9]*) return 0 ;; esac
    [ -r "/proc/$pid/cmdline" ] || return 0
    tr '\0' '\n' < "/proc/$pid/cmdline" 2>/dev/null \
        | sed -n 's#^.*file=\(.*/intp-vm[gf]\{0,1\}-[^/,]*\)/overlay\.qcow2.*$#\1#p' | head -1
}

_vm_reap_tmpdir() {
    local d="$1"
    case "$d" in */intp-vm-*|*/intp-vmg-*|*/intp-vmf-*) ;; *) return 0 ;; esac
    [ -d "$d" ] && rm -rf "$d" 2>/dev/null
    return 0
}

_vm_forget_host_pid() {
    # Filter $1 out of VM_HOST_PIDS in-place. O(n) but n is small (one entry
    # per concurrent VM workload). No-op if the pid is not tracked.
    local target="$1" p
    local -a kept=()
    for p in "${VM_HOST_PIDS[@]:-}"; do
        [ -z "$p" ] && continue
        [ "$p" = "$target" ] && continue
        kept+=("$p")
    done
    VM_HOST_PIDS=("${kept[@]:-}")
}

_vm_kill_orphan_qpids() {
    # Reap any qemu host PIDs still alive at trap time. Idempotent.
    # launch_workload runs in a subshell, and what it adds to VM_HOST_PIDS stays
    # there; the VMs of this campaign are found by their disks in its work directory.
    local p
    if _workdir_common; then
        for p in $(pgrep -f "file=$WORKDIR_HOST/intp-vm" || true); do VM_HOST_PIDS+=("$p"); done
    fi
    for p in "${VM_HOST_PIDS[@]:-}"; do
        [ -z "$p" ] && continue
        kill -0 "$p" 2>/dev/null || continue
        # Soft kill first; SIGTERM gives qemu a chance to flush.
        kill -TERM "$p" 2>/dev/null || true
    done
    # Wait up to 5 s for SIGTERM to take effect.
    local i any_alive
    for i in 1 2 3 4 5; do
        any_alive=0
        for p in "${VM_HOST_PIDS[@]:-}"; do
            [ -z "$p" ] && continue
            kill -0 "$p" 2>/dev/null && { any_alive=1; break; }
        done
        [ "$any_alive" -eq 0 ] && break
        sleep 1
    done
    # Hard kill any survivor.
    for p in "${VM_HOST_PIDS[@]:-}"; do
        [ -z "$p" ] && continue
        kill -0 "$p" 2>/dev/null || continue
        kill -KILL "$p" 2>/dev/null || true
    done
    VM_HOST_PIDS=()
}

launch_workload_container_guest() {
    # Workload + profiler both run INSIDE the container (own PID namespace).
    # The host script later launches the profiler via `docker exec` (see
    # run_profiler_inguest_container) so it inherits the container's namespaces.
    #
    # Bind mounts:
    #   /opt/intp        ← repo root (binaries; read-only)
    #   /sys/fs/resctrl  ← RDT control fs (RW; profiler creates groups)
    #   /sys/kernel/btf  ← BTF for v3 (read-only)
    # Capabilities:
    #   CAP_PERFMON      perf_event_open without paranoid<-1
    #   CAP_BPF          load eBPF programs (5.8+)
    #   CAP_SYS_RESOURCE bump RLIMIT_MEMLOCK for BPF maps
    #   CAP_SYS_ADMIN    SystemTap module load (v0/v0.1/v1/v1.1)
    #   CAP_NET_ADMIN    bpftrace tracepoints touching net
    local logfile="$1" duration="$2" args="$3" name="$4"
    CURRENT_WORKLOAD_CGROUP=""
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: docker run (in-guest profiler) ... stress-ng $args"
        echo $$
        return 0
    fi
    if ! command -v docker >/dev/null 2>&1; then
        warn "docker not installed -- container-guest launch failed"
        echo 0; return 1
    fi
    docker rm -f "$name" >/dev/null 2>&1 || true

    local extra_caps=(
        --cap-add CAP_PERFMON --cap-add CAP_BPF
        --cap-add CAP_SYS_RESOURCE --cap-add CAP_SYS_ADMIN
        --cap-add CAP_SYS_NICE --cap-add CAP_NET_ADMIN
    )
    local extra_mounts=(
        -v "$REPO_ROOT:/opt/intp:ro"
    )
    if [ -d /sys/fs/resctrl ]; then
        extra_mounts+=(-v /sys/fs/resctrl:/sys/fs/resctrl)
    fi
    if [ -d /sys/kernel/btf ]; then
        extra_mounts+=(-v /sys/kernel/btf:/sys/kernel/btf:ro)
    fi
    if [ -d /usr/lib/modules ]; then
        # SystemTap variants need access to host kernel modules
        extra_mounts+=(-v /usr/lib/modules:/usr/lib/modules:ro)
    fi
    if [ -d /lib/modules ] && [ ! -L /lib/modules ]; then
        extra_mounts+=(-v /lib/modules:/lib/modules:ro)
    fi

    # Parity caps applied at the docker layer; same warn-and-retry fallback
    # as launch_workload_container in case the host cgroup driver rejects them.
    local parity_args=()
    [ -n "$BENCH_CPUS" ] && parity_args+=( --cpus="$BENCH_CPUS" )
    [ -n "$BENCH_MEM" ]  && parity_args+=( --memory="$BENCH_MEM" )

    docker run --rm -d --name "$name" \
        --network host \
        "${parity_args[@]}" \
        "${extra_caps[@]}" \
        "${extra_mounts[@]}" \
        "$CONTAINER_IMAGE" \
        bash -c "set -e
            apt-get update -qq && apt-get install -y -qq \
                stress-ng systemtap bpftrace linux-tools-generic >/dev/null 2>&1 || true
            stress-ng $args --timeout ${duration}s --metrics-brief &
            echo \$! > /tmp/intp-wl.pid
            wait \$!" \
        > "$logfile" 2>&1 \
        || {
            warn "[parity/container-guest] docker run with --cpus/--memory failed; retrying without parity caps"
            docker run --rm -d --name "$name" \
                --network host \
                "${extra_caps[@]}" \
                "${extra_mounts[@]}" \
                "$CONTAINER_IMAGE" \
                bash -c "set -e
                    apt-get update -qq && apt-get install -y -qq \
                        stress-ng systemtap bpftrace linux-tools-generic >/dev/null 2>&1 || true
                    stress-ng $args --timeout ${duration}s --metrics-brief &
                    echo \$! > /tmp/intp-wl.pid
                    wait \$!" \
                > "$logfile" 2>&1
        }
    # Wait briefly for stress-ng to start, then return its container-local PID
    local cpid="" attempt
    for attempt in 1 2 3 4 5 6 7 8 9 10; do
        cpid=$(docker exec "$name" cat /tmp/intp-wl.pid 2>/dev/null || true)
        [ -n "$cpid" ] && break
        sleep 0.5
    done
    [ -z "$cpid" ] && cpid=0
    echo "$cpid"
}

launch_workload_vm() {
    local logfile="$1" duration="$2" args="$3" name="$4"
    CURRENT_WORKLOAD_CGROUP=""
    # Default SLIRP user-net path leaves the tap iface empty; the optional
    # tap-netdev path below sets it. Reset here so a prior VM run's tap iface
    # never leaks into this run's profiler dispatch.
    CURRENT_VM_TAP_IFACE=""
    if [ "$DRY_RUN" -eq 1 ]; then
        if [ "${INTP_BENCH_VM_TAP:-0}" = "1" ]; then
            CURRENT_VM_TAP_IFACE="intp-tap-$name"
            log "DRY: qemu-system-x86_64 -enable-kvm ... -netdev tap,ifname=$CURRENT_VM_TAP_IFACE ... stress-ng $args"
        else
            log "DRY: qemu-system-x86_64 -enable-kvm ... -netdev user ... stress-ng $args"
        fi
        echo $$
        return 0
    fi
    # Hard-fail on missing prereqs. Previously these were warn+continue, which
    # produced "successful" runs that measured an empty qemu host process and
    # silently polluted the dataset. For paper-grade results, fail loud.
    if [ -z "$VM_IMAGE" ] || [ ! -f "$VM_IMAGE" ]; then
        die "VM env requested but VM_IMAGE is not set or file missing: '$VM_IMAGE'"
    fi
    if [ ! -e /dev/kvm ]; then
        die "/dev/kvm not present -- VM env unavailable. Install qemu-kvm and ensure /dev/kvm is accessible."
    fi
    if ! command -v qemu-system-x86_64 >/dev/null 2>&1; then
        die "qemu-system-x86_64 not in PATH. Install qemu-system-x86 (apt: qemu-system-x86)."
    fi
    if ! command -v cloud-localds >/dev/null 2>&1; then
        die "cloud-localds not in PATH. Install cloud-image-utils (apt: cloud-image-utils)."
    fi

    # Caveat documented for the operator:
    # ------------------------------------------------------------------------
    # SEMANTICS: The PID returned here is the qemu-system-x86_64 host process.
    # IntP profilers attach to that PID and observe the *host-side* view of
    # the VM (CPU time spent in qemu, memory bandwidth on host, host LLC
    # contention, host NIC traffic for SLIRP/TAP, host block I/O for the
    # qcow2 backing). They do NOT see the guest's per-process metrics —
    # those would require running a profiler INSIDE the guest and shipping
    # results back over SSH. Use INTP_VM_IN_GUEST=1 with INTP_VM_GUEST_SSH
    # to enable that path (currently a documented TODO; falls back to
    # host-observer mode otherwise).
    # ------------------------------------------------------------------------
    if [ "${INTP_VM_IN_GUEST:-0}" = "1" ]; then
        warn "INTP_VM_IN_GUEST=1 set but in-guest profiler hook not yet implemented; falling back to host-observer mode"
    fi

    local tmpdir; tmpdir="$(_vm_mktemp intp-vm)"
    VM_TMPDIRS+=("$tmpdir")

    cat > "$tmpdir/user-data" <<EOF
#cloud-config
package_update: true
packages: [stress-ng]
runcmd:
  - [ bash, -lc, "stress-ng $args --timeout ${duration}s --metrics-brief; poweroff" ]
EOF
    cat > "$tmpdir/meta-data" <<EOF
instance-id: intp-bench-$name
local-hostname: intp-bench
EOF
    cloud-localds "$tmpdir/seed.iso" "$tmpdir/user-data" "$tmpdir/meta-data" \
        || die "cloud-localds failed to build seed.iso for $name"

    # Per-instance qcow2 overlay over the read-only base (see launch_workload_vm_guest):
    # qemu write-locks the image it opens, so concurrent VMs must each use their own
    # overlay rather than open $VM_IMAGE directly.
    local overlay="$tmpdir/overlay.qcow2"
    qemu-img create -q -f qcow2 -b "$VM_IMAGE" -F qcow2 "$overlay" \
        || die "qemu-img overlay create failed for $name (base: $VM_IMAGE)"

    # Networking: default to SLIRP user-net (no host tap, requires no setup).
    # Opt into a host tap interface with INTP_BENCH_VM_TAP=1 so the host can
    # observe per-VM NIC traffic on intp-tap-<name>; v3.3 (and v2.1) then pass
    # --target-vm "$CURRENT_VM_TAP_IFACE". Without the tap there is no host-side
    # per-VM netp signal and VM netp degrades to a system-wide observation.
    # The tap device must already exist / be creatable for the qemu user
    # (script=no,downscript=no means qemu will NOT bring it up itself); set up
    # the bridge/tap out of band. Falls back to SLIRP if creation is impossible.
    local netdev_args=( -netdev "user,id=n0" -device "virtio-net-pci,netdev=n0" )
    if [ "${INTP_BENCH_VM_TAP:-0}" = "1" ]; then
        local tapif="intp-tap-$name"
        netdev_args=( -netdev "tap,id=n0,ifname=$tapif,script=no,downscript=no"
                      -device "virtio-net-pci,netdev=n0" )
        CURRENT_VM_TAP_IFACE="$tapif"
        log "  VM tap path enabled: host tap iface=$tapif (v3.3/v2.1 will use --target-vm $tapif)"
    fi

    # Hard-pin the VM's vCPU threads to this instance's core-set (taskset execs
    # qemu, so $! stays the qemu PID). 1/3 footprint; pairwise aggressor -> set B.
    local pin=(); local _cpuset; _cpuset="$(_current_cpuset)"
    [ -n "$_cpuset" ] && pin=( taskset -c "$_cpuset" )
    "${pin[@]}" qemu-system-x86_64 -enable-kvm -nographic \
        -name "$name" \
        -smp "$VM_CPUS" -m "$VM_MEM" \
        -drive "file=$overlay,if=virtio,format=qcow2" \
        -drive "file=$tmpdir/seed.iso,if=virtio,format=raw" \
        "${netdev_args[@]}" \
        > "$logfile" 2>&1 &
    local qpid=$!
    VM_HOST_PIDS+=("$qpid")
    echo "$qpid"
}

# Options for every SSH/SCP into a guest. A guest that stops answering (qemu
# pauses it when its overlay cannot grow) fails the call instead of hanging
# the run: ConnectTimeout also bounds the banner exchange.
VMG_SSH_OPTS=(-o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null
              -o ConnectTimeout=10 -o ServerAliveInterval=15 -o ServerAliveCountMax=4)

# Tracks ephemeral SSH keys + per-VM ports for vm-guest cleanup.
VM_GUEST_KEYS=()
VM_GUEST_PORTS=()

_vm_guest_cleanup() {
    local k
    for k in "${VM_GUEST_KEYS[@]:-}"; do
        [ -n "$k" ] && [ -f "$k" ] && rm -f "$k" "$k.pub"
    done
    VM_GUEST_KEYS=()
    VM_GUEST_PORTS=()
}

# Allocate a free TCP port in 12200–12299 for SSH forward to a vm-guest VM.
_vm_alloc_port() {
    local p used
    for p in $(seq 12200 12299); do
        used=$(ss -tln 2>/dev/null | awk -v p=":$p$" '$4 ~ p {print}' | wc -l)
        if [ "$used" -eq 0 ] && ! printf '%s\n' "${VM_GUEST_PORTS[@]:-}" | grep -qx "$p"; then
            echo "$p"; return 0
        fi
    done
    echo ""
    return 1
}

launch_workload_vm_guest() {
    # Workload + profiler run INSIDE the guest. Cloud-init provisions an
    # ephemeral SSH keypair so the host can scp the profiler binary in,
    # launch it via SSH, and scp results back. Requires the qcow2 to have
    # cloud-init + sshd + (kernel headers for stap variants OR libbpf for
    # eBPF variants); pre-installing IntP build dependencies in the qcow2
    # is RECOMMENDED to keep launch latency tractable.
    #
    # The function exports VM_GUEST_SSH_PORT, VM_GUEST_SSH_KEY, VM_GUEST_NAME
    # so run_profiler_inguest_vm() can use them. Returns qemu host PID.
    local logfile="$1" duration="$2" args="$3" name="$4"
    CURRENT_WORKLOAD_CGROUP=""
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: qemu-system-x86_64 -enable-kvm -cpu host,pmu=on + cloud-init SSH ... stress-ng $args"
        echo $$
        return 0
    fi
    [ -z "$VM_IMAGE" ] || [ ! -f "$VM_IMAGE" ] && die "vm-guest needs VM_IMAGE: '$VM_IMAGE'"
    [ -e /dev/kvm ] || die "/dev/kvm absent — vm-guest unavailable"
    command -v qemu-system-x86_64 >/dev/null 2>&1 || die "qemu-system-x86_64 not in PATH"
    command -v cloud-localds >/dev/null 2>&1 || die "cloud-localds not in PATH"
    command -v ssh >/dev/null 2>&1 || die "ssh client missing (apt: openssh-client)"

    local tmpdir; tmpdir="$(_vm_mktemp intp-vmg)"
    VM_TMPDIRS+=("$tmpdir")
    local sshport; sshport=$(_vm_alloc_port)
    [ -z "$sshport" ] && die "no free TCP port in 12200-12299 for vm-guest SSH"
    VM_GUEST_PORTS+=("$sshport")

    # Ephemeral keypair, deleted on EXIT trap (_vm_guest_cleanup)
    ssh-keygen -t ed25519 -N '' -q -f "$tmpdir/key"
    VM_GUEST_KEYS+=("$tmpdir/key")
    local pubkey; pubkey=$(cat "$tmpdir/key.pub")

    # An image that has both programs needs no package at boot. The lists of packages that
    # the guest otherwise fetches overlap the first seconds of the load, and take as long
    # as the network of the day. The timers of a system that was off for days start an
    # upgrade in the first hour after a boot, during some of the loads (D63).
    local packages="package_update: true
packages: [stress-ng, openssh-server]"
    [ "${INTP_BENCH_VM_PACKAGES:-1}" = 1 ] || packages="package_update: false
bootcmd:
  - [ systemctl, mask, --now, apt-daily.timer, apt-daily-upgrade.timer, fwupd-refresh.timer, man-db.timer, motd-news.timer ]"

    cat > "$tmpdir/user-data" <<EOF
#cloud-config
$packages
users:
  - name: intp
    ssh_authorized_keys: ["$pubkey"]
    sudo: ALL=(ALL) NOPASSWD:ALL
    shell: /bin/bash
    groups: [sudo]
runcmd:
  - [ systemctl, enable, --now, ssh ]
EOF
    cat > "$tmpdir/meta-data" <<EOF
instance-id: intp-bench-$name
local-hostname: intp-bench
EOF
    cloud-localds "$tmpdir/seed.iso" "$tmpdir/user-data" "$tmpdir/meta-data" \
        || die "cloud-localds failed for vm-guest $name"

    # Per-instance qcow2 OVERLAY backed by the read-only base image. qemu
    # write-locks the image it opens, so two concurrent VMs (pairwise: aggressor +
    # victim) cannot both open $VM_IMAGE directly -- the 2nd fails to start and its
    # sshd is unreachable ("port refused"). A copy-on-write overlay per VM lets any
    # number of VMs share the base read-only (the vpmu-probe.sh pattern). Used for
    # solo too (one code path); cleaned with $tmpdir on EXIT.
    local overlay="$tmpdir/overlay.qcow2"
    qemu-img create -q -f qcow2 -b "$VM_IMAGE" -F qcow2 "$overlay" \
        || die "qemu-img overlay create failed for vm-guest $name (base: $VM_IMAGE)"

    # -cpu host,pmu=on (C25/P5): expose the host CPU model + a virtual PMU to
    # the guest so the in-guest profiler can read perf LLC counters => llcmr is
    # measurable in vm-guest (directional). Requires KVM (-enable-kvm, present).
    # Without it the guest gets qemu64 with no PMU and llcmr degrades to 0.
    # (Real-NIC netp/nets via a TAP device is wired with the cross-env-net
    # dispatch; vm-guest keeps -netdev user for the SSH-based profiler launch.)
    # Hard-pin the vCPU threads to this instance's core-set (taskset execs qemu,
    # so $! stays the qemu PID). 1/3 footprint; pairwise aggressor VM -> set B.
    local pin=(); local _cpuset; _cpuset="$(_current_cpuset)"
    [ -n "$_cpuset" ] && pin=( taskset -c "$_cpuset" )
    "${pin[@]}" qemu-system-x86_64 -enable-kvm -nographic \
        -name "$name" \
        -cpu host,pmu=on \
        -smp "$VM_CPUS" -m "$VM_MEM" \
        -drive "file=$overlay,if=virtio,format=qcow2" \
        -drive "file=$tmpdir/seed.iso,if=virtio,format=raw" \
        -netdev user,id=n0,hostfwd=tcp::${sshport}-:22 \
        -device virtio-net-pci,netdev=n0 \
        > "$logfile" 2>&1 &
    local qpid=$!
    VM_HOST_PIDS+=("$qpid")

    # Wait for sshd, 60 tries of 2 s. Cloud images usually boot in 30-60 s. A guest that
    # stalls after its sshd answered costs 10 s per try, not the minute of VMG_SSH_OPTS.
    local i
    for i in $(seq 1 60); do
        if ssh -o ConnectTimeout=2 -o ServerAliveInterval=2 -o ServerAliveCountMax=5 "${VMG_SSH_OPTS[@]}" \
               -i "$tmpdir/key" -p "$sshport" intp@127.0.0.1 'true' >/dev/null 2>&1; then
            break
        fi
        sleep 2
    done

    # Persist the per-run state for run_profiler_inguest_vm()
    echo "$sshport"   > "$tmpdir/.sshport"
    echo "$tmpdir"    > "$tmpdir/.tmpdir"
    export INTP_VMG_TMPDIR="$tmpdir"
    export INTP_VMG_SSHPORT="$sshport"

    # Start stress-ng inside the guest, in a DEDICATED guest cgroup, so the in-guest
    # profiler scopes to the whole stress-ng tree via --cgroup instead of --pids on
    # the (idle) supervisor PID (T1). NEW (vm-guest pairwise reorder): the workload
    # start is SPLIT out into _vmg_start_workload and SKIPPED under INTP_VMG_BOOT_ONLY
    # so the pairwise path can boot the aggressor VM idle, boot the victim VM cleanly,
    # and only then trigger the aggressor attack (see stage_pairwise / run_one). For
    # solo + the victim, the workload still starts here, right after boot.
    # COMPOSE suites scope via a guest systemd SLICE (the in-guest docker uses
    # the systemd cgroup driver; the staged launcher parents every service
    # under it) -- deterministic, so no return channel from the guest is
    # needed. Other specs keep the plain delegated cgroup dir.
    local guest_cg="/sys/fs/cgroup/intp-vmg-wl"
    [[ "$args" == COMPOSE:* ]] && guest_cg="/sys/fs/cgroup/intpvmgwl.slice"
    local gpid=0
    if [ "${INTP_VMG_BOOT_ONLY:-0}" = "1" ]; then
        log "  vm-guest $name: booted idle (boot-only); workload deferred to the attack trigger"
    else
        gpid=$(_vmg_start_workload "$tmpdir" "$sshport" "$guest_cg" "$args" "$duration")
    fi
    # Return host-side qemu PID so the existing stop_workload path can kill it. The
    # guest workload cgroup (profiler scoping) + PID (informational) are published.
    export INTP_VMG_GUEST_PID="$gpid"
    export INTP_VMG_GUEST_CGROUP="$guest_cg"
    # C25/P5: the exports above are lost across the launch_workload subshell; publish
    # the vm-guest state (incl. for boot-only, so the caller can trigger the attack).
    _vmg_publish_state "$logfile" "$tmpdir" "$sshport" "$gpid" "$guest_cg"
    echo "$qpid"
}

launch_workload_container_full() {
    # All-in-one container: HDFS + Spark + workload + profiler INSIDE.
    # Host-side HDFS/YARN must already be paused (host-services.sh pause).
    # This is the deployment-isolated mode for paper-grade comparisons.
    #
    # The variant is read from $CURRENT_VARIANT (set by run_one before launch).
    # Output: profiler.tsv lands in the bind-mounted $RUN_OUTDIR via
    # /opt/results inside the container.
    local logfile="$1" duration="$2" args="$3" name="$4"
    CURRENT_WORKLOAD_CGROUP=""
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: container-full $INTP_FULL_IMAGE run-stressng $CURRENT_VARIANT $args (${duration}s)"
        echo $$
        return 0
    fi
    if ! command -v docker >/dev/null 2>&1; then
        warn "docker not installed -- container-full launch failed"
        echo 0; return 1
    fi
    if ! docker image inspect "$INTP_FULL_IMAGE" >/dev/null 2>&1; then
        warn "image '$INTP_FULL_IMAGE' not found — build with bench/deploy/build-full-image.sh"
        echo 0; return 1
    fi
    docker rm -f "$name" >/dev/null 2>&1 || true

    # Detect host-services pause status and warn loudly if HDFS/YARN still up
    # (port 9000 collision would fail HDFS startup inside container).
    if ss -tln 2>/dev/null | awk '{print $4}' | grep -qE ':9000$'; then
        warn "host port 9000 is still bound — pause host services first:"
        warn "  bash bench/deploy/host-services.sh pause"
    fi

    # The container needs SYS_ADMIN for SystemTap variants and CAP_BPF/PERFMON
    # for v3/v3.1; we grant the union since one image handles all variants.
    docker run --rm -d --name "$name" \
        --network host \
        --cap-add SYS_ADMIN --cap-add SYS_RESOURCE --cap-add SYS_NICE \
        --cap-add NET_ADMIN --cap-add CAP_PERFMON --cap-add CAP_BPF \
        -v "$REPO_ROOT:/opt/intp:ro" \
        -v "$RUN_OUTDIR:/opt/results" \
        -v /sys/kernel/btf:/sys/kernel/btf:ro \
        -v /sys/fs/resctrl:/sys/fs/resctrl \
        -v /usr/lib/modules:/usr/lib/modules:ro \
        -e "INTP_DURATION=$duration" \
        -e "INTP_INTERVAL=$INTERVAL" \
        "$INTP_FULL_IMAGE" \
        bash -lc "intp-entrypoint start-hdfs && \
                  intp-entrypoint run-stressng $CURRENT_VARIANT $args" \
        > "$logfile" 2>&1
    # Return container's host PID (qemu/main process) for stop_workload tracking.
    local cpid
    cpid=$(docker inspect -f '{{.State.Pid}}' "$name" 2>/dev/null || echo 0)
    echo "$cpid"
}

launch_workload_vm_full() {
    # All-in-one VM: HDFS + Spark + workload + profiler INSIDE the guest.
    # Requires INTP_FULL_VM_IMAGE pointing at a qcow2 produced by
    # bench/deploy/build-full-vm.sh. SSH key + 9p share scaffolded by
    # cloud-init as in launch_workload_vm_guest, but the entrypoint is the
    # baked-in /usr/local/bin/intp-entrypoint script.
    local logfile="$1" duration="$2" args="$3" name="$4"
    CURRENT_WORKLOAD_CGROUP=""
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: vm-full $INTP_FULL_VM_IMAGE boot + intp-entrypoint run-stressng $CURRENT_VARIANT $args"
        echo $$
        return 0
    fi
    [ -z "$INTP_FULL_VM_IMAGE" ] || [ ! -f "$INTP_FULL_VM_IMAGE" ] && \
        die "vm-full needs INTP_FULL_VM_IMAGE (build via bench/deploy/build-full-vm.sh): '$INTP_FULL_VM_IMAGE'"
    [ -e /dev/kvm ] || die "/dev/kvm absent — vm-full unavailable"
    command -v qemu-system-x86_64 >/dev/null 2>&1 || die "qemu-system-x86_64 not in PATH"
    command -v cloud-localds >/dev/null 2>&1 || die "cloud-localds not in PATH"

    local tmpdir; tmpdir="$(_vm_mktemp intp-vmf)"
    VM_TMPDIRS+=("$tmpdir")
    local sshport; sshport=$(_vm_alloc_port)
    [ -z "$sshport" ] && die "no free TCP port for vm-full SSH"
    VM_GUEST_PORTS+=("$sshport")

    ssh-keygen -t ed25519 -N '' -q -f "$tmpdir/key"
    VM_GUEST_KEYS+=("$tmpdir/key")
    local pubkey; pubkey=$(cat "$tmpdir/key.pub")

    cat > "$tmpdir/user-data" <<EOF
#cloud-config
users:
  - name: intp
    ssh_authorized_keys: ["$pubkey"]
    sudo: ALL=(ALL) NOPASSWD:ALL
    shell: /bin/bash
    groups: [sudo]
runcmd:
  - [ systemctl, enable, --now, ssh ]
  - [ bash, -lc, "intp-entrypoint start-hdfs >> /var/log/intp-bootstrap.log 2>&1 &" ]
EOF
    cat > "$tmpdir/meta-data" <<EOF
instance-id: intp-bench-$name
local-hostname: intp-bench
EOF
    cloud-localds "$tmpdir/seed.iso" "$tmpdir/user-data" "$tmpdir/meta-data" \
        || die "cloud-localds failed for vm-full $name"

    # Per-instance qcow2 overlay over the read-only base (see launch_workload_vm_guest):
    # qemu write-locks the image, so concurrent VMs each need their own overlay.
    local overlay="$tmpdir/overlay.qcow2"
    qemu-img create -q -f qcow2 -b "$INTP_FULL_VM_IMAGE" -F qcow2 "$overlay" \
        || die "qemu-img overlay create failed for vm-full $name (base: $INTP_FULL_VM_IMAGE)"

    # Hard-pin the vCPU threads to this instance's core-set (taskset execs qemu,
    # so $! stays the qemu PID). 1/3 footprint; pairwise aggressor VM -> set B.
    local pin=(); local _cpuset; _cpuset="$(_current_cpuset)"
    [ -n "$_cpuset" ] && pin=( taskset -c "$_cpuset" )
    "${pin[@]}" qemu-system-x86_64 -enable-kvm -nographic \
        -name "$name" \
        -smp "$VM_CPUS" -m "$VM_MEM" \
        -drive "file=$overlay,if=virtio,format=qcow2" \
        -drive "file=$tmpdir/seed.iso,if=virtio,format=raw" \
        -netdev user,id=n0,hostfwd=tcp::${sshport}-:22 \
        -device virtio-net-pci,netdev=n0 \
        > "$logfile" 2>&1 &
    local qpid=$!
    VM_HOST_PIDS+=("$qpid")

    # Wait for sshd
    local i
    for i in $(seq 1 90); do
        if ssh -o ConnectTimeout=2 "${VMG_SSH_OPTS[@]}" \
               -i "$tmpdir/key" -p "$sshport" intp@127.0.0.1 'true' >/dev/null 2>&1; then
            break
        fi
        sleep 2
    done

    export INTP_VMG_TMPDIR="$tmpdir"
    export INTP_VMG_SSHPORT="$sshport"

    # Launch workload+profiler via the baked-in entrypoint, results land in
    # /opt/results inside guest; we scp profiler.tsv back via run_profiler
    # (vm-full reuses the vm-guest profiler-fetch path).
    ssh "${VMG_SSH_OPTS[@]}" \
        -i "$tmpdir/key" -p "$sshport" intp@127.0.0.1 \
        "sudo bash -lc 'INTP_DURATION=$duration INTP_INTERVAL=$INTERVAL \
            intp-entrypoint run-stressng $CURRENT_VARIANT $args > /tmp/wl.log 2>&1 &'" \
        || warn "ssh dispatch to vm-full failed for $name"
    sleep 1
    echo "$qpid"
}

launch_workload() {
    # $1 env, $2 logfile, $3 duration, $4 stress_args, $5 unique_name
    # Clear the VM tap iface before every workload; only launch_workload_vm
    # under INTP_BENCH_VM_TAP=1 re-sets it. Prevents a prior VM-tap run from
    # leaking --target-vm into a later bare/container/SLIRP run.
    CURRENT_VM_TAP_IFACE=""
    case "$1" in
        bare)             launch_workload_bare            "$2" "$3" "$4" "$5" ;;
        container)        launch_workload_container       "$2" "$3" "$4" "$5" ;;
        container-podman) launch_workload_container_podman "$2" "$3" "$4" "$5" ;;
        container-k8s)    launch_workload_container_k8s   "$2" "$3" "$4" "$5" ;;
        container-lxc)    launch_workload_container_lxc   "$2" "$3" "$4" "$5" ;;
        container-guest)  launch_workload_container_guest "$2" "$3" "$4" "$5" ;;
        container-full)   launch_workload_container_full  "$2" "$3" "$4" "$5" ;;
        vm)               launch_workload_vm              "$2" "$3" "$4" "$5" ;;
        vm-guest)         launch_workload_vm_guest        "$2" "$3" "$4" "$5" ;;
        vm-full)          launch_workload_vm_full         "$2" "$3" "$4" "$5" ;;
        *) die "Unknown env: $1" ;;
    esac
}

stop_workload() {
    local env="$1" pid="$2" name="$3" cgroup_path="${4:-}"
    [ "$DRY_RUN" -eq 1 ] && return 0
    # Compose suites (bare = compose-on-host, container): tear down the whole
    # project by its label (project name is deterministic from $name, same fn
    # the launcher used). -v wipes volumes so reps start from identical state.
    if [ "$env" = "bare" ] || [ "$env" = "container" ]; then
        local _proj; _proj="$(_compose_project_name "$name")"
        if command -v docker >/dev/null 2>&1 && \
           [ -n "$(docker ps -aq --filter "label=com.docker.compose.project=$_proj" 2>/dev/null)" ]; then
            docker compose -p "$_proj" down -v -t 10 >/dev/null 2>&1 || true
            # Reap the (now empty) parent: the slice under the systemd driver,
            # the raw cgroup dir under cgroupfs. Both best-effort.
            systemctl stop "$(_compose_slice_name "$name")" 2>/dev/null || true
            [ -n "$cgroup_path" ] && rmdir "$cgroup_path" 2>/dev/null || true
            return 0
        fi
    fi
    case "$env" in
        bare)
            terminate_pid_gracefully "$pid" "stop_workload/bare/$name"
            if [ -n "$cgroup_path" ] && [ -d "$cgroup_path" ]; then
                rmdir "$cgroup_path" 2>/dev/null || true
            fi
            ;;
        container|container-guest|container-full)
            docker rm -f "$name" >/dev/null 2>&1 || true
            ;;
        container-podman)
            # Mirrors the docker arm; --rm already reaps a finished container,
            # this force-removes a still-running one. Best-effort, never aborts.
            "$PODMAN_BIN" rm -f "$name" >/dev/null 2>&1 || true
            ;;
        container-k8s)
            # Mirrors the docker/podman arm: force-delete the pod (and its
            # containerd scope cgroup) whether finished or still Running.
            # restartPolicy Never means it won't relaunch. Best-effort.
            "$KUBECTL" delete pod "$(_k8s_pod_name "$name")" -n "$K8S_NS" \
                --force --grace-period=0 >/dev/null 2>&1 || true
            ;;
        container-lxc)
            # Deleting the instance stops it and reaps its cgroup; --force
            # covers a still-running container. Sanitize to the same name the
            # launcher used (incus name rules). Best-effort, never aborts.
            "$LXC_BIN" delete --force "$(_lxc_instance_name "$name")" >/dev/null 2>&1 || true
            ;;
        vm|vm-full)
            local _vmdir; _vmdir="$(_vm_tmpdir_of_pid "$pid")"
            terminate_pid_gracefully "$pid" "stop_workload/$env/$name"
            _vm_forget_host_pid "$pid"
            _vm_reap_tmpdir "$_vmdir"
            ;;
        vm-guest)
            local _vmgdir; _vmgdir="$(_vm_tmpdir_of_pid "$pid")"
            # Best-effort guest-side cleanup before host-side qemu kill.
            if [ -n "${INTP_VMG_TMPDIR:-}" ] && [ -d "$INTP_VMG_TMPDIR" ]; then
                local sshport="${INTP_VMG_SSHPORT:-}"
                if [ -n "$sshport" ]; then
                    ssh -o ConnectTimeout=3 "${VMG_SSH_OPTS[@]}" \
                        -i "$INTP_VMG_TMPDIR/key" -p "$sshport" intp@127.0.0.1 \
                        'sudo poweroff' 2>/dev/null || true
                fi
            fi
            sleep 2
            terminate_pid_gracefully "$pid" "stop_workload/vm-guest/$name"
            _vm_forget_host_pid "$pid"
            _vm_reap_tmpdir "$_vmgdir"
            ;;
    esac
    _workdir_remove "$name"
}

# -----------------------------------------------------------------------------
# 10. Profiler launchers (one per variant)
#
# All write their output to $outfile in a normalised TSV: 7 metrics per row,
# whitespace-separated, optionally with a `# header` line. The plot script
# treats `--` as missing.
# -----------------------------------------------------------------------------

start_resctrl_helper() {
    [ "$ACTIVE_RESCTRL_HELPER" -eq 1 ] && return 0
    [ "$DRY_RUN" -eq 1 ] && { ACTIVE_RESCTRL_HELPER=1; return 0; }
    if [ -x "$RESCTRL_HELPER" ]; then
        "$RESCTRL_HELPER" start >/dev/null 2>&1 || true
    fi
    # Also create our own monitoring group "intp-bench" so groundtruth can
    # read the same numbers the profiler sees. Resctrl is reference-counted.
    if [ -d /sys/fs/resctrl ] && [ ! -d /sys/fs/resctrl/intp-bench ]; then
        mkdir -p /sys/fs/resctrl/intp-bench 2>/dev/null || true
    fi
    ACTIVE_RESCTRL_HELPER=1
}

stop_resctrl_helper() {
    [ "$ACTIVE_RESCTRL_HELPER" -eq 0 ] && return 0
    [ "$DRY_RUN" -eq 1 ] && { ACTIVE_RESCTRL_HELPER=0; return 0; }
    rmdir /sys/fs/resctrl/intp-bench 2>/dev/null || true
    [ -x "$RESCTRL_HELPER" ] && "$RESCTRL_HELPER" stop >/dev/null 2>&1 || true
    ACTIVE_RESCTRL_HELPER=0
}

# Force-unload all lingering stap_ kernel modules with retry + exponential
# backoff.  Called before every V1 stap launch and periodically between runs.
# Prevents the module-accumulation pattern that drains systemd DBus budget
# and stalls pam_systemd scope creation on the next SSH login.
stap_deep_cleanup() {
    local context="${1:-cleanup}"
    pkill -9 -f stapio  2>/dev/null || true
    pkill -9 -f staprun 2>/dev/null || true
    sleep 1
    local attempt mods
    for attempt in 1 2 3 4 5; do
        mods=$(lsmod | awk '/^stap_/ {print $1}')
        [ -z "$mods" ] && break
        for m in $mods; do
            rmmod "$m" 2>/dev/null || true
        done
        sleep "$attempt"
    done
    local remaining
    remaining=$(lsmod | awk '/^stap_/ {print $1}' | wc -l)
    if [ "$remaining" -gt 0 ]; then
        warn "[stap_deep_cleanup/$context] $remaining stap_ module(s) still loaded after 5 attempts; systemd may degrade"
    else
        log "[stap_deep_cleanup/$context] OK (0 stap_ modules in kernel)"
    fi
}

# Resolve the comm-name to attach SystemTap probes against. The launch wrapper
# is `bash -c '...; exec stress-ng'`, so during a small race window
# /proc/$pid/comm reads as "bash" before exec. If we trace "bash" we end up
# self-monitoring the orchestration scripts, which creates recursive probe
# pressure and can deadlock the kernel under load. Wait briefly for exec to
# land, and refuse to ever target shell wrappers.
_detect_stap_target() {
    local pid="$1"
    local target="stress-ng"
    if [ -n "$pid" ] && [ "$pid" != "0" ] && [ -d "/proc/$pid" ]; then
        local _try
        for _try in 1 2 3 4 5 6 7 8 9 10; do
            target=$(awk '{print $2}' /proc/$pid/stat 2>/dev/null | tr -d '()')
            case "$target" in
                bash|sh|dash|"") sleep 0.5 ;;
                *) break ;;
            esac
        done
        case "$target" in
            bash|sh|dash|"") target="stress-ng" ;;
        esac
    fi
    printf '%s' "$target"
}

# stap_options VARIANT -- sets STAP_OPTIONS, the same for the module that the
# build stage makes ahead and for the runs, so that stap finds it again.
stap_options() {
    STAP_OPTIONS=(--suppress-handler-errors -g
        -B CONFIG_MODVERSIONS=y
        -DMAXSKIPPED=1000000
        -DSTP_OVERLOAD_THRESHOLD=2000000000LL
        -DSTP_OVERLOAD_INTERVAL=1000000000LL)
    # Variant-specific stap globals (v1.1 takes NIC line rate via -G so the
    # netphy denominator adapts to 1/10/25/40/100 GbE without recompiling).
    # `capabilities.env` was written at orchestrator startup but not eval'd
    # into this shell; sourcing it here is cheap and keeps the function
    # self-contained.
    if [ "$1" = "v1.1" ]; then
        local nic_mbps="${INTP_NIC_SPEED_MBPS:-}"
        if [ -z "$nic_mbps" ] && [ -f "$OUTPUT_DIR/capabilities.env" ]; then
            nic_mbps=$(awk -F= '/^INTP_NIC_SPEED_MBPS=/{print $2}' "$OUTPUT_DIR/capabilities.env" | head -1)
        fi
        if [ -n "$nic_mbps" ] && [ "$nic_mbps" -gt 0 ] 2>/dev/null; then
            STAP_OPTIONS+=(-G "nic_bytes_per_sec=$((nic_mbps * 125000))")
        fi
    fi
}

# stap_build_ahead VARIANT -- compiles the script for stress-ng before any load
# runs. The first time, stap reads the debug symbols of the kernel, 750 MB on
# Ubuntu 22.04, and that can take longer than the 30 s that a run waits (D58).
stap_build_ahead() {
    local variant="$1" stp log
    case "$variant" in
        v0.1) stp=$V0_1_STP ;;
        v0.2) stp=$V0_2_RECAL_STP ;;
        v1)   stp=$V1_STP ;;
        v1.1) stp=$V1_1_STP ;;
    esac
    log "Compiling the script of $variant..."
    [ "$DRY_RUN" -eq 0 ] || return 0
    command -v stap >/dev/null || return 0
    log=$(mktemp)
    stap_options "$variant"
    if { [ "$variant" != v0.2 ] || "$V0_2_GENERATOR"; } >"$log" 2>&1 &&
            stap -p4 "${STAP_OPTIONS[@]}" "$stp" stress-ng >>"$log" 2>&1; then :; else
        warn "the script of $variant does not compile:"
        tail -5 "$log" >&2
    fi
    rm -f "$log"
}

run_profiler_systemtap() {
    # $1 variant, $2 stp_path, $3 outfile, $4 duration, $5 target_pid
    local variant="$1" stp="$2" outfile="$3" duration="$4" pid="$5"
    local stap_log="${outfile%.tsv}.stap.log"
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: stap -g $stp <target> for ${duration}s -> $outfile"
        printf 'netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\n' > "$outfile"
        echo 0 > "$outfile.samples"
        return 0
    fi

    # SystemTap pre-run: increment run counter, clean any modules left from the
    # previous run, and do a full deep pause every V3_DEEP_CLEANUP_EVERY runs so
    # the kernel fully reclaims resources before loading the next stap_ module.
    # Applies to all stap-based variants (v0, v0.1, v1, v1.1) since any of them can
    # leak modules under load if a stapio orphan survives.
    case "$variant" in
        v0)
            V0_RUN_COUNT=$((V0_RUN_COUNT + 1))
            stap_deep_cleanup "pre-run-${variant}-${V0_RUN_COUNT}"
            if [ "$V0_RUN_COUNT" -gt 1 ] && [ $(( (V0_RUN_COUNT - 1) % V0_DEEP_CLEANUP_EVERY )) -eq 0 ]; then
                log "[$variant] periodic deep pause at run ${V0_RUN_COUNT} (every ${V0_DEEP_CLEANUP_EVERY} runs) — sleeping 8s"
                sleep 8
            fi
            ;;
        v0.1|v1|v1.1)
            V3_RUN_COUNT=$((V3_RUN_COUNT + 1))
            stap_deep_cleanup "pre-run-${variant}-${V3_RUN_COUNT}"
            if [ "$V3_RUN_COUNT" -gt 1 ] && [ $(( (V3_RUN_COUNT - 1) % V3_DEEP_CLEANUP_EVERY )) -eq 0 ]; then
                log "[$variant] periodic deep pause at run ${V3_RUN_COUNT} (every ${V3_DEEP_CLEANUP_EVERY} runs) — sleeping 8s"
                sleep 8
            fi
            ;;
    esac
    if [ "$variant" = "v1" ]; then
        start_resctrl_helper
    fi

    local target
    target=$(_detect_stap_target "$pid")
    log "  [$variant] stap target=$target (pid=$pid)"

    stap_options "$variant"
    stap "${STAP_OPTIONS[@]}" "$stp" "$target" > "$stap_log" 2>&1 &
    local stap_pid=$!

    # Wait for /proc/.../intestbench
    local intestbench=""
    for _ in $(seq 1 30); do
        intestbench=$(find /proc/systemtap -name intestbench 2>/dev/null | head -1)
        [ -n "$intestbench" ] && break
        sleep 1
    done

    {
        printf '# variant=%s probe=%s pid=%s\n' "$variant" "$target" "$pid"
        printf 'ts\tnetp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\n'
    } > "$outfile"

    if [ -z "$intestbench" ]; then
        warn "[$variant] /proc/systemtap/intestbench did not appear after 30s"
        terminate_pid_gracefully "$stap_pid" "stap/startup-timeout" || true
        stap_deep_cleanup "startup-timeout"
        echo 0 > "$outfile.samples"
        return 1
    fi

    local end=$(($(date +%s) + duration))
    while [ "$(date +%s)" -lt "$end" ]; do
        local ts; ts=$(date +%s.%N)
        local line
        line=$(timeout "$SYSTEMTAP_READ_TIMEOUT_S" awk '/^[0-9]/{l=$0}END{print l}' "$intestbench" 2>/dev/null || true)
        if [ -n "$line" ]; then
            printf '%s\t%s\n' "$ts" "$line" >> "$outfile"
        else
            warn "[$variant] sample read timeout/empty at ts=$ts"
        fi
        sleep "$INTERVAL"
    done

    terminate_pid_gracefully "$stap_pid" "stap/post-run" || true
    stap_deep_cleanup "post-run"

    awk '/^[0-9]/{n++}END{print n+0}' "$outfile" > "$outfile.samples"
}

run_profiler_systemtap_v0() {
    # V0 wraps run_profiler_systemtap with a per-run recalibration step plus
    # the forensic stall watchdog. The 2022 baseline embeds NIC/LLC/IMC/CMT/
    # MEM-BW constants for the original PUCRS dev machine; on any other host
    # they would produce garbage normalisation. generate-stp.sh sources
    # shared/intp-detect.sh, substitutes placeholders in intp.stp.template,
    # and writes intp.recal.stp. v0-stall-monitor.sh runs in parallel and
    # captures dmesg / sysrq evidence the moment stall indicators trip.
    local outfile="$1" duration="$2" pid="$3"
    local kv_log="${outfile%.tsv}.v0-calibration.kv"
    local monitor_dir
    monitor_dir="$(dirname -- "$outfile")/stall-monitor"
    local monitor_pid=""

    _v0_stop_monitor() {
        if [ -n "$monitor_pid" ] && kill -0 "$monitor_pid" 2>/dev/null; then
            kill -TERM "$monitor_pid" 2>/dev/null || true
            wait "$monitor_pid" 2>/dev/null || true
        fi
    }

    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: $V0_GENERATOR -> $V0_RECAL_STP ; v0-stall-monitor.sh -> $monitor_dir ; stap $V0_RECAL_STP <target> for ${duration}s -> $outfile"
        : > "$kv_log"
        run_profiler_systemtap v0 "$V0_RECAL_STP" "$outfile" "$duration" "$pid"
        return $?
    fi

    if [ ! -x "$V0_GENERATOR" ]; then
        warn "[v0] generator not executable ($V0_GENERATOR)"
        return 1
    fi
    # The generator is frozen like the rest of v0. It takes INTP_MEM_BW_MBPS
    # for Mbit/s and would write an eighth of the ceiling into the script, so
    # it gets eight times the value (D57).
    if ! INTP_BENCH_MEM_BW_MAX_BPS="${_MEM_BW_MAX_BPS_RESOLVED:+$((_MEM_BW_MAX_BPS_RESOLVED * 8))}" \
            "$V0_GENERATOR" > "$kv_log" 2>"${kv_log%.kv}.err"; then
        warn "[v0] generate-stp.sh failed (rc=$?); see ${kv_log%.kv}.err"
        cat "${kv_log%.kv}.err" >&2 || true
        return 1
    fi

    mkdir -p "$monitor_dir"
    if [ -x "$REPO_ROOT/bench/v0-stall-monitor.sh" ]; then
        OUT_DIR="$monitor_dir" TARGET_PID=AUTO \
            "$REPO_ROOT/bench/v0-stall-monitor.sh" \
            >"$monitor_dir/monitor.log" 2>&1 &
        monitor_pid=$!
    else
        warn "[v0] v0-stall-monitor.sh missing/not exec; running without forensic capture"
    fi

    # Ensure the monitor is reaped on timeout / crash / normal exit.
    trap '_v0_stop_monitor' EXIT
    run_profiler_systemtap v0 "$V0_RECAL_STP" "$outfile" "$duration" "$pid"
    local rc=$?
    _v0_stop_monitor
    trap - EXIT
    return $rc
}

run_profiler_systemtap_v0_2() {
    # v0.2 = V0-faithful stap + userspace helper, targeting kernel 5.15 GA.
    # The stap script keeps V0's probe set for netp/nets/blk/llcmr/cpu and
    # reads mbw/llcocc from /tmp/intp-v0.2-hw-data which intp-helper writes
    # once per second via perf_event_open(2) + resctrl mon_groups -- bypassing
    # V0's RCU-unsafe in-probe operations that destabilise stap on Ubuntu
    # 22.04's 5.15 kernel.
    #
    # This wrapper combines V0's per-rep recalibration + stall watchdog with
    # V1.1's helper-launch pattern. Helper env knobs (DRAM_BW_MBPS, L3_SIZE_KB,
    # IMC_PMU_TYPE) come from shared/intp-detect.sh output captured into the
    # calibration KV log.
    local outfile="$1" duration="$2" pid="$3"
    local kv_log="${outfile%.tsv}.v0.2-calibration.kv"
    local helper_log="${outfile%.tsv}.helper.log"
    local monitor_dir
    monitor_dir="$(dirname -- "$outfile")/stall-monitor"
    local monitor_pid=""
    local helper_pid=""

    _v0_2_stop_monitor() {
        if [ -n "$monitor_pid" ] && kill -0 "$monitor_pid" 2>/dev/null; then
            kill -TERM "$monitor_pid" 2>/dev/null || true
            wait "$monitor_pid" 2>/dev/null || true
        fi
    }
    _v0_2_stop_helper() {
        if [ -n "$helper_pid" ] && kill -0 "$helper_pid" 2>/dev/null; then
            kill -TERM "$helper_pid" 2>/dev/null || true
            local _try
            for _try in 1 2 3 4 5; do
                kill -0 "$helper_pid" 2>/dev/null || break
                sleep 0.5
            done
            kill -KILL "$helper_pid" 2>/dev/null || true
        fi
        wait "$helper_pid" 2>/dev/null || true
    }

    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: $V0_2_GENERATOR -> $V0_2_RECAL_STP ; $V0_2_HELPER <target> & ; v0-stall-monitor.sh -> $monitor_dir ; stap $V0_2_RECAL_STP <target> for ${duration}s -> $outfile"
        : > "$kv_log"
        run_profiler_systemtap v0.2 "$V0_2_RECAL_STP" "$outfile" "$duration" "$pid"
        return $?
    fi

    if [ ! -x "$V0_2_GENERATOR" ]; then
        warn "[v0.2] generator not executable ($V0_2_GENERATOR)"
        return 1
    fi
    if [ ! -x "$V0_2_HELPER" ]; then
        warn "[v0.2] helper not built ($V0_2_HELPER); run 'make -C $REPO_ROOT/variants/v0.2-legacy-intp-baseline'"
        return 1
    fi
    if ! "$V0_2_GENERATOR" > "$kv_log" 2>"${kv_log%.kv}.err"; then
        warn "[v0.2] generate-stp.sh failed (rc=$?); see ${kv_log%.kv}.err"
        cat "${kv_log%.kv}.err" >&2 || true
        return 1
    fi

    # Pipe the matching subset of intp-detect.sh output to the helper via env.
    # Variables already eval'd above by generate-stp.sh; re-source here so we
    # can pass DRAM_BW, L3_SIZE, IMC_PMU_TYPE that the .stp side does not need.
    # DRAM_BW is the ceiling of the campaign (preflight_mem_bw_ceiling).
    local detect_out
    detect_out="$("$REPO_ROOT/shared/intp-detect.sh" 2>/dev/null || true)"
    # shellcheck disable=SC2046
    eval "$(echo "$detect_out" | grep -E '^INTP_[A-Z0-9_]+=' || true)"

    local target
    target=$(_detect_stap_target "$pid")

    mkdir -p "$monitor_dir"
    if [ -x "$REPO_ROOT/bench/v0-stall-monitor.sh" ]; then
        OUT_DIR="$monitor_dir" TARGET_PID=AUTO \
            "$REPO_ROOT/bench/v0-stall-monitor.sh" \
            >"$monitor_dir/monitor.log" 2>&1 &
        monitor_pid=$!
    else
        warn "[v0.2] v0-stall-monitor.sh missing/not exec; running without forensic capture"
    fi

    rm -f /tmp/intp-v0.2-hw-data
    # IMC_PMU_TYPE_FIRST/LAST come from intp-detect.sh's filtered scan of
    # /sys/devices/uncore_imc_<N>/type (free_running pseudos excluded). The
    # helper iterates the full range so multi-channel hosts (SPR: 8 real
    # channels, types 73-80) get accurate mbw; without this it falls back
    # to a single type and undercounts by channel_count×. Parent-env
    # overrides take precedence.
    INTP_HELPER_DRAM_BW_MBPS="${INTP_MEM_BW_MBPS:-}" \
    INTP_HELPER_L3_SIZE_KB="${INTP_LLC_SIZE_KB:-}" \
    INTP_HELPER_IMC_PMU_TYPE="${INTP_IMC_PMU_TYPE:-}" \
    INTP_HELPER_IMC_PMU_TYPE_FIRST="${INTP_HELPER_IMC_PMU_TYPE_FIRST:-${INTP_IMC_PMU_TYPE_FIRST:-}}" \
    INTP_HELPER_IMC_PMU_TYPE_LAST="${INTP_HELPER_IMC_PMU_TYPE_LAST:-${INTP_IMC_PMU_TYPE_LAST:-}}" \
    INTP_HELPER_DATA_FILE="/tmp/intp-v0.2-hw-data" \
        "$V0_2_HELPER" "$target" >"$helper_log" 2>&1 &
    helper_pid=$!
    sleep 0.3

    # Reap helper + monitor on any exit path.
    trap '_v0_2_stop_helper; _v0_2_stop_monitor' EXIT
    run_profiler_systemtap v0.2 "$V0_2_RECAL_STP" "$outfile" "$duration" "$pid"
    local rc=$?
    _v0_2_stop_helper
    _v0_2_stop_monitor
    trap - EXIT
    return $rc
}

run_profiler_systemtap_v1_1() {
    # v1.1 = stap script + userspace helper. Helper owns the RCU-unsafe
    # operations (uncore IMC perf events, resctrl mon_group); the stap
    # script reads /tmp/intp-hw-data from a procfs read probe.
    local outfile="$1" duration="$2" pid="$3"
    local helper_log="${outfile%.tsv}.helper.log"

    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: $V1_1_HELPER <target> & ; stap $V1_1_STP <target> for ${duration}s -> $outfile"
        printf 'netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\n' > "$outfile"
        echo 0 > "$outfile.samples"
        return 0
    fi

    if [ ! -x "$V1_1_HELPER" ]; then
        warn "[v1.1] helper not built ($V1_1_HELPER); run 'make -C $REPO_ROOT/variants/v1.1-stap-modern'"
        return 1
    fi

    local target
    target=$(_detect_stap_target "$pid")

    # Forward the host calibration from intp-detect.sh to the helper, as the
    # v0.2 path does: IMC PMU range (free_running pseudos already filtered
    # out), DRAM bandwidth and L3 size. Empty values (detect failed) make the
    # helper keep its built-in testbed defaults; parent-env overrides win, but
    # not for the DRAM bandwidth, the ceiling of the campaign for all variants
    # (preflight_mem_bw_ceiling).
    local detect_out
    detect_out="$("$REPO_ROOT/shared/intp-detect.sh" 2>/dev/null || true)"
    eval "$(echo "$detect_out" | grep -E '^INTP_(IMC_PMU_TYPE(_FIRST|_LAST)?|MEM_BW_MBPS|LLC_SIZE_KB)=' || true)"

    rm -f /tmp/intp-hw-data
    INTP_HELPER_DRAM_BW_MBPS="${INTP_MEM_BW_MBPS:-}" \
    INTP_HELPER_L3_SIZE_KB="${INTP_HELPER_L3_SIZE_KB:-${INTP_LLC_SIZE_KB:-}}" \
    INTP_HELPER_IMC_PMU_TYPE="${INTP_HELPER_IMC_PMU_TYPE:-${INTP_IMC_PMU_TYPE:-}}" \
    INTP_HELPER_IMC_PMU_TYPE_FIRST="${INTP_HELPER_IMC_PMU_TYPE_FIRST:-${INTP_IMC_PMU_TYPE_FIRST:-}}" \
    INTP_HELPER_IMC_PMU_TYPE_LAST="${INTP_HELPER_IMC_PMU_TYPE_LAST:-${INTP_IMC_PMU_TYPE_LAST:-}}" \
        "$V1_1_HELPER" "$target" >"$helper_log" 2>&1 &
    local helper_pid=$!
    sleep 0.3   # give the helper a moment to open events and write the first line

    run_profiler_systemtap v1.1 "$V1_1_STP" "$outfile" "$duration" "$pid"
    local rc=$?

    if kill -0 "$helper_pid" 2>/dev/null; then
        kill -TERM "$helper_pid" 2>/dev/null || true
        local _try
        for _try in 1 2 3 4 5; do
            kill -0 "$helper_pid" 2>/dev/null || break
            sleep 0.5
        done
        kill -KILL "$helper_pid" 2>/dev/null || true
    fi
    wait "$helper_pid" 2>/dev/null || true

    return "$rc"
}

run_profiler_v2() {
    local outfile="$1" duration="$2" pid="$3" cgroup_path="${4:-}"
    if [ "$DRY_RUN" -eq 1 ]; then
        if [ -n "$cgroup_path" ]; then
            log "DRY: $V2_BIN --interval $INTERVAL --duration $duration --cgroup $cgroup_path -> $outfile"
        elif [ "$V_USE_PID_FILTER" = "1" ] && [ -n "$pid" ] && [ "$pid" != "0" ]; then
            log "DRY: $V2_BIN --interval $INTERVAL --duration $duration --pids $pid -> $outfile"
        else
            log "DRY: $V2_BIN --interval $INTERVAL --duration $duration (system-wide) -> $outfile"
        fi
        printf 'netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\n' > "$outfile"
        echo 0 > "$outfile.samples"
        return 0
    fi
    local args=( --interval "$INTERVAL" --duration "$duration" --output tsv )
    local scope="system-wide"
    if [ -n "$cgroup_path" ]; then
        args+=( --cgroup "$cgroup_path" )
        scope="cgroup=$cgroup_path"
    elif [ "$V_USE_PID_FILTER" = "1" ] && [ -n "$pid" ] && [ "$pid" != "0" ]; then
        args+=( --pids "$pid" )
        scope="pid=$pid"
    fi
    # Same campaign ceiling as the other variants. Left to detect its own, v2
    # normalized mbw by about 1.5x the harness ceiling on the SBAC-PAD 2026 host.
    local mbw_bps; mbw_bps="$(resolve_mem_bw_max_bps)"
    [ -n "$mbw_bps" ] && args+=( --mem-bw-max-bps "$mbw_bps" )
    local nic_bps; nic_bps="$(resolve_nic_speed_bps)"
    [ -n "$nic_bps" ] && args+=( --nic-speed-bps "$nic_bps" )
    # Prefix every line with a wallclock timestamp via awk so all profilers
    # share the same (ts, metrics...) layout in their TSVs.
    {
        printf '# variant=v2 scope=%s\n' "$scope"
        "$V2_BIN" "${args[@]}" 2>"${outfile%.tsv}.v2.log" \
            | awk 'BEGIN{cmd="date +%s.%N"} /^#/||/^netp/{print;next} {cmd|getline ts;close(cmd); print ts"\t"$0}'
    } > "$outfile" || true
    awk '/^[0-9]/{n++}END{print n+0}' "$outfile" > "$outfile.samples"
}

# v2.1 is the c-abi-cgroup sibling of v2: same intp-c-abi CLI, but its
# cpu/blk/llcmr backends attribute per-cgroup (continuous) when --cgroup is
# given, and blk self-detects disk bandwidth. Pass --disk-bw-max-bps here if a
# measured per-host value is ever wired in (binary self-detects otherwise).
run_profiler_v2_1() {
    local outfile="$1" duration="$2" pid="$3" cgroup_path="${4:-}"
    if [ "$DRY_RUN" -eq 1 ]; then
        if [ -n "$cgroup_path" ]; then
            log "DRY: $V2_1_BIN --interval $INTERVAL --duration $duration --cgroup $cgroup_path -> $outfile"
        elif [ "$V_USE_PID_FILTER" = "1" ] && [ -n "$pid" ] && [ "$pid" != "0" ]; then
            log "DRY: $V2_1_BIN --interval $INTERVAL --duration $duration --pids $pid -> $outfile"
        elif [ -n "$pid" ] && [ "$pid" != "0" ]; then
            log "DRY: $V2_1_BIN --interval $INTERVAL --duration $duration --cgroup \$(resolve_pid_cgroup $pid) -> $outfile"
        else
            log "DRY: $V2_1_BIN --interval $INTERVAL --duration $duration (system-wide) -> $outfile"
        fi
        if [ "$PORTABLE_METRICS" = "1" ]; then
            printf 'netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\tschedlat\tpsi_mem\tmembw_est\tpsi_io\tschedthr\tsteal\n' > "$outfile"
            printf '0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\n' >> "$outfile"
        else
            printf 'netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\n' > "$outfile"
        fi
        echo 0 > "$outfile.samples"
        return 0
    fi
    local args=( --interval "$INTERVAL" --duration "$duration" --output tsv )
    # Portable benchmark (C26): append the 8 portable and regime columns. Canonical 7
    # stay byte-identical; the capture lands in portable.tsv (run_one).
    [ "$PORTABLE_METRICS" = "1" ] && args+=( --portable-metrics )
    local scope="system-wide"
    if [ -n "$cgroup_path" ]; then
        args+=( --cgroup "$cgroup_path" )
        scope="cgroup=$cgroup_path"
    elif [ "$V_USE_PID_FILTER" = "1" ] && [ -n "$pid" ] && [ "$pid" != "0" ]; then
        args+=( --pids "$pid" )
        scope="pid=$pid"
    elif [ -n "$pid" ] && [ "$pid" != "0" ]; then
        # C25/P7 (T3 fix): for PID-launched envs (docker/podman hand a PID, not
        # a cgroup) resolve the PID's cgroup v2 path and scope v2.1 to it,
        # exactly as run_profiler_v3_3 does. Without this v2.1 falls to its
        # system-wide <root> resctrl mon_group and reports whole-machine L3
        # occupancy (llcocc ~97 in-container vs ~2 on bare; T3). --cgroup gives
        # the tenant's mon_group so occupancy attributes the tenant. The
        # residual incus(lxc) whole-container-cgroup scope artifact is not
        # addressed by this (it passes an explicit cgroup_path) and stays a
        # documented caveat.
        local cg21; cg21=$(resolve_pid_cgroup "$pid")
        if [ -n "$cg21" ]; then
            args+=( --cgroup "$cg21" )
            scope="cgroup=$cg21 (resolved from pid=$pid)"
        else
            warn "v2.1: could not resolve cgroup for pid=$pid; running system-wide"
        fi
    fi
    # When the optional VM tap path is active (INTP_BENCH_VM_TAP=1), point v2.1
    # at the per-VM tap iface too, mirroring run_profiler_v3_3, so the
    # v2.1<->v3.3 VM comparison observes the same NIC. Empty otherwise (SLIRP).
    if [ -n "${CURRENT_VM_TAP_IFACE:-}" ]; then
        args+=( --target-vm "$CURRENT_VM_TAP_IFACE" )
        scope="$scope tap=$CURRENT_VM_TAP_IFACE"
    fi
    # Same campaign ceiling as v3.3 (resolved once in preflight), so the two
    # variants never normalize mbw against different scales (C34).
    local mbw_bps; mbw_bps="$(resolve_mem_bw_max_bps)"
    [ -n "$mbw_bps" ] && args+=( --mem-bw-max-bps "$mbw_bps" )
    local nic_bps; nic_bps="$(resolve_nic_speed_bps)"
    [ -n "$nic_bps" ] && args+=( --nic-speed-bps "$nic_bps" )
    [ "$CPU_NORM" != "online" ] && args+=( --cpu-norm "$CPU_NORM" )
    {
        printf '# variant=v2.1 scope=%s\n' "$scope"
        "$V2_1_BIN" "${args[@]}" 2>"${outfile%.tsv}.v2.1.log" \
            | awk 'BEGIN{cmd="date +%s.%N"} /^#/||/^netp/{print;next} {cmd|getline ts;close(cmd); print ts"\t"$0}'
    } > "$outfile" || true
    awk '/^[0-9]/{n++}END{print n+0}' "$outfile" > "$outfile.samples"
}

run_profiler_v3_1() {
    local outfile="$1" duration="$2" pid="$3"
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: $V3_1_RUNNER --interval $INTERVAL --duration $duration --pid $pid -> $outfile"
        printf 'netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\n' > "$outfile"
        echo 0 > "$outfile.samples"
        return 0
    fi
    local args=( --interval "$INTERVAL" --duration "$duration" --header )
    if [ -n "$pid" ] && [ "$pid" != "0" ]; then args+=( --pid "$pid" ); fi
    # Same campaign ceiling as the other variants; the wrapper passes it to its
    # aggregator instead of detecting one.
    local mbw_bps; mbw_bps="$(resolve_mem_bw_max_bps)"
    [ -n "$mbw_bps" ] && args+=( --mem-bw-max-bps "$mbw_bps" )
    local nic_bps; nic_bps="$(resolve_nic_speed_bps)"
    [ -n "$nic_bps" ] && args+=( --nic-speed-bps "$nic_bps" )
    {
        printf '# variant=v3.1 pid=%s\n' "$pid"
        "$V3_1_RUNNER" "${args[@]}" 2>"${outfile%.tsv}.v3.1.log" \
            | awk 'BEGIN{cmd="date +%s.%N"} /^#/||/^netp/{print;next} {cmd|getline ts;close(cmd); print ts"\t"$0}'
    } > "$outfile" || true
    awk '/^[0-9]/{n++}END{print n+0}' "$outfile" > "$outfile.samples"
}

# Resolve the bytes/sec memory-bandwidth ceiling to pass to the binary variants
# as --mem-bw-max-bps. Cached after first call. Precedence:
#   1. explicit MEM_BW_MAX_BPS (env INTP_BENCH_MEM_BW_MAX_BPS) -- used as-is;
#   2. INTP_MEM_BW_MBPS from the capabilities.env written at the detect stage;
#   3. a direct shared/intp-detect.sh invocation.
# Cases 2/3 report MB/s, so they are multiplied by 1e6 -- the binaries
# expect bytes/sec and do NOT convert. Echoes the value (empty if undetermined).
# NIC speed (bytes/s) that every variant normalizes netp by, so the value in
# capabilities.env is the one the profilers used. Left to detect it, each
# variant took the first interface that was up in readdir order, which was
# not recorded and could differ from the interface intp-detect.sh reported
# (cni0 at 10 Gbit/s in the JSA campaigns). Precedence: INTP_BENCH_NIC_SPEED_BPS,
# then INTP_NIC_SPEED_MBPS from capabilities.env. Empty when neither is set.
resolve_nic_speed_bps() {
    if [ -n "$NIC_SPEED_BPS" ]; then printf '%s\n' "$NIC_SPEED_BPS"; return 0; fi
    local mbps=""
    if [ -n "${OUTPUT_DIR:-}" ] && [ -f "$OUTPUT_DIR/capabilities.env" ]; then
        mbps=$(awk -F= '/^INTP_NIC_SPEED_MBPS=/{v=$2} END{print v}' "$OUTPUT_DIR/capabilities.env" 2>/dev/null || true)
    fi
    case "$mbps" in
        ''|*[!0-9]*|0) return 0 ;;
        *) printf '%s\n' "$(( mbps * 125000 ))" ;;   # Mbit/s -> bytes/s
    esac
}

resolve_mem_bw_max_bps() {
    if [ -n "$_MEM_BW_MAX_BPS_RESOLVED" ]; then
        printf '%s\n' "$_MEM_BW_MAX_BPS_RESOLVED"; return 0
    fi
    local bps="$MEM_BW_MAX_BPS" mbps="" fb="" src=""
    if [ -z "$bps" ]; then
        local capsrc=""
        if [ -n "${OUTPUT_DIR:-}" ] && [ -f "$OUTPUT_DIR/capabilities.env" ]; then
            capsrc=$(cat "$OUTPUT_DIR/capabilities.env" 2>/dev/null || true)
        fi
        # `|| true` and the END-print awk (no early `exit`) keep this safe
        # under `set -o pipefail` -- an early awk exit would SIGPIPE detect.
        if ! printf '%s\n' "$capsrc" | grep -q '^INTP_MEM_BW_MBPS=' && [ -x "$DETECT_SH" ]; then
            capsrc=$("$DETECT_SH" 2>/dev/null || true)
        fi
        mbps=$(printf '%s\n' "$capsrc" | awk -F= '/^INTP_MEM_BW_MBPS=/{v=$2} END{print v}')
        fb=$(printf '%s\n' "$capsrc" | awk -F= '/^INTP_MEM_BW_FALLBACK=/{v=$2} END{print v}')
        src=$(printf '%s\n' "$capsrc" | awk -F= '/^INTP_MEM_BW_SOURCE=/{v=$2} END{print v}')
        case "$mbps" in
            ''|*[!0-9]*) bps="" ;;
            *)           bps=$(( mbps * 1000000 )) ;;   # MB/s -> B/s
        esac
        # A placeholder ceiling silently rescales every mbw cell (C34): fail
        # closed unless the operator explicitly accepts it.
        if [ -n "$bps" ] && [ "$fb" = "1" ]; then
            if [ "$ALLOW_MBW_FALLBACK" = "1" ]; then
                warn "mbw ceiling is a PLACEHOLDER (${src:-unknown}); continuing because INTP_BENCH_ALLOW_MBW_FALLBACK=1; absolute mbw values are NOT valid" >&2
            else
                die "mbw ceiling is a placeholder (${src:-unknown}). Pass INTP_BENCH_MEM_BW_MAX_BPS=<bytes/s> (e.g. the DRAM theoretical peak or a measured STREAM peak), or INTP_BENCH_ALLOW_MBW_FALLBACK=1 for a smoke test."
            fi
        fi
        _MEM_BW_SOURCE="detect:${src:-unknown}"
        # log to stderr -- stdout is this function's return channel.
        [ -n "$bps" ] && log "mbw ceiling: ${bps} B/s (derived: ${mbps} MB/s × 1e6 from intp-detect.sh; ${src:-no source line})" >&2
    else
        _MEM_BW_SOURCE="override"
        log "mbw ceiling: ${bps} B/s (explicit override)" >&2
    fi
    _MEM_BW_MAX_BPS_RESOLVED="$bps"
    printf '%s\n' "$bps"
}

# Resolve the mbw ceiling ONCE in the parent shell, before any run. The
# capture sites call resolve_mem_bw_max_bps inside $(...), where a `die` only
# ends the subshell and the cache is lost; resolving here makes the fail-closed
# check effective and fixes the value recorded in every run.json.
# v0, v0.2 and v1.1 call intp-detect.sh again before each run. The exported
# value makes it answer with this ceiling: left to detect it, they took the
# placeholder in some runs, without a word (D57). v0.1 and v1 have no mbw.
preflight_mem_bw_ceiling() {
    case ",$VARIANTS_CSV," in
        *,v0,*|*,v0.2,*|*,v1.1,*|*,v2,*|*,v2.1,*|*,v3,*|*,v3.1,*|*,v3.2,*|*,v3.3,*) ;;
        *) return 0 ;;
    esac
    [ "$DRY_RUN" -eq 1 ] && return 0
    resolve_mem_bw_max_bps >/dev/null
    if [ -n "$_MEM_BW_MAX_BPS_RESOLVED" ]; then
        export INTP_BENCH_MEM_BW_MAX_BPS="$_MEM_BW_MAX_BPS_RESOLVED"
    fi
    log "mbw ceiling for this campaign: ${_MEM_BW_MAX_BPS_RESOLVED:-unresolved} B/s (${_MEM_BW_SOURCE:-n/a})"
}

run_profiler_v3() {
    local outfile="$1" duration="$2" pid="$3" cgroup_path="${4:-}"
    if [ "$DRY_RUN" -eq 1 ]; then
        if [ -n "$cgroup_path" ]; then
            log "DRY: $V3_BIN --interval $INTERVAL --duration $duration --cgroup $cgroup_path -> $outfile"
        elif [ "$V_USE_PID_FILTER" = "1" ] && [ -n "$pid" ] && [ "$pid" != "0" ]; then
            log "DRY: $V3_BIN --interval $INTERVAL --duration $duration --pids $pid -> $outfile"
        else
            log "DRY: $V3_BIN --interval $INTERVAL --duration $duration (system-wide) -> $outfile"
        fi
        printf 'netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\n' > "$outfile"
        echo 0 > "$outfile.samples"
        return 0
    fi
    local args=( --interval "$INTERVAL" --duration "$duration" --output tsv )
    local scope="system-wide"
    if [ -n "$cgroup_path" ]; then
        args+=( --cgroup "$cgroup_path" )
        scope="cgroup=$cgroup_path"
    elif [ "$V_USE_PID_FILTER" = "1" ] && [ -n "$pid" ] && [ "$pid" != "0" ]; then
        args+=( --pids "$pid" )
        scope="pid=$pid"
    fi
    local mbw_bps; mbw_bps="$(resolve_mem_bw_max_bps)"
    [ -n "$mbw_bps" ] && args+=( --mem-bw-max-bps "$mbw_bps" )
    local nic_bps; nic_bps="$(resolve_nic_speed_bps)"
    [ -n "$nic_bps" ] && args+=( --nic-speed-bps "$nic_bps" )
    {
        printf '# variant=v3 scope=%s\n' "$scope"
        "$V3_BIN" "${args[@]}" 2>"${outfile%.tsv}.v3.log" \
            | awk 'BEGIN{cmd="date +%s.%N"} /^#/||/^netp/{print;next} {cmd|getline ts;close(cmd); print ts"\t"$0}'
    } > "$outfile" || true
    awk '/^[0-9]/{n++}END{print n+0}' "$outfile" > "$outfile.samples"
}

run_profiler_v3_2() {
    # V3.2 (eBPF in-kernel aggregating). Same shape as run_profiler_v3
    # but invokes V3_2_BIN and passes --no-raw-mbw so the captured TSV
    # remains 7-column (compatible with the rest of the pipeline). The
    # mbw_raw_mbps diagnostic stream is opt-in -- analysts can re-run
    # outside the bench harness if they need it.
    local outfile="$1" duration="$2" pid="$3" cgroup_path="${4:-}"
    if [ "$DRY_RUN" -eq 1 ]; then
        if [ -n "$cgroup_path" ]; then
            log "DRY: $V3_2_BIN --interval $INTERVAL --duration $duration --cgroup $cgroup_path --no-raw-mbw -> $outfile"
        elif [ "$V_USE_PID_FILTER" = "1" ] && [ -n "$pid" ] && [ "$pid" != "0" ]; then
            log "DRY: $V3_2_BIN --interval $INTERVAL --duration $duration --pids $pid --no-raw-mbw -> $outfile"
        else
            log "DRY: $V3_2_BIN --interval $INTERVAL --duration $duration --no-raw-mbw (system-wide) -> $outfile"
        fi
        printf 'netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\n' > "$outfile"
        echo 0 > "$outfile.samples"
        return 0
    fi
    local args=( --interval "$INTERVAL" --duration "$duration"
                 --output tsv --no-raw-mbw )
    local scope="system-wide"
    if [ -n "$cgroup_path" ]; then
        args+=( --cgroup "$cgroup_path" )
        scope="cgroup=$cgroup_path"
    elif [ "$V_USE_PID_FILTER" = "1" ] && [ -n "$pid" ] && [ "$pid" != "0" ]; then
        args+=( --pids "$pid" )
        scope="pid=$pid"
    fi
    local mbw_bps; mbw_bps="$(resolve_mem_bw_max_bps)"
    [ -n "$mbw_bps" ] && args+=( --mem-bw-max-bps "$mbw_bps" )
    local nic_bps; nic_bps="$(resolve_nic_speed_bps)"
    [ -n "$nic_bps" ] && args+=( --nic-speed-bps "$nic_bps" )
    {
        printf '# variant=v3.2 scope=%s\n' "$scope"
        "$V3_2_BIN" "${args[@]}" 2>"${outfile%.tsv}.v3.2.log" \
            | awk 'BEGIN{cmd="date +%s.%N"} /^#/||/^netp/{print;next} {cmd|getline ts;close(cmd); print ts"\t"$0}'
    } > "$outfile" || true
    awk '/^[0-9]/{n++}END{print n+0}' "$outfile" > "$outfile.samples"
}

# Resolve a PID's cgroup v2 path (host view) to /sys/fs/cgroup<rel>, for the
# cgroup-only v3.3 profiler when a workload is launched by PID (docker/podman
# container, vm-guest) rather than in a pre-created cgroup. Empty if unresolvable.
resolve_pid_cgroup() {
    local pid="$1" cgrel
    [ -n "$pid" ] && [ "$pid" != "0" ] || return 0
    cgrel=$(awk -F: '/^0::/{print $3; exit}' "/proc/$pid/cgroup" 2>/dev/null)
    [ -n "$cgrel" ] && [ -d "/sys/fs/cgroup$cgrel" ] && printf '%s\n' "/sys/fs/cgroup$cgrel"
}

# Container launchers return once the engine reports a PID, before the command
# inside reaches the workload, and a container whose workload never started
# (an install that hung, a pod OOM-killed whole) read as an idle tenant. True
# when a workload process lives in the workload's cgroup tree.
_workload_running() {
    local pid="$1" cg="${2:-}" p comm
    [ -n "$cg" ] || cg="$(resolve_pid_cgroup "$pid")"
    [ -n "$cg" ] && [ -d "$cg" ] || return 1
    while read -r p; do
        comm=$(cat "/proc/$p/comm" 2>/dev/null) || continue
        case "$comm" in stress-ng*|iperf3|redis-server) return 0 ;; esac
    done < <(find "$cg" -name cgroup.procs -exec cat {} + 2>/dev/null)
    return 1
}

# Best-effort copy of a container's own output into the run's workload log:
# docker and podman run detached with --rm, so their log is otherwise lost.
_save_container_log() {
    local env="$1" name="$2" logfile="$3"
    {
        echo "--- engine log at $(date -Iseconds) ---"
        case "$env" in
            container) docker logs "$name" ;;
            container-podman) "$PODMAN_BIN" logs "$name" ;;
            container-k8s) "$KUBECTL" logs "$(_k8s_pod_name "$name")" -n "$K8S_NS"
                           "$KUBECTL" get pod "$(_k8s_pod_name "$name")" -n "$K8S_NS" \
                               -o jsonpath='{.status.containerStatuses[0].state}{"\n"}' ;;
            container-lxc) "$LXC_BIN" info "$(_lxc_instance_name "$name")" ;;
        esac
    } >> "$logfile" 2>&1 || true
}

run_profiler_v3_3() {
    # V3.3 (eBPF c-abi-cgroup). Cloned verbatim from run_profiler_v3_2 but
    # invokes V3_3_BIN and passes --no-diag-cols EXACTLY where v3.2 passes
    # --no-raw-mbw (C13). This keeps the captured TSV at leading-ts + EXACTLY
    # the 7 canonical columns; the v3.3 diagnostic columns (netp_dev, nets_sys,
    # mbw_raw_mbps, blk_MBps) are emitted only WITHOUT --no-diag-cols and would
    # otherwise leak into stage_report's off=n-7 metric window. Do not drop the
    # --no-diag-cols flag from any capture site here.
    #
    # VM tap: when launch_workload_vm ran under INTP_BENCH_VM_TAP=1 it exports
    # CURRENT_VM_TAP_IFACE=intp-tap-<name>; we hand it to --target-vm so netp
    # reflects the per-VM tap. Without the tap (default SLIRP) the var is empty
    # and netp degrades to the system-wide observation.
    local outfile="$1" duration="$2" pid="$3" cgroup_path="${4:-}"
    if [ "$DRY_RUN" -eq 1 ]; then
        if [ -n "$cgroup_path" ]; then
            log "DRY: $V3_3_BIN --interval $INTERVAL --duration $duration --cgroup $cgroup_path --no-diag-cols -> $outfile"
        elif [ -n "$pid" ] && [ "$pid" != "0" ]; then
            log "DRY: $V3_3_BIN --interval $INTERVAL --duration $duration --cgroup \$(resolve_pid_cgroup $pid) --no-diag-cols -> $outfile"
        else
            log "DRY: $V3_3_BIN --interval $INTERVAL --duration $duration --no-diag-cols (system-wide) -> $outfile"
        fi
        [ -n "${CURRENT_VM_TAP_IFACE:-}" ] && log "DRY:   v3.3 --target-vm $CURRENT_VM_TAP_IFACE (tap active)"
        if [ "$PORTABLE_METRICS" = "1" ]; then
            printf 'netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\tschedlat\tpsi_mem\tmembw_est\tpsi_io\tschedthr\tsteal\n' > "$outfile"
            printf '0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\t0\n' >> "$outfile"
        else
            printf 'netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\n' > "$outfile"
        fi
        echo 0 > "$outfile.samples"
        return 0
    fi
    # --no-diag-cols (C13): captured TSV stays leading-ts + exactly 7 metrics.
    local args=( --interval "$INTERVAL" --duration "$duration"
                 --output tsv --no-diag-cols )
    # Portable benchmark (C26): append the 8 portable and regime columns AFTER
    # the 7 canonical (--no-diag-cols still suppresses the 4 diag cols, so the row
    # is leading-ts + 7 canonical + 8 portable = 16 fields). Capture -> portable.tsv.
    [ "$PORTABLE_METRICS" = "1" ] && args+=( --portable-metrics )
    local scope="system-wide"
    if [ -n "$cgroup_path" ]; then
        args+=( --cgroup "$cgroup_path" )
        scope="cgroup=$cgroup_path"
    elif [ -n "$pid" ] && [ "$pid" != "0" ]; then
        # v3.3 is cgroup-id only (no --pids path). Resolve the target PID's
        # cgroup v2 path so PID-launched envs (docker/podman container,
        # vm-guest) get per-cgroup attribution instead of silently degrading to
        # system-wide -- the docker container launcher hands us a PID, not a
        # cgroup (W3 found v3.3 ran system-wide => all-zero in the container).
        local cg33; cg33=$(resolve_pid_cgroup "$pid")
        if [ -n "$cg33" ]; then
            args+=( --cgroup "$cg33" )
            scope="cgroup=$cg33 (resolved from pid=$pid)"
        else
            warn "v3.3: could not resolve cgroup for pid=$pid; running system-wide"
        fi
    fi
    if [ -n "${CURRENT_VM_TAP_IFACE:-}" ]; then
        args+=( --target-vm "$CURRENT_VM_TAP_IFACE" )
        scope="$scope tap=$CURRENT_VM_TAP_IFACE"
    fi
    local mbw_bps; mbw_bps="$(resolve_mem_bw_max_bps)"
    [ -n "$mbw_bps" ] && args+=( --mem-bw-max-bps "$mbw_bps" )
    local nic_bps; nic_bps="$(resolve_nic_speed_bps)"
    [ -n "$nic_bps" ] && args+=( --nic-speed-bps "$nic_bps" )
    [ "$CPU_NORM" != "online" ] && args+=( --cpu-norm "$CPU_NORM" )
    {
        printf '# variant=v3.3 scope=%s\n' "$scope"
        "$V3_3_BIN" "${args[@]}" 2>"${outfile%.tsv}.v3.3.log" \
            | awk 'BEGIN{cmd="date +%s.%N"} /^#/||/^netp/{print;next} {cmd|getline ts;close(cmd); print ts"\t"$0}'
    } > "$outfile" || true
    awk '/^[0-9]/{n++}END{print n+0}' "$outfile" > "$outfile.samples"
}

# Map a variant to the profiler invocation as it appears INSIDE the guest.
# Inside the container, /opt/intp/ is the bind-mounted REPO_ROOT (read-only);
# inside the VM, /home/intp/intp is assumed (scp'd by run_profiler_inguest_vm).
_inguest_profiler_cmd() {
    # _inguest_profiler_cmd <variant> <pid> <duration> <interval> <prefix> [cgroup]
    # For the c-abi-cgroup variants (v2.1/v3.3) prefer --cgroup when the
    # in-guest workload was placed in a dedicated cgroup: --pids on the idle
    # stress-ng supervisor misses the worker children (cpu/llcmr ~0). T1.
    local variant="$1" pid="$2" duration="$3" interval="$4" prefix="$5" cgroup="${6:-}"
    # Portable benchmark (C26): the in-guest v2.1/v3.3 invocations also append
    # the 8 portable and regime columns. This is the path that recovers the
    # memory/scheduling dimensions in-guest where mbw/llcocc/llcmr are gapped.
    local pm=""
    [ "$PORTABLE_METRICS" = "1" ] && pm=" --portable-metrics"
    # --cpu-norm only applies with a --cgroup target; the --pids fallbacks keep
    # the online divisor.
    local cn=""
    [ "$CPU_NORM" != "online" ] && cn=" --cpu-norm $CPU_NORM"
    case "$variant" in
        v2)   echo "$prefix/variants/v2-c-abi/intp-c-abi --pid $pid --interval $interval --duration $duration --no-prom" ;;
        v2.1) if [ -n "$cgroup" ]; then
                  echo "$prefix/variants/v2.1-c-abi-cgroup/intp-c-abi-cgroup --cgroup $cgroup --interval $interval --duration $duration$pm$cn"
              else
                  echo "$prefix/variants/v2.1-c-abi-cgroup/intp-c-abi-cgroup --pids $pid --interval $interval --duration $duration$pm"
              fi ;;
        v3)   echo "$prefix/variants/v3-ebpf-ring/intp-ebpf-ring --pid $pid --interval $interval --duration $duration" ;;
        v3.1) echo "bash $prefix/variants/v3.1-bpftrace/run-intp-bpftrace.sh --pid $pid --interval $interval --duration $duration" ;;
        v3.2) echo "$prefix/variants/v3.2-ebpf-core/intp-ebpf-core --pids $pid --interval $interval --duration $duration --no-raw-mbw" ;;
        v3.3) if [ -n "$cgroup" ]; then
                  echo "$prefix/variants/v3.3-ebpf-core-cgroup/intp-ebpf-core-cgroup --cgroup $cgroup --interval $interval --duration $duration --no-diag-cols$pm$cn"
              else
                  echo "$prefix/variants/v3.3-ebpf-core-cgroup/intp-ebpf-core-cgroup --pids $pid --interval $interval --duration $duration --no-diag-cols$pm"
              fi ;;
        v1.1) echo "stap -DMAXACTION=8192 -DSTP_NO_OVERLOAD --suppress-handler-errors $prefix/variants/v1.1-stap-modern/intp-v1.1.stp -x $pid --target-pid=$pid -F" ;;
        v0|v0.1|v1) echo "stap -DMAXACTION=8192 --suppress-handler-errors $prefix/variants/v0.1-stap-nollc/intp-6.8.stp -x $pid -F" ;;
        *) echo ""; return 1 ;;
    esac
}

run_profiler_inguest_container() {
    # Launches profiler inside the running container via docker exec.
    local variant="$1" outfile="$2" duration="$3" pid="$4" cname="$5"
    local cmd
    cmd=$(_inguest_profiler_cmd "$variant" "$pid" "$duration" "$INTERVAL" "/opt/intp")
    [ -z "$cmd" ] && { warn "no in-guest cmd for variant=$variant"; return 1; }
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: docker exec $cname bash -lc '$cmd' -> $outfile"
        : > "$outfile"; echo 0 > "$outfile.samples"
        return 0
    fi
    log "    [in-guest container] $cmd"
    # shellcheck disable=SC2086
    docker exec "$cname" bash -lc "$cmd" > "$outfile" 2>&1 &
    local prof_pid=$!
    wait_pid_timeout "$prof_pid" $((duration + 30)) "in-guest-container/$variant" || true
    awk '/^[0-9]/{n++}END{print n+0}' "$outfile" > "$outfile.samples" 2>/dev/null || true
}

# Copies the IntP checkout into a guest. The neighbor and overhead stages do it before the
# load starts, so that the copy is not part of what they measure.
_vmg_stage_checkout() {
    local tmpdir="$1" sshport="$2"
    [ ! -e "$tmpdir/.staged" ] || return 0
    ssh "${VMG_SSH_OPTS[@]}" -i "$tmpdir/key" -p "$sshport" intp@127.0.0.1 \
        'test -d /home/intp/intp || mkdir -p /home/intp/intp' || true
    rsync -az --delete -e "ssh ${VMG_SSH_OPTS[*]} -i $tmpdir/key -p $sshport" \
        --exclude='.git' --exclude='results' --exclude='*.o' \
        "$REPO_ROOT/" intp@127.0.0.1:/home/intp/intp/ 2>/dev/null \
        && : > "$tmpdir/.staged" || warn "rsync of IntP checkout into vm-guest failed"
}

run_profiler_inguest_vm() {
    # Launches profiler inside the booted VM via SSH; results scp'd back.
    local variant="$1" outfile="$2" duration="$3" pid="$4"
    if [ "$DRY_RUN" -eq 1 ]; then
        log "DRY: rsync IntP into vm-guest, ssh launch profiler $variant pid=$pid duration=${duration}s, scp profiler.tsv back -> $outfile"
        : > "$outfile"; echo 0 > "$outfile.samples"
        return 0
    fi
    local tmpdir="${INTP_VMG_TMPDIR:-}" sshport="${INTP_VMG_SSHPORT:-}"
    if [ -z "$tmpdir" ] || [ -z "$sshport" ]; then
        warn "vm-guest state not exported (INTP_VMG_TMPDIR/SSHPORT) — skipping"
        return 1
    fi
    _vmg_stage_checkout "$tmpdir" "$sshport"

    # Target the GUEST-LOCAL workload PID (INTP_VMG_GUEST_PID, propagated via
    # the .vmg-state sidecar), NOT the $pid arg -- $pid is the host-side qemu
    # PID and is meaningless inside the guest PID namespace, so the profiler
    # attributes no activity (cpu/llcmr read 0). T1 target-PID fix.
    local gpid="${INTP_VMG_GUEST_PID:-}" gcg="${INTP_VMG_GUEST_CGROUP:-}"
    if [ -z "$gcg" ] && { [ -z "$gpid" ] || [ "$gpid" = "0" ]; }; then
        warn "vm-guest: no guest-local workload cgroup or PID -- profiler would mis-target; skipping"
        return 1
    fi
    local cmd
    cmd=$(_inguest_profiler_cmd "$variant" "$gpid" "$duration" "$INTERVAL" "/home/intp/intp" "$gcg")
    [ -z "$cmd" ] && { warn "no in-guest cmd for variant=$variant"; return 1; }
    log "    [in-guest vm] $cmd  (guest cgroup=${gcg:-none} pid=$gpid)"
    ssh "${VMG_SSH_OPTS[@]}" \
        -i "$tmpdir/key" -p "$sshport" intp@127.0.0.1 \
        "sudo bash -lc '$cmd > /tmp/profiler.tsv 2>&1'" &
    local prof_pid=$!
    wait_pid_timeout "$prof_pid" $((duration + 60)) "in-guest-vm/$variant" || true
    scp "${VMG_SSH_OPTS[@]}" \
        -i "$tmpdir/key" -P "$sshport" \
        intp@127.0.0.1:/tmp/profiler.tsv "$outfile" 2>/dev/null \
        || warn "scp of profiler.tsv from vm-guest failed"
    awk '/^[0-9]/{n++}END{print n+0}' "$outfile" > "$outfile.samples" 2>/dev/null || true
}

run_profiler() {
    local variant="$1" outfile="$2" duration="$3" pid="$4" cgroup_path="${5:-}"
    # In-guest envs propagate the env name through CURRENT_ENV (set in run_one).
    case "${CURRENT_ENV:-}" in
        container-guest)
            run_profiler_inguest_container "$variant" "$outfile" "$duration" "$pid" "${CURRENT_CONTAINER_NAME:-}"
            return $?
            ;;
        vm-guest)
            run_profiler_inguest_vm "$variant" "$outfile" "$duration" "$pid"
            return $?
            ;;
        container-full)
            # Profiler runs INSIDE the container, launched by the entrypoint.
            # The container's /opt/results is bind-mounted to host outdir, so
            # profiler.tsv lands directly. Host just waits for completion.
            log "    [$CURRENT_ENV] profiler runs inside container; host waits up to ${duration}s"
            if [ "$DRY_RUN" -eq 1 ]; then
                : > "$outfile"; echo 0 > "$outfile.samples"
                return 0
            fi
            local end=$((SECONDS + duration + 30))
            while [ $SECONDS -lt $end ]; do
                if [ -s "$outfile.samples" ]; then break; fi
                sleep 2
            done
            [ -s "$outfile.samples" ] || { warn "$CURRENT_ENV did not produce samples"; echo 0 > "$outfile.samples"; }
            return 0
            ;;
        vm-full)
            # Profiler runs INSIDE the VM. Host waits then scp's profiler.tsv
            # back from /opt/results/profiler.tsv inside the guest.
            log "    [$CURRENT_ENV] profiler runs inside VM; host waits up to ${duration}s then scp back"
            if [ "$DRY_RUN" -eq 1 ]; then
                : > "$outfile"; echo 0 > "$outfile.samples"
                return 0
            fi
            local tmpdir="${INTP_VMG_TMPDIR:-}" sshport="${INTP_VMG_SSHPORT:-}"
            [ -z "$tmpdir" ] || [ -z "$sshport" ] && { warn "vm-full state missing"; echo 0 > "$outfile.samples"; return 1; }
            sleep "$duration"
            sleep 5  # allow profiler to flush
            scp "${VMG_SSH_OPTS[@]}" \
                -i "$tmpdir/key" -P "$sshport" \
                intp@127.0.0.1:/opt/results/profiler.tsv "$outfile" 2>/dev/null \
                || warn "scp profiler.tsv from vm-full failed"
            awk '/^[0-9]/{n++}END{print n+0}' "$outfile" > "$outfile.samples" 2>/dev/null || true
            return 0
            ;;
    esac
    case "$variant" in
        v0) run_profiler_systemtap_v0 "$outfile" "$duration" "$pid" ;;
        v0.1) run_profiler_systemtap v0.1 "$V0_1_STP" "$outfile" "$duration" "$pid" ;;
        v0.2) run_profiler_systemtap_v0_2 "$outfile" "$duration" "$pid" ;;
        v1) run_profiler_systemtap v1 "$V1_STP" "$outfile" "$duration" "$pid" ;;
        v1.1) run_profiler_systemtap_v1_1 "$outfile" "$duration" "$pid" ;;
        v2) run_profiler_v2 "$outfile" "$duration" "$pid" "$cgroup_path" ;;
        v2.1) run_profiler_v2_1 "$outfile" "$duration" "$pid" "$cgroup_path" ;;
        v3.1) run_profiler_v3_1 "$outfile" "$duration" "$pid" ;;
        v3) run_profiler_v3 "$outfile" "$duration" "$pid" "$cgroup_path" ;;
        v3.2) run_profiler_v3_2 "$outfile" "$duration" "$pid" "$cgroup_path" ;;
        v3.3) run_profiler_v3_3 "$outfile" "$duration" "$pid" "$cgroup_path" ;;
        *) die "Unknown variant: $variant" ;;
    esac
}

# -----------------------------------------------------------------------------
# 11. One run = (env, variant, workload, rep)
# -----------------------------------------------------------------------------

run_one() {
    local stage="$1" env="$2" variant="$3" wl_id="$4" wl_args="$5" rep="$6" duration="$7"
    local notes=""
    local run_rc=0

    # Capture basename: portable mode (C26) lands in portable.tsv, canonical
    # mode in profiler.tsv. Computed once so the resume guard and the actual
    # capture path (below) can never disagree.
    local _capture="profiler.tsv"
    [ "$PORTABLE_METRICS" = "1" ] && _capture="portable.tsv"
    # ── Resume guard: skip run if the capture file already has samples ───────
    local _outdir_check="$OUTPUT_DIR/$env/$variant/$stage/$wl_id/rep$rep"
    local _prof_check="$_outdir_check/$_capture"
    local _samples_check=0
    if [ -f "$_prof_check.samples" ]; then
        _samples_check=$(cat "$_prof_check.samples" 2>/dev/null || echo 0)
    elif [ -f "$_prof_check" ]; then
        _samples_check=$(awk '/^[0-9]/{n++}END{print n+0}' "$_prof_check" 2>/dev/null || echo 0)
    fi
    # A rep whose workload never ran still has a full capture (of an idle
    # tenant); resuming must redo it, not count it as done.
    if [ "$_samples_check" -gt 0 ] && grep -q '"notes": *"[^"]*workload_not_running' "$_outdir_check/run.json" 2>/dev/null; then
        log "  redo [$env/$variant/$stage/$wl_id rep=$rep]: earlier capture had no workload"
        _samples_check=0
    fi
    if [ "$_samples_check" -gt 0 ] && [ ! -s "$_outdir_check/run.json" ]; then   # the last file of a run
        log "  redo [$env/$variant/$stage/$wl_id rep=$rep]: the earlier run was cut short"
        _samples_check=0
    fi
    if [ "$_samples_check" -gt 0 ]; then
        log "  skip [$env/$variant/$stage/$wl_id rep=$rep]: already_done (samples=$_samples_check)"
        return 0
    fi
    # ─────────────────────────────────────────────────────────────────────────

    if ! variant_kernel_ok "$variant"; then
        notes="kernel_too_new_for_$variant"
        log "  skip [$env/$variant/$stage/$wl_id rep=$rep]: $notes"
        record_index "$env" "$variant" "$stage" "$wl_id" "$rep" 0 0 0 "" "" "$notes" "skip"
        return 0
    fi
    if ! variant_env_ok "$variant" "$env"; then
        notes="${variant}_unsupported_in_${env}"
        log "  skip [$env/$variant/$stage/$wl_id rep=$rep]: $notes"
        record_index "$env" "$variant" "$stage" "$wl_id" "$rep" 0 0 0 "" "" "$notes" "skip"
        return 0
    fi

    local outdir="$OUTPUT_DIR/$env/$variant/$stage/$wl_id/rep$rep"
    mkdir -p "$outdir"
    # Portable benchmark (C26) captures into portable.tsv so the canonical
    # profiler.tsv schema (and its off=n-7 report) is never disturbed; the
    # portable report aggregates portable.tsv separately, header-aware.
    local prof="$outdir/$_capture"
    local wl_log="$outdir/workload.log"
    local cname="intp-bench-${env}-${variant}-${wl_id}-${rep}-$$"
    local total=$((WARMUP + duration + COOLDOWN))
    local start_iso; start_iso=$(date -Iseconds)
    local t0; t0=$(date +%s)

    log "  run [$env/$variant/$stage/$wl_id rep=$rep duration=${duration}s]"

    local wl_cgroup=""
    local target_scope
    # COMPOSE suites resolve their scoping cgroup only AFTER `up` (the engine
    # creates it), so the bare precompute must not shadow the launcher's
    # sidecar-published path (C33).
    if [ "$env" = "bare" ] && [ "$USE_CGROUP_TARGETING" = "1" ] && [[ "$wl_args" != COMPOSE:* ]]; then
        wl_cgroup="/sys/fs/cgroup/intp-bench-$cname"
    fi

    # Export per-run state BEFORE launch_workload so full-deployment launchers
    # (container-full, vm-full) can read CURRENT_VARIANT and RUN_OUTDIR for
    # bind-mounting and entrypoint dispatch.
    export CURRENT_ENV="$env"
    export CURRENT_VARIANT="$variant"
    export CURRENT_CONTAINER_NAME="$cname"
    export RUN_OUTDIR="$outdir"

    local _table_message="" _table_now=""
    [ "$DRY_RUN" -eq 1 ] || _table_message=$(_connection_table_message)

    local wl_pid
    wl_pid=$(launch_workload "$env" "$wl_log" "$total" "$wl_args" "$cname" 2>&1 | tail -1 || echo 0)
    # Harden against multi-line/non-numeric launcher tails (seen as "0\n0" on a
    # compose launch failure): keep the last numeric token, else 0.
    wl_pid=$(printf '%s\n' "$wl_pid" | awk '{t=$NF} END{ if (t ~ /^[0-9]+$/) print t; else print 0 }')
    if [ "$wl_pid" = "0" ] || [ -z "$wl_pid" ]; then
        notes="workload_launch_failed"
        record_index "$env" "$variant" "$stage" "$wl_id" "$rep" "$start_iso" 0 1 "" "" "$notes" "skip"
        return 0
    fi

    # Envs that resolve their cgroup only after launch (container-lxc, compose
    # suites) publish it via a per-rep sidecar, since launch_workload runs in a
    # subshell.
    if [ -z "$wl_cgroup" ] && [ "$USE_CGROUP_TARGETING" = "1" ] && [ -f "$outdir/.workload-cgroup" ]; then
        wl_cgroup=$(cat "$outdir/.workload-cgroup" 2>/dev/null || echo "")
        rm -f "$outdir/.workload-cgroup" 2>/dev/null || true
    fi

    # The bare LABEL for a compose suite executes compose-on-host (C33): the
    # honest record in run.json (the leg is kept for the 3-label symmetry).
    if [ "$env" = "bare" ] && [[ "$wl_args" == COMPOSE:* ]]; then
        notes="${notes:+$notes;}compose_on_host"
    fi

    # vm-guest publishes its SSH connection state (tmpdir/sshport/guest PID) via
    # a per-rep sidecar, same subshell rationale as the cgroup sidecar above:
    # launch_workload_vm_guest exports them but the $(... | tail -1) subshell
    # drops them, so run_profiler_inguest_vm saw nothing and skipped. Source it
    # here, before run_profiler dispatches, so the in-guest launch has the key.
    if [ "$env" = "vm-guest" ] && [ -f "$outdir/.vmg-state" ]; then
        # shellcheck disable=SC1090
        . "$outdir/.vmg-state"
        export INTP_VMG_TMPDIR INTP_VMG_SSHPORT INTP_VMG_GUEST_PID INTP_VMG_GUEST_CGROUP
        rm -f "$outdir/.vmg-state" 2>/dev/null || true
    fi

    # Parity caps audit (P2): launchers publish whether the CPU/RAM caps
    # actually applied. Default "n/a" if no caps were requested; "engine" if
    # caps were requested but this env applied them through the engine without
    # a harness-verified sidecar (lxc/k8s/vm). bare/docker/podman publish a
    # verified yes|no. A run with caps_applied!=yes is excluded from parity
    # comparisons downstream.
    local caps_applied="n/a"
    [ -n "$BENCH_CPUS$BENCH_MEM" ] && caps_applied="engine"
    if [ -f "$outdir/.caps-applied" ]; then
        caps_applied=$(cat "$outdir/.caps-applied" 2>/dev/null || echo "$caps_applied")
        rm -f "$outdir/.caps-applied" 2>/dev/null || true
    fi

    if [ -n "$wl_cgroup" ]; then
        target_scope="cgroup:$wl_cgroup"
    elif [ "${V_USE_PID_FILTER:-0}" = "1" ]; then
        target_scope="pid:$wl_pid"
    else
        target_scope="system-wide"
    fi

    if [ "$env" = "vm-guest" ] && [ "$DRY_RUN" -eq 0 ] && [ "${INTP_VMG_BOOT_ONLY:-0}" = 1 ]; then
        _vmg_stage_checkout "$INTP_VMG_TMPDIR" "$INTP_VMG_SSHPORT"
        # The cache counts a line for the group that brought it in, so both groups are
        # there before the loads start.
        _host_rdt_group intp-victim "$wl_pid" || true
        [ "${INTP_NEIGHBOR_PID:-0}" = 0 ] || _host_rdt_group intp-neighbor "$INTP_NEIGHBOR_PID" || true
    fi

    # VM pairwise reorder: the victim VM is up and its workload running; NOW launch
    # the aggressor's attack into the (idle, pre-booted) aggressor VM so contention
    # is present through WARMUP + the measurement -- the aggressor never competed
    # with the victim's boot. (Set by stage_pairwise for vm-guest pairwise only.)
    if [ "$env" = "vm-guest" ] && [ "$DRY_RUN" -eq 0 ] && [ -n "${INTP_VMG_ATTACK_SSHPORT:-}" ]; then
        log "  vm-guest pairwise: victim up -> launching aggressor attack"
        _vmg_start_workload "$INTP_VMG_ATTACK_TMPDIR" "$INTP_VMG_ATTACK_SSHPORT" \
            "$INTP_VMG_ATTACK_CG" "$INTP_VMG_ATTACK_ARGS" "$INTP_VMG_ATTACK_DURATION" \
            >/dev/null 2>&1 || warn "vm-guest aggressor attack dispatch failed"
    fi
    # Neighbor campaign: both VMs are up and idle, the neighbor's load has just started,
    # and the victim's starts now, so its operations per second are all next to it.
    if [ "$env" = "vm-guest" ] && [ "$DRY_RUN" -eq 0 ] && [ "${INTP_VMG_BOOT_ONLY:-0}" = 1 ]; then
        sleep 3
        INTP_VMG_GUEST_PID=$(_vmg_start_workload "$INTP_VMG_TMPDIR" "$INTP_VMG_SSHPORT" "$INTP_VMG_GUEST_CGROUP" "$wl_args" "$total")
        export INTP_VMG_GUEST_PID
    fi

    [ "$DRY_RUN" -eq 0 ] && sleep "$WARMUP"

    # The run still goes ahead (same timing for the campaign), but it carries the
    # note, rc=1, and intp_metrics.rep_summary leaves it out of every analysis.
    case "$env" in
        container|container-podman|container-lxc|container-k8s)
            if [ "$DRY_RUN" -eq 0 ] && [[ "$wl_args" != COMPOSE:* ]] \
               && ! _workload_running "$wl_pid" "$wl_cgroup"; then
                warn "$env/$variant/$stage/$wl_id rep=$rep: no workload process after the ${WARMUP}s warmup (see $wl_log)"
                _save_container_log "$env" "$cname" "$wl_log"
                notes="${notes:+$notes;}workload_not_running"
                run_rc=1
            fi
            ;;
    esac

    # What the run's memory limits and work directory actually were (C43).
    local _mem_max="" _swap_max="" _oom_group="" _wd_path="" _wd_fstype="" _wd_source=""
    if [ "$DRY_RUN" -eq 0 ]; then
        read -r _mem_max _swap_max _oom_group <<< "$(_cgroup_limits "$wl_cgroup" "$wl_pid")"
        [ "$_mem_max" = "-" ] && _mem_max=""; [ "$_swap_max" = "-" ] && _swap_max=""; [ "$_oom_group" = "-" ] && _oom_group=""
    fi
    IFS=$'\t' read -r _wd_path _wd_fstype _wd_source <<< "$(_workdir_of_run "$env" "$cname" "$wl_pid")"

    # Propagate env / variant / outdir / container name so launch_workload and
    # run_profiler can dispatch to in-guest / full deployments without changing
    # the existing caller signatures.
    export CURRENT_ENV="$env"
    export CURRENT_VARIANT="$variant"
    export CURRENT_CONTAINER_NAME="$cname"
    export RUN_OUTDIR="$outdir"

    start_groundtruth "$outdir" "$duration" "$wl_pid"
    [ "$env" = "vm-guest" ] && start_host_rdt "$outdir" "$duration" "$wl_pid" "${INTP_NEIGHBOR_PID:-0}"
    run_profiler "$variant" "$prof" "$duration" "$wl_pid" "$wl_cgroup" || true
    stop_groundtruth "$outdir"
    stop_host_rdt "$outdir"

    [ "$DRY_RUN" -eq 1 ] || _table_now=$(_connection_table_message)
    if [ -n "$_table_now" ] && [ "$_table_now" != "$_table_message" ]; then
        warn "$env/$variant/$stage/$wl_id rep=$rep: the connection table of the kernel was full, and it dropped new connections. A load that needs them stood still (D57); repeat the run with a larger net.netfilter.nf_conntrack_max"
        notes="${notes:+$notes;}connection_table_full"
    fi

    # The profilers resolve a container's cgroup from its PID themselves, after
    # target_scope was set above; take the scope they actually used from the
    # capture's "# variant=... scope=..." header when there is one.
    local _hdr_scope
    _hdr_scope=$(sed -n '1s/^# variant=[^ ]* scope=\([^ ]*\).*/\1/p' "$prof" 2>/dev/null || true)   # no capture: a failed run, not the end of the campaign
    [ -n "$_hdr_scope" ] && target_scope="${_hdr_scope/#cgroup=/cgroup:}"

    [ "$DRY_RUN" -eq 0 ] && sleep "$COOLDOWN"
    if [ "$env" = "vm-guest" ] && [ "$DRY_RUN" -eq 0 ] && [[ "$wl_args" != REDIS:* && "$wl_args" != COMPOSE:* ]]; then
        _vmg_collect_log "${INTP_VMG_TMPDIR:-}" "${INTP_VMG_SSHPORT:-}" "$outdir/workload-guest.log"
    fi
    local stop_rc=0
    stop_workload "$env" "$wl_pid" "$cname" "$wl_cgroup" || stop_rc=$?
    if [ "$stop_rc" -ne 0 ]; then
        run_rc=1
        if [ -n "$notes" ]; then
            notes="$notes;teardown_failed_rc=$stop_rc"
        else
            notes="teardown_failed_rc=$stop_rc"
        fi
    fi

    local samples=0
    [ -f "$prof.samples" ] && samples=$(cat "$prof.samples")
    samples=${samples:-0}        # the file is empty when the capture did not come back
    local elapsed=$(( $(date +%s) - t0 ))

    if [ "$samples" -eq 0 ]; then
        run_rc=1
        if [ -n "$notes" ]; then
            notes="$notes;profiler_no_samples"
        else
            notes="profiler_no_samples"
        fi
    fi

    # Per-run JSON envelope (helps debugging; also consumed by the plotter)
    cat > "$outdir/run.json" <<EOF
{
  "env": "$env",
  "variant": "$variant",
  "stage": "$stage",
  "workload": "$wl_id",
  "rep": $rep,
  "start_iso": "$start_iso",
  "duration_target_s": $duration,
  "duration_observed_s": $elapsed,
  "samples": $samples,
  "workload_pid": "$wl_pid",
  "bench_cpus": "$BENCH_CPUS",
  "bench_mem": "$BENCH_MEM",
  "caps_applied": "$caps_applied",
  "mbw_ceiling_bps": "${_MEM_BW_MAX_BPS_RESOLVED}",
  "mbw_ceiling_source": "${_MEM_BW_SOURCE}",
  "workdir": "$_wd_path",
  "workdir_fstype": "$_wd_fstype",
  "workdir_source": "$_wd_source",
  "memory_max": "$_mem_max",
  "memory_swap_max": "$_swap_max",
  "memory_oom_group": "$_oom_group",
  "cpu_norm": "${CPU_NORM}",
  "notes": "$notes"
}
EOF

    record_index "$env" "$variant" "$stage" "$wl_id" "$rep" "$start_iso" "$elapsed" "$run_rc" "$samples" "$prof" "$outdir/groundtruth.tsv" "$notes" "$target_scope"
}

record_index() {
    # env variant stage workload rep start dur rc samples prof gt notes target_scope
    printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$@" >> "$INDEX"
}

# -----------------------------------------------------------------------------
# 12. Stage: solo (= SBAC-PAD 1-after-1)
# -----------------------------------------------------------------------------

stage_solo() {
    log "== solo (1-after-1, SBAC-PAD reproduction) =="
    local env variant entry name cat args r
    for env in "${ENVS[@]}"; do
        for variant in "${VARIANTS[@]}"; do
            for entry in "${WORKLOADS[@]}"; do
                IFS='|' read -r name cat args <<< "$entry"
                workload_selected "$name" || continue
                for r in $(seq 1 "$REPS"); do
                    run_one solo "$env" "$variant" "$name" "$args" "$r" "$DURATION"
                done
            done
        done
    done
}

# -----------------------------------------------------------------------------
# 13. Stage: pairwise (true cross-application interference)
#
# Two stress-ng processes co-located. The profiler attaches to the VICTIM,
# so each row of profiler.tsv reports the metric the *victim* is exposed to
# under contention. We additionally record the antagonist-only ground truth
# and the victim-solo baseline so the plotter can compute interference
# directly as (paired - solo) per metric, with proper attribution.
# -----------------------------------------------------------------------------

# One pair: the neighbor on CPU set B, then the victim, which run_one measures. The
# neighbor NONE starts nothing, and IDLE a VM without a load.
_run_pair() {
    local env="$1" variant="$2" name="$3" vargs="$4" aargs="$5" press="$6" r="$7"
    local outdir="$OUTPUT_DIR/$env/$variant/pairwise/$name/rep$r"
    mkdir -p "$outdir"
    # A pair that an earlier start of the campaign has done needs no neighbor, and the new
    # one would replace the log of the first. run.json is the last file of a run: without it,
    # the run was cut short.
    local done_file="$outdir/profiler.tsv.samples"
    [ "${PORTABLE_METRICS:-0}" = 1 ] && done_file="$outdir/portable.tsv.samples"
    if [ "$(cat "$done_file" 2>/dev/null || echo 0)" -gt 0 ] && [ -s "$outdir/run.json" ] && ! grep -q workload_not_running "$outdir/run.json"; then
        log "  skip [$env/$variant/pairwise/$name rep=$r]: already_done"
        return 0
    fi
    local antag_log="$outdir/antagonist.log"
    local cname_a="intp-bench-antag-$$-$r"
    log "  pair [$env/$variant/$name press=$press rep=$r] antagonist up"
    local antag_pid=0
    local antag_dir="" antag_port=""
    local antag_dur=$((DURATION + WARMUP + COOLDOWN + 10))
    if [ "$aargs" = NONE ] || { [ "$aargs" = IDLE ] && [ "$env" != "vm-guest" ]; }; then
        :   # the victim is alone
    elif [ "$env" = "vm-guest" ]; then
        # VM reorder (boot everything, THEN attack): boot the aggressor
        # VM IDLE (boot-only), then let run_one boot the victim VM into a
        # QUIET machine; run_one triggers the aggressor's attack only once
        # the victim is up + measuring (a saturating aggressor started at
        # its own boot starves the victim VM's boot -> sshd refused).
        antag_pid=$(INTP_VMG_BOOT_ONLY=1 INTP_CPUSET="$CPUSET_B" launch_workload "$env" "$antag_log" "$antag_dur" "$aargs" "$cname_a" 2>&1 | tail -1 || echo 0)
        # The aggressor VM's SSH conn info is in $outdir/.vmg-state (written
        # by its boot); capture it for run_one BEFORE the victim launch
        # overwrites that file. INTP_VMG_ATTACK_* tells run_one to fire the
        # attack into this VM after the victim profiler starts.
        if [ "$DRY_RUN" -eq 0 ] && [ -f "$outdir/.vmg-state" ]; then
            # shellcheck disable=SC1090,SC1091
            . "$outdir/.vmg-state"
            antag_dir="$INTP_VMG_TMPDIR" antag_port="$INTP_VMG_SSHPORT"
            [ "$aargs" = IDLE ] || export INTP_VMG_ATTACK_TMPDIR="$INTP_VMG_TMPDIR" \
                   INTP_VMG_ATTACK_SSHPORT="$INTP_VMG_SSHPORT" \
                   INTP_VMG_ATTACK_CG="$INTP_VMG_GUEST_CGROUP" \
                   INTP_VMG_ATTACK_ARGS="$aargs" \
                   INTP_VMG_ATTACK_DURATION="$antag_dur"
        fi
    else
        antag_pid=$(INTP_CPUSET="$CPUSET_B" launch_workload "$env" "$antag_log" "$antag_dur" "$aargs" "$cname_a" || echo 0)
        [ "$DRY_RUN" -eq 0 ] && sleep 3
    fi
    # Now run the victim measurement -- profiler attaches to victim
    export INTP_NEIGHBOR_PID="$antag_pid"
    run_one pairwise "$env" "$variant" "$name" "$vargs" "$r" "$DURATION"
    unset INTP_VMG_ATTACK_TMPDIR INTP_VMG_ATTACK_SSHPORT INTP_VMG_ATTACK_CG \
          INTP_VMG_ATTACK_ARGS INTP_VMG_ATTACK_DURATION INTP_NEIGHBOR_PID
    [ -n "$antag_port" ] && [ "$aargs" != IDLE ] && _vmg_collect_log "$antag_dir" "$antag_port" "$outdir/antagonist-guest.log"
    # A guest that ends only with SIGKILL makes stop_workload fail; that ends no campaign.
    [ "$antag_pid" = 0 ] || stop_workload "$env" "$antag_pid" "$cname_a" || warn "  $name rep=$r: the neighbor did not stop by itself"
}

stage_pairwise() {
    log "== pairwise (cross-application interference, ground truth) =="
    local env variant entry name vargs aargs press r selected=0
    for env in "${ENVS[@]}"; do
        for variant in "${VARIANTS[@]}"; do
            for entry in "${PAIRWISE[@]}"; do
                IFS='|' read -r name vargs aargs press <<< "$entry"
                # a W5 pair id is <victim>__vs__<aggressor>: the victim's name selects it too
                workload_selected "$name" || workload_selected "${name%%__vs__*}" || continue
                selected=$((selected+1))
                for r in $(seq 1 "$REPS"); do
                    _run_pair "$env" "$variant" "$name" "$vargs" "$aargs" "$press" "$r"
                done
            done
        done
    done
    [ "$selected" -gt 0 ] || warn "pairwise: no entry matched --workloads; nothing was run"
}

# Neighbor campaign (D63). Every round measures each cell once, in a new random order, so
# that the runs of a cell are spread over the campaign and a slow change of the host
# reaches all cells alike. Any number of complete rounds is a balanced set: a file named
# STOP in the output directory ends the stage after the round that is running.
stage_neighbors() {
    log "== neighbors (each victim alone and next to ${#NEIGHBORS[@]} kinds of neighbor; seed=$RUN_SEED) =="
    local env variant v n victim r cell name vargs nargs i cells order orders="$OUTPUT_DIR/neighbors-order.tsv"
    [ -e "$orders" ] || printf 'round\tposition\tenv\tvariant\tpair\n' > "$orders"
    for r in $(seq 1 "$REPS"); do
        [ ! -e "$OUTPUT_DIR/STOP" ] || { log "  STOP found: $((r - 1)) complete rounds"; return 0; }
        cells=()
        for env in "${ENVS[@]}"; do
            for variant in "${VARIANTS[@]}"; do
                for v in "${NEIGHBOR_VICTIMS[@]}"; do
                    for n in "${NEIGHBORS[@]}"; do
                        [ "${n%%|*}" != idle ] || [ "$env" = vm-guest ] || continue
                        victim="${v%%|*}"
                        workload_selected "$victim" || workload_selected "${victim}__vs__${n%%|*}" || continue
                        cells+=("$env|$variant|${victim}__vs__${n%%|*}|${v#*|}|${n#*|}")
                    done
                    for n in "${NEIGHBORS_BY_NAME[@]}"; do
                        victim="${v%%|*}"
                        [ ${#WORKLOAD_NAMES[@]} -gt 0 ] && workload_selected "${victim}__vs__${n%%|*}" || continue
                        cells+=("$env|$variant|${victim}__vs__${n%%|*}|${v#*|}|${n#*|}")
                    done
                done
            done
        done
        order=(); i=0
        _overhead_shuffle_into "$(_overhead_subseed "neighbors-$r")" order "${cells[@]}"
        for cell in "${order[@]}"; do
            IFS='|' read -r env variant name vargs nargs <<< "$cell"
            i=$((i + 1))
            grep -q "^$r	$i	" "$orders" || printf '%s\t%s\t%s\t%s\t%s\n' "$r" "$i" "$env" "$variant" "$name" >> "$orders"
            if [ "$env" = vm-guest ]; then
                INTP_VMG_BOOT_ONLY=1 _run_pair "$env" "$variant" "$name" "$vargs" "$nargs" neighbor "$r"
            else
                _run_pair "$env" "$variant" "$name" "$vargs" "$nargs" neighbor "$r"
            fi
        done
        log "  round $r of $REPS complete"
    done
}

# -----------------------------------------------------------------------------
# 14. Stage: overhead (system-wide profiler runtime cost)
#
# For each (env, ref, rep) the script runs a deterministic stress-ng workload
# for OVH_WARMUP + OVERHEAD_DURATION seconds. The first OVH_WARMUP seconds are
# discarded (head-start so caches/thermals stabilise); the steady-state window
# is when each arm's gauges actually sample.
#
# Three layers of measurement, all symmetric across baseline and each variant:
#   (A) Throughput   bogo ops + bogo ops/s parsed from stress-ng --metrics-brief
#                    (workload.log -> throughput.tsv)
#   (B) Self-cost    /proc/stat jiffies delta over the steady-state window
#                    (cpu_stat.tsv) plus cgroup cpu.stat delta when cgroup
#                    targeting is active (cgroup_cpu_stat.tsv).
#   (C) Volpert      perf stat -a context-switches, cpu-migrations,
#                    sched:sched_{wakeup,switch} (perf_stat.csv) — opt-in via
#                    --overhead-volpert.
#
# Per-rep ordering of (refs x arms) is shuffled with a seed derived from
# RUN_SEED so thermal/cache drift is averaged out across reps. Output paths
# are independent of order, so resume keeps working across reseed/rerun.
# -----------------------------------------------------------------------------

# Derive a 32-bit unsigned subseed from RUN_SEED + a key string so different
# (env, rep) buckets shuffle independently and reproducibly.
_overhead_subseed() {
    printf '%s-%s' "$RUN_SEED" "$1" | cksum | awk '{print $1}'
}

# Fisher-Yates shuffle of an array, deterministic for a given seed.
_overhead_shuffle_into() {
    # $1 seed, $2 output-array name, rest = items
    local __seed="$1" __out_name="$2"; shift 2
    local __items=("$@")
    local __n=${#__items[@]}
    local -n __out_ref="$__out_name"
    if [ "$__n" -le 1 ]; then
        __out_ref=("${__items[@]}")
        return 0
    fi
    local __order
    __order=$(awk -v n="$__n" -v s="$__seed" 'BEGIN{
        srand(s)
        for (i=0; i<n; i++) a[i]=i
        for (i=n-1; i>0; i--) {
            j = int(rand()*(i+1))
            t = a[i]; a[i] = a[j]; a[j] = t
        }
        for (i=0; i<n; i++) printf "%d ", a[i]
    }')
    __out_ref=()
    local __idx
    for __idx in $__order; do
        __out_ref+=("${__items[$__idx]}")
    done
}

# Snapshot of /proc/stat aggregate cpu line as space-separated jiffies:
# user nice system idle iowait irq softirq steal guest guest_nice
_overhead_proc_stat_snapshot() {
    awk '/^cpu / { for (i=2; i<=11; i++) printf "%s%s", $i, (i==11?"\n":" "); exit }' /proc/stat
}

# Snapshot of cgroup-v2 cpu.stat as: usage_usec nr_periods nr_throttled throttled_usec
_overhead_cgroup_cpustat_snapshot() {
    local cg="$1"
    if [ -z "$cg" ] || [ ! -r "$cg/cpu.stat" ]; then
        echo "0 0 0 0"
        return 0
    fi
    awk '
        $1=="usage_usec"     { u  = $2 }
        $1=="nr_periods"     { np = $2 }
        $1=="nr_throttled"   { nt = $2 }
        $1=="throttled_usec" { tu = $2 }
        END { printf "%d %d %d %d\n", u+0, np+0, nt+0, tu+0 }
    ' "$cg/cpu.stat"
}

# TSV delta from two /proc/stat snapshots (one labelled jiffies row each).
_overhead_proc_stat_delta_tsv() {
    awk -v b="$1" -v a="$2" '
    BEGIN {
        nb = split(b, B, " "); na = split(a, A, " ")
        labels[1]="user";    labels[2]="nice";   labels[3]="system";  labels[4]="idle"
        labels[5]="iowait";  labels[6]="irq";    labels[7]="softirq"; labels[8]="steal"
        labels[9]="guest";   labels[10]="guest_nice"
        printf "metric\tjiffies\n"
        if (nb != 10 || na != 10) {
            printf "error\tincomplete_snapshot\n"
            exit 0
        }
        busy = 0; total = 0
        for (i=1; i<=10; i++) {
            d = A[i] - B[i]
            printf "%s\t%d\n", labels[i], d
            if (i > 8) continue            # the time of guests is in user and nice already
            total += d
            # Standard "non-idle" busy: exclude idle (4) and iowait (5).
            if (i != 4 && i != 5) busy += d
        }
        printf "busy\t%d\n",  busy
        printf "total\t%d\n", total
    }'
}

# TSV delta from two cgroup cpu.stat snapshots.
_overhead_cgroup_cpustat_delta_tsv() {
    awk -v b="$1" -v a="$2" '
    BEGIN {
        split(b, B, " "); split(a, A, " ")
        printf "metric\tvalue\n"
        printf "usage_usec\t%d\n",     A[1] - B[1]
        printf "nr_periods\t%d\n",     A[2] - B[2]
        printf "nr_throttled\t%d\n",   A[3] - B[3]
        printf "throttled_usec\t%d\n", A[4] - B[4]
    }'
}

# Parse stress-ng --metrics-brief output. One row per stressor; we sum bogo
# ops and per-second figures across stressors and take the max real time
# (stressors run concurrently). Tolerant of stress-ng version differences:
# we only require that field 5 of a data row is numeric.
_overhead_parse_stressng() {
    awk '
        # stress-ng prints the --metrics-brief table under the "metrc:" tag on
        # newer builds (>=0.15) and under "info:" on the 0.13.x line shipped
        # here; accept both. A genuine per-stressor data row has numeric
        # bogo-ops ($5), real-time ($6) and bogo-ops/s-real ($9). Guarding on
        # all three excludes the two header rows AND the stream stressor extra
        # "memory rate (MB|Mflop per sec)" lines (non-numeric $6/$9), which
        # would otherwise inflate the bogo-ops total.
        ($2 == "info:" || $2 == "metrc:") &&
        $5 ~ /^[0-9]+(\.[0-9]+)?$/ &&
        $6 ~ /^[0-9]+(\.[0-9]+)?$/ &&
        $9 ~ /^[0-9]+(\.[0-9]+)?$/ {
            ops    += $5
            if ($6 + 0 > rt) rt = $6 + 0
            ops_r  += $9
            ops_us += $10
            n++
        }
        END {
            if (n == 0) { print "NA\tNA\tNA\tNA"; exit 0 }
            printf "%d\t%.3f\t%.3f\t%.3f\n", ops, rt, ops_r, ops_us
        }' "$1"
}

# The second cgroup of the overhead stage on bare metal and in a container (D70).
# _overhead_second_start <env> <dir> <name> <seconds>: starts its load and prints the pid (0: none).
_overhead_second_start() {
    local env="$1" dir="$2" name="$3" seconds="$4" set="$CPUSET_A"
    [ "$OVERHEAD_SECOND" != apart ] || set="$CPUSET_B"
    mkdir -p "$dir"
    INTP_CPUSET="$set" launch_workload "$env" "$dir/workload.log" "$seconds" "$OVERHEAD_SECOND_ARGS" "$name" 2>&1 | tail -1 || echo 0
}

# _overhead_second_runs <env> <name> <pid>: yes when its load runs, on bare metal in a cgroup of
# its own, else no.
_overhead_second_runs() {
    [ "$DRY_RUN" -eq 0 ] || { echo yes; return 0; }
    case "$3" in ''|0|*[!0-9]*) echo no; return 0 ;; esac
    if [ "$1" = container ]; then
        [ "$(docker inspect -f '{{.State.Running}}' "$2" 2>/dev/null)" = true ] && echo yes || echo no
    else
        kill -0 "$3" 2>/dev/null && grep -qs . "/sys/fs/cgroup/intp-bench-$2/cgroup.procs" && echo yes || echo no
    fi
}

# _overhead_second_end <env> <name> <pid>: ends the load by SIGTERM, with which stress-ng still
# prints what it did, and removes what it leaves. Only stress-ng gets the signal: in a container
# the first process can be the shell that started it, and the container would end with the shell.
_overhead_second_end() {
    local env="$1" name="$2" pid="$3" cg="" i
    [ "$DRY_RUN" -eq 0 ] || return 0
    case "$pid" in
        ''|0|*[!0-9]*) ;;
        *)  [ "$(cat "/proc/$pid/comm" 2>/dev/null)" != stress-ng ] || kill -TERM "$pid" 2>/dev/null || true
            pkill -TERM -x stress-ng -P "$pid" 2>/dev/null || true
            for i in $(seq 75); do kill -0 "$pid" 2>/dev/null || break; sleep 0.2; done ;;
    esac
    [ "$env" != bare ] || cg="/sys/fs/cgroup/intp-bench-$name"
    stop_workload "$env" "$pid" "$name" "$cg" || warn "[overhead] the second load did not stop by itself"
}

# The cgroup of the second load inside a guest, next to /sys/fs/cgroup/intp-vmg-wl.
VMG_SECOND_CGROUP=/sys/fs/cgroup/intp-vmg-second

# One arm of one (env, ref, rep). Caller already enforced kernel/env gating.
_overhead_run_arm() {
    local env="$1" arm="$2" rid="$3" rargs="$4" r="$5"
    local outroot="$OUTPUT_DIR/overhead"
    local subdir
    if [ "$arm" = "_baseline" ]; then
        subdir="$outroot/$env/_baseline/$rid/rep$r"
    else
        subdir="$outroot/$env/$arm/$rid/rep$r"
    fi

    # Resume guard: if elapsed_s exists, this (env, arm, rid, rep) was completed.
    if [ -f "$subdir/elapsed_s" ]; then
        log "  skip [overhead $env $arm $rid rep=$r]: already_done"
        return 0
    fi

    mkdir -p "$subdir"
    local wl_log="$subdir/workload.log"
    local prof="$subdir/profiler.tsv"
    local cname="intp-bench-ovh-${arm/@/-}-${rid}-${r}-$$"
    local total=$(( OVH_WARMUP + OVERHEAD_DURATION ))
    log "  overhead [$env $arm $rid rep=$r] total=${total}s warmup=${OVH_WARMUP}s window=${OVERHEAD_DURATION}s${OVERHEAD_SECOND:+ second=$OVERHEAD_SECOND}"

    # (D70) The second cgroup works before the measured load starts and until it is over. In
    # a guest it is a cgroup of the guest, which starts below, once the guest is up.
    local s_dir="$subdir/second" s_name="intp-bench-ovh2-${rid}-${r}-$$" s_pid=0 s_before="" s_alive=""
    local s_seconds=$(( total + OVERHEAD_SECOND_LEAD + OVERHEAD_SECOND_TAIL ))
    if [ -n "$OVERHEAD_SECOND" ] && [ "$env" != "vm-guest" ]; then
        s_pid=$(_overhead_second_start "$env" "$s_dir" "$s_name" "$s_seconds")
        [ "$DRY_RUN" -eq 1 ] || sleep "$OVERHEAD_SECOND_LEAD"
        s_before=$(_overhead_second_runs "$env" "$s_name" "$s_pid")
        if [ "$s_before" != yes ]; then
            warn "[overhead/$arm/$rid] the second load did not start"
            _overhead_second_end "$env" "$s_name" "$s_pid"
            record_index "$env" "$arm" overhead "$rid" "$r" "$(date -Iseconds)" 0 1 "" "" "" "second_failed" "system-wide"
            return 0
        fi
    fi

    local t0; t0=$(date +%s.%N)
    local wpid
    wpid=$(INTP_VMG_BOOT_ONLY=1 launch_workload "$env" "$wl_log" "$total" "$rargs" "$cname" 2>&1 | tail -1 || echo 0)
    if [ -z "$wpid" ] || [ "$wpid" = "0" ]; then
        warn "[overhead/$arm/$rid] workload launch failed"
        [ -z "$s_before" ] || _overhead_second_end "$env" "$s_name" "$s_pid"
        record_index "$env" "$arm" overhead "$rid" "$r" "$(date -Iseconds)" 0 1 "" "" "" "launch_failed" "system-wide"
        return 0
    fi
    local wl_cgroup="${CURRENT_WORKLOAD_CGROUP:-}"
    # launch_workload ran in a subshell: on bare metal its cgroup is known by its name, as in
    # run_one. Without it the profiler looks up /proc/<pid>/cgroup, and right after the start
    # the load is still in the harness's own cgroup.
    if [ "$env" = "bare" ] && [ "$USE_CGROUP_TARGETING" = "1" ] && [[ "$rargs" != COMPOSE:* ]]; then
        wl_cgroup="/sys/fs/cgroup/intp-bench-$cname"
    fi
    export CURRENT_ENV="$env"        # run_profiler goes into a guest by it
    if [ "$env" = "vm-guest" ] && [ -f "$subdir/.vmg-state" ]; then
        # shellcheck disable=SC1091
        . "$subdir/.vmg-state"
        export INTP_VMG_TMPDIR INTP_VMG_SSHPORT INTP_VMG_GUEST_PID INTP_VMG_GUEST_CGROUP
        rm -f "$subdir/.vmg-state"
        # booted without a load: the checkout goes in first, in every arm
        _vmg_stage_checkout "$INTP_VMG_TMPDIR" "$INTP_VMG_SSHPORT"
        if [ -n "$OVERHEAD_SECOND" ]; then
            _vmg_start_second "$INTP_VMG_TMPDIR" "$INTP_VMG_SSHPORT" "$VMG_SECOND_CGROUP" "$OVERHEAD_SECOND_ARGS" "$s_seconds" || true
            sleep "$OVERHEAD_SECOND_LEAD"
            s_before=no
            ! _vmg_second_runs "$INTP_VMG_TMPDIR" "$INTP_VMG_SSHPORT" "$VMG_SECOND_CGROUP" || s_before=yes
            if [ "$s_before" != yes ]; then
                warn "[overhead/$arm/$rid] the second load did not start in the guest"
                stop_workload "$env" "$wpid" "$cname" "$wl_cgroup" || true
                record_index "$env" "$arm" overhead "$rid" "$r" "$(date -Iseconds)" 0 1 "" "" "" "second_failed" "system-wide"
                return 0
            fi
        fi
        INTP_VMG_GUEST_PID=$(_vmg_start_workload "$INTP_VMG_TMPDIR" "$INTP_VMG_SSHPORT" "$INTP_VMG_GUEST_CGROUP" "$rargs" "$total")
        export INTP_VMG_GUEST_PID
    fi

    # Head-start: let the workload reach steady state before any sampling.
    [ "$DRY_RUN" -eq 0 ] && [ "$OVH_WARMUP" -gt 0 ] && sleep "$OVH_WARMUP"

    # Snapshots opening the steady-state window.
    local ss_before cg_before
    ss_before=$(_overhead_proc_stat_snapshot)
    cg_before=$(_overhead_cgroup_cpustat_snapshot "$wl_cgroup")

    # (C) Optional Volpert perf-stat: bounded to OVERHEAD_DURATION via sleep.
    local perf_pid=""
    if [ "$OVERHEAD_VOLPERT" -eq 1 ] && [ "$DRY_RUN" -eq 0 ] && command -v perf >/dev/null 2>&1; then
        perf stat -a -x , \
            -e context-switches,cpu-migrations,sched:sched_wakeup,sched:sched_switch \
            -o "$subdir/perf_stat.csv" \
            -- sleep "$OVERHEAD_DURATION" >/dev/null 2>&1 &
        perf_pid=$!
    fi

    # The sampling window itself: profiler in a variant arm; idle sleep in
    # baseline. Both consume exactly OVERHEAD_DURATION seconds.
    if [ "$arm" = "_baseline" ]; then
        [ "$DRY_RUN" -eq 0 ] && sleep "$OVERHEAD_DURATION"
        : > "$prof"   # empty marker; baseline arm has no profiler output
        echo 0 > "$prof.samples"
    else
        # v3.3@NAME is v3.3 with the binary of another release: what run_profiler calls sees these
        local rel
        for rel in "${OVERHEAD_RELEASES[@]}"; do
            [ "${arm#*@}" = "${rel%%=*}" ] || continue
            local V2_1_BIN V3_3_BIN
            V2_1_BIN=$(release_bin "${rel#*=}" v2.1); V3_3_BIN=$(release_bin "${rel#*=}" v3.3)
        done
        run_profiler "${arm%@*}" "$prof" "$OVERHEAD_DURATION" "$wpid" "$wl_cgroup" || true
    fi

    # Wait for perf stat (same window length) before snapping the closing CPU.
    if [ -n "$perf_pid" ]; then
        wait "$perf_pid" 2>/dev/null || true
    fi

    local ss_after cg_after
    ss_after=$(_overhead_proc_stat_snapshot)
    cg_after=$(_overhead_cgroup_cpustat_snapshot "$wl_cgroup")

    # The workload exits on its own --timeout; this waits for the residual.
    # A guest stays up when its workload ends, and its console has no throughput; the
    # workload.log of a container has only its id.
    local thr_log="$wl_log" i
    if [ "$env" = "vm-guest" ]; then
        thr_log="$subdir/workload-guest.log"
        if [ "$DRY_RUN" -eq 1 ]; then
            :
        elif [ -n "$OVERHEAD_SECOND" ]; then
            mkdir -p "$s_dir"
            s_alive=$(_vmg_collect_with_second "${INTP_VMG_TMPDIR:-}" "${INTP_VMG_SSHPORT:-}" "${INTP_VMG_GUEST_CGROUP:-}" "$VMG_SECOND_CGROUP" "$thr_log" "$s_dir/workload-guest.log")
        else
            _vmg_collect_log "${INTP_VMG_TMPDIR:-}" "${INTP_VMG_SSHPORT:-}" "$thr_log"
        fi
    else
        [ "$DRY_RUN" -eq 0 ] && wait_pid_timeout "$wpid" "$WAIT_TIMEOUT_S" "overhead/$arm/$rid" || true
        # (D70) the measured load is over: did the second one work until now? Then it ends too
        if [ -n "$OVERHEAD_SECOND" ]; then
            s_alive=$(_overhead_second_runs "$env" "$s_name" "$s_pid")
            _overhead_second_end "$env" "$s_name" "$s_pid"
        fi
    fi
    if [ "$env" = "container" ] && [ "$DRY_RUN" -eq 0 ]; then
        thr_log="$subdir/workload-container.log"
        for i in $(seq 25); do grep -q 'metrc:' "$thr_log" 2>/dev/null && break; sleep 0.2; done
    fi
    stop_workload "$env" "$wpid" "$cname" "$wl_cgroup" || warn "[overhead/$arm/$rid] the workload did not stop by itself"

    local elapsed
    elapsed=$(awk -v t0="$t0" 'BEGIN{cmd="date +%s.%N";cmd|getline t1;close(cmd);printf "%.3f",t1-t0}')

    # (A) Throughput from stress-ng metrics-brief.
    local thr bo rt opr opu
    thr=$(_overhead_parse_stressng "$thr_log" 2>/dev/null || true)
    [ -z "$thr" ] && thr=$'NA\tNA\tNA\tNA'
    IFS=$'\t' read -r bo rt opr opu <<< "$thr"
    {
        printf 'metric\tvalue\n'
        printf 'bogo_ops_total\t%s\n'        "$bo"
        printf 'real_time_s\t%s\n'           "$rt"
        printf 'bogo_ops_per_s_real\t%s\n'   "$opr"
        printf 'bogo_ops_per_s_usrsys\t%s\n' "$opu"
    } > "$subdir/throughput.tsv"

    # (B) System-wide CPU jiffies delta and cgroup cpu.stat delta.
    _overhead_proc_stat_delta_tsv "$ss_before" "$ss_after" > "$subdir/cpu_stat.tsv"
    if [ -n "$wl_cgroup" ]; then
        _overhead_cgroup_cpustat_delta_tsv "$cg_before" "$cg_after" > "$subdir/cgroup_cpu_stat.tsv"
    fi

    {
        printf 'arm=%s\nrid=%s\nrep=%d\nseed=%s\nwarmup_s=%s\nwindow_s=%s\ntotal_s=%s\nelapsed_s=%s\nwl_pid=%s\nwl_cgroup=%s\nvolpert=%s\n' \
            "$arm" "$rid" "$r" "$RUN_SEED" "$OVH_WARMUP" "$OVERHEAD_DURATION" "$total" "$elapsed" "$wpid" "${wl_cgroup:-}" "$OVERHEAD_VOLPERT"
        [ -z "$OVERHEAD_SECOND" ] || printf 'second=%s\n' "$OVERHEAD_SECOND"
    } > "$subdir/run.meta"
    # (D70) the run counts only if the second load worked from before the start of the measured
    # one until its end
    if [ -n "$OVERHEAD_SECOND" ]; then
        local s_log="$s_dir/workload.log" s_ops
        if [ "$env" = "container" ]; then     # as for the measured load: its log ends a moment after the container
            s_log="$s_dir/workload-container.log"
            [ "$DRY_RUN" -eq 1 ] || for i in $(seq 25); do grep -q 'metrc:' "$s_log" 2>/dev/null && break; sleep 0.2; done
        fi
        [ "$env" != "vm-guest" ] || s_log="$s_dir/workload-guest.log"
        s_ops=$(_overhead_parse_stressng "$s_log" 2>/dev/null | cut -f3 || true)
        printf 'where\t%s\nargs\t%s\nlead_s\t%s\nran_before\t%s\nalive_at_end\t%s\nbogo_ops_per_s_real\t%s\n' \
            "$OVERHEAD_SECOND" "$OVERHEAD_SECOND_ARGS" "$OVERHEAD_SECOND_LEAD" "${s_before:-NA}" "${s_alive:-NA}" "${s_ops:-NA}" > "$subdir/second.tsv"
    fi
    echo "$elapsed" > "$subdir/elapsed_s"

    local note prof_path
    if [ "$arm" = "_baseline" ]; then
        note="no_profiler"; prof_path=""
    else
        note="with_profiler"; prof_path="$prof"
    fi
    record_index "$env" "$arm" overhead "$rid" "$r" "$(date -Iseconds)" "$elapsed" 0 "" "$prof_path" "" "$note" "system-wide"
}

stage_overhead() {
    log "== overhead (system-wide profiler runtime cost) =="
    log "   warmup=${OVH_WARMUP}s window=${OVERHEAD_DURATION}s seed=${RUN_SEED} volpert=${OVERHEAD_VOLPERT}"
    local outroot="$OUTPUT_DIR/overhead"
    mkdir -p "$outroot"

    if [ "$OVERHEAD_VOLPERT" -eq 1 ] && ! command -v perf >/dev/null 2>&1; then
        warn "--overhead-volpert: 'perf' not found; perf-stat data will be skipped"
    fi
    if [ -n "$OVERHEAD_SECOND" ]; then
        [ "$OVERHEAD_SECOND" != apart ] || [ -n "$CPUSET_B" ] || die "--overhead-second apart: no CPU set B (CPU pinning is off)"
        log "   second cgroup in every run ($OVERHEAD_SECOND): $OVERHEAD_SECOND_ARGS"
    fi

    # Build the kernel-OK arm pool once. Baseline is also an arm so that all
    # five (or however many) arms compete on equal footing in the shuffle.
    local arms_pool=("_baseline")
    local v
    for v in "${VARIANTS[@]}"; do
        if variant_kernel_ok "$v"; then arms_pool+=("$v"); fi
    done
    local rel
    for rel in "${OVERHEAD_RELEASES[@]}"; do
        for v in v2.1 v3.3; do
            if variant_selected "$v" && variant_kernel_ok "$v"; then arms_pool+=("$v@${rel%%=*}"); fi
        done
    done

    local env r entry rid rargs arm
    for env in "${ENVS[@]}"; do
        for r in $(seq 1 "$REPS"); do
            [ ! -e "$OUTPUT_DIR/STOP" ] || { log "  STOP found before rep $r of $env"; return 0; }
            local refs_seed
            refs_seed=$(_overhead_subseed "refs-$env-$r")
            local refs_order=()
            _overhead_shuffle_into "$refs_seed" refs_order "${OVERHEAD_REFS[@]}"

            mkdir -p "$outroot/$env"
            local rep_log="$outroot/$env/rep$r.order.txt"
            : > "$rep_log"
            printf 'seed=%s rep=%d refs_order=%s\n' "$RUN_SEED" "$r" "${refs_order[*]/|*/}" >> "$rep_log"

            for entry in "${refs_order[@]}"; do
                IFS='|' read -r rid rargs <<< "$entry"
                workload_selected "$rid" || [ ${#WORKLOAD_NAMES[@]} -eq 0 ] || continue

                local arms_seed
                arms_seed=$(_overhead_subseed "arms-$env-$r-$rid")
                local arms_order=()
                _overhead_shuffle_into "$arms_seed" arms_order "${arms_pool[@]}"
                printf '  ref=%s arms_order=%s\n' "$rid" "${arms_order[*]}" >> "$rep_log"

                for arm in "${arms_order[@]}"; do
                    _overhead_run_arm "$env" "$arm" "$rid" "$rargs" "$r"
                done
            done
        done
    done
}

# -----------------------------------------------------------------------------
# 15. Stage: timeseries (long capture, mixed workload)
# -----------------------------------------------------------------------------

stage_timeseries() {
    log "== timeseries (long capture, mixed workload) =="
    local mixed_args="--cpu 8 --vm 4 --vm-bytes 16G --hdd 4 --hdd-bytes 2G --sock 4"
    local env variant
    for env in "${ENVS[@]}"; do
        for variant in "${VARIANTS[@]}"; do
            run_one timeseries "$env" "$variant" "mixed_long" "$mixed_args" 1 "$TIMESERIES_DURATION"
        done
    done
}

# -----------------------------------------------------------------------------
# 16. Stage: report
# -----------------------------------------------------------------------------

stage_report() {
    log "== report =="
    local agg="$OUTPUT_DIR/aggregate-means.tsv"
    {
        printf 'env\tvariant\tstage\tworkload\trep\tnetp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\n'
        find "$OUTPUT_DIR" -name profiler.tsv | while read -r f; do
            # Path layout: .../<env>/<variant>/<stage>/<workload>/rep<R>/profiler.tsv
            local env variant stage wl rep
            env=$(echo "$f" | awk -F/ '{print $(NF-5)}')
            variant=$(echo "$f" | awk -F/ '{print $(NF-4)}')
            stage=$(echo "$f" | awk -F/ '{print $(NF-3)}')
            wl=$(echo "$f" | awk -F/ '{print $(NF-2)}')
            rep=$(echo "$f" | awk -F/ '{print $(NF-1)}' | sed 's/rep//')
            awk -v E="$env" -v V="$variant" -v S="$stage" -v W="$wl" -v R="$rep" '
                /^#/ || /^ts/ || /^netp/ || NF == 0 { next }
                /^[0-9]/ {
                    # 7 metrics live in the last 7 columns regardless of prefix:
                    #   V0/V0.1 (stap):    7 cols (no time_ms, no host ts)         → off=0
                    #   V2/V2.1/V3/V3.1:   8 cols (host ts + 7 metrics)            → off=1
                    #   V3.2/V3.3:         8 cols (host ts + 7 metrics)            → off=1
                    #   V1/V1.1 (stap):    9 cols (host ts + time_ms + 7 metrics)  → off=2
                    # INVARIANT: run_profiler_v3_2 (--no-raw-mbw) and
                    # run_profiler_v3_3 (--no-diag-cols) MUST suppress all
                    # diagnostic columns so the captured row is leading-ts + the
                    # 7 canonical metrics ONLY. A leaked diag column (v3.3:
                    # netp_dev/nets_sys/mbw_raw_mbps/blk_MBps) would push off
                    # past the real metric window and be mis-read here. off=n-7
                    # below assumes exactly 7 trailing metrics — do not relax it.
                    n=NF; off=n-7
                    if (off < 0) next
                    for(i=1;i<=7;i++){
                        if($(i+off) == "--") continue
                        s[i]+=$(i+off); c[i]++
                    }
                }
                END {
                    printf "%s\t%s\t%s\t%s\t%s",E,V,S,W,R
                    for(i=1;i<=7;i++){
                        if(c[i]>0) printf "\t%.3f",s[i]/c[i]
                        else printf "\t--"
                    }
                    printf "\n"
                }
            ' "$f"
        done
    } > "$agg"
    log "  wrote $agg"

    # Console summary table
    log ""
    log "Aggregate means (head):"
    head -20 "$agg" | column -t -s $'\t' | sed 's/^/  /'
    log ""
    log "Total rows in index: $(wc -l < "$INDEX")"
    log "Total profiler.tsv files: $(find "$OUTPUT_DIR" -name profiler.tsv | wc -l)"
    log ""
    log "To produce plots:"
    log "  python3 $SCRIPT_DIR/plot/plot-intp-bench.py $OUTPUT_DIR"
}

# Portable benchmark report (C26 / DESIGN §10). Aggregates the per-rep
# portable.tsv captures into aggregate-portable-means.tsv. HEADER-AWARE, NOT
# off=n-7: the 6 portable columns are located by NAME from the column-header
# line (so a leaked diagnostic column can never shift the window), then averaged
# across the rep's data rows. '--' (source unavailable) is skipped, not summed.
stage_report_portable() {
    log "== report (portable) =="
    # The portable capture (portable.tsv) carries the 13-metric SUPERSET (7
    # canonical + 6 portable). Emit the full 13-col aggregate-means.tsv so the
    # SAME campaign feeds the cross-env omnibus (plot-cross-environment.py reads
    # the 7 it knows) AND the cross-deployment paired-delta generator; then derive
    # the 6-col portable view. HEADER-AWARE (locate each metric by name, robust to
    # a leaked diag column) and ts-agnostic (off = NF - header field count: 1 for
    # host-observer captures, 0 for in-guest docker-exec/ssh captures). NOT off=n-7.
    local agg="$OUTPUT_DIR/aggregate-means.tsv"
    local pagg="$OUTPUT_DIR/aggregate-portable-means.tsv"
    {
        printf 'env\tvariant\tstage\tworkload\trep\tnetp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\tschedlat\tpsi_mem\tmembw_est\tpsi_io\tschedthr\tsteal\n'
        find "$OUTPUT_DIR" -name portable.tsv | while read -r f; do
            local env variant stage wl rep
            env=$(echo "$f" | awk -F/ '{print $(NF-5)}')
            variant=$(echo "$f" | awk -F/ '{print $(NF-4)}')
            stage=$(echo "$f" | awk -F/ '{print $(NF-3)}')
            wl=$(echo "$f" | awk -F/ '{print $(NF-2)}')
            rep=$(echo "$f" | awk -F/ '{print $(NF-1)}' | sed 's/rep//')
            awk -v E="$env" -v V="$variant" -v S="$stage" -v W="$wl" -v R="$rep" '
                BEGIN { split("netp nets blk mbw llcmr llcocc cpu schedlat psi_mem membw_est psi_io schedthr steal", P, " ") }
                /^netp/ { for (i=1;i<=NF;i++) col[$i]=i; hdr_nf=NF; haveh=1; next }
                /^#/ || NF==0 { next }
                /^[0-9]/ {
                    if (!haveh) next
                    off = NF - hdr_nf                    # 1 = leading ts present, 0 = none
                    if (off < 0 || off > 1) next
                    for (k=1;k<=13;k++) {
                        ci = col[P[k]]
                        if (ci == "") continue           # column absent (e.g. other variant)
                        val = $(ci + off)
                        if (val == "--" || val == "") continue
                        s[k]+=val; c[k]++
                    }
                }
                END {
                    printf "%s\t%s\t%s\t%s\t%s",E,V,S,W,R
                    for (k=1;k<=13;k++) {
                        if (c[k]>0) printf "\t%.3f",s[k]/c[k]
                        else        printf "\t--"
                    }
                    printf "\n"
                }
            ' "$f"
        done
    } > "$agg"
    # 6-col portable view: keys (cols 1-5) + the 6 portable metrics (cols 13-18).
    cut -f1-5,13-18 "$agg" > "$pagg"
    log "  wrote $agg (13-metric) + $pagg (portable view)"
    log ""
    log "Aggregate means (head):"
    head -20 "$agg" | column -t -s $'\t' | sed 's/^/  /'
    log ""
    log "Total portable.tsv files: $(find "$OUTPUT_DIR" -name portable.tsv | wc -l)"
    log ""
    log "To adjudicate / report:"
    log "  python3 $SCRIPT_DIR/analyze-portable.py $OUTPUT_DIR            # portable-vs-GT + falsification"
    log "  python3 $SCRIPT_DIR/analyze-cross-deployment.py $OUTPUT_DIR    # paired delta-vs-bare (13 metrics)"
}

# -----------------------------------------------------------------------------
# 17. Driver
# -----------------------------------------------------------------------------

main() {
    parse_args "$@"
    ensure_root
    ensure_basic_deps
    ensure_perf_paranoid
    _compute_default_resources
    trap restore_cpu_env EXIT  # a preflight can end the run before the trap below
    setup_cpu_env
    prepare_output_dir
    preflight_workdir
    preflight_swap
    preflight_connection_table
    preflight_idle
    write_metadata
    preflight_mem_bw_ceiling

    trap 'restore_cpu_env; stop_resctrl_helper; _host_rdt_cleanup; _vm_kill_orphan_qpids; _vm_cleanup_tmpdirs; _vm_guest_cleanup; _workdir_common && rm -rf -- "${WORKDIR_HOST:?}"/intp-bench-* "${WORKDIR_HOST:?}"/intp-vm*-* 2>/dev/null' EXIT INT TERM

    log "== intp-bench =="
    log "output: $OUTPUT_DIR"
    log "stages: $STAGES_CSV"
    log "variants: $VARIANTS_CSV"
    log "envs: $ENVS_CSV"
    log "workloads: ${WORKLOAD_FILTER:-all}"

    stage_enabled detect && log "detect: capabilities written to $OUTPUT_DIR/capabilities.env"
    stage_enabled build      && stage_build
    stage_enabled solo       && stage_solo
    stage_enabled pairwise   && stage_pairwise
    stage_enabled neighbors  && stage_neighbors
    stage_enabled overhead   && stage_overhead
    stage_enabled timeseries && stage_timeseries
    # Portable benchmark (C26) is a SEPARATE capture (portable.tsv) with its own
    # header-aware report; the canonical profiler.tsv aggregation is skipped in
    # that mode since no profiler.tsv files are produced.
    if stage_enabled report; then
        if [ "$PORTABLE_METRICS" = "1" ]; then stage_report_portable; else stage_report; fi
    fi

    log "done. results: $OUTPUT_DIR"
}

main "$@"
