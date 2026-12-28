# V3.3 — eBPF/cgroup per-tenant IntP

Per-cgroup interference profiler: the eBPF/CO-RE companion to
**v2.1-c-abi-cgroup**, extending the in-kernel-aggregating design of
[v3.2-ebpf-core](../v3.2-ebpf-core/) from per-PID to **per-cgroup** attribution so
interference can be charged to a single container or VM tenant.

See [DESIGN.md](DESIGN.md) for the full specification and
[docs/DECISIONS-container.md](../../docs/DECISIONS-container.md) for the ratified
artifact-contract decisions.

## Status

Active profiler variant. Binary `intp-ebpf-core-cgroup` (Prometheus label
`intp_v3_3`) builds and runs. It measures as the eBPF engine of `intp` 0.12.0 does
(D45). The eBPF object implements:

- **Cgroup-identity gating** — whether the cgroup of a task or of a request is the
  target (exact), or that or one below it (ancestor, default). The programs climb
  from it to the root, so the depth of the target in the tree plays no part;
  attribution lands in the `agg_per_cgroup` map keyed by cgroup id.
- **Per-cgroup `netp`** via `cgroup_skb` ingress/egress (canonical), with a
  device-level `netp_dev` diagnostic column. Loopback traffic is not in either.
- **Per-cgroup `blk`** from `bio->bi_blkg` (writeback attributed to the owning
  cgroup, not the flusher kworker). I/O through a loop or multipath device is
  counted once.
- **Per-cgroup `cpu`** from `sched_stat_runtime`.
- **`nets`** as a per-cgroup byte-share estimate over the system-wide softirq
  numerator (`nets_sys` diagnostic retained).
- **8 portable and regime columns** (`schedlat psi_mem membw_est psi_io schedthr
  steal psp idle_preempt`) emitted as a SEPARATE block under `--portable-metrics`
  (C26/C27). `schedlat` is the eBPF `sched_wakeup`→`sched_switch` run-queue wait;
  `membw_est` counts the misses that `llcmr` counts (× 64 B / interval → MB/s) so it
  survives the in-guest vPMU gap, and for a cgroup it goes by a clock on each CPU (D59); `psi_mem`/`psi_io`/`schedthr`/`steal` are
  guest-kernel file reads (PSI, `cpu.stat`, `/proc/stat`). `schedthr` reads 0
  without a `cpu.max` limit and counts only the cgroup's own limit; `steal` is
  VM-global and reflects host CPU contention only. The scheduling-regime pair
  comes from `sched_switch`: `psp` counts involuntary preemptions of the target's
  tasks (not Volpert's PSP) and `idle_preempt` counts idle-CPU takeovers
  (prev = swapper, next = target task; eBPF-only).

`llcmr` comes from cgroup-mode `perf_event` counters that count every event; until
D45 a BPF program ran at one event in so many, and a load with few misses read 0.
`mbw` and `llcocc` remain the userspace resctrl hybrid (RDT hardware, not eBPF).
All three are measured with the same code as in v2.1 (`common/`).

Without `--cgroup` the seven metrics are those of the whole host.

## When there is no value

A metric that could not be measured in a sample reads `--`, never 0: all those of
the target while its cgroup does not exist, or in the sample that finds a new one
with the same path (a service that restarted; it is measured from then on);
`mbw` and `llcocc` when a thread was outside the resctrl groups; `cpu` when a CPU
went offline or came online. On stderr the profiler says at the start, in lines
with `note:`, which values are a guess, of the whole host, or leave something out,
and later, once, when the cgroup of the target is gone (D49).

## Canonical output

The 7 canonical IntP metrics in fixed order — `netp nets blk mbw llcmr llcocc cpu`
— with optional trailing **diagnostic** columns (`netp_dev`, `nets_sys`,
`mbw_raw_mbps`, `blk_MBps`) suppressed by `--no-diag-cols`. See C1/C2/C4/C5 in
`docs/DECISIONS-container.md`.

`--portable-metrics` appends the 8 portable and regime columns
(`schedlat psi_mem membw_est psi_io schedthr steal psp idle_preempt`) AFTER the canonical/diagnostic
columns — a SEPARATE benchmark that never alters the canonical 7 (C27). Run it via
`run-intp-bench.sh --portable-metrics --variants v2.1,v3.3` and adjudicate with
`bench/analyze-portable.py`.

`--cpu-norm cgroup` changes only the divisor of the canonical `cpu` column:
per-cgroup on-CPU time is divided by interval × the target cgroup's CPU capacity
(CPU count of `cpuset.cpus.effective`, capped by the tightest `cpu.max` quota on
the path or an ancestor) instead of interval × online CPUs. `schedlat` keeps the
online-core budget. The default `--cpu-norm online` is the original IntP
semantics (all published campaigns, IADA training data). The TSV header declares
the basis in a `# cpu normalization:` line. The code is that of v2.1
(`common/procutil.c`).

## Metric provenance vs v2.1 (headline divergence)

- `netp` — **canonical = per-cgroup** (`cgroup_skb`); device-level retained as the
  diagnostic `netp_dev` column. For a VM (`--target-vm`) it comes from the counters
  of the tap interface on the host, and `nets` has no value.
- `nets` — **canonical = per-cgroup estimate** via an skb byte-share cost model
  (an explicit approximation, marked `PROXY`); system-wide softirq retained as the
  diagnostic `nets_sys` column. v2.1 keeps `nets` system-wide (no per-cgroup ABI).
  A packet counts at each network device that it passes, so behind a bridge the
  estimate is up to four times too low (D27). Up to v0.2.8, loopback was left out:
  a target that only uses it read 0 or the value of the whole host (D42). The
  estimate is the target's part of all the softirq time, also when that is more
  than the interval; up to v0.2.8 it was the part of 100 % then (D45).

## VM-guest path

Under a stock KVM guest, the RDT/PMU metrics are structurally gapped: resctrl is
host-only (mbw/llcocc emit `--`/NaN, recorded as structurally unsupported rather
than faked to 0), and the model-specific LL-read perf events are not virtualized.
For `llcmr`, v3.3 tries the LL events and, when they cannot be opened under the guest
vPMU, falls back to the **architectural** `PERF_COUNT_HW_CACHE_REFERENCES`/`_MISSES`
events, which are virtualized and match the W4 ground-truth (bare/host keeps the
LL events). In a guest without a vPMU `llcmr` has no value. The RDT-gapped dimensions
are instead covered by the flag-gated **`--portable-metrics`** block (`schedlat`, `psi_mem`,
`membw_est`, `psi_io`, `schedthr`, `steal`), keeping the canonical 7-metric
contract intact on every environment.

## Build

```sh
make            # build intp-ebpf-core-cgroup (needs clang >= 11, libbpf-dev >= 1.0, bpftool, BTF)
make test-unit  # the calculations and the modules of the loader (no root, no BPF)
sudo make test  # the profiler on this kernel, with a simulated resctrl
```

The loader is in `src/`: `intp_agg.c` (target, sampling, output), `programs.c` (the
BPF programs and what they counted), `sample.c` (the metrics from that) and `tap.c`
(traffic of a VM). `common/` has what the eBPF variants share, `count.c`,
`detect.c`, `perfev.c`, `procutil.c` and `resctrl.c` also with v2.1, which has their
unit tests.

Load/attach, RDT, and per-cgroup smoke validation require a kernel ≥5.8 host with
BTF, cgroup v2, and resctrl (W3 remote validation).

## Standalone use (packaging)

This folder is self-contained: copy it into your own project and use it on its own —
no other folder from this repository is required. `make` in this directory builds the
profiler binary; run it per the section(s) above.
