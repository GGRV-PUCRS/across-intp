#!/usr/bin/env python3
"""V3.1 aggregator -- reads bpftrace JSON streams plus resctrl and emits
IntP TSV output (7 columns: netp, nets, blk, mbw, llcmr, llcocc, cpu).

Each bpftrace script writes one record per interval on its own FIFO, which a
thread reads, with the time that the record covers. The main loop wakes every
``--interval`` seconds, takes the records that came since the last row, reads
the resctrl counters, and emits one TSV row with integer percentages. What was
not measured is "--", as in the other variants, and never 0 (D45).

Output format must match V0/V1/V2 byte-for-byte so IADA consumers work
unchanged.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import signal
import sys
import threading
import time
from pathlib import Path

import detect  # noqa: E402
from resctrl_reader import ResctrlReader  # noqa: E402


METRICS = ("netp", "nets", "blk", "mbw", "llcmr", "llcocc", "cpu")
SCRIPTS = ("netp", "nets", "blk", "cpu", "llcmr")

# The kernel brings the CPU time of what runs up to date at its clock tick.
CLOCK_TICK_NS = 10_000_000


class Streams:
    """The records of the scripts, from the threads that read them to the main
    loop."""

    def __init__(self, names: tuple[str, ...]) -> None:
        self._changed = threading.Condition()
        self._records: dict[str, list[dict]] = {name: [] for name in names}
        self._started: set[str] = set()
        self.ended: set[str] = set()

    def put(self, name: str, record: dict) -> None:
        with self._changed:
            self._records[name].append(record)
            self._started.add(name)
            self._changed.notify_all()

    def end(self, name: str) -> None:
        with self._changed:
            self.ended.add(name)
            self._changed.notify_all()

    def take(self, name: str, until: float) -> dict | None:
        """What came since the last call, added up, or None. A record that is
        due can come a little later than the row: wait for it. But not for the
        first one of a script, or all the others would be that late too."""
        with self._changed:
            if name in self._started:
                self._changed.wait_for(
                    lambda: self._records[name] or name in self.ended,
                    max(0.0, until - time.monotonic()))
            records, self._records[name] = self._records[name], []
        total: dict[str, int] = {}
        for record in records:
            for key, value in record.items():
                total[key] = total.get(key, 0) + value
        return total or None


# A print() of a scalar aggregation: "@name: N".
_SUM_LINE = re.compile(r"^@(\w+): (-?\d+)$")


def read_bpftrace_stream(pipe_path: Path, name: str, streams: Streams) -> None:
    """Reader thread for one bpftrace script's output.

    Each interval a script prints its per-CPU sums with print(), one
    "@name: N" line each, then a JSON line; the sums are merged into that
    record. A sum with no events prints nothing and reads as 0.
    """
    sums: dict[str, int] = {}
    with pipe_path.open("r") as fh:
        for raw in fh:
            line = raw.strip()
            m = _SUM_LINE.match(line)
            if m:
                sums[m.group(1)] = int(m.group(2))
                continue
            try:
                payload = json.loads(line) if line.startswith("{") else {}
            except json.JSONDecodeError:
                continue
            if payload.get("metric") == name and "total_ns" in payload:
                streams.put(name, {**sums, "total_ns": payload["total_ns"]})
                sums = {}
    streams.end(name)


def percent(part: float, whole: float) -> float | None:
    return part / whole * 100 if whole > 0 else None


def compute_netp(record: dict, nic_speed_bps: int) -> float | None:
    moved = record.get("tx_bytes", 0) + record.get("rx_bytes", 0)
    return percent(moved, nic_speed_bps * record["total_ns"] / 1e9)


def compute_nets(record: dict) -> float | None:
    # Aligned with V0: util = total_stack_lat_seconds, capped at 99. V0 does
    # NOT divide by num_cores (the metric represents cumulative wall-clock
    # spent in network stack code paths summed across all CPUs / events).
    return percent(record.get("tx_lat_ns", 0) + record.get("rx_lat_ns", 0),
                   record["total_ns"])


def compute_blk(record: dict) -> float | None:
    # Aligned with V3 (eBPF) blk: physical disk-busy fraction =
    #   util = sum(svctm_ns) / total_ns * 100
    # Algebraically equal to (avg_svctm × ops_per_sec / 100) when
    # ops > 0, but expressed directly so it works even when ops=0
    # (rare zero-IO sample), and produces the same numerical scale
    # as V3 instead of being 10× smaller.
    return percent(record.get("svctm_sum_ns", 0), record["total_ns"])


def compute_llcmr(record: dict) -> float | None:
    return percent(record.get("misses", 0), record.get("refs", 0))


class CpuShare:
    """cpu, of the CPUs that are online at the sample. A short interval can get
    more CPU time than it has, up to a clock tick of each CPU: the rest is of
    the next one."""

    def __init__(self) -> None:
        self._cpus = self._online()
        self._left = 0.0

    @staticmethod
    def _online() -> int:
        return os.sysconf("SC_NPROCESSORS_ONLN")

    def __call__(self, record: dict) -> float | None:
        cpus, self._cpus = self._cpus, self._online()
        if cpus != self._cpus:  # one was not there all the time
            self._left = 0.0
            return None
        used = record.get("on_cpu_ns", 0) + self._left
        there = record["total_ns"] * cpus
        self._left = min(max(used - there, 0.0), CLOCK_TICK_NS * cpus)
        return percent(min(used, there), there)


def cell(value: float | None) -> str:
    return "--" if value is None else f"{min(max(int(value + 0.5), 0), 99):02d}"


def tell_ended(streams: Streams, fifo_dir: Path, told: set[str]) -> None:
    """Say once of each script that has ended why it did."""
    for name in sorted(streams.ended - told):
        told.add(name)
        try:
            errors = (fifo_dir / f"{name}.err").read_text().splitlines()
        except OSError:
            errors = []
        why = [e.strip() for e in errors if "ERROR" in e] or errors[-1:]
        print(f"warning: {name} cannot be measured, its bpftrace script has "
              f"ended{': ' + why[0] if why else ''}", file=sys.stderr)


def print_notes(args: argparse.Namespace, caps: dict[str, str],
                has_resctrl: bool) -> None:
    """Which values are guesses, of something else than asked for, or not the
    metric, in the words of the other variants."""
    if args.pid > 0:
        print("note: netp, nets, blk, llcmr, cpu: of the whole host, not only of "
              "the target", file=sys.stderr)
    if args.nic_speed_bps <= 0 and not detect.nic_speed_is_known(caps):
        print("note: netp: 100 % is a guess, 1 Gbit/s: the speed of "
              f"{caps.get('INTP_NIC_IFACE', 'the network')} is not known "
              "(--nic-speed-bps sets it)", file=sys.stderr)
    if has_resctrl and args.mem_bw_max_bps <= 0 and \
            caps.get("INTP_MEM_BW_FALLBACK") == "1":
        print(f"note: mbw: 100 % is a guess, {caps.get('INTP_MEM_BW_SOURCE')} "
              "(--mem-bw-max-bps sets it)", file=sys.stderr)
    if caps.get("INTP_CPU_VENDOR") != "GenuineIntel":
        print("note: llcmr: not of the last-level cache: on this CPU the generic "
              "cache events count another one", file=sys.stderr)


def main() -> int:
    parser = argparse.ArgumentParser(description="V3.1 bpftrace IntP aggregator")
    parser.add_argument("--fifo-dir", required=True,
                        help="directory holding named pipes per metric")
    parser.add_argument("--interval", type=float, default=1.0,
                        help="sampling interval in seconds (default 1.0)")
    parser.add_argument("--duration", type=float, default=0.0,
                        help="total run time in seconds (0 = infinite)")
    parser.add_argument("--output", default="-",
                        help="output file path ('-' for stdout)")
    parser.add_argument("--pid", type=int, default=0,
                        help="target PID for resctrl monitoring (0 = system-wide)")
    parser.add_argument("--mon-group", default="",
                        help="resctrl monitoring group name")
    parser.add_argument("--header", action="store_true",
                        help="emit a header line describing each backend")
    parser.add_argument("--nic-speed-bps", type=int, default=0,
                        help="override detected NIC speed (bytes/sec)")
    parser.add_argument("--mem-bw-max-bps", type=int, default=0,
                        help="override detected memory bandwidth ceiling (bytes/sec)")
    parser.add_argument("--llc-size-bytes", type=int, default=0,
                        help="override detected LLC size (bytes)")
    args = parser.parse_args()

    stop = threading.Event()
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    signal.signal(signal.SIGTERM, lambda *_: stop.set())

    caps = detect.detect()
    nic_speed = args.nic_speed_bps if args.nic_speed_bps > 0 else detect.nic_speed_bps(caps)
    llc_bytes = args.llc_size_bytes if args.llc_size_bytes > 0 else detect.llc_size_bytes()
    mem_bw = args.mem_bw_max_bps if args.mem_bw_max_bps > 0 else detect.mem_bw_bps(caps)

    streams = Streams(SCRIPTS)
    fifo_dir = Path(args.fifo_dir)
    for name in SCRIPTS:
        threading.Thread(target=read_bpftrace_stream, name=f"reader-{name}",
                         args=(fifo_dir / f"{name}.jsonl", name, streams),
                         daemon=True).start()

    compute = {
        "netp": lambda record: compute_netp(record, nic_speed),
        "nets": compute_nets,
        "blk": compute_blk,
        "cpu": CpuShare(),
        "llcmr": compute_llcmr,
    }
    told: set[str] = set()
    out = sys.stdout if args.output == "-" else open(args.output, "w", buffering=1)  # noqa: SIM115
    reader = ResctrlReader(args.pid, args.mon_group)
    print_notes(args, caps, reader.available)
    try:
        reader.setup()
        if args.header:
            resctrl = "resctrl" if reader.available else "unavailable"
            out.write("# V3.1 bpftrace -- netp:tracepoint nets:tracepoint "
                      "blk:tracepoint cpu:sched_stat_runtime llcmr:hardware_event "
                      f"mbw:{resctrl} llcocc:{resctrl}\n")
            out.write("\t".join(METRICS) + "\n")

        start = next_tick = time.monotonic()
        while not stop.is_set():
            next_tick += args.interval
            if stop.wait(max(0.0, next_tick - time.monotonic())):
                break

            traffic, held = reader.sample()
            values = {
                "mbw": None if traffic is None else percent(traffic, mem_bw),
                "llcocc": None if held is None else percent(held, llc_bytes),
            }
            until = next_tick + min(0.1, args.interval / 4)
            for name in SCRIPTS:
                record = streams.take(name, until)
                values[name] = compute[name](record) if record else None
            out.write("\t".join(cell(values[m]) for m in METRICS) + "\n")
            out.flush()
            if not stop.is_set():
                tell_ended(streams, fifo_dir, told)

            if args.duration > 0 and (time.monotonic() - start) >= args.duration:
                break
    finally:
        reader.cleanup()
        if out is not sys.stdout:
            out.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
