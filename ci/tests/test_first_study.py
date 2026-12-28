"""bench/analyze-first-study.py (DECISIONS.md D55 and D57), on a small made-up campaign
whose answers are known."""
from __future__ import annotations

import os
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
METRICS = "netp nets blk mbw llcmr llcocc cpu".split()
HOST = "ts cpu_busy_pct disk_read_mb disk_write_mb net_rx_mb net_tx_mb".split()
RAW = "raw/fusion/ub22-and-24-full/bench-full"


def _tables(*args: Path) -> dict[str, dict[tuple[str, ...], list[str]]]:
    """Title -> {the cells that name a row: its other cells}."""
    out = subprocess.run([sys.executable, str(REPO / "bench/analyze-first-study.py"), *map(str, args)],
                         check=True, capture_output=True, text=True).stdout
    found: dict[str, dict[tuple[str, ...], list[str]]] = {}
    for part in out.split("\n## ")[1:]:
        title, _, header, _, *body = part.strip().splitlines()
        names = sum(x.strip() in ("variant", "load", "case", "samples") for x in header.strip("|").split("|"))
        cells = [[x.strip() for x in line.strip("|").split("|")] for line in body]
        found[title] = {tuple(c[:names]): c[names:] for c in cells}
    return found


def _write(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


def _run(at: Path, own: list[dict[str, float]], host: list[dict[str, float]], skipped: int = 0) -> None:
    """A run with one sample per second of the profiler and of the host. The first row of
    the host has its totals."""
    _write(at / "profiler.tsv", "# variant=x\nts\t" + "\t".join(METRICS) + "\n" + "".join(
        f"{1000 + i}.000\t" + "\t".join(f"{r.get(m, 0):g}" for m in METRICS) + "\n" for i, r in enumerate(own)))
    _write(at / "groundtruth.tsv", "\t".join(HOST) + "\n" + "\t".join(["990", *["9e9"] * 5]) + "\n" + "".join(
        f"{995 + i}.000\t" + "\t".join(f"{r.get(c, 0):g}" for c in HOST[1:]) + "\n" for i, r in enumerate(host)))
    _write(at / "profiler.stap.log", f"WARNING: Number of errors: 0, skipped probes: {skipped}\n" if skipped else "")


def _overhead(at: Path, ops: float, busy: int, switches: int) -> None:
    _write(at / "workload.log", f"stress-ng: info:  [1] cpu   1000   100.00   10.00   0.00   {ops:.2f}   1.00\n")
    _write(at / "cpu_stat.tsv", f"metric\tjiffies\nuser\t1\nbusy\t{busy}\ntotal\t9\n")
    _write(at / "perf_stat.csv", f"# started\n\n{switches},,context-switches,1,100.00,,\n{switches},,sched:sched_switch,1,100.00,,\n")


def _campaign(tmp: Path) -> tuple[Path, Path]:
    payload, raw = tmp / "sbac", tmp / "raw"
    raw.mkdir()
    for rep in (1, 2):
        _overhead(payload / f"overhead/bare/_baseline.v0.2/ref_cpu/rep{rep}", 1000, 100_000, 10_000)
        _overhead(payload / f"overhead/bare/v0.2/ref_cpu/rep{rep}", 950, 108_000, 1_010_000)
        _overhead(payload / f"overhead/bare/_baseline/ref_cpu/rep{rep}", 1000, 100_000, 10_000)
        _overhead(payload / f"overhead/bare/v2/ref_cpu/rep{rep}", 1001, 100_000, 12_000)
        for t in (1000, 1020, 1040, 1060):              # rounds of 20 s, of which it sleeps for 5
            _write(tmp / RAW / f"overhead/bare/v0.2/ref_cpu/rep{rep}/stall-monitor/heartbeat-{t}.txt", "")
    # app10 alone: the host is two points busier while the script works
    beats = (1000, 1010, 1020, 1030, 1040)
    host = [{"cpu_busy_pct": 52 if any(b + 1 <= 995 + i <= b + 5 for b in beats) else 50} for i in range(60)]
    _run(payload / "bare/v0.2/solo/app10_search/rep1", [{"cpu": 50}] * 90, host)
    _write(payload / "bare/v0.2/solo/app10_search/rep1/workload.log",
           "stress-ng: info:  [1] cpu   1000   100.00   10.00   0.00   970.00   1.00\n")
    for t in beats:
        _write(tmp / RAW / f"bare/v0.2/solo/app10_search/rep1/stall-monitor/heartbeat-{t}.txt", "")
    # app15 loses a tenth of its samples, and its alarms are in a directory with a misspelled name
    _run(payload / "bare/v0.2/solo/app15_query_merge/rep1", [{"cpu": 3}] * 81, [{"cpu_busy_pct": 5}] * 100, skipped=77)
    for n in (1, 2):
        _write(tmp / RAW / f"bare/v0.2/solo/app15_query_inerge/rep1/stall-monitor/stall-dump-{n}/why.txt", "")
    # app01 changes, and the readings follow it; in app02, those of v3.2 do so only over four samples
    wave = [10 if (i - 5) // 8 % 2 else 60 for i in range(100)]         # the profiler starts at the sixth sample
    late = [0, 0, 0, 4]                                  # what a task did comes in one sample of four
    for var in ("v2", "v3.2"):
        _run(payload / f"bare/{var}/solo/app01_ml_llc/rep1", [{"cpu": w} for w in wave[5:95]], [{"cpu_busy_pct": w} for w in wave])
        _run(payload / f"bare/{var}/solo/app02_ml_llc/rep1",
             [{"cpu": w * (late[i % 4] if var == "v3.2" else 1)} for i, w in enumerate(wave[5:95])], [{"cpu_busy_pct": w} for w in wave])
        _run(payload / f"bare/{var}/solo/app03_ml_llc/rep1", [{"cpu": 25}] * 90, [{"cpu_busy_pct": 25}] * 100)
        # the disk writes 2.8 GB/s next to v2 and 1.2 GB/s next to v3.2; the file counts it twice, in MiB
        rate = (2800 if var == "v2" else 1200) * 2 / 1.048576
        for rep in (1, 2):
            _run(payload / f"bare/{var}/solo/app13_query_scan/rep{rep}",
                 [{"blk": 99, "cpu": 3 + rep}] * 90, [{"disk_write_mb": rate}] * 100)
    # the network pair is idle next to v0.2, because the kernel drops new connections since 18.5 s after its start.
    # The first look at the log still has a message of the run before
    _run(payload / "bare/v0.2/pairwise/net_v_net/rep1",
         [{"netp": 5}] * 88, [{"cpu_busy_pct": 88}] * 4 + [{"cpu_busy_pct": 1}] * 96)
    log = "epoch=1 iso=2026-05-22T01:00:20+00:00\n--- dmesg new ---\n" + "".join(f"2026-05-22T{t}+00:00 {text}\n" for t, text in (
        ("00:59:58,000000", "nf_conntrack: nf_conntrack: table full, dropping packet"),
        ("01:00:18,500000", "nf_conntrack: nf_conntrack: table full, dropping packet"),
        ("01:00:18,750000", "stap_1 (intp.recal.stp): systemtap: 5.2/0.186, base: 0"),
        ("01:00:19,000000", "nf_conntrack: nf_conntrack: table full, dropping packet")))
    for load, kernel in (("net_v_net", log), ("cpu_v_cache", log.replace("nf_conntrack: table full", "something else"))):
        _write(tmp / RAW / f"bare/v0.2/pairwise/{load}/rep1/run.json", '{\n  "start_iso": "2026-05-22T01:00:00+00:00"\n}\n')
        _write(tmp / RAW / f"bare/v0.2/pairwise/{load}/rep1/stall-monitor/heartbeat-1779411620.txt", kernel)
    # one run of app04 divides by the placeholder
    for rep, (mbw, ceiling) in enumerate(((0.1, 281600), (0.8, 42656), (0.3, 281600)), 1):
        _run(payload / f"bare/v0.2/solo/app04_ml_llc/rep{rep}", [{"mbw": mbw}] * 90, [{"cpu_busy_pct": 9}] * 100)
        _write(payload / f"bare/v0.2/solo/app04_ml_llc/rep{rep}/profiler.helper.log", f"[00:55:12] info: dram_bw={ceiling} MB/s l3=1 KB\n")
    rows = [("solo", "app03", 40, 20), ("pairwise", "net_v_net", 0, 0), ("pairwise", "cpu_v_cache", 50, 30)]
    _write(payload / "aggregate-means.tsv", "\t".join(["env", "variant", "stage", "workload", "rep", *METRICS]) + "\n" + "".join(
        f"bare\tv0.2\t{stage}\t{load}\t1\t0\t0\t0\t0\t{cache}\t{cache}\t{cpu}\n" for stage, load, cache, cpu in rows))
    return payload, raw


def test_what_the_script_next_to_v0_2_costs(tmp_path):
    tables = _tables(*_campaign(tmp_path))
    overhead = tables["Overhead runs against the load without a profiler (item 1)"]
    assert overhead["v0.2", "ref_cpu"] == ["2", "5.00", "+80", "+1,000", "75"]
    assert overhead["v2", "ref_cpu"] == ["2", "-0.10", "+0", "+2", "--"]
    alone = tables["The same loads alone under v0.2, against the load without a profiler (item 1)"]
    assert alone["app10_search",] == ["1", "3.00", "50", "50.0", "52.0"]


def test_samples_that_are_missing_and_alarms(tmp_path):
    payload, raw = _campaign(tmp_path)
    title = next(t for t in _tables(payload, raw) if t.startswith("Samples that are missing"))
    assert _tables(payload, raw)[title] == {("v0.2", "app15_query_merge"): ["1", "9", "77", "82", "2"]}
    assert _tables(payload)[title] == {("v0.2", "app15_query_merge"): ["1", "9", "77", "82", "--"]}


def test_the_network_pair(tmp_path):
    tables = _tables(*_campaign(tmp_path))
    pair = tables["The pair net_v_net: how busy the host is, netp, and the samples that are missing (item 3)"]
    assert pair["v0.2",] == ["1", "88", "1", "5", "2"]
    index = tables["Discrimination index: mean change of the metrics from the loads alone to the pairs, in points (item 3)"]
    assert index["v0.2",] == ["-15.0", "-5.0", "+10.0", "+10.0"]


def test_the_kernel_drops_the_connections_of_the_pair(tmp_path):
    payload, raw = _campaign(tmp_path)
    title = next(t for t in _tables(payload, raw) if t.startswith("v0.2: when the kernel says"))
    found = _tables(payload, raw)[title]
    assert found["net_v_net",] == ["1", "1", "1", "18.5", "18.5", "18.8", "18.8", "1"]
    assert found["all others",][1:] == ["1", "0", *["--"] * 5]         # only cpu_v_cache has a log here
    assert title not in _tables(payload)


def test_runs_that_divide_by_the_placeholder(tmp_path):
    tables = _tables(*_campaign(tmp_path))
    count = next(t for title, t in tables.items() if title.startswith("Runs that divide mbw by the placeholder"))
    assert count["v0.2",] == ["3", "1", "281,600"]
    assert count["v1.1",] == ["0", "0", "--"]
    assert tables["mbw of these runs, in % (D57, item 1)"] == {
        ("v0.2", "app04_ml_llc"): ["2", "0.80", "0.12", "0.10 to 0.30", "0.40", "0.17"]}


def test_a_load_that_does_not_change_has_no_correlation(tmp_path):
    tables = _tables(*_campaign(tmp_path))
    cpu = next(t for title, t in tables.items() if title.startswith("Mean r of `cpu` with the host within a run"))
    assert cpu["app01_ml_llc",][1:3] == ["1.00 (1)", "1.00 (1)"]
    assert ("app03_ml_llc",) not in cpu
    late = tables["Mean r of `cpu` with the host in app02, with means of more samples (item 4)"]
    v2, v32 = ([float(late[size,][i].split()[0]) for size in ("1", "4")] for i in (1, 2))
    assert v2 == [1.0, 1.0]
    assert v32[0] < 0.5 and v32[1] == 1.0


def test_the_speeds_of_the_disk(tmp_path):
    speeds = _tables(*_campaign(tmp_path))["Speed of the disk in each run (item 5)"]
    assert speeds["app13_query_scan", "v2"] == ["2", "2", "2,800", "4.0 to 5.0"]
    assert speeds["app13_query_scan", "v3.2"] == ["2", "0", "1,200", "4.0 to 5.0"]


def test_it_asks_for_the_two_directories(tmp_path):
    out = subprocess.run([sys.executable, str(REPO / "bench/analyze-first-study.py"), str(tmp_path)],
                         capture_output=True, text=True, env=os.environ)
    assert out.returncode != 0 and "Usage" in out.stderr
