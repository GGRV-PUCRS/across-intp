# v2 (C-ABI) Design -- Hybrid procfs / perf_event / resctrl

## 1. Architectural rationale

The dissertation's contribution rests on a portability survey of the seven
IntP interference dimensions. That survey concluded that, for the
seconds-resolution interference characterisation IntP targets, every
dimension can be observed through stable kernel ABIs already shipped by
mainstream distributions. v2 (C-ABI) is the empirical proof of that finding: a
binary that collects all seven metrics, on all major server architectures,
without SystemTap, without eBPF, and without compiling against debuginfo.

C-ABI is **not** "one implementation with one code path". It is a
runtime-adaptive hierarchy of backends. Each metric carries an ordered
list; at startup the runtime probes them in order and binds the first one
that succeeds. The output declares the chosen backend per metric so
consumers can treat the data appropriately.

This separation -- backend hierarchy at the data-plane, capability
detection at the control-plane, target binding shared via a single
`intp_target_t` -- makes the variant credible across heterogeneous hardware
without giving up the simplicity of a single C99 binary.

## 2. Backend hierarchy per metric

The decision tree below is encoded in each `src/<metric>.c`. "ID" is the
string written into `metric_sample_t.backend_id` and the `# v2 backends:`
TSV banner.

### netp -- network physical utilisation

| order | id      | interface                                                           | min kernel | requires       |
|-------|---------|---------------------------------------------------------------------|------------|----------------|
| 1     | procfs  | `/proc/net/dev`                                                     | 2.0        | none           |
| 2     | sysfs   | `/sys/class/net/<iface>/statistics/{rx,tx}_bytes`                   | 2.6        | none           |

Both backends compute `(rx+tx)/interval / nic_speed_bps * 100`. NIC speed
unknown -> assume 1Gbps and report status=DEGRADED. `/proc/net/dev` is that of
the network namespace of the profiler. The files in `/sys` belong to the one
that mounted it, which is another one after `nsenter -n`, so they come last and
serve only the interfaces that both have (D45).

What we lose vs SystemTap: nothing meaningful for utilisation; per-packet
latency is out of scope for C-ABI.

### nets -- network stack utilisation

| order | id                  | interface                                              | requires |
|-------|---------------------|--------------------------------------------------------|----------|
| 1     | procfs_softirq      | `/proc/stat` softirq time x the share of NET_TX+NET_RX in `/proc/softirqs` | none |
| 2     | procfs_throughput   | `/proc/net/dev` packets * fixed 1us per-packet cost    | none     |

stap-2022 measures real per-packet kernel service time via kprobes on
`__dev_queue_xmit` and `napi_complete_done`. C-ABI cannot replicate that
without kprobes; both backends report `status=DEGRADED` and a `note`
identifying the approximation. This is the metric where C-ABI honestly loses
the most fidelity, and the `note` makes that explicit at consumption time.

### blk -- block I/O utilisation

| order | id          | interface                                                   |
|-------|-------------|-------------------------------------------------------------|
| 1     | diskstats   | `/proc/diskstats` field 13 (`io_ticks`), sum of the disks   |
| 2     | sysfs       | `/sys/block/<dev>/stat`, one disk                           |

`(io_ticks_delta / interval_ms) * 100` matches iostat's `%util`. Aggregated
backend skips loop / ram / zram / dm-* virtual devices and partitions. Each disk
has a baseline of its own, so one that comes or goes changes no value of the
others, and the metric has no value while the kernel does not count a disk
(`queue/iostats`). From Linux 5.0 to 5.17 the kernel counts a whole clock tick
when a request starts, however short it is (D43). There a disk is taken to be
busy for no longer than its requests take (D45).

### mbw -- memory bandwidth utilisation

| order | id              | interface                                  | vendor | min kernel | requires       |
|-------|-----------------|--------------------------------------------|--------|------------|----------------|
| 1     | perf_uncore_imc | `uncore_imc_*` CAS_COUNT.RD+WR             | Intel  | any        | paranoid<=-1 / root   |
| 2     | perf_amd_df     | `amd_df` events 0x07 + 0x40 x channel (0 to 7), umask 0x38 | AMD Zen to Zen 3 | 5.0 | paranoid<=-1 / root |
| 3     | perf_arm_cmn    | `arm_cmn_*` event `hnf_mc_reqs`            | ARM    | 5.13       | paranoid<=-1 / root   |
| 4     | resctrl_mbm     | `mbm_total_bytes` summed across L3 domains and, for the whole host, control groups | any    | 4.10/5.1/6.19 | resctrl mounted, root |

The first three count the traffic of the whole host, so `mbw` of a process or
a cgroup comes from resctrl only (D12). Instead of `perf_event_paranoid <= -1`,
`CAP_PERFMON` is enough for them.

When the events of all programs do not fit in the counters of a PMU, the kernel
counts them in turns. `mbw`, `llcmr` and `membw_est` go by the time that each
event was counted, and have no value for a sample in which one had no turn
(D39, D45).

On Linux 6.2 to 6.6.1, `mbw` of the whole host also has no value while another
program counts a cgroup and tasks of different cgroups take turns on the CPU that
reads the memory controllers: these kernels do not count all of the traffic then
(D48).

Normalised by `--mem-bw-max-bps` or `detect_memory_bandwidth_max_bps()`: the
channels from EDAC, else the DIMMs of dmidecode (root), else the `uncore_imc`
PMUs, else two; the speed from dmidecode, else DDR4-2400. A warning says when
that is a guess.

`perf_uncore_imc` encodes CAS_COUNT from the kernel's sysfs aliases of each
`uncore_imc_*` PMU (free-running pseudo PMUs skipped):
`events/cas_count_read` + `cas_count_write`, or the four
`cas_count_{read,write}_sch{0,1}` on Granite Rapids / Sierra Forest, placed
through `format/` (multi-range fields such as `config:8-15,32-55`
included); bytes per count come from the alias `.scale` x `.unit`, else
64. The fixed Skylake-SP encoding (event 0x04, umask 0x03/0x0c) equals the
aliases only on SNB-EP through Skylake-SP: on Ice Lake-SP it counts no
writes, on Sapphire/Emerald Rapids one of the two DDR5 sub-channels (half
the traffic), and on Granite Rapids event 0x04 is not CAS_COUNT. It is used
only when a PMU has no `cas_count*` alias at all (stderr warning, samples
carry note `imc_fixed_encoding`). Incomplete, malformed or unknown
`cas_count*` aliases, or scales that disagree, fail the backend's init so
selection falls through to the next mbw backend. Unit test:
`tests/test-perfev-alias.c` on the fake trees in
`tests/fixtures/sysfs/uncore_imc/`.

What we lose vs stap-2022 SystemTap: nothing if MBM/uncore PMU is available;
fewer Intel SKUs are accurate (per Sohal et al. RTNS 2022 and Intel errata
SKX99/BDF102, MBM may report up to 2x theoretical bandwidth on affected
hardware -- the kernel applies correction factors but the warning stands).

### llcmr -- LLC miss ratio

| order | id            | interface                                       | requires       |
|-------|---------------|-------------------------------------------------|----------------|
| 1     | perf_hwcache  | `PERF_TYPE_HW_CACHE` LL access/miss             | CAP_PERFMON    |
| 2     | perf_raw      | the raw codes of Intel                          | CAP_PERFMON    |

Per-PID when target has PIDs; on every online CPU otherwise. Per-PID uses
`inherit=1` so child threads count. The counters of the CPUs are opened again
after a CPU came back or the machine was suspended (D45).

Where the kernel has no LL events, as on AMD and in some guests, `perf_hwcache`
takes the generic cache events. Those of AMD, and of any CPU but one of Intel,
are of a lower level, so the value is degraded and a `note:` says so (D45).
Before that, v2 had no value there.

### llcocc -- LLC occupancy

| order | id                    | interface                                                   |
|-------|-----------------------|-------------------------------------------------------------|
| 1     | resctrl               | `llc_occupancy` summed across mon_L3_* (bytes / LLC size)   |
| 2     | proxy_from_miss_ratio | reuse llcmr value as a directional indicator (status PROXY) |

The proxy only signals direction (high miss rate -> contending for cache);
its magnitude is not directly comparable to bytes-of-cache-occupied. The
`status=PROXY` flag tells consumers to interpret accordingly.
When a neighbor takes cache from the target, the occupancy falls and the proxy
rises, so it must not be read as an occupancy (D53).

### cpu -- CPU utilisation

| order | id              | interface                                                       |
|-------|-----------------|-----------------------------------------------------------------|
| 1     | procfs_pid      | `/proc/<pid>/stat` utime+stime / (ncpus * interval)             |
| 2     | procfs_system   | the time of `/proc/stat` that was not idle / (ncpus * interval) |

PID backend is selected when `--pids` or `--cgroup` is given; system backend
otherwise. The number of CPUs is that of the sample. A sample in which a process
of the target ended has no value, since its last part is lost (D45).

## 3. Tradeoffs vs v0 (stap-2022) / v1 (stap-nohelper)

C-ABI cannot do sub-second event-driven detection. The polling loop wakes
once per `--interval`; transient spikes shorter than that are smoothed
into the surrounding window. stap-2022's SystemTap probes are event-driven and
will catch them.

A value is the mean over the time since its metric was last read. That is
one interval, or more after a reading that failed. When the profiler itself
is held up past the time of a sample, it leaves that sample out: the next
one covers the whole gap, and the timestamps show it (D35).

C-ABI cannot causally attribute interference between processes. resctrl
gives per-`mon_group` byte counters but does not say *whose* requests
hit *whose* cache lines. stap-2022's kprobes can tag stack frames with the
calling task. For the dissertation's coarse-grained characterisation
this distinction is acceptable; for fine-grained debugging it is not.

C-ABI's nets metric is an approximation. The softirq-fraction backend is
the best we can do without per-packet timestamps. Cross-validating
against stap-2022 in Phase 3 will quantify the gap.

C-ABI's resctrl-based backends consume an RMID per IntP run. RMIDs are a
hard resource (32-256 per system on Intel). See section 5.

## 4. Per-process attribution strategy

| metric  | per-PID via                                        | system fallback                |
|---------|----------------------------------------------------|--------------------------------|
| cpu     | sum of `/proc/<pid>/stat` utime+stime              | `/proc/stat`                   |
| netp    | none -- of the network namespace of the profiler   | `/proc/net/dev`                |
| nets    | not possible without kprobes                       | always system-wide             |
| blk     | none                                               | `/proc/diskstats`              |
| mbw     | resctrl mon_group with every thread of the target  | memory controllers, else resctrl |
| llcocc  | resctrl mon_group with every thread of the target  | proxy from llcmr               |
| llcmr   | `perf_event_open(tid)` per thread + `inherit=1`    | one event per online CPU       |

`--cgroup` reads `cgroup.procs` of the cgroup and of the ones below it once
at startup, then assigns the threads of those processes to the resctrl group
and to the per-PID `cpu`/`llcmr` backends. A process that enters later counts
only when one of them started it, and then in `llcmr`, `membw_est`, `mbw` and
`llcocc` but not in `cpu` and `schedlat`, which read the listed processes. Up to
4096 processes are taken. A target that does not exist, or a cgroup without a
process, is an error (D34). When all of the listed processes have ended, the
metrics of the target have no value from the next sample on, also when what they
started still runs (D49).

mbw and llcocc follow the target at every sample: threads that somebody moved
out of the mon_group are put back, and so are those that a member started right
before it joined. Child processes that ran before the profiler count with
`--pids`; with `--cgroup` they are in the list, or in another cgroup. The kernel
lets a thread only into the mon_groups of its own control group, so there is one
in each control group that has a thread of the target. A sample in which a
thread was out of them for a part of the time has no `mbw` and no `llcocc`, and
neither has one in which another instance of the profiler measures a thread of
the target (D45).

## 5. RMID budget management

resctrl exposes `/sys/fs/resctrl/info/L3_MON/num_rmids` -- typically 32-256
per L3 instance on Intel, similar on AMD. Each `mon_group` consumes one
RMID for the duration of its existence. C-ABI follows three rules:

1. **One run, one RMID** in each control group that has a thread of the target,
   nearly always the default one only. mbw and llcocc share the mon_group, whose
   name has the PID of the profiler and its PID namespace.
2. **Cleanup on signal.** SIGINT/SIGTERM trigger `metric_cleanup()` on
   every backend, and the last one removes the groups. A run that was killed
   leaves its group, and the next one removes it.
3. **Co-existence.** The profiler makes no group when more than 75% of
   `num_rmids` would be in use, so background tools (perf, intel-cmt-cat,
   kernel selftests) still have headroom.

## 6. Accuracy validation strategy

Each C-ABI backend is cross-validatable against an external reference:

- **mbw resctrl_mbm** vs **mbw perf_uncore_imc** on the same Intel host
  (use `--force-backend`). Per kernel selftests on Skylake-SP the gap is
  ~5%; larger gaps indicate firmware/microcode skew.
- **mbw** vs Intel PCM `pcm-memory.x` output (independent code path).
- **llcocc resctrl** vs Intel CMT-CAT `pqos -m` output.
- **cpu procfs_pid** vs `top -p <pid>`.
- **blk** vs `iostat -x 1` `%util` column (reads the same `io_ticks`).
- **netp** vs `nload` / `bmon` (the same counters, byte-comparable).
- **nets** has no clean reference; cross-validate against stap-2022 directly.

Phase 3 of the dissertation runs the same workload under stap-2022, stap-nohelper, and C-ABI
side-by-side and reports per-metric correlation.

## 7. Cross-environment behaviour

**Bare-metal**: all backends usable subject to privileges. Reference
configuration.

**Docker container**: `--privileged` plus a host bind-mount of
`/sys/fs/resctrl` is sufficient. Without privileges the container loses
mbw, llcmr, llcocc; netp/nets/blk/cpu still work. See
`scripts/test-environments.sh` for an end-to-end harness.

**KVM/QEMU VM**: resctrl and uncore PMU availability depend on host
configuration. With `<feature policy='require' name='pmu'/>` (libvirt) or
the equivalent, llcmr works; resctrl typically requires explicit host
support not enabled in default cloud images.

`detect_execution_environment()` reports the environment and the
`--list-backends` output makes the resulting selection visible.

## 8. Comparison points for Phase 3 evaluation

| metric  | v0 (stap-2022, SystemTap)    | v1 (stap-nohelper, refactored SystemTap+resctrl) | v2 (C-ABI, this variant)            |
|---------|------------------------------|--------------------------------------------------|----------------------------------------|
| netp    | counter delta                | same                                             | /proc/net/dev (byte-equivalent)        |
| nets    | per-packet service time      | same                                             | softirq fraction (approximation)       |
| blk     | bio probe latency            | bio probe latency                                | io_ticks (iostat-equivalent)           |
| mbw     | RMID via kprobe              | resctrl                                          | IMC > AMD DF > ARM CMN > resctrl       |
| llcmr   | perf events via SystemTap    | perf events via SystemTap                        | perf_event_open direct                 |
| llcocc  | RMID via kprobe              | resctrl                                          | resctrl > proxy                        |
| cpu     | task stats                   | task stats                                       | /proc/<pid>/stat                       |

C-ABI's overhead profile is fundamentally different: no kprobe insertion,
no debuginfo loading, deterministic sleep-poll loop. Phase 3 measures
RSS, CPU%, and decision-quality preservation versus stap-2022.

## 9. Known limitations and honest framing

C-ABI is **not** a claim that eBPF or SystemTap are obsolete. They remain
the right tool for: per-event sub-millisecond detection, causal
attribution between processes, kernel-internal counters not exposed via
ABI, and any analysis where the loss of half-a-microsecond probe overhead
matters less than missing the event entirely.

C-ABI is the claim that, for **aggregate interference characterisation at
seconds-resolution as defined by IntP**, stable kernel ABIs are
sufficient. The dissertation's novelty is in the comparative analysis
that demonstrates this -- not in any one of these backends individually.

The honest framing for the document is: C-ABI trades a small amount of
fidelity (chiefly in nets) and per-process attribution depth for a large
reduction in deployment complexity (no kernel build, no debuginfo, single
C99 binary, works on locked-down kernels and inside containers/VMs). For
some operational contexts that trade is unambiguously worth it; for
others it is not. The dissertation's job is to make the boundary
quantitative.
