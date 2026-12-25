/*
 * intp_agg.bpf.c -- kernel-side programs for IntP V3.2.
 *
 * V3.2 is the in-kernel-aggregating variant of V3. Where V3 pushes one
 * record per event into a 16 MiB BPF_MAP_TYPE_RINGBUF and burns a
 * userspace consumer in a polling loop to drain it (see SBAC-PAD 2026
 * paper, §V-B: 194-416x context-switch amplification structurally
 * coupled to that consumer), V3.2 accumulates the same per-event signal
 * directly into per-CPU/per-PID counter maps. Userspace polls those
 * maps once per --interval and emits one TSV row -- no ring-buffer
 * draining, no `ring_buffer__poll`, no consumer-wakeup feedback loop.
 *
 * It counts netp, nets, blk and cpu. The cache events of llcmr and membw_est
 * need no program: until D45 one ran at one event in so many, see
 * common/hardware.h.
 */

#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_core_read.h>
#include <bpf/bpf_tracing.h>

#include "intp_agg.bpf.h"

char LICENSE[] SEC("license") = "Dual MIT/GPL";

/* ------------------------------------------------------------------ Maps */

/* Config map: same shape as V3. Userspace writes it before the attach, and
 * again without target_pids when descendant_tgids has every process of the
 * target (D49); probes read it on every invocation via intp_cfg(). */
struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 1);
    __type(key, __u32);
    __type(value, struct intp_config);
} intp_cfg_map SEC(".maps");

/* Global counter map: one struct intp_counters per CPU at key=0. Each
 * probe does an __sync_fetch_and_add() into the current-CPU slot; the
 * userspace poller sums slots across all CPUs at sampling time. This is
 * the iprof pattern (Gögge thesis ch. 3.3, Becker et al. IEEE BigData
 * 2024) and what eliminates the ring-buffer consumer entirely. */
struct {
    __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
    __uint(max_entries, 1);
    __type(key, __u32);
    __type(value, struct intp_counters);
} agg_global SEC(".maps");

/* Per-TGID counter map. Updated only when intp_cfg.system_wide == 0
 * (and the TGID passes the filter). Lets users break out a per-process
 * contribution via --per-pid-output. In system-wide mode we leave this
 * empty -- agg_global already covers everything on the box. */
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, INTP_AGG_HASH_MAX);
    __type(key, __u32);
    __type(value, struct intp_counters);
} agg_per_pid SEC(".maps");

/* Single-slot per-CPU template of zeros, used to seed new entries in
 * agg_per_pid without putting a struct intp_counters on the BPF stack
 * (the struct is 128 bytes; the verifier accepts it, but pushing it
 * through every probe inflates instruction count). Userspace doesn't
 * touch this; the BPF side reads from it under BPF_NOEXIST insertion. */
struct {
    __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
    __uint(max_entries, 1);
    __type(key, __u32);
    __type(value, struct intp_counters);
} agg_zero SEC(".maps");

/* Per-request state for block svctm, keyed by the struct request pointer
 * (stable from insert to completion). block_rq_insert stamps the submitter
 * (tgid and whether it passes the PID filter) with state RQ_INSERTED;
 * block_rq_issue sets the issue timestamp and moves to RQ_ISSUED;
 * block_rq_requeue moves to RQ_REQUEUED so a re-insert or re-issue keeps the
 * original submitter; block_rq_complete and block_rq_merge (the request
 * merged away is freed without completing) delete the entry. Request
 * pointers come from preallocated tag sets, so an entry that still leaks is
 * overwritten by the next insert or issue of the same pointer. Same state
 * machine as v3.3 (DECISIONS.md D25). */
#define RQ_INSERTED  1
#define RQ_ISSUED    2
#define RQ_REQUEUED  3

/* Of `above`: the device is above others (above_bits). */
#define RQ_LOOP      1
#define RQ_DM        2

struct rq_issue {
    __u64 ts;
    __u32 tgid;      /* submitter */
    __u8  match;     /* 1 = submitter passes the PID filter */
    __u8  above;
    __u16 state;
};

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 16384);
    __type(key, __u64);
    __type(value, struct rq_issue);
} rq_start SEC(".maps");

/* Dynamically-tracked TGIDs of processes descended from any of the
 * configured target PIDs. Populated from two places:
 *
 *   1. Userspace seeds it at attach time with the processes of the target,
 *      which may be more than target_pids holds, and by walking /proc with
 *      their pre-existing descendants. Workloads like stress-ng spawn their
 *      stressor children before the profiler attaches; without the seed
 *      those children are invisible to the PID filter even though their
 *      parent is in target_pids.
 *
 *   2. The sched_wakeup_new tracepoint adds child TGIDs whenever a
 *      task already in the filter (config or this map) forks. New forks
 *      after attach therefore stay tracked without requiring polling.
 *
 * sched_process_free removes the TGID of a process that is gone so the
 * map doesn't grow unbounded. value is just a presence flag. Same map
 * as V3 -- the filter machinery is unchanged in V3.2. */
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 8192);
    __type(key, __u32);
    __type(value, __u8);
} descendant_tgids SEC(".maps");

/* Processes that the target has started so far (D49), and those of them that the
 * map had no room for. */
__u64 started = 0;
__u64 untracked = 0;

/* -------------------------------------------------------------- Helpers */

static __always_inline struct intp_config *intp_cfg(void)
{
    __u32 key = 0;
    return bpf_map_lookup_elem(&intp_cfg_map, &key);
}

static __always_inline int is_system_wide(void)
{
    struct intp_config *cfg = intp_cfg();
    return !cfg || cfg->system_wide;
}

/* Returns 1 if pid is to be observed under the current config.
 *
 * Lookup order: (a) system_wide short-circuit, (b) static target_pids
 * array from the config map, which is empty from when user space has put all
 * processes in the next one (D49), (c) dynamic descendant_tgids hash map.
 * Same logic as V3. */
static __always_inline int pid_in_filter(struct intp_config *cfg, __u32 pid)
{
    if (!cfg)              return 1;
    if (cfg->system_wide)  return 1;

    __u32 n = cfg->num_target_pids;
    if (n > INTP_MAX_PIDS) n = INTP_MAX_PIDS;

    for (__u32 i = 0; i < INTP_MAX_PIDS; i++) {
        if (i >= n) break;
        if (cfg->target_pids[i] == pid) return 1;
    }

    __u8 *p = bpf_map_lookup_elem(&descendant_tgids, &pid);
    if (p) return 1;
    return 0;
}

/* Short-circuit form using the current task's TGID. */
static __always_inline int should_monitor_current(void)
{
    struct intp_config *cfg = intp_cfg();
    __u32 pid = bpf_get_current_pid_tgid() >> 32;
    return pid_in_filter(cfg, pid);
}

/* Return the per-CPU agg_global slot for the calling probe. NULL on
 * lookup failure (which is unreachable for PERCPU_ARRAY[key=0] in
 * practice, but the verifier insists). */
static __always_inline struct intp_counters *agg_global_slot(void)
{
    __u32 key = 0;
    return bpf_map_lookup_elem(&agg_global, &key);
}

/* Return (and lazily create) the per-TGID slot. The lazy-create path
 * seeds from agg_zero rather than putting a 128-byte struct on the
 * probe stack. The BPF_NOEXIST insert can race across CPUs; the
 * subsequent lookup is authoritative. */
static __always_inline struct intp_counters *
agg_per_pid_slot(__u32 tgid)
{
    struct intp_counters *p = bpf_map_lookup_elem(&agg_per_pid, &tgid);
    if (p) return p;

    __u32 zk = 0;
    struct intp_counters *z = bpf_map_lookup_elem(&agg_zero, &zk);
    if (!z) return NULL;

    bpf_map_update_elem(&agg_per_pid, &tgid, z, BPF_NOEXIST);
    return bpf_map_lookup_elem(&agg_per_pid, &tgid);
}

/* =====================================================================
 * netp -- network physical utilization
 *
 * Identical probe sites to V3 (tracepoint:net:net_dev_xmit and
 * tracepoint:net:netif_receive_skb) but the destination is the counter
 * maps instead of bpf_ringbuf_reserve. Loopback skip is preserved
 * verbatim: single-host workloads otherwise double-count and inflate
 * netp ≥2x relative to the per-NIC sysfs ground-truth.
 * ===================================================================== */

static __always_inline int tp_dev_is_lo(void *ctx, unsigned int data_loc)
{
    /* tracepoint __data_loc fields encode (length << 16) | offset.
     * Resolve the string by adding the offset to ctx, then read 4 bytes. */
    unsigned int offset = data_loc & 0xFFFFu;
    char buf[4] = {};
    bpf_probe_read_kernel_str(buf, sizeof(buf), (char *)ctx + offset);
    return buf[0] == 'l' && buf[1] == 'o' && buf[2] == '\0';
}

SEC("tracepoint/net/net_dev_xmit")
int tp_net_dev_xmit(struct trace_event_raw_net_dev_xmit *ctx)
{
    /* netp is a DEVICE-level metric (physical NIC utilization) -- the same
     * thing V2 reads from /sys/class/net non-lo byte counters. Count it
     * host-wide and do NOT gate on should_monitor_current(): TCP xmit/recv
     * runs largely in softirq / deferred context (TSQ, ACK-clocked) where the
     * current task is unrelated to the monitored cgroup, so PID-gating here
     * silently dropped veth/TSO TCP traffic entirely -- the v3.2
     * netp=0-on-tcp_v_tcp_veth artifact (UB22/UB24 validity notes). 'lo' stays
     * excluded to avoid the single-host xmit+recv 2x double-count. nets
     * (softirq) is already device-level for the same reason; this brings netp
     * into line with it and with V2. */
    if (tp_dev_is_lo(ctx, ctx->__data_loc_name)) return 0;

    struct intp_counters *g = agg_global_slot();
    if (!g) return 0;

    __u32 len = BPF_CORE_READ(ctx, len);
    __sync_fetch_and_add(&g->netp_tx_bytes, len);

    /* Best-effort per-PID slot only when the current task actually matches the
     * filter (process-context sends, e.g. UDP sendto). Softirq-driven bytes
     * are still captured host-wide in the global counter above. */
    if (!is_system_wide() && should_monitor_current()) {
        __u32 tgid = bpf_get_current_pid_tgid() >> 32;
        struct intp_counters *p = agg_per_pid_slot(tgid);
        if (p) __sync_fetch_and_add(&p->netp_tx_bytes, len);
    }
    return 0;
}

SEC("tracepoint/net/netif_receive_skb")
int tp_netif_receive_skb(struct trace_event_raw_net_dev_template *ctx)
{
    /* RX always runs in softirq context, so the current task is whoever was
     * interrupted -- never reliably the monitored workload. netp is therefore
     * counted DEVICE-level (host-wide, 'lo' excluded), exactly like the TX
     * side and like V2's non-lo sysfs counters; PID-gating it here is what
     * dropped veth TCP RX. See tp_net_dev_xmit for the full rationale. */
    if (tp_dev_is_lo(ctx, ctx->__data_loc_name)) return 0;

    struct intp_counters *g = agg_global_slot();
    if (!g) return 0;

    __u32 len = BPF_CORE_READ(ctx, len);
    __sync_fetch_and_add(&g->netp_rx_bytes, len);

    if (!is_system_wide() && should_monitor_current()) {
        __u32 tgid = bpf_get_current_pid_tgid() >> 32;
        struct intp_counters *p = agg_per_pid_slot(tgid);
        if (p) __sync_fetch_and_add(&p->netp_rx_bytes, len);
    }
    return 0;
}

/* =====================================================================
 * blk -- block I/O utilization, attributed to the submitting process
 *
 * issue stashes the start ts keyed by the request pointer; complete looks
 * it up and increments svctm_sum / blk_ops / blk_bytes. Canonical blk stays
 * %-of-interval svctm. Under --pids, whether a request is the target's is
 * decided by its submitter, not by the task current at completion:
 * completion runs in interrupt context, and block_rq_issue fires wherever
 * the hardware queue is run (another process, a kblockd worker) once an I/O
 * scheduler or a busy queue defers dispatch. The submitter is current at
 * block_rq_insert (submission or plug flush, in the submitting task), or at
 * block_rq_issue for requests that bypass insert on the direct-issue path.
 * Writeback is submitted by a kernel worker and stays unattributed per PID,
 * as is the per-queue flush request issued from kblockd. System-wide runs
 * count every completed request, as before. DECISIONS.md D25.
 *
 * A loop device and a multipath one have requests of their own, and the disks
 * below them have others for the same I/O: those above are left out of the
 * whole host. The target has those of a loop device, since a kernel worker
 * submits the ones below, and those of a multipath device apart, since it
 * submits some of the ones below itself (D45).
 * ===================================================================== */

/* struct request of the kernels without request_queue.disk (before 5.15). */
struct request___old {
    struct gendisk *rq_disk;
} __attribute__((preserve_access_index));

#define INTP_LOOP_MAJOR 7

/* A loop device or a multipath one (dm-0): the disks below it show requests
 * for the same I/O. Volumes and arrays have none of their own. */
static __always_inline __u8 above_bits(struct request *rq)
{
    struct gendisk *disk;
    char name[4] = {};

    if (bpf_core_field_exists(rq->q->disk))
        disk = BPF_CORE_READ(rq, q, disk);
    else
        disk = BPF_CORE_READ((struct request___old *)rq, rq_disk);
    if (!disk) return 0;
    if (BPF_CORE_READ(disk, major) == INTP_LOOP_MAJOR) return RQ_LOOP;
    bpf_core_read(name, sizeof(name) - 1, &disk->disk_name);
    return name[0] == 'd' && name[1] == 'm' && name[2] == '-' ? RQ_DM : 0;
}

static __always_inline void stamp_submitter(struct rq_issue *v)
{
    v->tgid = bpf_get_current_pid_tgid() >> 32;
    v->match = should_monitor_current() ? 1 : 0;
}

/* Submission context: stamp the submitter. A request requeued by the driver
 * is re-inserted from a kblockd worker; keep the original stamp then. */
SEC("tp_btf/block_rq_insert")
int BPF_PROG(tp_block_rq_insert, struct request *rq)
{
    if (is_system_wide()) return 0;

    __u64 key = (__u64)rq;
    struct rq_issue *old = bpf_map_lookup_elem(&rq_start, &key);
    if (old && old->state == RQ_REQUEUED) {
        old->state = RQ_INSERTED;
        return 0;
    }

    struct rq_issue v = { .state = RQ_INSERTED };
    stamp_submitter(&v);
    bpf_map_update_elem(&rq_start, &key, &v, BPF_ANY);
    return 0;
}

SEC("tp_btf/block_rq_issue")
int BPF_PROG(tp_block_rq_issue, struct request *rq)
{
    __u64 key = (__u64)rq;
    struct rq_issue v = {
        .ts = bpf_ktime_get_ns(),
        .state = RQ_ISSUED,
    };

    if (!is_system_wide()) {
        /* An RQ_ISSUED entry here is a leak from an earlier life of this
         * request pointer, not a stamp for this one. */
        struct rq_issue *old = bpf_map_lookup_elem(&rq_start, &key);
        if (old && old->state != RQ_ISSUED) {
            v.tgid = old->tgid;
            v.match = old->match;
        } else {
            stamp_submitter(&v);   /* bypassed insert: direct issue */
        }
    }
    v.above = above_bits(rq);
    bpf_map_update_elem(&rq_start, &key, &v, BPF_ANY);
    return 0;
}

/* Driver requeue (busy device, partial dispatch): the request is re-inserted
 * or re-issued later from another context, keeping its submitter. */
SEC("tp_btf/block_rq_requeue")
int BPF_PROG(tp_block_rq_requeue, struct request *rq)
{
    __u64 key = (__u64)rq;
    struct rq_issue *old = bpf_map_lookup_elem(&rq_start, &key);
    if (old)
        old->state = RQ_REQUEUED;
    return 0;
}

/* The request merged into another one is freed without completing. */
SEC("tp_btf/block_rq_merge")
int BPF_PROG(tp_block_rq_merge, struct request *rq)
{
    __u64 key = (__u64)rq;
    bpf_map_delete_elem(&rq_start, &key);
    return 0;
}

SEC("tp_btf/block_rq_complete")
int BPF_PROG(tp_block_rq_complete, struct request *rq, blk_status_t error,
             unsigned int nr_bytes)
{
    __u64 key = (__u64)rq;
    __u64 now = bpf_ktime_get_ns();
    __u64 svctm = 0;
    __u32 tgid = 0, match = 0, above = 0;
    struct rq_issue *v = bpf_map_lookup_elem(&rq_start, &key);
    if (v) {
        /* Only an issued request has a start time; one inserted and ended
         * without issue, or requeued before its first issue, adds none. */
        if (v->state == RQ_ISSUED) {
            svctm = now - v->ts;
            tgid = v->tgid;
            match = v->match;
            above = v->above;
        }
        bpf_map_delete_elem(&rq_start, &key);
    }

    int sw = is_system_wide();
    if (sw ? above : !match) return 0;

    struct intp_counters *g = agg_global_slot();
    if (!g) return 0;
    if (above == RQ_DM) {
        __sync_fetch_and_add(&g->blk_above_ns_sum, svctm);
        return 0;
    }
    __sync_fetch_and_add(&g->blk_svctm_ns_sum, svctm);
    __sync_fetch_and_add(&g->blk_ops, 1);
    __sync_fetch_and_add(&g->blk_bytes, nr_bytes);

    if (!sw) {
        struct intp_counters *p = agg_per_pid_slot(tgid);
        if (p) {
            __sync_fetch_and_add(&p->blk_svctm_ns_sum, svctm);
            __sync_fetch_and_add(&p->blk_ops, 1);
            __sync_fetch_and_add(&p->blk_bytes, nr_bytes);
        }
    }
    return 0;
}

/* =====================================================================
 * cpu -- CPU utilization via sched_stat_runtime (D27 item 5)
 *
 * The kernel fires this tracepoint in update_curr(), where it adds to the
 * task's sum_exec_runtime: on every tick of a running task and when the task
 * leaves the CPU. Summing `runtime` counts time that is still being run. The
 * former close-at-sched_switch accounting credited a task only when it left
 * the CPU, so a task alone on its CPU (switched every few seconds on kernel
 * 7.x with lazy preemption) was credited late in one lump that the 100 % cap
 * of its sample then cut, and a task already running at attach counted 0
 * until its first switch. The sum lands in cpu_on_ns_sum as before.
 * The filter and the per-PID slot take the task's TGID, as every other
 * probe here does: the former code passed the thread id, so a thread
 * other than the main one matched only if the fork tracker had added
 * it, and threads already running at attach were never counted. The
 * task comes from the arguments (tp_btf), not `current`: update_curr()
 * also runs for a task on another CPU. Kernels before 6.8 pass a third
 * argument (vruntime), which is not read.
 * ===================================================================== */

SEC("tp_btf/sched_stat_runtime")
int BPF_PROG(tp_cpu_runtime, struct task_struct *task, __u64 runtime)
{
    struct intp_config *cfg = intp_cfg();

    __u32 tgid = (__u32)BPF_CORE_READ(task, tgid);
    if (!pid_in_filter(cfg, tgid))
        return 0;

    struct intp_counters *g = agg_global_slot();
    if (g) __sync_fetch_and_add(&g->cpu_on_ns_sum, runtime);

    if (!cfg || !cfg->system_wide) {
        struct intp_counters *p = agg_per_pid_slot(tgid);
        if (p) __sync_fetch_and_add(&p->cpu_on_ns_sum, runtime);
    }
    return 0;
}

/* =====================================================================
 * nets -- network stack service time via softirq tracepoints
 *
 * On modern kernels (>=6.x) napi_poll is inlined; kprobes don't attach.
 * irq:softirq_entry / softirq_exit fire for every NET_TX (vec=2) and
 * NET_RX (vec=3) dispatch and capture the actual CPU time spent in
 * the network bottom half -- same signal V2 reads from /proc/stat
 * and V3.1 captures via bpftrace tracepoints.
 *
 * Per-CPU keyed because softirqs are non-preemptible on a CPU, so the
 * entry/exit pair always lives on the same CPU.
 * ===================================================================== */

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 256);
    __type(key, __u32);
    __type(value, __u64);
} softirq_tx_start SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 256);
    __type(key, __u32);
    __type(value, __u64);
} softirq_rx_start SEC(".maps");

SEC("tracepoint/irq/softirq_entry")
int tp_softirq_entry(struct trace_event_raw_softirq *ctx)
{
    __u32 vec = BPF_CORE_READ(ctx, vec);
    if (vec != 2 && vec != 3) return 0;
    __u32 cpu = bpf_get_smp_processor_id();
    __u64 ts  = bpf_ktime_get_ns();
    if (vec == 2)
        bpf_map_update_elem(&softirq_tx_start, &cpu, &ts, BPF_ANY);
    else
        bpf_map_update_elem(&softirq_rx_start, &cpu, &ts, BPF_ANY);
    return 0;
}

SEC("tracepoint/irq/softirq_exit")
int tp_softirq_exit(struct trace_event_raw_softirq *ctx)
{
    __u32 vec = BPF_CORE_READ(ctx, vec);
    if (vec != 2 && vec != 3) return 0;
    __u32 cpu = bpf_get_smp_processor_id();
    __u64 now = bpf_ktime_get_ns();

    __u64 *start_ts;
    if (vec == 2)
        start_ts = bpf_map_lookup_elem(&softirq_tx_start, &cpu);
    else
        start_ts = bpf_map_lookup_elem(&softirq_rx_start, &cpu);
    if (!start_ts) return 0;
    __u64 delta = now - *start_ts;

    if (vec == 2)
        bpf_map_delete_elem(&softirq_tx_start, &cpu);
    else
        bpf_map_delete_elem(&softirq_rx_start, &cpu);

    /* softirqs run in interrupted context; current task is whoever was
     * preempted by the interrupt. Per-PID attribution is structurally
     * impossible at this site, so we only update agg_global. This
     * matches V3's per-event model: the netif_receive_skb event there
     * also lands under the interrupted task's PID approximately. */
    struct intp_counters *g = agg_global_slot();
    if (!g) return 0;
    if (vec == 2) {
        __sync_fetch_and_add(&g->nets_tx_lat_ns_sum, delta);
        __sync_fetch_and_add(&g->nets_tx_lat_n, 1);
    } else {
        __sync_fetch_and_add(&g->nets_rx_lat_ns_sum, delta);
        __sync_fetch_and_add(&g->nets_rx_lat_n, 1);
    }
    return 0;
}

/* =====================================================================
 * fork tracking -- keep descendant_tgids in sync with the workload tree
 *
 * Same semantics as V3: the parent's TGID is in the filter, so when it
 * forks, the child's TGID is added to descendant_tgids, until the kernel
 * frees the process. Required for any workload that spawns children
 * after we attach (stress-ng --cache 24, Spark executors, etc.).
 * ===================================================================== */

/* This used to be at sched_process_fork, where a task can lose the CPU since
 * Linux 7.0. Until it goes on, the kernel runs the program for no other fork on
 * that CPU: the process was lost, and with it all that it started (D50). Here,
 * a moment later in the same fork, the interrupts are off, and the new process
 * has not run yet. The current task is the one that starts it. */
SEC("tp_btf/sched_wakeup_new")
int BPF_PROG(tp_sched_wakeup_new, struct task_struct *child)
{
    struct intp_config *cfg = intp_cfg();
    if (!cfg || cfg->system_wide) return 0;

    /* A new thread is of a process that is in the filter already. Its ID used
     * to be added as well, and stayed: a workload that starts threads all the
     * time filled the map, and the processes that it started after that did
     * not count (D35). */
    __u32 tgid = (__u32)BPF_CORE_READ(child, tgid);
    if ((__u32)BPF_CORE_READ(child, pid) != tgid) return 0;
    if (!should_monitor_current()) return 0;

    __u8 one = 1;
    if (bpf_map_update_elem(&descendant_tgids, &tgid, &one, BPF_ANY) != 0)
        __sync_fetch_and_add(&untracked, 1);
    /* After the map: when this has not changed, none was added. */
    __sync_fetch_and_add(&started, 1);
    return 0;
}

/* The kernel frees a task after it has left the CPU for the last time, and the
 * first task of a process after all of its threads. This used to be done at
 * sched_process_exit, too early: a process whose first thread ended before the
 * others, or in which another thread called exec(), was lost, and so was the
 * CPU time since the last tick, which is all that a short process has (D35). */
SEC("tp_btf/sched_process_free")
int BPF_PROG(tp_sched_process_free, struct task_struct *task)
{
    __u32 tgid = (__u32)BPF_CORE_READ(task, tgid);
    if ((__u32)BPF_CORE_READ(task, pid) != tgid) return 0;
    bpf_map_delete_elem(&descendant_tgids, &tgid);
    /* Also clean up the per-PID counter slot so the hash stays bounded. */
    bpf_map_delete_elem(&agg_per_pid, &tgid);
    return 0;
}
