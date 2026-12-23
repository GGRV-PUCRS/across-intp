"""The two scripts behind the comparisons of the JSA article (DECISIONS.md D36),
on small made-up archives whose answers are known."""
from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
METRICS = "netp nets blk mbw llcmr llcocc cpu".split()
COLUMNS = METRICS + "schedlat psi_mem membw_est psi_io schedthr steal psp idle_preempt".split()


def _run(script: str, *args: str) -> dict[str, list[str]]:
    """First cell -> other cells, for every table row; loads get their environment too."""
    out = subprocess.run([sys.executable, str(REPO / "bench" / script), *args],
                         check=True, capture_output=True, text=True).stdout
    rows: dict[str, list[str]] = {}
    for line in out.splitlines():
        if line.startswith("| ") and "---" not in line:
            c = [x.strip() for x in line.strip("|\n").split("|")]
            rows.setdefault(c[0], []).append(c[1:])
    return rows


# ---------------------------------------------------- conference releases

def _conference(tmp_path: Path) -> Path:
    """Two loads that all releases read alike, but for the defects: v2 reads a
    third of mbw and v0.2 and v1.1 a half, v2 has no llcmr for app11b, and v3.2
    no cpu for app12b and no blk for app15."""
    true = {
        "app04_streaming": [0, 0, 0, 60, 97, 85, 25],
        "app11b_tcp_veth": [80, 40, 0, 0, 36, 5, 1],
        "app12b_udp_veth": [70, 60, 0, 0, 1, 5, 34],
        "app15_query_merge": [0, 0, 60, 1, 2, 5, 3],
    }
    lines = ["\t".join(["env", "variant", "stage", "workload", "rep", *METRICS])]
    for rel, factor in (("v0.2", 2), ("v1.1", 2), ("v2", 3), ("v3.2", 1)):
        for app, v in true.items():
            v = list(v)
            v[3] /= factor
            if (rel, app) == ("v2", "app11b_tcp_veth"):
                v[4] = 0
            if (rel, app) == ("v3.2", "app12b_udp_veth"):
                v[6] = 0
            if (rel, app) == ("v3.2", "app15_query_merge"):
                v[2] = 0
            for rep in (1, 2):
                lines.append("\t".join(["bare", rel, "solo", app, str(rep), *(str(x) for x in v)]))
    (tmp_path / "aggregate-means.tsv").write_text("\n".join(lines) + "\n")
    return tmp_path


def test_conference_releases_agree_once_the_defects_are_left_out(tmp_path):
    rows = _run("analyze-conference-agreement.py", str(_conference(tmp_path)))
    modern = {name: float(cells[0][0]) for name, cells in rows.items() if name in
              ("published", "mbw corrected", "both", "both, llcmr left out", "both, llcmr and cpu left out")}
    assert modern["published"] < modern["mbw corrected"] < modern["both"]
    assert modern["both"] < modern["both, llcmr left out"] < 1
    assert modern["both, llcmr and cpu left out"] == 1
    # across the families the SystemTap releases read llcmr, and v2 does not
    assert float(rows["both, llcmr and cpu left out"][0][2]) == 1


# ---------------------------------------------------------- variant pairs

def _capture(base: Path, variant: str, load: str, rep: int, ops: float,
             samples: list[tuple[float, float]], reference: tuple[float, float]) -> None:
    """samples: (membw_est in MB/s, llcmr); reference: (llc_ref, llc_miss) per second."""
    d = base / "bare" / variant / "solo" / load / f"rep{rep}"
    d.mkdir(parents=True)
    (d / "run.json").write_text(json.dumps(dict(env="bare", variant=variant, stage="solo", workload=load, rep=rep)))
    (d / "workload.log").write_text(
        "stress-ng: metrc: [7] stressor       bogo ops real time  usr time  sys time   bogo ops/s     bogo ops/s\n"
        f"stress-ng: metrc: [7] sock            3313886    145.00    115.04   2185.39     {ops:.2f}        1440.55\n")
    out = ["\t".join(COLUMNS)]
    for i, (bw, mr) in enumerate([(0, 0), *samples]):        # the first sample is dropped
        v = dict.fromkeys(COLUMNS, "0") | {"membw_est": f"{bw:g}", "llcmr": f"{mr:g}"}
        out.append("\t".join([str(1765000000 + i), *(v[c] for c in COLUMNS)]))
    (d / "portable.tsv").write_text("\n".join(out) + "\n")
    ref, miss = reference
    gt = ["ts\tcpu_busy_pct\tdisk_read_mb\tdisk_write_mb\tnet_rx_mb\tnet_tx_mb\tinstr\tcycles\tllc_ref\tllc_miss\tresctrl_mbw_bps\tresctrl_llcocc_bytes"]
    gt += [f"{1765000000 + i}\t9\t0\t0\t0\t0\t1\t1\t{ref}\t{miss}\t--\t--" for i in range(4)]
    (d / "groundtruth.tsv").write_text("\n".join(gt) + "\n")


def _campaign(tmp_path: Path) -> Path:
    """64 MB/s are one million misses a second. On app11 v3.3 loses half of the
    references and no miss, so its llcmr doubles; on app17 half of the misses."""
    base = tmp_path / "camp"
    loads = {  # load: ((ops, samples) of v2.1, of v3.3, the host's references and misses)
        "app05_streaming": ((100, [(6400, 50)] * 3), (100, [(6400, 50)] * 3), (200e6, 100e6)),
        "app10_search": ((50, [(64, 5)] * 3), (50, [(64, 5)] * 3), (20e6, 1e6)),
        "app11_sort_net": ((200, [(640, 30)] * 3), (150, [(640, 60)] * 3), (33e6, 10e6)),
        "app17_mem_pressure": ((80, [(12800, 90), (64, 90)]), (80, [(6400, 90), (32, 90)]), (112e6, 101e6)),
    }
    for load, (c, e, host) in loads.items():
        for variant, (ops, samples) in (("v2.1", c), ("v3.3", e)):
            for rep in (1, 2, 3):
                _capture(base, variant, load, rep, ops + rep, samples, host)
    return base


def test_variant_pairs(tmp_path):
    rows = _run("analyze-variant-pairs.py", str(_campaign(tmp_path)), "--counted", "app11_sort_net,app17_mem_pressure")
    ops, events = rows["app11_sort_net"]
    assert ops == ["bare", "202 [201, 203], n=3", "152 [151, 153], n=3", "0.752", "-1.00"]
    # references 17 and 33 M/s, the same misses, the ratio twice as high
    assert events == ["bare", "17 / 33", "10.0 / 10.0", "10 / 10", "0 %", "60 / 30", "640 / 640"]
    assert rows["app17_mem_pressure"][1][2:5] == ["50.2 / 100.5", "100 / 200", "50 %"]
    assert float(rows["app10_search"][0][3]) == 1
    # llcmr of app11 under v3.3 (60) passes app05 (50) although the host has it below
    as_archived = [float(x) for x in rows["as archived"][0]]
    counted = [float(x) for x in rows["v2.1 readings for app11_sort_net, app17_mem_pressure"][0]]
    assert as_archived[0] < counted[0]
    assert as_archived[1] < counted[1]


def test_unknown_load_is_refused(tmp_path):
    r = subprocess.run([sys.executable, str(REPO / "bench/analyze-variant-pairs.py"), str(_campaign(tmp_path)),
                        "--counted", "app99"], capture_output=True, text=True)
    assert r.returncode != 0 and "app99" in r.stderr
