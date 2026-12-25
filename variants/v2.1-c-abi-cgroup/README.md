# V2 -- Hybrid procfs / perf_event / resctrl Implementation

IntP rebuilt using only stable Linux kernel interfaces. No SystemTap, no
eBPF, no kernel modules, no debuginfo. The dissertation's claim that all
seven IntP interference dimensions can be collected with stable ABIs is
proven empirically by this binary.

## Architecture in one sentence

V2 is a runtime-adaptive hierarchy of backends -- each metric carries an
ordered list of (probe, init, read, cleanup) backends, the runtime picks
the first backend that probes successfully on the current host, and the
output declares which backend supplied each value so consumers can tell
"real reading" from "approximation" from "proxy".

See `DESIGN.md` for the full backend hierarchy, decision tree, tradeoffs,
RMID budget management, and cross-environment behaviour.

## Quick start

Build (no external dependencies beyond glibc + libpthread):

    make

Detect what backends will be used on this host (no monitoring, just a
capability dump):

    ./intp-c-abi --list-backends

Run system-wide, IntP-compatible 7-column TSV at 1-second resolution:

    sudo ./intp-c-abi --interval 1

Per-PID monitoring, JSON line-delimited output:

    sudo ./intp-c-abi --pids 1234,5678 --output json

Prometheus exposition (intended for `textfile_collector`):

    sudo ./intp-c-abi --output prometheus --duration 1

## Output format

The default `tsv` output is byte-compatible with the original `intestbench`
7-column TSV (`netp nets blk mbw llcmr llcocc cpu`), so the existing IADA
pipeline and downstream consumers work unchanged. A leading `# v2 backends:`
banner declares which backend each column came from.

`--output json` is line-delimited; each record carries `value`, `status`
(ok/degraded/proxy/unavailable), `backend`, and an optional `note`.

`--output prometheus` writes the standard text exposition format with
labels `metric`, `backend`, `status`.

When it starts, the profiler says on stderr which values are not what their
column seems to say, in lines that begin with `note:`: those of the whole host
although there is a target, those whose 100 % is a guess, and those that go by
the clock tick of the kernel (D45). The lines that begin with `warning:` are
about something that went wrong, such as a target that has ended or a cgroup that
is gone. What is measured of the first has no value from the next sample on, and of
the second until it is there again (D45, D49).

`--portable-metrics` appends eight portable and regime columns
(`schedlat psi_mem membw_est psi_io schedthr steal psp idle_preempt`) AFTER the
canonical 7 — a SEPARATE benchmark for KVM guests, where `mbw`/`llcocc`/`llcmr`
are structurally unavailable. The canonical 7-column output is byte-identical
when the flag is off, so the IADA pipeline is unaffected.

- `schedlat` — run-queue wait of the target's threads (per-thread
  `/proc/<tid>/schedstat`, PSI `cpu.pressure` as fallback), % of interval × CPUs.
- `psi_mem`, `psi_io` — PSI `memory.pressure` / `io.pressure` 'some', % of interval.
- `membw_est` — LLC misses × 64 B / interval, MB/s (a DRAM-bandwidth estimate).
- `schedthr` — `cpu.stat` `throttled_usec`, % of interval; a confound guard. It
  reads 0 without a `cpu.max` limit and counts only this cgroup's own limit.
- `steal` — `/proc/stat` steal, % of total; VM-global, host CPU contention only.
- `psp` — involuntary preemptions/s summed over the target's threads (not
  Volpert's PSP).
- `idle_preempt` — idle-CPU takeovers/s; eBPF-only, always `--` here.

`schedlat` and `psp` are read per thread (TID), not per process: the procfs
counters describe one task, so reading only the process leader missed every
worker thread of a multi-threaded workload (C38). `/proc` has nothing of a
thread that has ended, so both report `--` for a sample in which threads of the
target ended, joined or left and used more than 5 % of its CPU time (D42, D45);
v3.3 counts them. So do they while the target has 16384 threads or more.

A source that is absent (`CONFIG_PSI=n`, cpu controller not enabled, no perf, no
cgroup) reports `--`, never a fake 0. See [DESIGN.md](DESIGN.md) and
`docs/reports/8th-metric-vm-portable-design.md`; adjudicate with
`bench/analyze-portable.py`.

`--cpu-norm cgroup` changes only the divisor of the `cpu` column for a
`--cgroup` target: on-CPU time is divided by interval × the CPUs the cgroup may
use (CPU count of `cpuset.cpus.effective`, capped by the tightest `cpu.max`
quota on the path or an ancestor) instead of interval × online CPUs. The default
`--cpu-norm online` keeps the original IntP semantics used by every published
campaign and by the IADA training data. A `# cpu normalization:` comment line
declares the basis in use whenever the cgroup cpu backend is active.

## Privileges

| capability                               | what it unlocks                       |
|------------------------------------------|---------------------------------------|
| no privileges                            | netp, nets, blk, cpu (system-wide)    |
| `CAP_PERFMON` (kernel 5.8+) or root      | llcmr and membw_est (perf events)     |
| the same, or `perf_event_paranoid <= -1` | mbw via uncore IMC / AMD DF / ARM CMN |
| root (or CAP_SYS_ADMIN)                  | resctrl mon_groups (mbw + llcocc)     |

The binary degrades gracefully: every metric whose backend cannot be
selected reports `--` in TSV and `null` in JSON, with the `# v2 backends:`
banner naming `none` for that column.

## Supported platforms

| Platform                    | netp | nets | blk  | mbw                            | llcmr  | llcocc   | cpu  |
|-----------------------------|------|------|------|--------------------------------|--------|----------|------|
| Intel Xeon (RDT)            | full | dgrd | full | imc \* / resctrl               | full   | resctrl  | full |
| Intel Consumer (no RDT)     | full | dgrd | full | imc \* / none                  | full   | proxy    | full |
| AMD EPYC Rome+ (resctrl)    | full | dgrd | full | amd_df \* (to Zen 3) / resctrl | dgrd   | resctrl  | full |
| AMD EPYC pre-Rome           | full | dgrd | full | amd_df \* / none               | dgrd   | proxy    | full |
| ARM Neoverse + MPAM (6.19+) | full | dgrd | full | arm_cmn \* / resctrl           | full   | resctrl  | full |
| ARM Neoverse (no MPAM)      | full | dgrd | full | arm_cmn \* / none              | full   | proxy    | full |
| VM with PMU passthrough     | full | dgrd | full | varies                         | full   | varies   | full |
| VM without PMU passthrough  | full | dgrd | full | none                           | none   | none     | full |
| Container, host resctrl mnt | full | dgrd | full | resctrl                        | varies | resctrl  | full |
| Container, no resctrl mnt   | full | dgrd | full | none                           | varies | proxy    | full |

`full` = primary backend; `dgrd` = degraded (always for nets, see
DESIGN.md); `proxy` = llcocc derived from llcmr (directional only);
`*` = needs CAP_PERFMON or `perf_event_paranoid <= -1`. `a / b` = of the
whole host / of a process or cgroup.

## Forcing or disabling a backend (for experiments)

For evaluation runs that need a specific backend (e.g. comparing resctrl
MBM against uncore IMC on the same Intel host):

    ./intp-c-abi --force-backend mbw:perf_uncore_imc
    ./intp-c-abi --disable-metric nets

## Layout

    include/        intp.h, backend.h, detect.h, netp.h, resctrl.h, perfev.h, procutil.h
    src/            one .c per concern; metrics expose metric_<name>()
    tests/          unit tests, without root or a PMU (run via `make run-tests`)
    scripts/        test-environments.sh, build-deb.sh, compare-environments.py
    intp-hybrid.c   CLI, polling loop, output formatters

## Validating per-cgroup attribution

`bench/validate-attribution.sh` (repo root) is a ground-truth check that the
per-cgroup signals this profiler emits attribute correctly under colocation --
the property the IADA closed loop depends on. Against a heavy/idle split known
by construction it runs two experiments: apps as sub-cgroups in **one**
container (per-app `cpu/blk/llcmr/mbw/llcocc`), and **two** sibling containers
interfering on the host (per-container `netp`, plus conservation across the
pair). Per-app `netp`/`nets` inside one netns are reported `LIMIT[v3.3]`/
`SKIP[v3.3]` -- they need v3.3. See `variants/v3.3-ebpf-core-cgroup/DESIGN.md` §8.2.

    make validate-attribution VALIDATE_ARGS="--dry-run"   # structure only
    sudo make validate-attribution                        # live (needs lxd)

## Standalone use (packaging)

This folder is self-contained: copy it into your own project and use it on its own —
no other folder from this repository is required. `make` in this directory builds the
profiler binary; run it per the section(s) above.
