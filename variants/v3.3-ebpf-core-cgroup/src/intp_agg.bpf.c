/*
 * intp_agg.bpf.c -- kernel-side programs for IntP V3.3 (eBPF/cgroup).
 *
 * V3.3 is the per-CGROUP sibling of V3.2. Like V3.2 it accumulates the
 * per-event signal directly into per-CPU / per-cgroup counter maps and is
 * polled once per --interval by userspace -- no ring buffer, no
 * ring_buffer__poll, no consumer-wakeup feedback loop (the 194-416x
 * context-switch amplification V3 incurs, SBAC-PAD 2026 §V-B).
 *
 * The change from V3.2 is the ATTRIBUTION KEY: instead of a static
 * target_pids[] + a fork/exit-maintained descendant_tgids hash (membership
 * by PID-lineage, which misses tasks migrated into the cgroup after attach),
 * V3.3 gates on CGROUP IDENTITY:
 *
 *   exact   : bpf_get_current_cgroup_id()              == target_cgid
 *   ancestor: bpf_get_current_ancestor_cgroup_id(level) == target_cgid   (default)
 *
 * Migration-safe, no /proc seed, no fork tracking (DESIGN §3). Per-event
 * attribution lands in agg_per_cgroup keyed by cgroup id; a single --cgroup
 * run uses one slot at target_cgid and the loader reads it.
 *
 * Backend map (DECISIONS-container.md):
 *   C1 netp : canonical per-cgroup via cgroup_skb ingress/egress; trailing
 *             diagnostic netp_dev from net_dev_xmit / netif_receive_skb.
 *   C2 nets : softirq is NOT cgroup-keyable in softirq context, so the BPF
 *             side accumulates NET_TX/NET_RX time SYSTEM-WIDE into agg_global
 *             only; the per-cgroup byte-share split happens in the loader.
 *   C7 blk  : svctm (complete - issue), canonical unit stays %-of-interval.
 *
 * Kernel target: 6.17 with BTF + cgroup v2 unified + resctrl.
 */

#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_core_read.h>
#include <bpf/bpf_tracing.h>

#include "intp_agg.bpf.h"

char LICENSE[] SEC("license") = "Dual MIT/GPL";

/* ------------------------------------------------------------------ Maps */

/* Config map. Userspace populates this once at attach time with
 * {target_cgid, target_level, exact_flag, system_wide}; probes read it on
 * every invocation via intp_cfg(). */
struct {
    __uint(type, BPF_MAP_TYPE_ARRAY);
    __uint(max_entries, 1);
    __type(key, __u32);
    __type(value, struct intp_config);
} intp_cfg_map SEC(".maps");

/* Global counter map: one struct intp_counters per CPU at key=0. Carries the
 * host-wide totals the loader needs -- system-wide softirq nets (C2), the
 * diagnostic device-level netp_dev (C1), and bytes_total (the netp_tx/rx
 * fields, the cost-model denominator). Userspace sums slots across all CPUs
 * at sampling time. iprof pattern (Goege thesis ch. 3.3, Becker et al. UCC
 * Companion 2024); this is what eliminates the ring-buffer consumer. */
struct {
    __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
    __uint(max_entries, 1);
    __type(key, __u32);
    __type(value, struct intp_counters);
} agg_global SEC(".maps");

/* Per-cgroup counter map, keyed by cgroup id (u64 inode). Updated when the
 * cgroup-identity gate matches (not in system-wide mode). A single --cgroup
 * run populates exactly one slot at target_cgid; the headroom generalizes to
 * the DESIGN §6 whole-node view without a probe rewrite. */
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, INTP_AGG_HASH_MAX);
    __type(key, __u64);
    __type(value, struct intp_counters);
} agg_per_cgroup SEC(".maps");

/* Single-slot per-CPU template of zeros, used to seed new entries in
 * agg_per_cgroup without putting a struct intp_counters on the BPF stack
 * (the struct is 128 bytes). Userspace doesn't touch this; the BPF side
 * reads from it under BPF_NOEXIST insertion. */
struct {
    __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
    __uint(max_entries, 1);
    __type(key, __u32);
    __type(value, struct intp_counters);
} agg_zero SEC(".maps");

/* Per-request state for block svctm, keyed by the struct request pointer
 * (stable from insert to completion). block_rq_insert stamps the submitter
 * (sub, RQ_SUB_* bits) with state RQ_INSERTED; block_rq_issue sets the issue
 * timestamp, decides owner_match once and moves to RQ_ISSUED;
 * block_rq_requeue moves to RQ_REQUEUED so a re-insert or re-issue keeps the
 * original submitter; block_rq_complete and block_rq_merge (the request
 * merged away is freed without completing) delete the entry. Request
 * pointers come from preallocated tag sets, so an entry that still leaks (a
 * request freed with none of those events) is overwritten by the next
 * insert or issue of the same pointer; the map never holds more than one
 * entry per request. */
#define RQ_INSERTED  1
#define RQ_ISSUED    2
#define RQ_REQUEUED  3

#define RQ_SUB_VALID    0x1   /* submitter stamped                        */
#define RQ_SUB_EXACT    0x2   /* submitter's cgroup is the target          */
#define RQ_SUB_ANC      0x4   /* submitter's cgroup is the target or below */
#define RQ_SUB_KTHREAD  0x8   /* submitter is a kernel thread (writeback)  */

/* PF_KTHREAD from include/linux/sched.h: flag values are macros, absent
 * from vmlinux.h. Unchanged since 2.6. */
#define INTP_PF_KTHREAD 0x00200000

struct rq_issue {
    __u64 ts;
    __u32 owner_match;
    __u16 sub;
    __u16 state;
};

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 16384);
    __type(key, __u64);
    __type(value, struct rq_issue);
} rq_start SEC(".maps");

/* Per-task on-CPU start timestamp, keyed by tid. */
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 32768);
    __type(key, __u32);
    __type(value, __u64);
} task_oncpu_start SEC(".maps");

/* Per-task wakeup timestamp, keyed by tid, for run-queue (scheduling) latency
 * (schedlat). Stamped at sched_wakeup/sched_wakeup_new when the task becomes
 * runnable; consumed + deleted at sched_switch when it is dispatched. */
struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, 32768);
    __type(key, __u32);
    __type(value, __u64);
} task_wakeup_ts SEC(".maps");

/* -------------------------------------------------------------- Helpers */

static __always_inline struct intp_config *intp_cfg(void)
{
    __u32 key = 0;
    return bpf_map_lookup_elem(&intp_cfg_map, &key);
}

/* Cgroup-identity gate for TASK-CONTEXT probes (sched_switch close, perf
 * overflow). Returns 1 when the *current* task's cgroup is the target
 * (exact) or a descendant of it (ancestor gate, the V3.3 default).
 * DESIGN §3. */
static __always_inline int cg_in_filter(struct intp_config *cfg)
{
    if (!cfg)             return 1;   /* misconfigured -> observe all */
    if (cfg->system_wide) return 1;

    if (cfg->exact_flag)
        return bpf_get_current_cgroup_id() == cfg->target_cgid;
    return bpf_get_current_ancestor_cgroup_id(cfg->target_level)
               == cfg->target_cgid;
}

/* Return the per-CPU agg_global slot for the calling probe. NULL on lookup
 * failure (unreachable for PERCPU_ARRAY[key=0] in practice, but the verifier
 * insists). */
static __always_inline struct intp_counters *agg_global_slot(void)
{
    __u32 key = 0;
    return bpf_map_lookup_elem(&agg_global, &key);
}

/* Return (and lazily create) the per-cgroup slot for cgid. The lazy-create
 * path seeds from agg_zero rather than putting a 128-byte struct on the probe
 * stack. The BPF_NOEXIST insert can race across CPUs; the subsequent lookup
 * is authoritative. */
static __always_inline struct intp_counters *
agg_per_cgroup_slot(__u64 cgid)
{
    struct intp_counters *p = bpf_map_lookup_elem(&agg_per_cgroup, &cgid);
    if (p) return p;

    __u32 zk = 0;
    struct intp_counters *z = bpf_map_lookup_elem(&agg_zero, &zk);
    if (!z) return NULL;

    bpf_map_update_elem(&agg_per_cgroup, &cgid, z, BPF_NOEXIST);
    return bpf_map_lookup_elem(&agg_per_cgroup, &cgid);
}

/* Convenience: the per-cgroup slot to charge a current-task event to.
 * Always keyed by target_cgid so a single --cgroup run uses one slot the
 * loader can read directly; cg_in_filter() has already confirmed the current
 * task belongs to the target. */
static __always_inline struct intp_counters *
target_cgroup_slot(struct intp_config *cfg)
{
    if (!cfg) return NULL;
    return agg_per_cgroup_slot(cfg->target_cgid);
}

/* Bounded ancestor walk for cgroups that are not current's: the incoming
 * task at sched_switch, or a request's owner (the bio's blkcg) at
 * block_rq_issue, where current is whoever dispatches the hardware queue.
 * The per-task ancestor helper cannot be used. Given a cgroup pointer, decide
 * whether it is (exact) or descends from (ancestor gate) target_cgid.
 *
 * cgroup v2 exposes cgroup->level (depth) and cgroup->ancestors[level]; we
 * read the leaf id and, for the ancestor gate, climb the ->self.parent chain
 * a bounded number of steps comparing the kernfs id. Bounded loop keeps the
 * verifier happy. CO-RE reads throughout. */
static __always_inline int cg_ptr_matches_target(struct intp_config *cfg,
                                                  struct cgroup *cg)
{
    if (!cfg) return 1;
    if (!cg)  return 0;

    __u64 id = BPF_CORE_READ(cg, kn, id);
    if (cfg->exact_flag)
        return id == cfg->target_cgid;

    /* ancestor gate: this cgroup OR any ancestor equals target_cgid. Climb
     * up via cgroup_subsys_state.parent->cgroup. 16 levels covers any sane
     * container nesting (LXD/systemd scopes are <= ~6 deep). */
    struct cgroup_subsys_state *css = BPF_CORE_READ(cg, self.parent);
#pragma unroll
    for (int i = 0; i < 16; i++) {
        if (id == cfg->target_cgid) return 1;
        if (!css) break;
        struct cgroup *pc = BPF_CORE_READ(css, cgroup);
        if (!pc) break;
        id  = BPF_CORE_READ(pc, kn, id);
        css = BPF_CORE_READ(css, parent);
    }
    return id == cfg->target_cgid;
}

/* =====================================================================
 * netp -- canonical PER-CGROUP via cgroup_skb + diagnostic device-level
 *
 * C1: the canonical netp column is per-cgroup. We attach
 * BPF_PROG_TYPE_CGROUP_SKB ingress + egress to the target cgroup fd; those
 * programs only fire for the target cgroup's sockets (and descendants),
 * so the attach point IS the gate -- every byte is charged to target_cgid.
 * That also yields the bytes(cg) numerator for the nets cost model (C2).
 *
 * The device-level signal (host-wide NIC bytes, what V3.2 reported and V2
 * reads from /sys/class/net non-lo) is retained for cross-check as the
 * trailing diagnostic netp_dev column -- it comes from the net_dev_xmit /
 * netif_receive_skb tracepoints into agg_global only.
 * ===================================================================== */

/* __sk_buff has the packet length in ->len directly (stable UAPI field). */
SEC("cgroup_skb/egress")
int cg_skb_egress(struct __sk_buff *skb)
{
    struct intp_config *cfg = intp_cfg();
    if (!cfg) return 1;

    __u32 len = skb->len;

    /* bytes_total numerator host-wide (the cost-model denominator lives in
     * agg_global). For a single-target attach this equals the cgroup bytes,
     * but the loader uses agg_global.netp_* as bytes_total regardless. */
    struct intp_counters *g = agg_global_slot();
    if (g) __sync_fetch_and_add(&g->netp_tx_bytes, len);

    /* membw_est fidelity fix: the per-packet per-cgroup HASH update that used to
     * live here is intentionally GONE. cgroup_skb is attached ONLY to the target
     * cgroup (single-target gate, see header), so agg_global.netp_* already
     * equals the target's bytes -- the loader now reads netp/bytes_cg from
     * agg_global (PERCPU, CPU-local). The old target_cgroup_slot() lookup +
     * shared-HASH __sync_fetch_and_add bounced a cache line across CPUs and
     * missed the bucket on every packet; on high-rate net workloads those misses
     * landed in the architectural cache-miss counter that membw_est integrates,
     * inflating v3.3's net-victim membw_est ~7x over v2.1 (the eBPF net-path
     * artifact). agg_global alone carries the same per-cgroup bytes for a
     * single-target attach with no shared-line traffic. */
    return 1;   /* cgroup_skb: 1 = allow the packet */
}

SEC("cgroup_skb/ingress")
int cg_skb_ingress(struct __sk_buff *skb)
{
    struct intp_config *cfg = intp_cfg();
    if (!cfg) return 1;

    __u32 len = skb->len;

    struct intp_counters *g = agg_global_slot();
    if (g) __sync_fetch_and_add(&g->netp_rx_bytes, len);

    /* membw_est fidelity fix (see cg_skb_egress): per-cgroup HASH update dropped;
     * agg_global (single-target attach) carries the per-cgroup bytes, and the
     * loader reads netp/bytes_cg from it -- removing the per-packet shared-line
     * miss source that inflated v3.3 net-victim membw_est. */
    return 1;
}

/* Device-level diagnostic (netp_dev). lo excluded to avoid the single-host
 * xmit+recv 2x double-count, exactly as V3.2's device-level netp. */
static __always_inline int tp_dev_is_lo(void *ctx, unsigned int data_loc)
{
    unsigned int offset = data_loc & 0xFFFFu;
    char buf[4] = {};
    bpf_probe_read_kernel_str(buf, sizeof(buf), (char *)ctx + offset);
    return buf[0] == 'l' && buf[1] == 'o' && buf[2] == '\0';
}

SEC("tracepoint/net/net_dev_xmit")
int tp_net_dev_xmit(struct trace_event_raw_net_dev_xmit *ctx)
{
    if (tp_dev_is_lo(ctx, ctx->__data_loc_name)) return 0;

    struct intp_counters *g = agg_global_slot();
    if (!g) return 0;

    __u32 len = BPF_CORE_READ(ctx, len);
    __sync_fetch_and_add(&g->netp_dev_tx_bytes, len);
    return 0;
}

SEC("tracepoint/net/netif_receive_skb")
int tp_netif_receive_skb(struct trace_event_raw_net_dev_template *ctx)
{
    if (tp_dev_is_lo(ctx, ctx->__data_loc_name)) return 0;

    struct intp_counters *g = agg_global_slot();
    if (!g) return 0;

    __u32 len = BPF_CORE_READ(ctx, len);
    __sync_fetch_and_add(&g->netp_dev_rx_bytes, len);
    return 0;
}

/* =====================================================================
 * blk -- block I/O utilization, attributed by request owner or submitter
 *
 * issue stashes the start ts keyed by the request pointer; complete looks it
 * up and increments svctm_sum / blk_ops / blk_bytes. C7: canonical blk stays
 * %-of-interval svctm. Whether a request is the target's is decided once, at
 * issue, and carried to completion. Neither end runs reliably in the
 * submitter's context: completion runs in interrupt context, and
 * block_rq_issue fires from blk_mq_start_request wherever the hardware queue
 * is run (another cgroup's submitter, a kblockd worker) as soon as an I/O
 * scheduler or a busy queue defers dispatch. Gating on current at completion
 * read 1.4 % for a cgroup that kept a SAS RAID disk 95 % busy.
 *
 *   owner     : bio->bi_blkg->blkcg, the cgroup the kernel's io controller
 *               charges (writeback included). Used alone when the target has
 *               its own io css (target_has_io): only then can the blkcg name
 *               the target or a descendant.
 *   submitter : current at block_rq_insert (submission or plug flush, in
 *               the submitting task), or at block_rq_issue for requests that
 *               bypass insert on the direct-issue path (issuer == submitter).
 *               Exceptions: the per-queue flush_rq is issued from kblockd
 *               and stays unattributed; dm-rq clones bypass insert and go
 *               to the task dispatching the dm queue (D25).
 *               Used when the io controller is not delegated to the target
 *               (the blkcg is an ancestor) and for requests without a bio or
 *               blkg (flushes). Writeback from such a target is submitted by
 *               a kernel worker and stays unattributable (the target then
 *               has no io.stat either).
 * DECISIONS.md D25.
 * ===================================================================== */

/* Who is submitting this request? Both gates are recorded because --exact
 * needs to tell "the target itself" from "a descendant" (rq_owner_matches). */
static __always_inline __u16 submitter_bits(struct intp_config *cfg)
{
    __u16 b = RQ_SUB_VALID;

    if (bpf_get_current_cgroup_id() == cfg->target_cgid)
        b |= RQ_SUB_EXACT;
    if (bpf_get_current_ancestor_cgroup_id(cfg->target_level)
            == cfg->target_cgid)
        b |= RQ_SUB_ANC;

    struct task_struct *t = (struct task_struct *)bpf_get_current_task();
    if (BPF_CORE_READ(t, flags) & INTP_PF_KTHREAD)
        b |= RQ_SUB_KTHREAD;
    return b;
}

static __always_inline __u32 submitter_matches(struct intp_config *cfg,
                                               __u16 sub)
{
    if (cfg->exact_flag)
        return (sub & RQ_SUB_EXACT) ? 1 : 0;
    return (sub & RQ_SUB_ANC) ? 1 : 0;
}

/* Does the request belong to the target? The first bio's blkcg is the owner
 * (all bios of a request share it). With target_has_io the owner decides
 * alone: an owner above the target's depth, or outside its subtree, is
 * another cgroup's I/O whoever issues it. Under --exact an owner equal to the
 * target can still come from a descendant without its own io css (it
 * inherits the target's blkg); a request submitted by a task in such a
 * descendant is not the leaf's. Writeback submitted by a kernel worker keeps
 * the owner's verdict. Without target_has_io, or without a bio or blkg, the
 * submitter decides. */
static __always_inline __u32 rq_owner_matches(struct intp_config *cfg,
                                              struct request *rq, __u16 sub)
{
    struct cgroup *cg = NULL;
    struct bio *bio = BPF_CORE_READ(rq, bio);
    if (bio) {
        struct blkcg_gq *blkg = BPF_CORE_READ(bio, bi_blkg);
        if (blkg)
            cg = BPF_CORE_READ(blkg, blkcg, css.cgroup);
    }

    if (cg && cfg->target_has_io) {
        if ((__u32)BPF_CORE_READ(cg, level) < cfg->target_level)
            return 0;
        if (!cg_ptr_matches_target(cfg, cg))
            return 0;
        if (cfg->exact_flag && !(sub & RQ_SUB_KTHREAD) &&
            (sub & RQ_SUB_ANC) && !(sub & RQ_SUB_EXACT))
            return 0;
        return 1;
    }
    return submitter_matches(cfg, sub);
}

/* Submission context: stamp the submitter. A request requeued by the driver
 * is re-inserted from a kblockd worker; keep the original stamp then. */
SEC("tp_btf/block_rq_insert")
int BPF_PROG(tp_block_rq_insert, struct request *rq)
{
    struct intp_config *cfg = intp_cfg();
    if (!cfg || cfg->system_wide) return 0;

    __u64 key = (__u64)rq;
    struct rq_issue *old = bpf_map_lookup_elem(&rq_start, &key);
    if (old && old->state == RQ_REQUEUED) {
        old->state = RQ_INSERTED;
        return 0;
    }

    struct rq_issue v = {
        .sub = submitter_bits(cfg),
        .state = RQ_INSERTED,
    };
    bpf_map_update_elem(&rq_start, &key, &v, BPF_ANY);
    return 0;
}

SEC("tp_btf/block_rq_issue")
int BPF_PROG(tp_block_rq_issue, struct request *rq)
{
    struct intp_config *cfg = intp_cfg();
    __u64 key = (__u64)rq;
    struct rq_issue v = {
        .ts = bpf_ktime_get_ns(),
        .state = RQ_ISSUED,
    };

    if (cfg && !cfg->system_wide) {
        /* An RQ_ISSUED entry here is a leak from an earlier life of this
         * request pointer, not a stamp for this one. */
        struct rq_issue *old = bpf_map_lookup_elem(&rq_start, &key);
        __u16 sub = 0;
        if (old && old->state != RQ_ISSUED)
            sub = old->sub;
        if (!(sub & RQ_SUB_VALID))
            sub = submitter_bits(cfg);   /* bypassed insert: direct issue */
        v.sub = sub;
        v.owner_match = rq_owner_matches(cfg, rq, sub);
    }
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
    struct intp_config *cfg = intp_cfg();

    __u64 key = (__u64)rq;
    __u64 now = bpf_ktime_get_ns();
    __u64 svctm = 0;
    __u32 owner = 0;
    struct rq_issue *v = bpf_map_lookup_elem(&rq_start, &key);
    if (v) {
        /* Only an issued request has a start time; one inserted and
         * ended without issue (offline device, controller reset) or
         * requeued before its first issue contributes nothing. */
        if (v->state == RQ_ISSUED) {
            svctm = now - v->ts;
            owner = v->owner_match;
        }
        bpf_map_delete_elem(&rq_start, &key);
    }

    struct intp_counters *g = agg_global_slot();
    if (!g) return 0;
    __sync_fetch_and_add(&g->blk_svctm_ns_sum, svctm);
    __sync_fetch_and_add(&g->blk_ops, 1);
    __sync_fetch_and_add(&g->blk_bytes, nr_bytes);

    if (cfg && !cfg->system_wide && owner) {
        struct intp_counters *p = target_cgroup_slot(cfg);
        if (p) {
            __sync_fetch_and_add(&p->blk_svctm_ns_sum, svctm);
            __sync_fetch_and_add(&p->blk_ops, 1);
            __sync_fetch_and_add(&p->blk_bytes, nr_bytes);
        }
    }
    return 0;
}

/* =====================================================================
 * cpu -- CPU utilization via sched_switch
 *
 * On every sched_switch we close the outgoing task's on-CPU interval
 * (delta = now - task_oncpu_start[prev_pid]) and start the incoming task's
 * interval. At this tracepoint `current` is still the prev task, so
 * cg_in_filter() (which reads the current task's cgroup) decides whether the
 * outgoing slice belongs to the target cgroup. DESIGN §4: keyed by the
 * ancestor-cgroup-id of the switching task.
 * ===================================================================== */

SEC("tracepoint/sched/sched_switch")
int tp_sched_switch(struct trace_event_raw_sched_switch *ctx)
{
    struct intp_config *cfg = intp_cfg();

    __u32 prev_pid = BPF_CORE_READ(ctx, prev_pid);
    __u32 next_pid = BPF_CORE_READ(ctx, next_pid);
    __u64 now      = bpf_ktime_get_ns();

    __u64 *start_ts = bpf_map_lookup_elem(&task_oncpu_start, &prev_pid);
    if (start_ts) {
        __u64 delta = now - *start_ts;

        /* current == prev at sched_switch; gate on its cgroup. */
        int match = cg_in_filter(cfg);

        struct intp_counters *g = agg_global_slot();
        if (g && match) __sync_fetch_and_add(&g->cpu_on_ns_sum, delta);

        if (cfg && !cfg->system_wide && match) {
            struct intp_counters *p = target_cgroup_slot(cfg);
            if (p) __sync_fetch_and_add(&p->cpu_on_ns_sum, delta);
        }
        bpf_map_delete_elem(&task_oncpu_start, &prev_pid);
    }

    if (next_pid != 0)
        bpf_map_update_elem(&task_oncpu_start, &next_pid, &now, BPF_ANY);
    return 0;
}

/* =====================================================================
 * schedlat -- run-queue (scheduling) latency  [C26, VM-portable]
 *
 * sched_wakeup makes a task runnable; we stamp its wakeup time per tid. When
 * the task is later dispatched (sched_switch -> next), we charge the waited
 * interval (now - wakeup_ts) to the INCOMING task's cgroup. RDT/PMU-free and
 * VM-portable: run-queue wait as in Volpert ICPE'25 PSL / runqlat, the metric Paper 1's
 * future work names. We use tp_btf/sched_switch so the typed `next`
 * task_struct* is available -- bpf_get_current_cgroup_id() at switch returns
 * PREV, so we read next->cgroups directly via the deferred-context idiom
 * (cg_ptr_matches_target), exactly like the request-owner case (block_rq_issue).
 */
static __always_inline void schedlat_enqueue(__u32 pid)
{
    if (pid == 0) return;
    __u64 now = bpf_ktime_get_ns();
    bpf_map_update_elem(&task_wakeup_ts, &pid, &now, BPF_ANY);
}

SEC("tracepoint/sched/sched_wakeup")
int tp_sched_wakeup(struct trace_event_raw_sched_wakeup_template *ctx)
{
    schedlat_enqueue((__u32)BPF_CORE_READ(ctx, pid));
    return 0;
}

SEC("tracepoint/sched/sched_wakeup_new")
int tp_sched_wakeup_new(struct trace_event_raw_sched_wakeup_template *ctx)
{
    schedlat_enqueue((__u32)BPF_CORE_READ(ctx, pid));
    return 0;
}

SEC("tp_btf/sched_switch")
int BPF_PROG(tp_schedlat, bool preempt, struct task_struct *prev,
             struct task_struct *next, unsigned int prev_state)
{
    __u64 now = bpf_ktime_get_ns();
    /* prev was preempted but still RUNNABLE -> it re-enters the run-queue now;
     * stamp its requeue time. CPU-bound tasks rarely sleep, so they almost
     * never hit sched_wakeup -- without this their run-queue wait is invisible
     * (runqlat handles this preempt-requeue case explicitly). Read prev->__state
     * DIRECTLY (TASK_RUNNING==0): the tracepoint `prev_state` ARG is the masked
     * TASK_REPORT value (preempted => TASK_REPORT_MAX, not 0), so it can't be
     * used for this test. */
    (void)prev_state;
    __u32 prev_pid = (__u32)BPF_CORE_READ(prev, pid);
    int prev_preempted = (BPF_CORE_READ(prev, __state) == 0);
    if (prev_preempted && prev_pid != 0)
        bpf_map_update_elem(&task_wakeup_ts, &prev_pid, &now, BPF_ANY);

    __u32 next_pid = (__u32)BPF_CORE_READ(next, pid);
    struct intp_config *cfg = intp_cfg();

    /* --- scheduling-regime sub-family (psp + idle_preempt), VM-portable. Counted
     * unconditionally here (the tp_btf/sched_switch handler is already attached for
     * schedlat); userspace emits them only under --portable-metrics, exactly like
     * schedlat, so the canonical 7 stay byte-identical. ---
     * psp is not Volpert's PSP (switches to PID 0 as a throttling indicator).
     * psp: prev was preempted (still RUNNABLE) -> involuntary context switch.
     * Charge to the PREV task's cgroup (the task that got forced off). */
    if (prev_preempted && prev_pid != 0) {
        if (cfg && cfg->system_wide) {
            struct intp_counters *g = agg_global_slot();
            if (g) __sync_fetch_and_add(&g->psp_count, 1);
        } else if (cfg) {
            struct cgroup *pcg = BPF_CORE_READ(prev, cgroups, dfl_cgrp);
            if (cg_ptr_matches_target(cfg, pcg)) {
                struct intp_counters *p = target_cgroup_slot(cfg);
                if (p) __sync_fetch_and_add(&p->psp_count, 1);
            }
        }
    }
    /* idle-preempt: prev was the idle task (pid 0) and a real task takes the CPU.
     * Charge to the INCOMING (next) task's cgroup -- it is the one waking the CPU. */
    if (prev_pid == 0 && next_pid != 0) {
        if (cfg && cfg->system_wide) {
            struct intp_counters *g = agg_global_slot();
            if (g) __sync_fetch_and_add(&g->idle_preempt_count, 1);
        } else if (cfg) {
            struct cgroup *icg = BPF_CORE_READ(next, cgroups, dfl_cgrp);
            if (cg_ptr_matches_target(cfg, icg)) {
                struct intp_counters *p = target_cgroup_slot(cfg);
                if (p) __sync_fetch_and_add(&p->idle_preempt_count, 1);
            }
        }
    }

    /* --- schedlat (existing): run-queue wait of the INCOMING task. --- */
    if (next_pid == 0) return 0;
    __u64 *wts = bpf_map_lookup_elem(&task_wakeup_ts, &next_pid);
    if (!wts) return 0;
    __u64 wait = now - *wts;
    bpf_map_delete_elem(&task_wakeup_ts, &next_pid);

    if (cfg && cfg->system_wide) {
        struct intp_counters *g = agg_global_slot();
        if (g) __sync_fetch_and_add(&g->schedlat_wait_ns_sum, wait);
        return 0;
    }
    /* per-cgroup: charge the INCOMING task's cgroup (next->cgroups->dfl_cgrp). */
    struct cgroup *ncg = BPF_CORE_READ(next, cgroups, dfl_cgrp);
    if (cg_ptr_matches_target(cfg, ncg)) {
        struct intp_counters *p = target_cgroup_slot(cfg);
        if (p) __sync_fetch_and_add(&p->schedlat_wait_ns_sum, wait);
    }
    return 0;
}

/* =====================================================================
 * nets -- network stack service time via softirq tracepoints
 *
 * C2: softirqs run in interrupted context, so bpf_get_current_cgroup_id()
 * returns whoever was preempted -- NOT the packet's owner. nets is therefore
 * structurally NOT cgroup-keyable at this site. The BPF side only accumulates
 * NET_TX (vec=2) / NET_RX (vec=3) softirq CPU time SYSTEM-WIDE into
 * agg_global (the nets_sys numerator); the per-cgroup byte-share split
 * (nets_sys * bytes(cg) / bytes_total) happens entirely in the loader.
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

    /* System-wide ONLY (C2). agg_global, never per-cgroup. */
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
 * llcmr -- LLC miss ratio via perf_event BPF programs
 *
 * Userspace opens two perf_event counters (HW_CACHE_L3 references and
 * misses) in cgroup mode (PERF_FLAG_PID_CGROUP) bound to the target cgroup
 * and attaches these programs to each. cgroup-mode counters only accrue
 * while a task of the target cgroup is on-CPU, so per-cgroup attribution is
 * finished by the open flag -- these probes just fold the period-scaled
 * overflow into both agg_global and the target's per-cgroup slot.
 *
 * NOTE on reading sample_period from ctx: BPF_CORE_READ() on
 * bpf_perf_event_data hits the wrong offset and returns 0 (verified on V3 /
 * Sapphire Rapids / kernel 6.8). Direct field access is the verifier-blessed
 * path.
 * ===================================================================== */

SEC("perf_event")
int perf_llc_refs(struct bpf_perf_event_data *ctx)
{
    struct intp_config *cfg = intp_cfg();

    struct intp_counters *g = agg_global_slot();
    if (!g) return 0;
    __sync_fetch_and_add(&g->llc_refs, ctx->sample_period);

    if (cfg && !cfg->system_wide) {
        struct intp_counters *p = target_cgroup_slot(cfg);
        if (p) __sync_fetch_and_add(&p->llc_refs, ctx->sample_period);
    }
    return 0;
}

SEC("perf_event")
int perf_llc_misses(struct bpf_perf_event_data *ctx)
{
    struct intp_config *cfg = intp_cfg();

    struct intp_counters *g = agg_global_slot();
    if (!g) return 0;
    __sync_fetch_and_add(&g->llc_misses, ctx->sample_period);

    if (cfg && !cfg->system_wide) {
        struct intp_counters *p = target_cgroup_slot(cfg);
        if (p) __sync_fetch_and_add(&p->llc_misses, ctx->sample_period);
    }
    return 0;
}
