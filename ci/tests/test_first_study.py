"""bench/analyze-first-study.py (DECISIONS.md D55 and D57, and docs/ARTICLE-CORRECTIONS.md),
on a small made-up campaign whose answers are known."""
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


def _means(payload: Path, rows: list[tuple]) -> None:
    _write(payload / "aggregate-means.tsv", "\t".join(["env", "variant", "stage", "workload", "rep", *METRICS]) + "\n" + "".join(
        "\t".join(map(str, r)) + "\n" for r in rows))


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
    # The first look at the log still has a message of the run before. One of its loads alone fills the network
    _run(payload / "bare/v0.2/solo/app11_sort_net/rep1", [{"netp": 99}] * 90, [{"cpu_busy_pct": 50}] * 100)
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
    rows = [("solo", "app03", 40, 20, 9), ("pairwise", "net_v_net", 0, 0, 0), ("pairwise", "cpu_v_cache", 50, 30, 4)]
    _means(payload, [("bare", "v0.2", stage, load, 1, 0, 0, blk, 0, cache, cache, cpu) for stage, load, cache, cpu, blk in rows])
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
    assert pair["v0.2",] == ["1", "88", "1", "5", "99", "2", "2.2"]
    index = tables["Discrimination index: mean change of the metrics from the loads alone to the pairs, in points (item 3)"]
    assert index["v0.2",] == ["-15.0", "-5.0", "+10.0", "+10.0", "-7.0"]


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


def test_mbw_against_the_bandwidth_of_the_workers(tmp_path):
    """Two workers move 140.8 GB/s, half of what the host can. v2 reads a third of that; v3.2 all of
    it, and on the pair only its own load. The older stress-ng prints one number per worker, and the
    MB of both has 2^20 bytes: 70.4 GB/s are 67138.67 of them."""
    payload, _ = _campaign(tmp_path)
    old = "stress-ng: info:  [1] stress-ng-stream: memory rate: 67138.67 MB/sec, 4831.39 Mflop/sec (instance 0)\n" * 2
    new = "stress-ng: info:  [1] stream: memory rate: 40283.20 MB read/sec, 26855.47 MB write/sec, 748.37 double precision Mflop/sec (instance 0)\n" * 2
    for var, log, mbw in (("v0.2", old, 25), ("v2", new, 17), ("v3.2", new, 50)):
        at = payload / f"bare/{var}/solo/app04_streaming/rep1"
        _run(at, [{"mbw": mbw}] * 90, [{}] * 100)
        _write(at / "workload.log", log)
    at = payload / "bare/v3.2/pairwise/stream_v_stream/rep1"
    _run(at, [{"mbw": 25}] * 90, [{}] * 100)
    _write(at / "workload.log", new)
    _write(at / "antagonist.log", new)
    table = next(t for title, t in _tables(payload).items() if "for its own workers, 1.00 being correct" in title)
    assert table["app04_streaming",] == ["0.50", "--", "0.34", "1.00", "70.4, --, 47.9, 140.8"]
    assert table["stream_v_stream",] == ["--", "--", "--", "0.25", "--, --, --, 70.4"]


def test_cpu_against_the_time_of_the_workers(tmp_path):
    """24 busy workers have a half of the 48 CPUs. v2 reads it, and v3.2, which counts late and at most
    100 %, does not. Workers of two kinds add up: 12 and 4 CPUs. iperf3 does not report its time."""
    payload, _ = _campaign(tmp_path)
    line = "stress-ng: metrc: [1] {}   1000   {:.2f}   {:.2f}   {:.2f}   10.00   1.00\n"
    one, two = line.format("cpu", 100, 2390, 10), line.format("cpu", 100, 1200, 0) + line.format("vm", 120, 300, 180)
    iperf = "[SUM]   0.00-100.00 sec  9.99 TBytes   800 Gbits/sec  0.020 ms  0/1000 (0%)  receiver\n"
    for load, log, v2, v32 in (("app10_search", one, [50], [10, 10, 10, 100]), ("app09_classification", two, [34], [32]),
                               ("app12b_udp_veth", iperf, [34], [0])):
        for var, levels in (("v2", v2), ("v3.2", v32)):
            at = payload / f"bare/{var}/solo/{load}/rep1"
            _run(at, [{"cpu": x} for x in levels] * 20, [{}] * 100)
            _write(at / "workload.log", log)
    table = next(t for title, t in _tables(payload).items() if title.startswith("`cpu` of the loads alone against"))
    assert table["app10_search",] == ["50.0", "50.0", "+0.0", "32.5", "50.0", "-17.5"]
    assert table["app09_classification",] == ["34.0", "33.3", "+0.7", "32.0", "33.3", "-1.3"]
    assert table["app12b_udp_veth",] == ["34.0", "--", "--", "0.0", "--", "--"]
    assert table["app03_ml_llc",] == ["25.0", "--", "--", "25.0", "--", "--"]        # its runs have no log here
    assert table["all but app06 and app10",] == ["--", "--", "+0.7", "--", "--", "-1.3"]


def test_the_means_against_the_raw_runs(tmp_path):
    """Twelve runs of one load, a trace and a run of HiBench. Then the table gets a value that is off by
    more than its rounding, one that is missing, and a row without a run."""
    (tmp_path / "overhead").mkdir()
    places = {("bare", "v2", "solo", "app10_search", rep): f"bare/v2/solo/app10_search/rep{rep}" for rep in range(1, 13)}
    places["bare", "v2", "timeseries", "mixed_long", 1] = "bare/v2/timeseries/mixed_long/rep1"
    places["bare", "v2", "hibench-cpu-extreme", "terasort", 1] = "hibench/cpu-extreme-large-20260519_131512/bare/v2/hibench/terasort/rep1"
    for at in places.values():
        _run(tmp_path / at, [{"cpu": 10}, {"cpu": 20}, {"cpu": 20}], [{}] * 5)
    rows = {key: [*key, *["0.000"] * 6, "16.667"] for key in places}
    title = "aggregate-means.tsv against the raw runs (docs/ARTICLE-CORRECTIONS.md, part 2)"
    cells = ["3", "1", "bare/v2/hibench-cpu-extreme/terasort (1), bare/v2/timeseries/mixed_long (1)"]
    _means(tmp_path, [*rows.values()])
    assert _tables(tmp_path)[title][()] == ["14", "14", "0", "98", "0", *cells]
    rows["bare", "v2", "solo", "app10_search", 3][-1] = "16.669"
    rows["bare", "v2", "solo", "app10_search", 4][-1] = "--"
    rows["bare", "v2", "solo", "app10_search", 13] = ["bare", "v2", "solo", "app10_search", 13, *["0.000"] * 7]
    _means(tmp_path, [*rows.values()])
    assert _tables(tmp_path)[title][()] == ["15", "14", "1", "98", "2", *cells]


def test_how_the_variants_agree(tmp_path):
    """Three loads that use four metrics: the other nine means are zero in both variants. v3.2 reads
    `cpu` the other way around."""
    payload, _ = _campaign(tmp_path)
    loads = {"app01": (10, 20, 30, 40), "app02": (20, 30, 50, 10), "app03": (30, 60, 40, 25)}
    _means(payload, [("bare", var, "solo", load, 1, 0, 0, 0, *used[:3], 50 - used[3] if var == "v3.2" else used[3])
                     for var in ("v2", "v3.2") for load, used in loads.items()])
    table = next(t for title, t in _tables(payload).items() if title.startswith("How the variants agree on the loads alone"))
    assert table["v0.2", "v2"] == ["0", "--", "0", "--", "--"]
    means, r, used, among_these, alone = table["v2", "v3.2"]
    assert (means, used, alone) == ("21", "12", "-1.00 to 1.00")
    assert float(among_these) < float(r) < 1


def test_cpu_of_the_loopback_loads_and_context_switches(tmp_path):
    """An eBPF program on the tracepoint hides the switches from perf stat, but not from its other event."""
    payload, _ = _campaign(tmp_path)
    at = payload / "bare/v0.2/solo/app11_sort_net/rep1"
    _run(at, [{"cpu": 13}] * 90, [{"cpu_busy_pct": 60}] * 5 + [{"cpu_busy_pct": 45}] * 95)
    _write(at / "workload.log", "stress-ng: info:  [1] sock   1000   100.00   1000.00   1256.00   10.00   1.00\n")
    at = payload / "overhead/bare/v3.2/ref_cpu/rep1"
    _overhead(at, 1000, 100_000, 12_600)
    _write(at / "perf_stat.csv", "12600,,context-switches,1,100.00,,\n0,,sched:sched_switch,1,100.00,,\n")
    tables = _tables(payload)
    cpu = next(t for title, t in tables.items() if title.startswith("`cpu` of the two loads over loopback"))
    assert cpu["app11_sort_net", "v0.2"] == ["13.0", "47.0", "45.2"]       # one sample of the host is from before the profiler
    switches = next(t for title, t in tables.items() if title.startswith("Context switches of the overhead runs"))
    assert switches["v3.2", "ref_cpu"] == ["1", "+26", "-100"]
    assert switches["v2", "ref_cpu"] == ["2", "+20", "+20"]


def test_hibench_jobs_that_failed_and_the_seconds_before_a_job(tmp_path):
    """Two jobs in two conditions, of which one job fails. Its samples count, as in the means that were
    published. The runs of the package of May 2026 are beside the directory that the script gets."""
    payload, _ = _campaign(tmp_path)
    for var, top in (("v2", payload / "hibench"), ("v3.2", payload / "hibench"), ("v3", payload / "../hibench/_ub24-raw")):
        for condition, more in (("standard", 0), ("cpu-extreme", 20)):
            for job, code, cpu in (("bayes", 0, 40), ("kmeans", 1, 20)):
                at = top / f"{condition}-large-20260519_1/bare/{var}/hibench/{job}/rep1"
                _run(at, [{"cpu": more}] * 15 + [{"cpu": cpu + more}] * 30, [])
                _write(at / "workload.log", f"job\n===== rep 1 end rc={code} 2026-05-19T01:00:00+02:00 =====\n")
    tables = _tables(payload)
    jobs = next(t for title, t in tables.items() if title.startswith("HiBench: jobs that failed"))
    assert jobs["v2",] == ["4", "2", "kmeans (2)", "33", "20.0", "0.0", "30.0"]
    assert set(jobs) == {("v2",), ("v3",), ("v3.2",)}
    agree = next(t for title, t in tables.items() if title.startswith("How the variants agree on HiBench"))
    assert agree["v2", "v3.2"] == ["1.00", "1.00"]


def test_it_asks_for_the_two_directories(tmp_path):
    out = subprocess.run([sys.executable, str(REPO / "bench/analyze-first-study.py"), str(tmp_path)],
                         capture_output=True, text=True, env=os.environ)
    assert out.returncode != 0 and "Usage" in out.stderr
