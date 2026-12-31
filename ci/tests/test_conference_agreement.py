"""bench/analyze-conference-agreement.py: the tables behind the text of Section S7 of the JSA
article, on a small made-up archive whose answers are known. The correlations of Table S5 are
in test_article_comparisons.py."""
from __future__ import annotations

import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
METRICS = "netp nets blk mbw llcmr llcocc cpu".split()
RELEASES = ("v0.2", "v1.1", "v2", "v3.2")

# what each load is, for a release without a defect; every other metric is 0
LOADS = {
    ("solo", "app06_ordering"): dict(llcocc=90, cpu=33),
    ("solo", "app10_search"): dict(llcocc=2, cpu=50),
    ("solo", "app11b_tcp_veth"): dict(netp=80, llcmr=36),
    ("solo", "app12b_udp_veth"): dict(netp=70, cpu=34),
    ("solo", "app13_query_scan"): dict(blk=99, llcocc=60),
    ("solo", "app15_query_merge"): dict(blk=60, llcocc=45),
    ("pairwise", "tcp_v_tcp_veth"): dict(netp=90, llcmr=40),
    ("hibench-standard", "terasort"): dict(llcmr=20, cpu=40),
    ("hibench-cpu-extreme", "terasort"): dict(llcmr=30, cpu=20),
}
# what the release with a defect reads in its two runs
WRONG = {
    ("v3.2", "solo", "app06_ordering", "cpu"): (27, 28),
    ("v3.2", "solo", "app10_search", "cpu"): (26, 32),
    ("v3.2", "solo", "app12b_udp_veth", "cpu"): (0, 0),
    ("v3.2", "solo", "app13_query_scan", "blk"): (49, 50),
    ("v3.2", "solo", "app15_query_merge", "blk"): (0, 0.02),
    ("v2", "solo", "app11b_tcp_veth", "llcmr"): (0, 0),
    ("v2", "pairwise", "tcp_v_tcp_veth", "llcmr"): (0, 0),
    ("v2", "hibench-standard", "terasort", "llcmr"): (9, 11),
    ("v2", "hibench-cpu-extreme", "terasort", "llcmr"): (13, "--"),       # a run without a value
}


def _table(tmp_path: Path, start: str, stages: str = "solo pairwise hibench-standard hibench-cpu-extreme") -> dict[str, list[str]]:
    """The table whose title starts so, as {first cell of a row: its other cells}."""
    lines = ["\t".join(["env", "variant", "stage", "workload", "rep", *METRICS])]
    for rel in RELEASES:
        for (stage, load), true in LOADS.items():
            if stage in stages.split():
                for rep in (1, 2):
                    values = [WRONG.get((rel, stage, load, m), (true.get(m, 0),) * 2)[rep - 1] for m in METRICS]
                    lines.append("\t".join(map(str, ["bare", rel, stage, load, rep, *values])))
    (tmp_path / "aggregate-means.tsv").write_text("\n".join(lines) + "\n")
    out = subprocess.run([sys.executable, str(REPO / "bench/analyze-conference-agreement.py"), str(tmp_path)],
                         check=True, capture_output=True, text=True).stdout
    parts = out.strip().split("\n\n")
    body = next(body for title, body in zip(parts, parts[1:]) if title.startswith(start))
    cells = [[c.strip() for c in line.strip("|").split("|")] for line in body.splitlines()[2:]]
    return {c[0]: c[1:] for c in cells}


def test_the_readings_that_each_defect_reaches(tmp_path):
    table = _table(tmp_path, "Readings that each defect reaches")
    assert table == {
        "blk, app13_query_scan": ["99.00", "99.00", "99.00", "49.50", "v3.2: 2 runs, 49.00 to 50.00"],
        "blk, app15_query_merge": ["60.00", "60.00", "60.00", "0.01", "v3.2: 2 runs, 0.00 to 0.02"],
        "llcmr, app11b_tcp_veth": ["36.00", "36.00", "0.00", "36.00", "v2: 2 runs, 0.00 to 0.00"],
        "llcmr, tcp_v_tcp_veth": ["40.00", "40.00", "0.00", "40.00", "v2: 2 runs, 0.00 to 0.00"],
        "llcmr, HiBench": ["25.00", "25.00", "11.00", "25.00", "v2: 3 runs, 9.00 to 13.00"],
        "cpu, app06_ordering": ["33.00", "33.00", "33.00", "27.50", "v3.2: 2 runs, 27.00 to 28.00"],
        "cpu, app10_search": ["50.00", "50.00", "50.00", "29.00", "v3.2: 2 runs, 26.00 to 32.00"],
        "cpu, app12b_udp_veth": ["34.00", "34.00", "34.00", "0.00", "v3.2: 2 runs, 0.00 to 0.00"],
        "cpu, HiBench": ["30.00", "30.00", "30.00", "30.00", "v3.2: 4 runs, 20.00 to 40.00"],
    }


def test_an_archive_without_pairs_and_hibench(tmp_path):
    table = _table(tmp_path, "Readings that each defect reaches", stages="solo")
    assert "llcmr, app11b_tcp_veth" in table
    assert not {"llcmr, tcp_v_tcp_veth", "llcmr, HiBench", "cpu, HiBench"} & set(table)


def test_blk_agrees_without_the_mixed_io_load(tmp_path):
    """On app13 v3.2 reads a half of what the others read, which alone would not lower r."""
    table = _table(tmp_path, "`blk` alone")
    assert table["without app15_query_merge"] == ["1.000"] * 3
    assert all(float(r) < 0.9 for r in table["every load"])


def test_the_largest_metrics_of_each_load(tmp_path):
    table = _table(tmp_path, "The two largest metrics")
    assert table["app13_query_scan"] == [*["blk 99.0, llcocc 60.0"] * 3, "llcocc 60.0, blk 49.5"]
    assert table["app06_ordering"] == [*["llcocc 90.0, cpu 33.0"] * 3, "llcocc 90.0, cpu 27.5"]
    assert set(table) == {load for stage, load in LOADS if stage == "solo"}
