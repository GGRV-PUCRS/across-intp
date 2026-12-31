"""Measured numbers that the text of the JSA article and its supplement quote (DECISIONS.md D64),
on small made-up runs whose answers are known."""
from __future__ import annotations

import importlib.util
import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

BENCH = Path(__file__).resolve().parents[2] / "bench"
HOST = ("ts cpu_busy_pct disk_read_mb disk_write_mb net_rx_mb net_tx_mb instr cycles llc_ref llc_miss "
        "resctrl_mbw_bps resctrl_llcocc_bytes").split()
DISK, DISK_PAIR = "app13_query_scan", "app13_query_scan__vs__app05_membw"


def _load(script: str):
    spec = importlib.util.spec_from_file_location(script.replace("-", "_"), BENCH / f"{script}.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


TEXT = _load("analyze-article-text")
COLUMNS = TEXT.M.METRICS_ALL


def _run(base: Path, env: str, variant: str, load: str, rep: int = 1, stage: str = "solo", samples=({},) * 4, host=((1, {}),) * 4,
         log: str = "", scope: str = "x", start_iso: str = "") -> None:
    """samples: what the profiler reads. host: the length of each interval of the host's counters, in
    seconds, and what they count in it. The first sample and the first line of the host are dropped."""
    d = base / env / variant / stage / load / f"rep{rep}"
    d.mkdir(parents=True)
    (d / "run.json").write_text(json.dumps(dict(env=env, variant=variant, stage=stage, workload=load, rep=rep, start_iso=start_iso)))
    (d / "workload.log").write_text(log)
    lines = [f"# variant={variant} scope=cgroup=/sys/fs/cgroup/{scope}", "\t".join(COLUMNS)]
    lines += ["\t".join(f"{s.get(c, 0):g}" for c in COLUMNS) for s in ({"blk": 7, "steal": 7, "mbw": 7}, *samples)]
    (d / "portable.tsv").write_text("\n".join(lines) + "\n")
    t, lines = 0.0, ["\t".join(HOST), "\t".join(["0", *["9e9"] * 9, "--", "--"])]
    for seconds, counts in host:
        t += seconds
        lines.append("\t".join([f"{t}", *(f"{counts.get(c, 0)}" for c in HOST[1:10]), "--", "--"]))
    (d / "groundtruth.tsv").write_text("\n".join(lines) + "\n")


def _disk(*parts):
    """The host's counters while the disk writes (seconds, GB/s). The harness counted every byte twice, in MiB."""
    return [(s, {"disk_write_mb": 2 * s * speed * 1e9 / 2**20}) for s, speed in parts]


def _rows(out: str) -> list[list[str]]:
    """The rows of a table, without its header."""
    rows = [[x.strip() for x in line.strip("|").split("|")] for line in out.splitlines() if line.startswith("|")]
    return [r for r in rows[1:] if set(r[0]) != {"-"}]


def _script(name: str, *args: object) -> str:
    env = {k: v for k, v in os.environ.items() if not k.startswith("INTP_")}
    return subprocess.run([sys.executable, str(BENCH / name), *map(str, args)], check=True, capture_output=True, text=True, env=env).stdout


@pytest.fixture(autouse=True)
def _default_env(monkeypatch):
    for name in ("INTP_ALL_RUNS", "INTP_MBW_RAW", "INTP_UNMEASURED_RAW"):
        monkeypatch.delenv(name, raising=False)


# --------------------------------------------------------- analyze-article-text.py

def test_what_the_disk_victim_writes(tmp_path, capsys):
    """3 GB/s for one second and 1 GB/s for three are 1.5 GB/s over the run."""
    for rep in (1, 2):
        _run(tmp_path, "vm-guest", "v2.1", DISK, rep, host=_disk((1, 3), (3, 1)))
        _run(tmp_path, "vm-guest", "v2.1", DISK_PAIR, rep, "pairwise", host=_disk((2, 1.32), (2, 1.32)))
    _run(tmp_path, "bare", "v2.1", DISK, host=_disk((1, 3)))                   # without its pair there is no change
    TEXT.disk_writes(str(tmp_path))
    assert _rows(capsys.readouterr().out) == [["VM", "v2.1", "1.50", "1.32", "-12 %"]]


def test_the_two_speeds_of_the_disk(tmp_path, capsys):
    """Ten seconds each: always fast, slow in two of them, and slow from the fifth on."""
    fast, slow = (1, 2.7), (1, 1.3)
    for rep, parts, blk in ((1, [fast] * 10, 100), (2, [fast] * 4 + [slow] * 2 + [fast] * 4, 99), (3, [fast] * 4 + [slow] * 6, 100)):
        _run(tmp_path, "bare", "v3.3", DISK, rep, samples=[{"blk": blk}] * 4, host=_disk(*parts))
    _run(tmp_path, "bare", "v3.3", DISK_PAIR, 1, "pairwise", samples=[{"blk": 100}] * 4, host=_disk(*[fast] * 10))
    TEXT.disk_speeds(str(tmp_path))
    assert _rows(capsys.readouterr().out) == [["bare metal", "v3.3", "alone", "3", "2", "1", "1", "1.3", "2.7", "99 to 100"],
                                              ["bare metal", "v3.3", "next to app05", "1", "0", "0", "0", "--", "2.7", "100 to 100"]]


def test_the_faster_runs_of_the_disk_show_no_change(tmp_path, capsys):
    """`blk` next to app05 is above that of the two slow runs alone, and between those of the two fast ones."""
    for rep, (speed, blk) in enumerate(((1.3, 40), (1.3, 40), (2.7, 75), (2.7, 77)), 1):
        _run(tmp_path, "container", "v2.1", DISK, rep, samples=[{"blk": blk}] * 4, host=_disk((1, speed), (1, speed)))
    for rep in (1, 2):
        _run(tmp_path, "container", "v2.1", DISK_PAIR, rep, "pairwise", samples=[{"blk": 76, "cpu": 3}] * 4, host=_disk((1, 2.7), (1, 2.7)))
    TEXT.disk_faster_runs(str(tmp_path))
    out = capsys.readouterr().out
    assert "all 4 runs alone | the 2 at" in out
    delta = {r[0]: r[1:] for r in _rows(out)}
    assert delta["`blk`"] == ["+0.50", "+0.00"] and delta["`cpu`"] == ["+1.00", "+1.00"]


def test_blk_of_the_disk_load_is_a_mean(tmp_path, capsys):
    """One sample below 100 does not move the median of a run, and the first one does not count."""
    for env, rep, last in (("bare", 1, 96), ("bare", 2, 100), ("container", 1, 92)):
        _run(tmp_path, env, "v3.3", DISK, rep, samples=[{"blk": 100}] * 3 + [{"blk": last}])
    TEXT.disk_busy(str(tmp_path))
    assert _rows(capsys.readouterr().out) == [["bare metal", "2", "99.5", "99.0 to 100.0"], ["Docker", "1", "98.0", "98.0 to 98.0"],
                                              ["all of them", "3", "99.0", "98.0 to 100.0"]]


def test_contention_of_web_search_in_the_vm(tmp_path, capsys):
    """A burst in one sample leaves the median of its run at zero."""
    _run(tmp_path, "vm-guest", "v3.3", "app20_cs_websearch", 1, samples=[{}, {"steal": 3}, {}, {}])
    _run(tmp_path, "vm-guest", "v3.3", "app20_cs_websearch", 2, samples=[{"schedlat": 8}] * 4)
    TEXT.web_search(str(tmp_path))
    assert _rows(capsys.readouterr().out) == [["v3.3", "steal", "2", "2", "1 of 8", "3"], ["v3.3", "schedlat", "2", "1", "4 of 8", "8"],
                                              ["v3.3", "schedthr", "2", "2", "0 of 8", "0"]]


STREAM = "stress-ng: info:  [1] stream: memory rate: 40283.20 MB read/sec, 26855.47 MB write/sec, 748.37 double precision Mflop/sec (instance 0)\n"


def test_mbw_against_the_stream_kernels(tmp_path, capsys):
    """Two workers move 70.4 GB/s each, in an MB of 2^20 bytes. One percent of `mbw` is 2.816 GB/s
    under v3.3, and 1.5 times as much under v2.1."""
    for variant, mbw in (("v2.1", 40), ("v3.3", 50)):
        _run(tmp_path, "bare", variant, "app05_streaming", samples=[{"mbw": mbw}] * 4, log=STREAM * 2)
    TEXT.stream_rate(str(tmp_path))
    assert _rows(capsys.readouterr().out) == [["v2.1", "1", "140.8", "140.8 to 140.8", "169.0", "1.20"],
                                              ["v3.3", "1", "140.8", "140.8 to 140.8", "140.8", "1.00"]]


def test_what_the_excluded_runs_change(tmp_path, capsys):
    """Two runs of the table in provenance/, whose profiler watched systemd and read nothing."""
    for rep, start, cpu, psp in ((1, "", 12, 1030), (2, "", 12, 1030), (7, "2026-06-11T17:39:21+02:00", 0, 0), (11, "2026-06-11T17:49:16+02:00", 0, 0)):
        _run(tmp_path, "container-lxc", "v3.3", "app05_streaming", rep, samples=[{"cpu": cpu, "psp": psp}] * 4, start_iso=start)
    _run(tmp_path, "container-lxc", "v3.3", "app10_search")                   # none of its runs is left out
    for load in ("app05_streaming", "app10_search"):
        _run(tmp_path, "bare", "v3.3", load, samples=[{"cpu": 12, "psp": 30}] * 4)
    TEXT.left_out(str(tmp_path))
    assert _rows(capsys.readouterr().out) == [["v3.3", "app05_streaming", "2", "0.50 [0.00, 1.00]", "1.00 [1.00, 1.00]", "+485", "+1.0k"],
                                              ["both", "1 cells", "2", "--", "1 change", "--", "1 change"]]


def test_every_table_finds_its_runs(tmp_path):
    """The whole script, on an archive with one run of each kind."""
    tier_a, pairs = tmp_path / "final/01-tier-a-cross-deployment", tmp_path / "final/02-w5-colocation"
    busy = {"cpu_busy_pct": 25, "cycles": 36e9, "llc_miss": 1e6}
    _run(tier_a, "bare", "v3.3", "app05_streaming", samples=[{"mbw": 50}] * 4, log=STREAM * 2, host=[(1, busy)] * 20)
    _run(tier_a, "container", "v3.3", DISK, samples=[{"blk": 100}] * 4)
    for env in ("bare", "container", "vm-guest"):
        for stage, load, speed in (("solo", DISK, 2.7), ("pairwise", DISK_PAIR, 2.43)):
            _run(pairs, env, "v2.1", load, 1, stage, samples=[{"membw_est": 32}] * 4, host=[(s, busy | disk) for s, disk in _disk(*[(1, speed)] * 20)],
                 log="stress-ng: metrc: [7] hdd  9  1.0  1.0  1.0  100.00  1.0\n")
    _run(tmp_path / "final/04-tier-b-realapps", "vm-guest", "v2.1", "app20_cs_websearch")
    tables = {part.split(" (", 1)[0].splitlines()[0]: _rows(part) for part in _script("analyze-article-text.py", tmp_path).split("\n## ")[1:]}
    assert tables["app13: what the host writes to its disk, GB/s over the whole run"][2] == ["VM", "v2.1", "2.70", "2.43", "-10 %"]
    assert len(tables["app13: the two speeds of the disk, the lower one below 1.8 GB/s"]) == 6
    assert [r[0] for r in tables["app13 in Docker under v2.1, next to app05 against alone: Cliff's delta"]] == ["`cpu`", "`blk`", "`mbw`", "`membw_est`"]
    assert tables["app13 alone: `blk` of v3.3 on the host, mean of the samples, %"][0] == ["Docker", "1", "100.0", "100.0 to 100.0"]
    assert [r[1] for r in tables["Web-search in the VM, app20: the metrics that would show contention for the CPU, %"]] == ["steal", "schedlat", "schedthr"]
    assert tables["app05 alone on bare metal: `mbw` against the rate that stress-ng reports for its STREAM kernels"][0][-1] == "1.00"


# ---------------------------------------------------------- analyze-host-agreement.py

def test_the_variation_of_cpu_is_a_90th_percentile():
    """Of eleven cells, the second highest. 9 and 11 are 10 % from their mean, 8 and 12 are 20 %."""
    assert _load("analyze-host-agreement").run_variation([[10, 10]] * 9 + [[9, 11], [8, 12]]) == pytest.approx(0.1)


def test_noise_of_cpu_and_the_two_variants(tmp_path):
    for load, readings in (("app01_ml_llc", {"v2.1": (16, 16, 19), "v3.3": (17, 17, 17)}), ("app10_search", {"v2.1": (33, 33, 33), "v3.3": (33, 33, 33)}),
                           ("app13_query_scan", {"v2.1": (3, 3, 3), "v3.3": (2, 2, 2)})):       # below 5 % of the host: not in the noise
        for variant, cpus in readings.items():
            for rep, cpu in enumerate(cpus, 1):
                _run(tmp_path, "bare", variant, load, rep, samples=[{"cpu": cpu}] * 4, host=[(1, {"cpu_busy_pct": cpu + 1})] * 4)
    out = _script("analyze-host-agreement.py", tmp_path)
    assert "cpu, lowest reading of these cells: 16 %, of which half a point is 3.1 % " in out
    assert "cpu, 90th percentile of the coefficient of variation between the runs of a cell: 0.058 " in out       # 0.7 of 0.083, of four cells
    assert "cpu of v2.1 against v3.3, 3 combinations of environment and load, largest difference in points: 1 (bare/app01_ml_llc, bare/app13_query_scan)" in out


# ------------------------------------------------------------ check-excluded-runs.py

def test_cells_of_the_excluded_runs(tmp_path):
    """In Incus, the profiler watched systemd in one of three runs of one load and in two of the other.
    `blk` of v2.1 then has the whole disk."""
    camp, table = tmp_path / "camp", tmp_path / "table.tsv"
    rows = ["env\tvariant\tstage\tworkload\trep\tstart_iso\trule"]
    for load, wrong in (("app05_streaming", (1,)), (DISK, (1, 2))):
        for rep in (1, 2, 3):
            start = f"2026-06-01T0{rep}:00:00+02:00"
            _run(camp, "container-lxc", "v2.1", load, rep, start_iso=start, scope="lxc.payload.x" + "/init.scope" * (rep in wrong),
                 samples=[{"blk": 99 * (load == DISK), "cpu": 33 * (rep not in wrong)}] * 4)
            if rep in wrong:
                rows.append(f"container-lxc\tv2.1\tsolo\t{load}\t{rep}\t{start}\ttarget-init-scope")
    _run(camp, "bare", "v2.1", DISK)
    table.write_text("\n".join(rows) + "\n")
    assert _script("check-excluded-runs.py", camp, "--table", table).splitlines()[1:4] == [
        "  camp: 7 runs, 3 listed",
        "    container-lxc, solo: 3 of its 6 runs, in 2 cells: 1 with 1 of 3, 1 with 2 of 3",
        "    highest median of a metric in them: blk 99 (v2.1), 0 or no reading for the others"]


# -------------------------------------------------------- analyze-cadence-overhead.py

def test_runs_without_a_profiler_against_their_median(tmp_path):
    """The disk does 2,000 operations per second in the median run, and 38 % less in another."""
    speeds = {"_baseline": {"ref_cpu": (100, 101, 99), "ref_disk": (2000, 1240, 2010)}, "v2.1": {"ref_cpu": (99, 99, 99), "ref_disk": (1900, 1900, 1900)}}
    (tmp_path / "sweep-manifest.tsv").write_text("interval_s\ttag\n1\t1000ms\n")
    for arm, refs in speeds.items():
        for ref, ops in refs.items():
            for rep, x in enumerate(ops, 1):
                d = tmp_path / f"cadence-1000ms/overhead/bare/{arm}/{ref}/rep{rep}"
                d.mkdir(parents=True)
                (d / "throughput.tsv").write_text(f"bogo_ops_per_s_real\t{x}\n")
    _script("analyze-cadence-overhead.py", tmp_path, "--out", tmp_path / "report.md", "--fig", tmp_path / "fig")
    parts = (tmp_path / "report.md").read_text().split("\n## ")
    assert _rows(parts[1]) == [["v2.1 · cpu", "+1.00", "1.00"], ["v2.1 · disk", "+5.00", "5.00"]]
    assert "Section 6.4.1" in parts[2] and _rows(parts[2]) == [["cpu", "-1.0 to +1.0"], ["disk", "-38.0 to +0.5"]]
