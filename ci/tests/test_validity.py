"""What the archive says about the claims of the JSA article (bench/analyze-validity.py,
DECISIONS.md D62), on made-up readings whose answers are known."""
from __future__ import annotations

import collections
import contextlib
import importlib.util
import io
import json
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("validity", REPO / "bench/analyze-validity.py")
V = importlib.util.module_from_spec(spec)
spec.loader.exec_module(V)
COLUMNS = V.M.METRICS_CANON + "schedlat psi_mem membw_est psi_io schedthr steal psp idle_preempt".split()


@pytest.mark.parametrize("there, bare, kind", [
    ([50, 51, 49, 50] * 3, [50, 50, 51, 49] * 3, "equivalent"),
    ([8] * 12, [10] * 12, "equivalent"),                       # 0.8 itself is still inside
    ([33, 34, 32, 33] * 3, [50, 50, 51, 49] * 3, "different"),
    ([0] * 12, [50] * 12, "different"),                        # a metric that a container loses
    ([6] * 6 + [5] * 6, [7] * 12, "inconclusive"),             # one point determines the result
    ([4] * 12, [2] * 12, "below 5 points"),
    ([], [50] * 12, "not measured"),
])
def test_equivalence(there, bare, kind):
    assert V.verdict(there, bare)[0] == kind


def test_below_the_floor_the_difference_is_in_points():
    assert V.verdict([4] * 12, [2] * 12)[1] == 2


def test_exact_p():
    assert V.exact_p(range(7), range(7)) == pytest.approx(2 / 5040)
    assert V.exact_p([1, 2, 3, 4, 5], [1, 2, 3, 5, 4]) == pytest.approx(10 / 120)      # rho = 0.9


def test_a_missing_reading_has_no_ratio():
    assert (V.ratio(3, 4), V.ratio(0, 4)) == (0.75, 0)
    assert V.ratio(3, 0) is V.ratio(3, None) is V.ratio(None, 4) is None
    assert (V.show(0.75), V.show(1279.5, ",g"), V.show(None)) == ("0.75", "1,279.5", None)


def test_the_load_is_the_unit():
    """The same five loads in one or in five environments are five units."""
    ref = [1, 2, 3, 4, 5]
    read = [1, 2, 3, 5, 4]
    cells = {(env, "v2.1", f"load{i}"): [{"llcmr": read[i], "gt_llcmr": ref[i]}] for env in V.HOST for i in range(5)}
    one = V.by_load({k: v for k, v in cells.items() if k[0] == "bare"}, "v2.1", ["bare"], "llcmr", "gt_llcmr")
    five = V.by_load(cells, "v2.1", V.HOST, "llcmr", "gt_llcmr")
    assert (one["n"], five["n"]) == (5, 25)
    assert one["loads"] == five["loads"] == 5
    assert one["p"] == five["p"] == pytest.approx(10 / 120)
    assert (one["low"], one["high"]) == (five["low"], five["high"])


def test_the_interval_is_that_of_the_value_next_to_it():
    """Two orders that agree have no draw below 1, and the interval always holds the value."""
    assert V.drawn_again([(i, i) for i in range(6)]) == [pytest.approx(1), pytest.approx(1)]
    one = [(1, 1), (2, 2), (3, 3), (4, 5), (5, 4), (6, 6), (7, 7)]
    lo, hi = V.drawn_again(one)
    rho = V.spearmanr([x for x, _ in one], [y for _, y in one])[0]
    assert lo < rho <= hi <= 1
    rng, k = V.np.random.default_rng(0), len(one)                  # the same by drawing at random
    draws = [[one[i] for i in rng.integers(0, k, k)] for _ in range(4000)]
    rhos = [V.spearmanr([x for x, _ in q], [y for _, y in q])[0] for q in draws if len(set(q)) > 1]
    assert (lo, hi) == pytest.approx(tuple(V.np.percentile(rhos, [2.5, 97.5])), abs=0.03)


def _run(base: Path, env: str, variant: str, stage: str, load: str, rep: int, start: str, log: str = "",
         host: tuple[float, float] = (200, 100), every: float = 1, busy: float = 50, **metrics: float | tuple[float, ...]) -> None:
    """One run of five samples, of which the analysis drops the first. A metric is one number or five.
    host: the LLC references and misses that the host counted in each of its samples, every: the seconds between two of them,
    and busy: the share of its CPU time in which the host was busy."""
    d = base / env / variant / stage / load / f"rep{rep}"
    d.mkdir(parents=True)
    (d / "run.json").write_text(json.dumps(dict(env=env, variant=variant, stage=stage, workload=load, rep=rep, start_iso=start)))
    (d / "workload.log").write_text(log)
    x = [metrics.get(c, 0) for c in COLUMNS]
    samples = zip(*(v if isinstance(v, tuple) else (v,) * 5 for v in x))
    (d / "portable.tsv").write_text("\n".join(["\t".join(COLUMNS)] + ["\t".join([str(i), *(f"{v:g}" for v in r)]) for i, r in enumerate(samples)]) + "\n")
    counts = "\t".join(f"{v:.0f}" for v in host)
    (d / "perf-stat.txt").write_text("# started on ...\n\n" + "".join(f"{i * every:.9f};1;;{event};1;100.00;;\n" for i in range(1, 6) for event in ("cycles", "cache-misses")))
    (d / "groundtruth.tsv").write_text("ts\tcpu_busy_pct\n" + "".join(f"{i}\t{busy:g}\t0\t0\t0\t0\t1\t1\t{counts}\t--\t--\n" for i in range(5)))


def _runs(base: Path, env: str, variant: str, load: str, start: str = "2026-06-14T10", stage: str = "solo", n: int = 4, **reading) -> None:
    """n equal runs, one minute apart; start: the day and the hour."""
    for rep in range(1, n + 1):
        _run(base, env, variant, stage, load, rep, f"{start}:0{rep}:00+02:00", **reading)


KILL = "[   31.9] Out of memory: Killed process {} (stress-ng-mallo) total-vm:1kB\n"


@pytest.fixture
def archive(tmp_path: Path) -> Path:
    """The memory victim in the VM loses three workers per run alone and two next to
    the aggressor; alone it was measured two days before."""
    pairs = tmp_path / "final/02-w5-colocation"
    for rep in range(1, 7):
        for stage, load, day, n, mr, bw in (("solo", "app07_ordering", 10, 3, 80, 9000), ("pairwise", "app07_ordering__vs__app05_membw", 12, 2, 90, 4000)):
            _run(pairs, "vm-guest", "v2.1", stage, load, rep, f"2026-06-{day}T10:0{rep}:00+02:00",
                 "".join(KILL.format(i) for i in range(n)), llcmr=mr + rep, membw_est=bw + rep)
    return tmp_path


def _part(root: Path, part: str) -> tuple[dict[str, list[dict[str, str]]], str]:
    """What a part prints: title -> its rows, each as header -> cell, and the lines outside the tables."""
    with contextlib.redirect_stdout(io.StringIO()) as out:
        V.PARTS[part](str(root))
    tables, text = {}, []
    for line in out.getvalue().splitlines():
        cells = [x.strip() for x in line.strip("|").split(" | ")]
        if line.startswith("## "):
            rows, header = tables.setdefault(line[3:], []), None
        elif not line.startswith("|"):
            text.append(line)
        elif header is None:
            header = cells
        elif "---" not in line:
            rows.append(dict(zip(header, cells, strict=True)))
    return tables, "\n".join(text)


def _table(tables: dict[str, list[dict[str, str]]], start: str) -> list[dict[str, str]]:
    """The rows of the one table whose title begins like this."""
    [title] = [t for t in tables if t.startswith(start)]
    return tables[title]


def _rows(root: Path, part: str) -> dict[str, list[str]]:
    out = subprocess.run([sys.executable, str(REPO / "bench/analyze-validity.py"), str(root), "--only", part],
                         check=True, capture_output=True, text=True).stdout
    rows = {}
    for line in out.splitlines():
        if line.startswith("| ") and "---" not in line:
            c = [x.strip() for x in line.strip("|").split("|")]
            rows[" ".join(c[:2])] = c[2:]
    return rows | {"text": [x for x in out.splitlines() if x and not x.startswith("|")]}


def test_kills_in_the_guest(archive):
    pair, solo = _table(_part(archive, "kills")[0], "Workers that the kernel")
    assert [pair[k] for k in ("stage", "runs", "median", "range")] == ["pairwise", "6", "2", "2 to 2"]
    assert [solo[k] for k in ("stage", "runs", "median", "range")] == ["solo", "6", "3", "3 to 3"]


def test_what_the_runs_with_kills_read(tmp_path):
    """The run without a kill reads as much as the others. Of its five samples of `psi_mem`, the first does not count."""
    pairs = tmp_path / "final/02-w5-colocation"
    for rep, (n, bw) in enumerate([(12, 16500), (0, 16700), (13, 16900)], 1):
        _run(pairs, "vm-guest", "v3.3", "pairwise", "app07_ordering__vs__app05_membw", rep, f"2026-06-14T06:0{rep}:00+02:00",
             KILL.format(1) * n, membw_est=bw, psi_mem=(9, 0, 0, 0, 5))
    _runs(pairs, "vm-guest", "v3.3", "app01_ml_llc", psi_mem=7)                      # loses no worker
    tables, text = _part(tmp_path, "kills")
    [share] = _table(tables, "Workers that the kernel")
    assert share["samples with `psi_mem` = 0 (Section 7.3)"] == "75 % of 12"
    assert "read 0 in 75 % of 12 samples" in text and "lost a worker: app01_ml_llc." in text
    [read] = _table(tables, "`membw_est` of these runs")
    assert read["median of the runs"] == "16.7"
    assert read["workers lost: `membw_est`, for each run"] == "0: 16.7, 12: 16.5, 13: 16.9"


@pytest.mark.parametrize("delta, signif, cell, earlier", [
    ("5.5", "***", "+5.5 (+0.90)", "+5.5 (+0.90)"),             # half a point does not become a whole one
    ("4.5", "***", "+4.5 (+0.90)", "+4.5 (+0.90)"),
    ("-3.0", "**", "-3 (+0.90)", "-3 (+0.90)"),
    ("-6460", "***", "-6,460 (+0.90)", "-6,460 (+0.90)"),
    ("4.0", "n.s.", "n.s.", "n.s., +4 (+0.90)"),
    ("0.000", "n.s.", "n.s.", "n.s."),
    ("0.000", "n/a", "0", "0"),                                 # the same reading in every run: nothing to test
])
def test_a_change_as_the_table_has_it(delta, signif, cell, earlier):
    r = dict(delta=delta, signif=signif, cliffs_delta="0.9", solo_median="1.0")
    assert (V.change(r), V.change(r, all_sizes=True)) == (cell, earlier)
    assert V.change(None) is None                               # a metric that the set does not have


def test_one_load_in_four_situations(tmp_path):
    base = tmp_path / "final/02-w5-colocation"
    for var in V.VARIANTS:
        for env, solo, pair in (("bare", 80, 60), ("container", 82, 61), ("vm-guest", 7, 9)):
            _runs(base, env, var, V.ONE, llcocc=solo, mbw=4, schedlat=30)
            _runs(base, env, var, f"{V.ONE}__vs__app05_membw", stage="pairwise", llcocc=pair, mbw=8, schedlat=35)
    rows = {(r["variant"], r["metric"]): list(r.values())[2:] for r in _table(_part(tmp_path, "overview")[0], "One load in four")}
    assert rows["eBPF", "`llcocc`"] == ["80", "82", "--", "--"]      # the VM has no occupancy
    assert rows["C", "`llcocc`"] == ["80", "82", "--", "--"]         # nor has the C variant: its value there is an estimate
    assert rows["C", "`mbw`"] == ["6", "6", "--", "--"]              # on the ceiling of the eight channels
    assert rows["eBPF", "`mbw`"] == ["4", "4", "--", "--"]
    assert rows["eBPF", "`schedlat`"] == ["30", "30", "30", "35"]


def test_change_of_a_victim_in_the_vm(archive):
    rows = _rows(archive, "guest")
    header, victim = rows["victim variant"], rows["app07_ordering C"]
    assert victim[header.index("`llcmr`")] == "+10 (+1.00)"
    assert victim[header.index("`membw_est`")] == "-5,000 (-1.00)"
    assert victim[header.index("`psi_io`")] == "0"              # both sides read zero: nothing to test


def test_hours_between_a_victim_alone_and_its_pair(archive):
    text = " ".join(_rows(archive, "order")["text"])
    assert "median 48 h" in text and "1.0 minutes" in text


def test_the_earlier_set_of_the_victims(archive):
    """Its victim was measured alone three hours before its pair, on 8 June. The runs of its `cpu` overlap,
    and the table shows by how much the medians differ all the same."""
    for hour, stage, load, mr, cpu in ((5, "solo", "app01_ml_llc", 1, (1, 1, 1, 2, 2, 2)), (8, "pairwise", "app01_ml_llc__vs__app05_membw", 4.5, (1, 1, 2, 2, 2, 2))):
        for rep in range(1, 7):
            _run(archive / V.EARLIER_GUEST, "vm-guest", "v2.1", stage, load, rep, f"2026-06-08T0{hour}:0{rep}:00+02:00", llcmr=mr, cpu=cpu[rep - 1])
    tables, _ = _part(archive, "guest")
    assert _table(tables, "Each victim in the VM")[2]["`llcmr`"] == "+10 (+1.00)"      # app07, C
    app01 = _table(tables, "The same in an earlier set")[0]
    assert (app01["`llcmr`"], app01["`cpu`"]) == ("+3.5 (+1.00)", "n.s., +0.5 (+0.17)")
    assert "8 June, 05:01 to 08:06, 6 repetitions. From a victim alone to its pair: median 3.0 h, from 3.0 to 3.0 h" in _part(archive, "order")[1]


def test_when_each_group_of_runs_was_made(archive):
    """The columns of Table S4 of the supplement: only the memory victim is not in the cross-environment set."""
    _runs(archive / "final/02-w5-colocation", "vm-guest", "v2.1", "app05_streaming", "2026-06-11T23")
    _runs(archive / "final/02-w5-colocation", "vm-guest", "v2.1", "app13_query_scan", "2026-06-12T00")
    [r] = _table(_part(archive, "order")[0], "The same for each group")
    assert r == {"environment": "VM", "variant": "C", "the seven loads alone": "11, 23:01 to 12, 00:04",
                 "the memory victim alone": "10, 10:01 to 10:06", "next to the aggressor": "12, 10:01 to 10:06"}


def test_the_runs_of_each_set(tmp_path):
    """The colocation set has copies of the runs of the first, and one pair of its own. The overhead set takes its two loads in
    turns, and has only an index. One run of the first set is in provenance/excluded-runs.tsv."""
    first, second = tmp_path / V.SETS["cross-environment"], tmp_path / "final/02-w5-colocation"
    for base in (first, second):
        _runs(base, "bare", "v2.1", "app01_ml_llc", "2026-06-10T10")
        _runs(base, "bare", "v2.1", "app05_streaming", "2026-06-10T11")
    _run(first, "container-lxc", "v2.1", "solo", "app01_ml_llc", 9, "2026-06-13T06:33:07+02:00")
    _runs(second, "bare", "v2.1", "app01_ml_llc__vs__app05_membw", "2026-06-12T10", "pairwise")
    _runs(tmp_path / V.SETS["864 earlier runs"], "bare", "v2.1", "app01_ml_llc", "2026-06-05T10")
    _runs(tmp_path / V.SETS["864 earlier runs"], "bare", "v2.1", "app01_ml_llc__vs__app05_membw", "2026-06-05T11", "pairwise")
    index = tmp_path / V.CAMPAIGNS["overhead"] / "cadence-1000ms/index.tsv"
    index.parent.mkdir(parents=True)
    index.write_text("env\tvariant\tworkload\trep\tstart_iso\n" + "".join(
        f"bare\t_baseline\t{load}\t{rep}\t2026-06-17T00:{10 * rep + i}:00+02:00\n" for rep in (1, 2, 3) for i, load in enumerate(("ref_cpu", "ref_disk"))))
    tables, text = _part(tmp_path, "sets")
    rows = {r.pop("set"): list(r.values()) for r in _table(tables, "Experiment sets")}
    assert rows == {
        "cross-environment": ["9", "9", "3", "1 or 4", "10 June 2026, 10:01", "13 June 2026, 06:33", "3 of 3", "1.0", "1"],
        "colocation": ["12", "4", "3", "4", "10 June 2026, 10:01", "12 June 2026, 10:04", "3 of 3", "1.0", "0"],
        "overhead": ["6", "6", "2", "3", "17 June 2026, 00:10", "17 June 2026, 00:31", "0 of 2", "10.0", "0"],
        "864 earlier runs": ["4", "4", "1", "4", "5 June 2026, 10:01", "5 June 2026, 10:04", "1 of 1", "1.0", "0"],      # without the pair
    }
    assert "hold 19 distinct runs" in text


def test_containers_and_the_vm_against_bare_metal(tmp_path):
    """app11 misses half as often in the containers, and the host counts that too. In the VM, `cpu` is a share
    of 16 CPUs instead of 48: app11 keeps as many of them busy as on bare metal, and app05 a third."""
    for var in V.VARIANTS:
        for env in [*V.HOST, "vm-guest"]:
            mr = 20 if env == "bare" else 10
            _runs(tmp_path / V.SETS["cross-environment"], env, var, "app05_streaming", cpu=25, llcmr=97)
            _runs(tmp_path / V.SETS["cross-environment"], env, var, "app11_sort_net", cpu=99 if env == "vm-guest" else 33, nets=100, llcmr=mr, host=(100, 3 * mr))
    tables, text = _part(tmp_path, "equivalence")
    reach = {r["metric"]: r["loads that reach 5 points (Table S2)"] for r in _table(tables, "Original metrics")}
    assert reach == {"`netp`": "0", "`nets`": "1", "`blk`": "0", "`mbw`": "0", "`llcmr`": "2", "`llcocc`": "0", "`cpu`": "2", "all": "--"}
    assert "8 read 99 or more on both sides, the limit of their scale: `nets` 8." in text
    differ = _table(tables, "The readings that are not equivalent")
    assert len(differ) == 8 and {(r["load"], r["metric"], *list(r.values())[5:]) for r in differ} == {
        ("app11_sort_net", "llcmr", "0.50", "0.50 to 0.50", "20", "10", "0.50")}
    assert "In the 8 readings that differ, the miss ratio that the host counted is 0.50 to 0.50 of that on bare metal." in text
    assert {tuple(list(r.values())[2:]) for r in _table(tables, "`cpu` in the VM")} == {("25", "25", "1.00", "0.33"), ("33", "99", "3.00", "1.00")}
    assert "1.00 to 3.00 times as much. Divided by 48 / 16, 2 of 4 lie within 0.8 to 1.25." in text


def test_counted_events_take_the_place_of_sampled_ones():
    """Only the metric, and only in the loads that lose samples; the reference stays that of the run."""
    c = collections.defaultdict(list, {("bare", var, load): [{"llcmr": mr, "gt_llcmr": ref}] for var, load, mr, ref in (
        ("v2.1", "app11_sort_net", 20, 41), ("v3.3", "app11_sort_net", 50, 42), ("v2.1", "app05_streaming", 96, 94), ("v3.3", "app05_streaming", 97, 95))})
    assert V.counted(c, "llcmr", "gt_llcmr") == {("bare", "v3.3", "app11_sort_net"): [{"llcmr": 20, "gt_llcmr": 42}],
                                                  ("bare", "v3.3", "app05_streaming"): [{"llcmr": 97, "gt_llcmr": 95}]}


def test_order_of_the_loads_and_of_the_applications(tmp_path):
    """v3.3 reads `llcmr` of app11 too high. In the applications, `mbw` falls where the misses rise, and v2.1 did not measure it."""
    for var in V.VARIANTS:
        for load, x in (("app13_query_scan", 20), ("app11_sort_net", 40), ("app17_mem_pressure", 60), ("app05_streaming", 80)):
            _runs(tmp_path / V.SETS["cross-environment"], "bare", var, load, host=(100, x), membw_est=x, mbw=x,
                  llcmr=70 if (var, load) == ("v3.3", "app11_sort_net") else x)
        for path, load, x in (("04-tier-b-realapps", "app18_redis_kv", 1), ("04-tier-b-realapps", "app20_cs_websearch", 2), ("05-tier-c-dsb", "app22_dsb_socialnet", 3)):
            _runs(tmp_path / "final" / path, "bare", var, load, host=(100, x), membw_est=x, llcmr=x, mbw=9 - x if var == "v3.3" else 0)
    tables, _ = _part(tmp_path, "rank")
    apps = [(r["metric against"], r["variant"], r["loads"], r["rho over the loads"], r["95 % interval, loads drawn again"])
            for r in _table(tables, "Order of the loads") if r["set"] == "real applications" and not r["metric against"].startswith("`llcmr`")]
    assert apps == [("`membw_est`, misses of the host", "C", "3", "1.00", "1.00 to 1.00"), ("`membw_est`, misses of the host", "eBPF", "3", "1.00", "1.00 to 1.00"),
                    ("`membw_est`, `mbw`, from RDT", "eBPF", "3", "-1.00", "-1.00 to -1.00")]
    assert [list(r.values()) for r in _table(tables, "The cross-environment set")] == [
        ["`llcmr`, miss ratio of the host", "0.80", "1.00"], ["`membw_est`, misses of the host", "1.00", "1.00"]]


def test_bandwidth_against_the_misses_of_the_host(tmp_path):
    """100 million misses per second are 6.4 GB/s, and the host reads its counters every 1.25 s here. 1 % of `mbw` is 4.224 GB/s under v2.1 and 2.816 under v3.3."""
    alone, pairs = tmp_path / V.SETS["cross-environment"], tmp_path / "final/02-w5-colocation"
    for var, gbs in V.MBW_GBS.items():
        _runs(alone, "bare", var, "app05_streaming", mbw=10, membw_est=1000 * gbs, host=(0, 1.25 * 5 * gbs / 64 * 1e9), every=1.25)
        for load, bare, vm, misses in (("app05_streaming", 1000, 20000, 312.5e6), ("app07_ordering", 800, 4000, 125e6),       # the host counts 20 and 8 GB/s
                                       ("app10_search", 2, 4, 1e6), ("app13_query_scan", 100, 5000, 1e9)):
            _runs(pairs, "bare", var, load, membw_est=bare)
            _runs(pairs, "vm-guest", var, load, membw_est=vm, host=(0, 1.25 * misses), every=1.25)
        _runs(tmp_path / "final/04-tier-b-realapps", "bare", var, "app20_cs_websearch", mbw=6 if var == "v3.3" else 0, membw_est=204)
        for env in ("bare", "container"):                                  # means: 2 and 3, where the medians are 1 and 3
            _runs(pairs, env, var, "app01_ml_llc__vs__app05_membw", stage="pairwise", mbw=(9, 1, 1, 1, 5) if var == "v2.1" else 3)
    tables, text = _part(tmp_path, "bandwidth")
    assert [list(r.values())[4:] for r in _table(tables, "`membw_est` against `mbw`")] == [["10 %", "21.1", "20.0 %"], ["10 %", "14.1", "20.0 %"]]
    vm = [list(r.values())[2:] for r in _table(tables, "`membw_est` in the VM") if r["variant"] == "C"]
    assert vm == [["1,000", "20,000", "20.00", "20.000", "1.00"], ["800", "4,000", "5.00", "8.000", "0.50"],
                  ["2", "4", "2.00", "0.064", "0.06"], ["100", "5,000", "50.00", "64.000", "0.08"]]
    assert "hardly misses the cache: 5.00 to 50.00." in text and "and no IO (app05, app07): 0.50 to 1.00." in text
    assert [list(r.values()) for r in _table(tables, "Order of the loads by `membw_est`")] == [
        ["3, of the cross-environment set", "1.00", "1.00"], ["4, with app07_ordering", "0.80", "0.80"]]
    assert [list(r.values()) for r in _table(tables, "`mbw` and `membw_est` of the real applications")] == [["app20_cs_websearch", "bare metal", "16.9", "0.2"]]
    scale = {(r["load"], r["stage"]): (r["bare metal"], r["Docker"]) for r in _table(tables, "`mbw` of the C variant")}
    assert scale["app01_ml_llc", "pairwise"] == ("0.67", "0.67") and scale["app11_sort_net", "pairwise"] == ("--", "--")


def test_mean_mbw_is_on_the_ceiling_of_the_host(tmp_path):
    """Until 13 June, the harness gave v3.3 a ceiling of 42656 MB/s instead of 281600."""
    _runs(tmp_path, "bare", "v3.3", "app05_streaming", "2026-06-11T10", mbw=66)
    _runs(tmp_path, "bare", "v3.3", "app17_mem_pressure", "2026-06-14T10", mbw=66)
    assert V.mean_mbw(f"{tmp_path}/bare/v3.3/solo/app05_streaming") == pytest.approx(66 * 42656 / 281600)
    assert V.mean_mbw(f"{tmp_path}/bare/v3.3/solo/app17_mem_pressure") == 66
    assert V.mean_mbw(f"{tmp_path}/bare/v3.3/solo/app10_search") is None


def test_the_loads_that_ran_twice(tmp_path):
    """v2.1 ran again 37 h later, and v3.3 did not. The disk load in Docker reads other values on the second date. Next to the
    aggressor, its `blk` rises by more than that, its `psi_io` by less, and its `cpu`, which was the same on both dates, by 3."""
    first, final, pairs = (tmp_path / p for p in ("superseded/p2-15metric-xdeploy-1of3-prerun-banked", V.SETS["cross-environment"], "final/02-w5-colocation"))
    for env in ("bare", "container"):
        for load, was, now in (("app01_ml_llc", dict(cpu=20, psp=100), dict(cpu=20, psp=110)),
                               ("app13_query_scan", dict(blk=40, psi_io=10), dict(blk=80, psi_io=30) if env == "container" else dict(blk=40, psi_io=10))):
            _runs(first, env, "v2.1", load, "2026-06-11T10", n=6, **was)
            for base in (final, pairs):
                _runs(base, env, "v2.1", load, "2026-06-12T23", n=6, **now)
        for base in (first, final):
            _runs(base, env, "v3.3", "app01_ml_llc", "2026-06-11T12", n=6, cpu=20)
    _runs(pairs, "container", "v2.1", "app13_query_scan__vs__app05_membw", "2026-06-13T20", "pairwise", n=6, blk=125, psi_io=35, cpu=3)
    tables, text = _part(tmp_path, "drift")
    assert {r["metric"]: r["outside 0.8 to 1.25"] for r in _table(tables, "The same loads under v2.1, 37 to 37 h later")} == {
        "`cpu`": "none", "`psp`": "none", "`blk`": "app13 Docker 2.00", "`psi_io`": "app13 Docker 3.00", "busy CPUs of the host": "none", "LLC misses of the host": "none"}
    assert "6 of 8 readings of the profiler of at least 5 lie within 0.8 to 1.25." in text
    assert "The median ratio of all of them is 1.05. The others: 2 of app13_query_scan" in text       # 1, 1, 1, 1, 1.1, 1.1, 2 and 3
    assert "24 runs of v2.1 were made twice: bare metal 12, Docker 12" in text
    assert "Of 3 significant changes next to the aggressor with both dates, 2 are larger" in text
    assert "The others: app13 Docker psi_io (5 against 20)." in text
    assert "The closest of the larger ones: app13 Docker blk (45 against 40)." in text


@pytest.mark.parametrize("host, reading, counts", [
    (25, 0, "own cgroup"), (25, -7, "own cgroup"), (25, 12, "own cgroup"),
    (25, 12.5, "whole system"), (25, 25, "whole system"),
    (4.9, 4.9, None),                                          # a neighbor that uses almost no CPU time shows nothing
    (None, 1, None),
])
def test_what_a_reading_counts(host, reading, counts):
    assert V.counts_of(host, reading) == counts


def test_cpu_next_to_a_second_cgroup(tmp_path):
    """The host is 25 points busier next to the aggressor. One victim reads what it read alone, one reads
    the whole system, and one has a neighbor that hardly runs."""
    base = tmp_path / "final/02-w5-colocation"
    for load, alone, pair, busy in (("app10_search", 33, 33, 58), ("app01_ml_llc", 33, 58, 58), ("app13_query_scan", 3, 3, 35)):
        _runs(base, "bare", "v2.1", load, cpu=alone, busy=33)
        _runs(base, "bare", "v2.1", f"{load}__vs__app05_membw", stage="pairwise", cpu=pair, busy=busy)
    _runs(base, "vm-guest", "v2.1", "app10_search", cpu=99, busy=33)                    # a guest does not see the host
    _runs(base, "vm-guest", "v2.1", "app10_search__vs__app05_membw", stage="pairwise", cpu=99, busy=58)
    tables, text = _part(tmp_path, "attribution")
    rows = {r["victim"]: r for r in _table(tables, "Does `cpu` count")}
    assert {w: r["`cpu` counts"] for w, r in rows.items()} == {"app10_search": "own cgroup", "app01_ml_llc": "whole system", "app13_query_scan": "not tested"}
    assert (rows["app10_search"]["change of the host"], rows["app10_search"]["change of `cpu`"]) == ("+25.0", "+0.0")
    assert "1 of 2 combinations" in text and "Not tested, because the host rises by less than 5 points: 1." in text

