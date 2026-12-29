# V2.1 Design -- Cgroup-native hybrid (procfs / perf_event / resctrl)

V2.1 is V2 plus **continuous per-cgroup attribution**. Where V2 attributes by
a PID set (a snapshot that misses short-lived children), V2.1 adds a `cgroup`
backend at the head of the chain for every metric that has a stable
per-cgroup kernel interface, so attribution follows the cgroup's current *and*
future tasks with no PID re-scan:

| metric | c-abi-cgroup source              | continuous?  |
|--------|-----------------------------------|:------------:|
| cpu    | cgroup v2 `cpu.stat usage_usec`   | yes          |
| blk    | cgroup v2 `io.stat` rbytes+wbytes | yes          |
| llcmr  | `perf_event_open` cgroup mode (`PERF_FLAG_PID_CGROUP`) | yes |
| mbw    | resctrl mon_group, threads looked up at every sample | yes |
| llcocc | resctrl mon_group, threads looked up at every sample | yes |
| netp   | per-netns `/proc/<pid>/net/dev`   | netns-scoped |
| nets   | **system-wide only** (softirq is host-global) | n/a |

`nets` is the one metric with no per-cgroup source: softirq CPU time
(`/proc/stat`, `/proc/softirqs`) is host-global and not namespaced, and the
kernel does not charge the net bottom-half to the originating task's cgroup.
So V2.1 attributes **6/7 metrics per-cgroup**; per-cgroup `nets` requires eBPF
(`cgroup/skb` or softirq tracepoints + cgroup id) and is left to the eBPF
variant. The selected backend is declared per metric in the output banner, so
a `cgroup` vs `procfs_system` choice is visible to consumers.

A container *is* a cgroup, so the same `cgroup` backends serve bare
co-located workloads, containers (point `--cgroup` at the container's cgroup),
and vm-guest profiling with one code path.

## 1. Architectural rationale

The dissertation's contribution rests on a portability survey of the seven
IntP interference dimensions. That survey concluded that, for the
seconds-resolution interference characterisation IntP targets, every
dimension can be observed through stable kernel ABIs already shipped by
mainstream distributions. V2 is the empirical proof of that finding: a
binary that collects all seven metrics, on all major server architectures,
without SystemTap, without eBPF, and without compiling against debuginfo.

V2 is **not** "one implementation with one code path". It is a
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
| 1     | tap     | the line of `--target-vm` in `/proc/net/dev`                        | 2.0        | a VM as target |
| 2     | cgroup  | `/proc/<pid>/net/dev` of each network namespace of the target       | 3.0        | a namespace of its own |
| 3     | procfs  | `/proc/net/dev`                                                     | 2.0        | none           |
| 4     | sysfs   | `/sys/class/net/<iface>/statistics/{rx,tx}_bytes`                   | 2.6        | none           |

All of them compute `(rx+tx)/interval / nic_speed_bps * 100`. NIC speed
unknown -> assume 1Gbps and report status=DEGRADED. `/proc/net/dev` is that of
the network namespace of the profiler. The files in `/sys` belong to the one
that mounted it, which is another one after `nsenter -n`, so they come last and
serve only the interfaces that both have (D45).

What we lose vs SystemTap: nothing meaningful for utilisation; per-packet
latency is out of scope for V2.

### nets -- network stack utilisation

| order | id                  | interface                                              | requires |
|-------|---------------------|--------------------------------------------------------|----------|
| 1     | procfs_softirq      | `/proc/stat` softirq time x the share of NET_TX+NET_RX in `/proc/softirqs` | none |
| 2     | procfs_throughput   | `/proc/net/dev` packets * fixed 1us per-packet cost    | none     |

V0 measures real per-packet kernel service time via kprobes on
`__dev_queue_xmit` and `napi_complete_done`. V2 cannot replicate that
without kprobes; both backends report `status=DEGRADED` and a `note`
identifying the approximation. This is the metric where V2 honestly loses
the most fidelity, and the `note` makes that explicit at consumption time.

### blk -- block I/O utilisation

| order | id          | interface                                                   |
|-------|-------------|-------------------------------------------------------------|
| 1     | cgroup      | cgroup v2 `io.stat` rbytes+wbytes / device max bandwidth    |
| 2     | diskstats   | `/proc/diskstats` field 13 (`io_ticks`), sum of the disks   |
| 3     | sysfs       | `/sys/block/<dev>/stat`, one disk                           |

The `cgroup` backend (selected when `--cgroup` is given) measures the cgroup's
I/O **throughput** as a fraction of device max bandwidth -- a *different*
physical quantity from the device-busy `%util` the diskstats / sysfs backends
report (cgroup v2 exposes per-cgroup bytes, not per-cgroup busy time).
Denominator precedence: `--disk-bw-max-bps` override (status ok) ->
`detect_disk_max_bps()` zero-I/O class estimate from device name +
`queue/rotational` (NVMe / SSD / HDD; status ok, note `detected_disk_bw`) ->
flat 500 MB/s fallback (status degraded).

What a cgroup writes to a volume, an md array or a loop device is in `io.stat`
once for each device on the way to the disk. It counts once here (D45).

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
| 4     | resctrl_mbm     | `mbm_total_bytes` summed across L3 domains and, for the whole host, control groups | any    | 4.14/5.1/6.19 | resctrl mounted, root |

The first three count the traffic of the whole host, so `mbw` of a process or
a cgroup comes from resctrl only (D12). Instead of `perf_event_paranoid <= -1`,
`CAP_PERFMON` is enough for them.

When the events of all programs do not fit in the counters of a PMU, the kernel
counts them in turns. `mbw`, `llcmr` and `membw_est` go by the time that each
event was counted, and have no value for a sample in which one had no turn
(D39, D45). For the `membw_est` of a cgroup, a clock on each CPU says how long
the cgroup ran there. The time that the kernel gives with the counter can go on
after the cgroup has left the CPU (D59).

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

What we lose vs V0 SystemTap: nothing if MBM/uncore PMU is available;
fewer Intel SKUs are accurate (per Sohal et al. RTNS 2022 and Intel errata
SKX99/BDF102, MBM may report up to 2x theoretical bandwidth on affected
hardware -- the kernel applies correction factors but the warning stands).

### llcmr -- LLC miss ratio

| order | id            | interface                                       | requires       |
|-------|---------------|-------------------------------------------------|----------------|
| 1     | cgroup        | the events of `perf_hwcache` in cgroup mode     | CAP_PERFMON    |
| 2     | perf_hwcache  | `PERF_TYPE_HW_CACHE` LL access/miss             | CAP_PERFMON    |
| 3     | perf_raw      | the raw codes of Intel                          | CAP_PERFMON    |

Per-PID when target has PIDs; on every online CPU otherwise. Per-PID uses
`inherit=1` so child threads count. The counters are opened again after a CPU
came back or the machine was suspended, and when the cgroup is created again
(D45).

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
| 1     | cgroup          | cgroup v2 `cpu.stat usage_usec` / (ncpus * interval); continuous |
| 2     | procfs_pid      | `/proc/<pid>/stat` utime+stime / (ncpus * interval)             |
| 3     | procfs_system   | the time of `/proc/stat` that was not idle / (ncpus * interval) |

cgroup backend is selected when `--cgroup` names a cgroup v2 path (counts
current+future tasks, no PID snapshot), or a v1 one, whose `cpuacct.usage` it
reads; PID backend when `--pids` is non-empty; system backend otherwise. The
number of CPUs is that of the sample. A sample in which a process of a list
ended has no value, since its last part is lost (D45).

## 3. Tradeoffs vs V0 / V1

V2 cannot do sub-second event-driven detection. The polling loop wakes
once per `--interval`; transient spikes shorter than that are smoothed
into the surrounding window. V0's SystemTap probes are event-driven and
will catch them.

A value is the mean over the time since its metric was last read. That is
one interval, or more after a reading that failed. When the profiler itself
is held up past the time of a sample, it leaves that sample out: the next
one covers the whole gap, and the timestamps show it (D35).

V2 cannot causally attribute interference between processes. resctrl
gives per-`mon_group` byte counters but does not say *whose* requests
hit *whose* cache lines. V0's kprobes can tag stack frames with the
calling task. For the dissertation's coarse-grained characterisation
this distinction is acceptable; for fine-grained debugging it is not.

V2's nets metric is an approximation. The softirq-fraction backend is
the best we can do without per-packet timestamps. Cross-validating
against V0 in Phase 3 will quantify the gap.

V2's resctrl-based backends consume an RMID per IntP run. RMIDs are a
hard resource (32-256 per system on Intel). See section 5.

## 4. Per-cgroup attribution strategy (V2.1)

V2.1 prefers a continuous c-abi-cgroup source over the V2 PID-set approach
wherever one exists:

| metric  | c-abi-cgroup (preferred)                             | fallback                                  |
|---------|-------------------------------------------------------|-------------------------------------------|
| cpu     | cgroup v2 `cpu.stat usage_usec` (continuous)          | `/proc/<pid>/stat` -> `/proc/stat`        |
| blk     | cgroup v2 `io.stat` rbytes+wbytes (continuous)        | `/proc/diskstats` io_ticks (device %util) |
| llcmr   | `perf_event_open` cgroup mode (`PERF_FLAG_PID_CGROUP`)| one event per thread + `inherit=1` -> one per online CPU |
| mbw     | resctrl mon_group, updated from `cgroup.threads`      | memory controllers, else resctrl          |
| llcocc  | resctrl mon_group, updated from `cgroup.threads`      | proxy from llcmr                          |
| netp    | own network namespaces, `/proc/<pid>/net/dev`         | `/proc/net/dev` system-wide               |
| nets    | none -- softirq is host-global                        | always system-wide                        |

The "continuous" backends (cpu, blk, llcmr cgroup mode) track the cgroup's
current and future tasks with no re-scan. mbw/llcocc share one mon_group. At
every sample `resctrl_target_group_rescan` reads `cgroup.threads` of the cgroup
and of the ones below it, adds the threads that the group lacks (late-launched
workers, cgroup migrations) and gives back those that left the cgroup; what a
member starts in between inherits its RMID. The kernel lets a thread only into
the mon_groups of its own control group, so there is one in each control group
that has a thread of the target. A sample in which a thread was out of them for
a part of the time has no `mbw` and no `llcocc`, and neither has one in which
another instance of the profiler measures a thread of the target (D45). `nets`
has no per-cgroup source at all.

`--cgroup PATH` selects the cgroup for the continuous backends and seeds the
resctrl mon_group / per-PID fallbacks from `cgroup.procs`. When a service
restarts, its cgroup is a new one with the same path: every backend that has
counters of the old one opens them again, and that sample has no value (D45).

The target of `--pids` is the processes of the list. When all of them have ended,
its metrics have no value from the next sample on, also when what they started
still runs (D49).

## 5. RMID budget management

resctrl exposes `/sys/fs/resctrl/info/L3_MON/num_rmids` -- typically 32-256
per L3 instance on Intel, similar on AMD. Each `mon_group` consumes one
RMID for the duration of its existence. V2 follows three rules:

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

Each V2 backend is cross-validatable against an external reference:

- **mbw resctrl_mbm** vs **mbw perf_uncore_imc** on the same Intel host
  (use `--force-backend`). Per kernel selftests on Skylake-SP the gap is
  ~5%; larger gaps indicate firmware/microcode skew.
- **mbw** vs Intel PCM `pcm-memory.x` output (independent code path).
- **llcocc resctrl** vs Intel CMT-CAT `pqos -m` output.
- **cpu procfs_pid** vs `top -p <pid>`.
- **blk** vs `iostat -x 1` `%util` column (reads the same `io_ticks`).
- **netp** vs `nload` / `bmon` (sysfs counters, byte-comparable).
- **nets** has no clean reference; cross-validate against V0 directly.

Phase 3 of the dissertation runs the same workload under V0, V1, and V2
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

| metric  | V0 (SystemTap)               | V1 (refactored SystemTap+resctrl) | V2 (this variant)                      |
|---------|------------------------------|-----------------------------------|----------------------------------------|
| netp    | counter delta                | same                              | /proc/net/dev (byte-equivalent)        |
| nets    | per-packet service time      | same                              | softirq fraction (approximation)       |
| blk     | bio probe latency            | bio probe latency                 | io_ticks (iostat-equivalent)           |
| mbw     | RMID via kprobe              | resctrl                           | IMC > AMD DF > ARM CMN > resctrl       |
| llcmr   | perf events via SystemTap    | perf events via SystemTap         | perf_event_open direct                 |
| llcocc  | RMID via kprobe              | resctrl                           | resctrl > proxy                        |
| cpu     | task stats                   | task stats                        | /proc/<pid>/stat                       |

V2's overhead profile is fundamentally different: no kprobe insertion,
no debuginfo loading, deterministic sleep-poll loop. Phase 3 measures
RSS, CPU%, and decision-quality preservation versus V0.

## 9. Known limitations and honest framing

V2 is **not** a claim that eBPF or SystemTap are obsolete. They remain
the right tool for: per-event sub-millisecond detection, causal
attribution between processes, kernel-internal counters not exposed via
ABI, and any analysis where the loss of half-a-microsecond probe overhead
matters less than missing the event entirely.

V2 is the claim that, for **aggregate interference characterisation at
seconds-resolution as defined by IntP**, stable kernel ABIs are
sufficient. The dissertation's novelty is in the comparative analysis
that demonstrates this -- not in any one of these backends individually.

The honest framing for the document is: V2 trades a small amount of
fidelity (chiefly in nets) and per-process attribution depth for a large
reduction in deployment complexity (no kernel build, no debuginfo, single
C99 binary, works on locked-down kernels and inside containers/VMs). For
some operational contexts that trade is unambiguously worth it; for
others it is not. The dissertation's job is to make the boundary
quantitative.
