# V3.1 -- bpftrace + resctrl Implementation

IntP reimplemented using bpftrace scripts (eBPF) for software metrics and
the resctrl filesystem for hardware metrics. No SystemTap, no kernel
modules, no debuginfo packages required (uses BTF).

## Why bpftrace

bpftrace is to eBPF what SystemTap is to kernel modules: a high-level DSL
that compiles to low-level instrumentation. V3.1 demonstrates that the
SystemTap-based IntP can be replaced with bpftrace scripts at comparable
expressiveness, while gaining:

- **Safety**: the BPF verifier prevents kernel crashes (unsafe programs
  will not load at all).
- **Portability**: BTF eliminates the debuginfo dependency.
- **Fast startup**: seconds instead of SystemTap's 10-30s kernel-module
  compilation.
- **No kernel module**: no `modprobe`, no version matching.

V3.1 is the pragmatic middle ground between the SystemTap lineage (V1
stap-native, V1.1 stap+helper) and V3 (full C/libbpf eBPF + resctrl).

## Architecture

```
        bpftrace scripts                orchestrator
  +-------------------------+      +------------------+
  | netp.bt, nets.bt,       |----->  aggregator.py    |
  | blk.bt, cpu.bt,         |      | (JSON parsing,   |
  | llcmr.bt                |      |  delta compute,  |
  +-------------------------+      |  normalization,  |
                                   |  TSV output)     |
  resctrl filesystem               |                  |
    mbw, llcocc  --------------->  | resctrl_reader.py|
                                   +-------------------+
                                            |
                                            v
                                   IntP TSV output
                                   (7 columns, stdout)
```

Each `.bt` script streams one metric as newline-delimited JSON on a named
pipe, one record per interval with the time that it covers. The Python
aggregator reads the pipes in parallel, polls resctrl for `mbw`/`llcocc`,
and emits a single TSV row per interval in the IntP format that IADA and
downstream classifiers already consume.

What was not measured is `--` and not 0: the metrics of a script that still
attaches or that has ended (a warning gives its error), `llcmr` when no event
was sampled, and `mbw`/`llcocc` without resctrl, in an interval in which a
thread of the process was in no monitoring group, or after the process and all
that it started have ended (a warning says so, D49).

## Quick start

```bash
# Check dependencies
make deps

# Validate scripts compile
make validate

# Run (system-wide, 1-second interval)
sudo ./run-intp-bpftrace.sh

# mbw and llcocc of a process and of all that it starts. The other five
# metrics stay those of the whole host.
sudo ./run-intp-bpftrace.sh --pid 1234

# Show what backends are being used
sudo ./run-intp-bpftrace.sh --list-capabilities
```

## Requirements

- Linux kernel 5.8+ with `CONFIG_DEBUG_INFO_BTF=y`.
- bpftrace >= 0.14.
- Python 3.8+.
- resctrl (mounted at `/sys/fs/resctrl`) for `mbw` and `llcocc`.
- Intel RDT, AMD PQoS (Rome+), or ARM MPAM (kernel 6.19+) for hardware
  metrics.

## Privileges

- bpftrace scripts require `CAP_BPF + CAP_PERFMON` (or root).
- Creating resctrl `mon_groups` requires root.

## Supported platforms

| Platform                | Software metrics | Hardware metrics |
|-------------------------|------------------|------------------|
| Intel Xeon (RDT)        | full (bpftrace)  | full (resctrl)   |
| Intel Consumer          | full (bpftrace)  | unavailable      |
| AMD EPYC Rome+          | full (bpftrace)  | full (resctrl)   |
| AMD EPYC pre-Rome       | full (bpftrace)  | unavailable      |
| ARM Neoverse + MPAM 6.19| full (bpftrace)  | full (resctrl)   |
| ARM Neoverse (no MPAM)  | full (bpftrace)  | unavailable      |
| Container (privileged)  | full             | requires mount   |
| VM (passthrough)        | full             | depends          |

## Known limitations

1. **llcmr is sampled**: bpftrace cannot read a hardware counter, only run
   a probe at one event of every 10,000. The miss ratio converges over
   1-second intervals but has more noise than that of the other variants,
   which count every event. The events are the generic
   `cache-references` and `cache-misses`, which on AMD and ARM are not those
   of the last-level cache (a note says so at the start).
2. **Target**: only `mbw` and `llcocc` follow `--pid`. A process that starts
   threads faster than the orchestrator looks for them has no value for the
   two.
3. **Missed intervals**: the kernel does not run a BPF program while another
   one runs on the same CPU. Under a load with many events the timer of a
   script is skipped now and then: that row has `--`, and the next one has the
   mean of both intervals.
4. **cpu**: before Linux 5.16 without real-time tasks, whose CPU time these
   kernels do not report in `sched_stat_runtime`.
5. **blk**: without persistent memory (pmem), which has no request queue and
   so no `block_rq_*` events.
6. **No guru mode**: unlike SystemTap, bpftrace cannot access arbitrary
   kernel internals. This is the safety trade-off -- V3.1 cannot implement
   features that require embedded C direct memory access.

## Files

- `run-intp-bpftrace.sh` -- entry point (launches scripts + aggregator).
- `scripts/netp.bt`, `nets.bt`, `blk.bt`, `cpu.bt`, `llcmr.bt` -- one
  bpftrace script per software metric.
- `orchestrator/aggregator.py` -- reads JSON streams, polls resctrl,
  emits IntP TSV.
- `orchestrator/resctrl_reader.py` -- resctrl mon_group lifecycle and
  counter polling, by the rules of the C variants.
- `orchestrator/detect.py` -- thin wrapper around `shared/intp-detect.sh`.
- `tests/validate-scripts.sh`, `check-btf.sh`, `test-output-format.sh`,
  `test_orchestrator.py`; and `test-live.sh`, which needs root
  (`sudo make test-live`).

## References

- bpftrace: https://github.com/iovisor/bpftrace
- BTF (BPF Type Format): https://docs.kernel.org/bpf/btf.html
- resctrl: https://docs.kernel.org/filesystems/resctrl.html

## Standalone use (packaging)

This folder builds and runs on its own (see the steps above) with **one** repo-level
dependency: `shared/intp-detect.sh` (hardware autodetection, wrapped by
`orchestrator/detect.py`). To use this folder outside the repository, copy
`shared/intp-detect.sh` next to it (or keep a repo checkout on hand).
