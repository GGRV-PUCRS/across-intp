# V3.2 (eBPF-CORE) Design -- eBPF In-Kernel Aggregating

This document describes the design rationale and implementation
strategy for v3.2 (eBPF-CORE) of IntP. eBPF-CORE is the fourth extension specified in
§III-A of the SBAC-PAD 2026 paper: a structural rework of v3 (ebpf-ring)
that replaces the ring-buffer-streaming consumer with in-kernel
counter aggregation, eliminating the 194-416x context-switch
amplification documented in paper §V-B.

## 1. Research positioning

eBPF-CORE is **not** an optimization of ebpf-ring. It is a distinct point on the
"streaming vs. aggregation" design axis that the paper enumerates
across the IntP variants. The axis is:

| Variant | Where aggregation happens                                      |
|---------|----------------------------------------------------------------|
| V0..V1.1| Per-event probe in kernel (.ko or `stap_` modules)             |
| V2      | Per-second poll of `/proc`, perf counters, resctrl             |
| V3.1    | Per-event probe in kernel via bpftrace, drained by Python      |
| **V3**  | **Per-event eBPF probe -> 16 MiB ringbuf -> userspace consumer** |
| **V3.2**| **Per-event eBPF probe -> in-kernel counter maps -> userspace poll** |

The hypothesis eBPF-CORE tests is that the difference between C-ABI and ebpf-ring on
the scheduler-perturbation axis (paper §V-B) is structurally
caused by the consumer loop, not by intrinsic eBPF cost. The
evidence transferred from the paper's discussion of iprof / PRISM
(section VII) is consistent with this: iprof (which aggregates in
kernel) and PRISM (which aggregates and emits statistical summaries
once per second) do not show the ebpf-ring-style amplification in any
published evaluation.

If eBPF-CORE converges with C-ABI on system-CPU and scheduler-perturbation
within noise while keeping the eBPF portability story (BTF + CO-RE)
and the 7-metric coverage, the hypothesis is supported.

## 2. CO-RE mechanics

Identical to ebpf-ring. eBPF-CORE inherits the same `vmlinux.h` dump pipeline,
the same `BPF_CORE_READ` relocation pattern, and the same kernel
floor (5.8) as ebpf-ring. See `variants/v3-ebpf-ring/DESIGN.md` sections 2 and 3
for the underlying machinery; nothing changes in the load/relocation
path.

## 3. libbpf skeleton pattern

Also identical to ebpf-ring. `bpftool gen skeleton` produces a header that
exposes the loaded programs and maps as named members of a struct.
eBPF-CORE's skeleton has no `events` member (there is no ring buffer) but
gains `agg_global`, `agg_per_pid`, and `agg_zero` map members.

## 4. In-kernel aggregation vs. event streaming

This is the load-bearing design decision. ebpf-ring streams every probe-fired
event through a BPF_MAP_TYPE_RINGBUF; userspace burns CPU on a
`ring_buffer__poll` loop draining records as they arrive. eBPF-CORE instead
has every probe atomically increment a counter slot:

```c
struct intp_counters {
    __u64 netp_tx_bytes, netp_rx_bytes;
    __u64 nets_tx_lat_ns_sum, nets_tx_lat_n;
    __u64 nets_rx_lat_ns_sum, nets_rx_lat_n;
    __u64 blk_svctm_ns_sum, blk_ops, blk_bytes;
    __u64 cpu_on_ns_sum;
    __u64 blk_above_ns_sum;
    __u64 _pad[5];     /* cache-line align to 128 bytes */
};

struct {
    __uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
    __uint(max_entries, 1);
    __type(key, __u32);
    __type(value, struct intp_counters);
} agg_global SEC(".maps");

struct {
    __uint(type, BPF_MAP_TYPE_HASH);
    __uint(max_entries, INTP_AGG_HASH_MAX);
    __type(key, __u32);              /* TGID */
    __type(value, struct intp_counters);
} agg_per_pid SEC(".maps");
```

Each probe does `__sync_fetch_and_add(&g->field, delta)` on the
current-CPU slot of `agg_global`, and (when not in system-wide mode)
on the per-TGID slot of `agg_per_pid`. Userspace polls
`agg_global` once per `--interval`, sums slots across CPUs, diffs
against the previous snapshot, normalizes, emits one TSV row.

The cache events need no program: `perf_event` counters count them for the
target, and userspace reads these once per interval too (`common/hardware.c`).
Until D45 a BPF program ran at one event in so many and added that number, so a
load with few misses read 0, and one with many was slowed down by the interrupts.

A request on a loop or multipath device shows up again at the disks below it. For
the whole host those above are left out. A target has the requests of a loop
device, since a kernel worker submits the ones below; those of a multipath device
go to `blk_above_ns_sum`, and `blk` is the larger of the two sums (D45).

**Why this works**: the iprof technique (Gögge 2023, ch. 3.3; Becker
et al. UCC Companion 2024) and PRISM (Landau et al. 2025) both rely
on the same primitive: BPF counter maps + atomic add, read by
userspace without a continuous event-streaming consumer. iprof reads
its maps exactly once at shutdown; PRISM polls them every second.
eBPF-CORE sits between these temporal models: it polls at a user-specified
`--interval` (default 1 s, matching PRISM), which gives time-series
output while preserving the absence of the amplification mechanism
documented in paper §V-B. The 5.8+ verifier accepts the
pattern, the prevailing libbpf-bootstrap examples ship with it, and
the hardware atomic on a per-CPU 64-bit field is essentially free on
modern x86 / arm64.

**Why ebpf-ring didn't do this originally**: ebpf-ring was designed against the
`net/tcp_set_state` style of probes where per-event introspection
matters -- knowing *which* packets contributed *how* to a metric.
Streaming preserves that observability. eBPF-CORE trades it away.

**Trade-offs accepted by design**:

1. *No per-event introspection.* `--trace` is removed. Future tools
   built on eBPF-CORE cannot iterate events; they iterate intervals.

2. *No MPSC FIFO ordering between probes.* A netp event and a blk
   event closing at the same time end up at unrelated counters; the
   "blk completed AFTER netp" relationship is lost. ebpf-ring preserves it.

3. *No ring buffer overflow signal.* ebpf-ring says when events were
   lost (since D45); under eBPF-CORE there is
   no analogous signal -- if a counter atomic doesn't happen (e.g.
   the BPF program was blocked by the verifier on an unforeseen
   field access), the metric just goes flat. This is mitigated by
   the equivalence test against ebpf-ring.

## 5. Comparison with iprof (Gögge 2023; Becker, Goegge, Kao 2024)

eBPF-CORE's counter-map pattern is **architecturally the same** as iprof's,
with three differences:

- *Filter*: iprof is system-wide only; eBPF-CORE inherits ebpf-ring's
  `descendant_tgids` + static `target_pids` filter so per-process
  scoping carries across.
- *Resctrl integration*: iprof has none; eBPF-CORE has the monitoring
  groups of section 8, with `mbm_total_bytes` summed across `mon_L3_*`
  domains, and adds the dual mbw output described in section 6.
- *Probe set coverage*: iprof covers a subset of the IntP metrics
  (disk I/O, LLC). eBPF-CORE carries the full 7-metric IntP set.

The thesis chapter that documents the technique is Gögge's MSc thesis
(2023), chapter 3.3 (HASH + PERCPU_ARRAY for disk I/O and LLC). That is
the direct template eBPF-CORE reuses.

## 6. mbw normalization fix

`docs/V3-OVERHEAD-FINDINGS.md` §3 documents a systematic ebpf-ring reporting issue: the
`mbw` column emits a bimodal discrete pattern 96/80/64/48/32/16/0
that is **not** measurement -- it is the artifact of the
silent clip of ebpf-ring (it caps `pct` at 100
without telling the analyst) combined with the `mem_bw_max_bps` that the
binary detected, 281 600 bytes/s and not 281 600 MB/s (D35, item 5).

eBPF-CORE fixes both halves:

- Percent and raw MB/s come from one reading of the counters
  (`set_bandwidth()`). The clip-at-100 behavior is opt-in
  (`--clip-mbw` restores ebpf-ring's hard cap).
- The trailing column `mbw_raw_mbps` appears in TSV by default so
  analysts can cross-validate against direct resctrl readings without
  retraining downstream consumers (the first 7 columns remain
  canonical).
- A warn-once stderr line fires the first time `pct > 100` in a run.

## 7. Per-thread attribution strategy

Inherited from ebpf-ring unchanged in machinery (its DESIGN.md §7.1 has
the reasons):

- `target_pids` static array, with the first 64 processes of the target, until
  the next map has all of them (D49).
- `descendant_tgids` hash map populated by:
  - `sched_wakeup_new` (`tp_btf`): processes that start after the
    attach, not threads (D50).
  - Userspace `target_follow()` right after the attach: every process of
    the target (up to 8192, the size of the map) and, for `--pids`, their
    pre-existing fork tree from `/proc`.
- `sched_process_free` (`tp_btf`) takes a TGID out when the kernel frees
  the process (D35).
- `target_see_end()` looks after each sample whether a process in the map still
  runs (D49).

The same list goes to the cache counters and to resctrl, so that all metrics of
the target are of the same processes (D45). A counter of a thread also counts
what that thread starts from then on. What a process started after it was listed,
and before its counter was there, has none: the loader looks for such processes
once the counters are open, and opens them again with the new list.

The added piece in eBPF-CORE: when a process is gone and we delete it from
`descendant_tgids`, we also delete its slot from `agg_per_pid` so
the hash doesn't leak entries as workloads churn:

```c
SEC("tp_btf/sched_process_free")
int BPF_PROG(tp_sched_process_free, struct task_struct *task)
{
    __u32 tgid = (__u32)BPF_CORE_READ(task, tgid);
    if ((__u32)BPF_CORE_READ(task, pid) != tgid) return 0;
    bpf_map_delete_elem(&descendant_tgids, &tgid);
    bpf_map_delete_elem(&agg_per_pid,      &tgid);
    return 0;
}
```

### 7.1 Why agg_per_pid doesn't use BPF_MAP_TYPE_LRU_HASH

The paper's workloads (stress-ng <= 32 stressors, HiBench peaks
~few hundred Spark executor TGIDs) fit inside
`INTP_AGG_HASH_MAX = 8192`. Adding LRU complicates the map type and
introduces eviction behavior the analyst now has to reason about
("did this PID's contribution get evicted before I read it?"). The
fixed-size hash + explicit delete when a process ends is simpler and the
paper does not motivate the additional complexity.

If a future workload exceeds 8192 simultaneously-live TGIDs, the
correct response is to raise `INTP_AGG_HASH_MAX` (and recheck the
verifier instruction budget), not to silently start evicting
samples.

## 8. Hybrid with resctrl

Same operational model as ebpf-ring, with the code of v2.1
(`common/resctrl.c`): one mon_group per run in each control group that has a
thread of the target, so that the limits of that control group stay, and every
thread of the target written into its tasks file, also the later ones, at each
sample. Counters are summed across `mon_L3_*` domains. A sample in which a
thread was out of the groups has no value (D45). Until D45 there was a single
group, in the default control group.

## 9. Performance characteristics

The goal of eBPF-CORE is to converge with C-ABI on the scheduler-perturbation
axis. Concretely:

- *Probe cost*: similar to ebpf-ring. Atomic add into a per-CPU 64-bit field
  is bounded by an LL/SC pair on arm64 or LOCK XADD on x86 -- about
  10 ns on Sapphire Rapids. ebpf-ring's `bpf_ringbuf_reserve` is also
  ~10-30 ns on the same hardware, so per-probe cost is comparable.
- *Userspace cost*: dominated by the once-per-interval
  `bpf_map_lookup_elem` on `agg_global` (~50 us for a 128-CPU box),
  then 11 64-bit adds per CPU, then the reads of the cache counters and
  of resctrl. Total
  per-interval userspace work is well under 1 ms.
- *Context switches*: ideally one per interval (the `nanosleep`
  wakeup). ebpf-ring incurs 194-416x amplification because every record in
  the ring buffer creates work for the consumer; eBPF-CORE's userspace
  does no per-event work.

The `test-no-ctxsw-amplification.sh` integration test makes the
context-switch ratio acceptance explicit (default: ratio <= 1.10).

## 10. Kernel version requirements

Same as ebpf-ring: 5.8+ with `CONFIG_DEBUG_INFO_BTF=y`. The maps eBPF-CORE uses
(`PERCPU_ARRAY`, `HASH`) have been available since 4.6; the kernel floor
is set by the BTF requirement.

No graceful-degradation paths exist for the BPF program set: all
probes either attach or the load fails. This mirrors ebpf-ring.

## 11. Execution environments

Same matrix as ebpf-ring (host / container / VM, host-observer or
in-guest). The `INTP_VMG_ALLOW_STAP=1` opt-in does not apply
because eBPF-CORE is not stap-based. The same `CAP_BPF + CAP_PERFMON`
capabilities ebpf-ring requires apply to eBPF-CORE.

## 12. Shared files

`common/` has the parts that are not eBPF: the detection of the hardware, the
cache counters, resctrl, and the files of `/proc`. Each variant has its own copy,
so that its folder can be used alone, but the files are the same in v3, v3.2 and
v3.3, and most of them in v2.1 (D45). `ci/tests/test_shared_modules.py` checks it.

## 13. Comparison matrix (v3 (ebpf-ring) vs. v3.2 (eBPF-CORE))

| Aspect                             | V3                | V3.2               |
|------------------------------------|-------------------|--------------------|
| Kernel-side transport              | BPF_MAP_TYPE_RINGBUF | PERCPU_ARRAY + HASH |
| Userspace transport                | `ring_buffer__poll` | `clock_nanosleep` + `bpf_map_lookup_elem` |
| Per-event introspection            | yes (`--trace`)   | no                 |
| MPSC FIFO ordering between probes  | yes               | no                 |
| 194-416x ctxsw amplification (§V-B) | yes               | no (test enforces <= 1.10) |
| mbw silent clip-at-100             | yes (legacy)      | no (opt-in via `--clip-mbw`) |
| `mbw_raw_mbps` diagnostic column   | no                | yes (suppressible via `--no-raw-mbw`) |
| Kernel floor                       | 5.8               | 5.8                |
| Probe set                          | netp/nets/blk/cpu | same               |
| Cache counters                     | llcmr             | llcmr, `membw_est` |
| Resctrl integration                | mon_groups + mbm  | mon_groups + mbm + raw MB/s |

## References

- **Original IntP:** Xavier, M. G., Cano, C. H. C., Meyer, V., and De Rose, C. A. F. (2022). *IntP: Quantifying cross-application interference via system-level instrumentation*. SBAC-PAD 2022, pp. 231-240. IEEE. PUCRS.
- **In-kernel aggregation, iprof:**
  - Gögge, R. (2023). *Finding noisy neighbours: Measuring application interference with system-level instrumentation using eBPF*. Master's thesis, Technical University of Berlin. Supervised by Sören Becker and Prof. Dr. Odej Kao.
  - Becker, S., Goegge, R., Kao, O. (2024). *Measuring application interference with system-level instrumentation*. UCC Companion 2024, IEEE/ACM.
- **PRISM:** Landau, D., Barbosa, J., Saurabh, N. (2025). *eBPF-based instrumentation for generalisable diagnosis of performance degradation*. arXiv:2505.13160.
- **CO-RE portability study:** Zhong, S. et al. (2025). *Revealing the unstable foundations of eBPF-based kernel extensions*. EuroSys '25. ACM.
- libbpf: <https://github.com/libbpf/libbpf>
- libbpf-bootstrap: <https://github.com/libbpf/libbpf-bootstrap>
