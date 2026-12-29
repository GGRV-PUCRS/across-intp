"""The scripts behind the comparisons and the text of the JSA article
(DECISIONS.md D36 and D40), on small made-up archives whose answers are known."""
from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
METRICS = "netp nets blk mbw llcmr llcocc cpu".split()
COLUMNS = METRICS + "schedlat psi_mem membw_est psi_io schedthr steal psp idle_preempt".split()


def _run(script: str, *args: str, **env: str) -> dict[str, list[str]]:
    """First cell -> other cells, for every table row; loads get their environment too."""
    out = subprocess.run([sys.executable, str(REPO / "bench" / script), *args],
                         check=True, capture_output=True, text=True, env=os.environ | env).stdout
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


# --------------------------------------------------------- text of the article

def _text_run(base: Path, env: str, variant: str, load: str, rep: int = 1, stage: str = "solo", start_iso: str = "",
              ops: float = 1, busy: float = 25, ghz: float = 3, misses: float = 1e6, net: float = 0, disk: float = 0,
              step: float = 1, **metrics: float) -> None:
    """One run of 20 equal samples; the host's 48 CPUs are `busy` percent busy."""
    d = base / env / variant / stage / load / f"rep{rep}"
    d.mkdir(parents=True)
    (d / "run.json").write_text(json.dumps(dict(
        env=env, variant=variant, stage=stage, workload=load, rep=rep, start_iso=start_iso)))
    (d / "workload.log").write_text(f"stress-ng: metrc: [7] cpu  9  1.0  1.0  1.0  {ops:.2f}  1.0\n")
    cells = [f"{metrics.get(c, 0):g}" for c in COLUMNS]
    (d / "portable.tsv").write_text("\n".join(["\t".join(COLUMNS)] + ["\t".join([str(i), *cells]) for i in range(21)]) + "\n")
    gt = f"{busy}\t{disk}\t0\t{net}\t0\t1\t{busy / 100 * 48 * ghz * 1e9:.0f}\t1\t{misses:.0f}\t--\t--"
    (d / "groundtruth.tsv").write_text("\n".join(["ts\tcpu_busy_pct"] + [f"{i * step}\t{gt}" for i in range(21)]) + "\n")


def _archive(tmp_path: Path) -> Path:
    root = tmp_path / "data"
    tier_a, pairs = root / "final/01-tier-a-cross-deployment", root / "final/02-w5-colocation"
    _text_run(tier_a, "bare", "v3.3", "app05_streaming", psp=30)
    _text_run(tier_a, "container-lxc", "v3.3", "app05_streaming", psp=1030, idle_preempt=990)
    # a run of provenance/excluded-runs.tsv, whose profiler watched systemd
    _text_run(tier_a, "container-lxc", "v3.3", "app05_streaming", rep=7, start_iso="2026-06-11T17:39:21+02:00", psp=0)
    for variant, bw, miss, psp in (("v2.1", 6400, 100e6, 33000), ("v3.3", 10240, 150e6, 17000)):
        _text_run(tier_a, "bare", variant, "app11_sort_net", membw_est=bw, misses=miss, psp=psp)
    _text_run(root / "superseded/p2-15metric-xdeploy-1of3-prerun-banked", "bare", "v2.1", "app11_sort_net", misses=110e6, psp=30000)
    for variant, bw in (("v2.1", 64), ("v3.3", 48)):
        _text_run(tier_a, "bare", variant, "app13_query_scan", membw_est=bw, misses=50e6)
    _text_run(root / "superseded/p2-15metric-xdeploy", "bare", "v2.1", "app16_cpu_oversub", schedthr=100)
    _text_run(pairs, "bare", "v2.1", "app10_search", ops=100)
    _text_run(pairs, "bare", "v2.1", "app10_search__vs__app05_membw", stage="pairwise", ops=63, busy=50, ghz=2.4)
    # 20 MB every 1.25 s as the harness counted them, which are 10 MB, and 300 million lines of 64 bytes a second
    _text_run(pairs, "container", "v3.3", "app07_ordering", disk=20, misses=300e6, step=1.25)
    for ms, psp in ((100, 140), (1000, 32)):
        _text_run(root / f"final/03-cadence-sweep/cadence-{ms:04d}ms", "bare", "v2.1", "app05_streaming", psp=psp, cpu=25)
    for rep, psp in ((1, 10000), (2, 300)):
        _text_run(root / "final/05-tier-c-dsb", "bare", "v3.3", "app22_dsb_socialnet", rep=rep, psp=psp)
    # 12.5 MB/s on the interfaces of the host, which is 1 % of 10 Gbit/s
    _text_run(root / "final/04-tier-b-realapps", "container", "v2.1", "app20_cs_websearch", net=12.5e6 / 2**20, netp=1, nets=6)
    for rep, netp in ((1, 50), (2, 100)):
        _text_run(root / "final/04-tier-b-realapps", "vm-guest", "v3.3", "app19_cs_datacaching", rep=rep, netp=netp, nets=25)
    return root


def test_article_text(tmp_path):
    rows = _run("analyze-article-text.py", str(_archive(tmp_path)))
    psp, idle = rows["app05_streaming"]
    assert psp == ["v3.3", "psp", "30.0", "--", "--", "+1,000 (34.33x)", "--", "--"]
    assert idle[5] == "+990"
    network, rounds, disk, _busy, quota, slow, fast, dsb = rows["bare metal"]       # the rest is in test_article_text.py
    assert network == ["1.60", "1.50"]
    assert rounds == ["30,000 / 110", "33,000 / 100", "17,000 / 150"]
    assert disk == ["0.020", "0.015", "-25 %"]
    assert quota == ["100", "--", "0"]
    assert slow == ["v2.1", "100", "140", "140", "20"]          # 12 CPUs, ten samples a second
    assert fast == ["v2.1", "1000", "32", "32", "20"]
    assert dsb == ["v3.3", "300, 10,000"]
    assert rows["app10_search"] == [["v2.1", "0.63", "2.40 / 3.00", "0.79"]]
    assert rows["app05_streaming, alone"] == [["1", "12.0", "3.00"]] and rows["app10_search, next to app05"] == [["1", "24.0", "2.40"]]
    assert rows["app07_ordering"] == [["Docker", "v3.3", "8.4", "19.2", "2,289"]]
    assert rows["app20_cs_websearch"] == [["Docker", "v2.1", "1.00", "1.00", "1.0 to 1.0", "6"]]
    assert rows["app19_cs_datacaching"] == [["VM", "v3.3", "--", "75.00", "50.0 to 100.0", "25"]]


def test_article_text_leaves_out_the_excluded_runs(tmp_path):
    rows = _run("analyze-article-text.py", str(_archive(tmp_path)), INTP_ALL_RUNS="1")
    assert rows["app05_streaming"][0][5].startswith("+485 ")      # with the run that watched systemd
