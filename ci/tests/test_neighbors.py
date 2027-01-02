"""The analysis of the neighbor campaign (bench/analyze-neighbors.py, DECISIONS.md D63) on
made-up runs: which case is degraded, which metric responds there, and which one also responds elsewhere."""
from __future__ import annotations

import importlib.util
import json
import random
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("neighbors", REPO / "bench/analyze-neighbors.py")
N = importlib.util.module_from_spec(spec)
spec.loader.exec_module(N)
COLUMNS = N.M.METRICS_CANON + "schedlat psi_mem membw_est psi_io schedthr steal psp idle_preempt".split()
NOISE = [0, 1, -1, 2, -2, 1, 0, -1]


def _run(base: Path, victim: str, neighbor: str, rep: int, ops: float, samples: int = 60, rdt: float | None = None, env="vm-guest", variant="v3.3", **metrics) -> Path:
    d = base / env / variant / "pairwise" / f"{victim}__vs__{neighbor}" / f"rep{rep}"
    d.mkdir(parents=True)
    (d / "run.json").write_text(json.dumps(dict(samples=samples)))
    (d / "workload.log").write_text("console of the guest\n")
    line = "stress-ng: metrc: [7] cache  9  1.0  1.0  1.0  {:.2f}  1.0\n"
    if ops:
        (d / "workload-guest.log").write_text(line.format(ops))
    if neighbor not in ("none", "idle"):
        (d / "antagonist-guest.log").write_text(line.format(1000))
    cells = [f"{metrics.get(c, 0):g}" for c in COLUMNS]
    (d / "portable.tsv").write_text("\n".join(["\t".join(COLUMNS)] + ["\t".join([str(i), *cells]) for i in range(5)]) + "\n")
    if rdt is not None:
        (d / "host-rdt.tsv").write_text("ts\tvictim_mbm_total_bytes\tvictim_mbm_local_bytes\tvictim_llc_occupancy\n"
                                        + "".join(f"{i}\t{i * rdt * 1e6:.0f}\t{i * 0.9 * rdt * 1e6:.0f}\t{2e6:.0f}\n" for i in range(5)))
    return d


@pytest.fixture
def campaign(tmp_path):
    """The cache victim loses 40 % with `membw3` and nothing with `cpu`. `llcmr` changes with both, which
    is a false positive with `cpu`; `schedlat` changes only in the degraded case; `steal` never changes."""
    for nb, ops, llcmr, wait in (("none", 100, 10, 5), ("idle", 100, 10, 5), ("cpu", 100, 30, 5), ("membw3", 60, 50, 20)):
        for rep, e in enumerate(NOISE, 1):
            _run(tmp_path, "app01_ml_llc", nb, rep, ops + e / 10, llcmr=llcmr + e, schedlat=wait + e, membw_est=1000 + 10 * llcmr + e, rdt=2000 + 20 * llcmr)
    return tmp_path


def test_loss_and_degradation(campaign):
    runs, out = N.read(str(campaign))
    lost = N.losses(runs)
    assert not out
    assert lost["vm-guest", "v3.3", "app01_ml_llc", "membw3"][0] == pytest.approx(0.4, abs=0.01)
    assert lost["vm-guest", "v3.3", "app01_ml_llc", "membw3"][3] == "degraded"
    assert lost["vm-guest", "v3.3", "app01_ml_llc", "cpu"][3] == "not degraded"


@pytest.mark.parametrize("lo, hi, verdict", [(0.06, 0.2, "degraded"), (-0.01, 0.04, "not degraded"), (0.04, 0.06, "inconclusive")])
def test_an_interval_that_includes_the_limit_is_inconclusive(lo, hi, verdict):
    assert N.degradation(lo, hi) == verdict


def test_true_and_false_positives(campaign):
    runs, _ = N.read(str(campaign))
    n = N.positives(runs)
    assert n["vm-guest", "v3.3", "llcmr"] == [1, 1, 1, 1]
    assert n["vm-guest", "v3.3", "schedlat"] == [1, 1, 0, 1]
    assert n["vm-guest", "v3.3", "steal"] == [0, 1, 0, 1]
    seen = N.responses(runs)
    assert not any(N.responds(r) for k, r in seen.items() if k[3] == "none")


def test_runs_that_do_not_count(campaign):
    _run(campaign, "app10_search", "idle", 1, ops=0)                   # no throughput
    _run(campaign, "app10_search", "idle", 2, ops=5, samples=20)       # cut short
    _run(campaign, "app10_search", "idle", 3, ops=5).rename(campaign / "vm-guest/v3.3/pairwise/app10_search__vs__idle/rep3.falhou-1")
    runs, out = N.read(str(campaign))
    assert ("vm-guest", "v3.3", "app10_search", "idle") not in runs
    assert [x[3] for x in out] == ["rep1", "rep2"]


def test_rdt_of_the_vm(campaign):
    runs, _ = N.read(str(campaign))
    s = runs["vm-guest", "v3.3", "app01_ml_llc", "membw3"][1]
    assert s["rdt_victim_bw"] == pytest.approx(3000) and s["rdt_victim_llc"] == pytest.approx(2)
    assert s["rdt_victim_local"] == pytest.approx(2700)


def test_the_victim_is_the_unit_of_the_traffic(tmp_path, capsys):
    """Within every victim the estimate falls where RDT rises, and over the victims both rise together."""
    victims = list(N.VICTIMS)
    for i, victim in enumerate(victims, 1):
        for j, nb in enumerate(("none", "idle", "cpu", "membw1")):
            for rep in range(1, 7):
                _run(tmp_path, victim, nb, rep, 100, membw_est=1000 * i - 10 * j, rdt=2000 * i + 10 * j)
    N.part_rdt(N.read(str(tmp_path))[0])
    rows = N.OUT.pop("rdt_rho")[1:]
    assert [r[:5] for r in rows] == [("v3.3", 5, pytest.approx(1), pytest.approx(1), pytest.approx(1))] * 5
    assert all(r[6] == pytest.approx(-1) for r in rows) and all(r[7] == pytest.approx(0.9) for r in N.OUT.pop("rdt")[1:])
    assert "90 %" in capsys.readouterr().out


def test_the_other_metrics_where_the_miss_ratio_does_not_match_the_loss(campaign, capsys):
    """`llcmr` is a false positive with `cpu`, where `schedlat` does not respond, and a true positive with `membw3`, where it does."""
    runs, _ = N.read(str(campaign))
    assert N.beyond(runs) == {("vm-guest", "v3.3", "true positive"): [1, 1, 0, 1, 1], ("vm-guest", "v3.3", "false positive"): [1, 0, 0, 1, 0]}
    assert N.last_check(runs) == {("vm-guest", "v3.3", "degraded"): [1, 1, 1], ("vm-guest", "v3.3", "not degraded"): [1, 1, 0]}
    N.part_beyond(runs)
    assert "| VM | eBPF | false positive | 1 | 0 | 0 | 1 | 0 |" in capsys.readouterr().out


def test_the_count_with_other_rules(tmp_path):
    """With `membw3` five metrics respond, which lets a weak change of `cpu` pass; Bonferroni does not. The loss of 4 % with
    `membw1` is a degradation only from 3 %."""
    weak = [3, 4, 5, 6, 7, 8, 9, 2]
    for nb, ops, up in (("idle", 100, 0), ("membw1", 96, 0), ("membw3", 60, 30)):
        for rep, e in enumerate(NOISE, 1):
            strong = {m: 20 + up + e for m in ("llcmr", "schedlat", "membw_est", "psi_io", "psp")}
            _run(tmp_path, "app01_ml_llc", nb, rep, ops + e / 10, cpu=weak[rep - 1] + (3.5 if up else 0), **strong)
    runs, _ = N.read(str(tmp_path))
    key = "vm-guest", "v3.3", "cpu"
    assert N.positives(runs)[key] == [1, 1, 0, 1] and N.positives(runs, adjust=N.bonferroni)[key] == [0, 1, 0, 1]
    assert N.positives(runs, limit=0.03)[key][1::2] == [2, 0]


def test_the_clock_and_the_end_of_a_scale(tmp_path, capsys):
    """32 of 64 CPUs are busy at 2.6 GHz, and the counters are read every 1.004 s."""
    for rep in range(1, 7):
        d = _run(tmp_path, "app01_ml_llc", "idle", rep, 100, schedlat=100, llcmr=98, psp=5000)
        (d / "perf-stat.txt").write_text("".join(f"{1.004 * i:.3f};1;;cycles;1;100;;\n" for i in range(1, 5)))
        (d / "groundtruth.tsv").write_text("ts\tcpu_busy_pct\n" + "".join(f"{i}\t50\t0\t0\t0\t0\t1\t{32 * 2.6e9 * 1.004:.0f}\t1\t1\t--\t--\n" for i in range(5)))
    runs, _ = N.read(str(tmp_path))
    N.part_host(runs)
    assert N.OUT.pop("clock")[1:] == [("vm-guest", "app01_ml_llc", "idle", pytest.approx(2.6))]
    assert N.OUT.pop("at_the_end")[1:] == [("vm-guest", "v3.3", "app01_ml_llc", "schedlat", 100.0)]


def test_the_cpu_time_of_a_profiler(tmp_path):
    """The time of a guest is in `user` already, and the profiler takes 30 of the 6,000 jiffies of a CPU."""
    for arm, user in (("_baseline", 6000), ("v2.1", 6030)):
        d = tmp_path / "overhead/bare" / arm / "ref_cpu/rep1"
        d.mkdir(parents=True)
        (d / "run.meta").write_text("window_s=60\n")
        (d / "cpu_stat.tsv").write_text(f"metric\tjiffies\nuser\t{user}\nnice\t0\nsystem\t0\nirq\t0\nsoftirq\t0\nsteal\t0\nguest\t{user}\n")
    N.part_cpu_time(str(tmp_path))
    assert N.OUT.pop("cpu_time")[1:] == [("bare", "ref_cpu", "v2.1", 1, pytest.approx(0.5), pytest.approx(0.5), pytest.approx(0.5))]


def test_the_change_follows_the_loss(tmp_path):
    for nb, ops, bw in (("idle", 100, 0), ("cpu", 98, 10), ("membw1", 90, 100), ("membw3", 70, 300), ("app05_membw", 40, 900)):
        for rep, e in enumerate(NOISE, 1):
            _run(tmp_path, "app01_ml_llc", nb, rep, ops + e / 10, membw_est=1000 + bw + e, llcmr=50 - bw / 100 + (30 if nb == "cpu" else 0) + e / 10)
    x = N.follow(N.read(str(tmp_path))[0])
    assert x["vm-guest", "v3.3", "membw_est"][:2] == (1.0, 1.0)
    assert x["vm-guest", "v3.3", "llcmr"][0] < 0.5


def test_what_rho_is_when_nothing_changes(tmp_path):
    """`membw_est` follows the losses of three victims; `schedlat` only has noise, and more of it
    where the loss is larger, which is enough for a rho above 0."""
    rng = random.Random(3)
    for i, victim in enumerate(("app01_ml_llc", "app07_ordering", "app13_query_scan"), 1):
        for nb, lost in (("idle", 0), ("cpu", 5), ("membw1", 10), ("membw3", 20), ("app05_membw", 25)):
            for rep in range(1, 9):
                _run(tmp_path, victim, nb, rep, 100 - i * lost + rng.gauss(0, 0.2), membw_est=1000 + 10 * i * lost + rng.gauss(0, 5), schedlat=50 + rng.gauss(0, i ** 2))
    x = N.follow(N.read(str(tmp_path))[0])
    rho, _within, pairs, low, high, victims = x["vm-guest", "v3.3", "membw_est"]
    assert rho > high and (pairs, victims) == (12, 3)
    rho, _within, _pairs, low, high, _victims = x["vm-guest", "v3.3", "schedlat"]
    assert low <= rho <= high and low + high > 0.2
    assert x.get(("vm-guest", "v3.3", "steal")) is None                 # always 0


def _cost(base: Path, arm: str, rep: int, ops: str, samples: int = 60) -> None:
    d = base / "overhead/container" / arm / "ref_net" / f"rep{rep}"
    d.mkdir(parents=True)
    (d / "throughput.tsv").write_text(f"metric\tvalue\nbogo_ops_per_s_real\t{ops}\n")
    (d / "profiler.tsv.samples").write_text(f"{0 if arm == '_baseline' else samples}\n")


def test_cost_is_paired_by_round(tmp_path):
    """Every round is slower than the one before, and the profiler always takes 2 %."""
    for rep in range(1, 7):
        for arm, f in (("_baseline", 1.0), ("v2.1", 0.99), ("v3.3", 0.98)):
            _cost(tmp_path, arm, rep, f"{1000 * f * (1 - rep / 20):.3f}")
    failed = tmp_path / "overhead/container/v3.3/ref_net/rep3.falhou-120000"
    failed.mkdir()
    (failed / "throughput.tsv").write_text("metric\tvalue\nbogo_ops_per_s_real\t1.0\n")
    c, left_out = N.costs(str(tmp_path))
    c = c["container", "v3.3", "ref_net"]
    assert len(c) == 6 and all(v == pytest.approx(0.98, abs=1e-5) for v in c.values()) and not left_out


def test_the_cost_names_what_it_leaves_out(tmp_path, capsys):
    for arm, ops in (("_baseline", "NA"), ("v2.1", "99.0"), ("v3.3", "NA")):
        _cost(tmp_path, arm, 1, ops)
    ratios, left_out = N.costs(str(tmp_path))
    assert not ratios and [x[1] for x in left_out] == ["_baseline", "v2.1", "v3.3"]
    N.part_cost(str(tmp_path))
    assert "Left out: 3." in capsys.readouterr().out


def test_a_load_without_its_profiler_costs_nothing_and_does_not_count(tmp_path):
    _cost(tmp_path, "_baseline", 1, "100.0")
    _cost(tmp_path, "v2.1", 1, "100.0", samples=0)                     # the profiler did not start; v3.3 has no folder at all
    ratios, left_out = N.costs(str(tmp_path))
    assert not ratios
    assert [(x[1], x[4]) for x in left_out] == [("v2.1", "the profiler has 0 samples"), ("v3.3", "never measured in this round")]


def test_two_releases_are_compared_round_by_round(tmp_path, capsys):
    """The rounds differ by up to 30 %, which the pairs take out: v2.1 costs the same in both
    releases, v3.3 costs 3 points less now, and one round has no reading of the other v3.3."""
    for rep in range(1, 9):
        for arm, f in (("_baseline", 1.0), ("v2.1", 0.99), ("v2.1@old", 0.991), ("v3.3", 0.98), ("v3.3@old", 0.95)):
            if (arm, rep) != ("v3.3@old", 8):
                _cost(tmp_path, arm, rep, f"{1000 * f * (1 + 0.04 * rep):.3f}")
    N.part_release(str(tmp_path))
    rows = {r[2]: r for r in N.OUT.pop("release")[1:]}
    assert rows["v2.1"][3:5] == ("old", 8) and rows["v2.1"][5] == pytest.approx(0.1, abs=0.01) and rows["v2.1"][8] == "the same cost"
    assert rows["v3.3"][4] == 7 and rows["v3.3"][5] == pytest.approx(-3, abs=0.01) and rows["v3.3"][8] == "another cost"
    N.part_cost(str(tmp_path))
    out = capsys.readouterr().out
    assert "eBPF of old" in out and "v3.3@old ref_net 8 never measured in this round" in out


@pytest.mark.parametrize("lo, hi, verdict", [(-0.9, 1.0, "the same cost"), (0.2, 0.8, "the same cost"), (0.2, 1.4, "another cost"),
                                             (-3.0, -0.1, "another cost"), (-1.1, 0.5, "inconclusive"), (0.0, 2.0, "inconclusive")])
def test_what_is_claimed_about_a_release(lo, hi, verdict):
    assert N.release_verdict(lo, hi) == verdict


def test_a_metric_without_a_value_in_one_run_is_named(campaign):
    f = campaign / "vm-guest/v3.3/pairwise/app01_ml_llc__vs__cpu/rep2/portable.tsv"
    head, *lines = f.read_text().splitlines()
    i = head.split("\t").index("schedlat") + 1                         # a line starts with its time
    f.write_text("\n".join([head] + ["\t".join("--" if j == i else x for j, x in enumerate(line.split("\t"))) for line in lines]) + "\n")
    runs, _ = N.read(str(campaign), min_samples=4)                      # the first of the 5 samples is dropped
    named = {(k[3], r): s["few"] for k, v in runs.items() for r, s in v.items() if s["few"]}
    assert named == {("cpu", 2): {"schedlat": 0}}


def test_fewer_than_six_rounds_give_no_verdict(tmp_path):
    for nb, ops in (("idle", 100), ("membw3", 50)):
        for rep in range(1, 6):
            _run(tmp_path, "app01_ml_llc", nb, rep, ops + rep / 10, llcmr=ops)
    runs, _ = N.read(str(tmp_path))
    assert not N.losses(runs) and not N.responses(runs)


def test_the_rdt_metrics_count_where_they_are_measured(tmp_path):
    for env in ("bare", "vm-guest"):
        for nb, x in ((N.base_of(env), 10), ("membw3", 30)):
            for rep, e in enumerate(NOISE, 1):
                _run(tmp_path, "app01_ml_llc", nb, rep, 100 + e / 10, env=env, mbw=x + e, llcocc=x + e, llcmr=x + e)
    seen = {k[0:1] + k[4:] for k in N.responses(N.read(str(tmp_path))[0])}
    assert {("bare", "mbw"), ("bare", "llcocc"), ("vm-guest", "llcmr")} <= seen
    assert not {("vm-guest", "mbw"), ("vm-guest", "llcocc")} & seen


def test_ties_do_not_cost_a_metric_its_response():
    """Six whole numbers against six others: 2 of the 924 ways to split them are as far apart."""
    assert N.p_value([1, 1, 2, 2, 3, 3], [7, 7, 8, 8, 9, 9]) == pytest.approx(2 / 924)
    assert N.p_value([0] * 6, [0] * 6) is None


def test_traffic_in_bursts(campaign):
    """The median second of a load that works one second in five sees nothing; the run moved 1 GB."""
    d = _run(campaign, "app10_search", "idle", 1, ops=5)
    grows = [0, 0, 0, 1e9, 1e9]
    (d / "host-rdt.tsv").write_text("ts\tvictim_mbm_total_bytes\n" + "".join(f"{i}\t{x:.0f}\n" for i, x in enumerate(grows)))
    assert N.rdt(str(d))["rdt_victim_bw"] == pytest.approx(250)


def test_a_neighbor_that_never_worked_is_no_neighbor(campaign):
    d = _run(campaign, "app10_search", "membw3", 1, ops=5)
    (d / "antagonist-guest.log").unlink()
    runs, out = N.read(str(campaign))
    assert ("vm-guest", "v3.3", "app10_search", "membw3") not in runs and [x[2] for x in out] == ["app10_search__vs__membw3"]


def test_cpu_of_the_victim_next_to_a_colocated_workload(tmp_path, capsys):
    """Outside a VM, the host is 25 points busier next to the full memory workload and 2 next to one worker.
    The C variant reads its own cgroup; the eBPF variant here reads the whole system."""
    def host(d, busy):
        (d / "groundtruth.tsv").write_text("ts\tcpu_busy_pct\n" + "".join(f"{i}\t{busy}\t0\t0\t0\t0\t1\t1\t1\t1\t--\t--\n" for i in range(5)))
    for var, there in (("v2.1", 25), ("v3.3", 50)):
        for nb, busy, cpu in (("none", 25, 25), ("app05_membw", 50, there), ("membw1", 27, 25)):
            for rep in range(1, 7):
                host(_run(tmp_path, "app10_search", nb, rep, 100, env="bare", variant=var, cpu=cpu), busy)
    for nb in ("idle", "app05_membw"):                    # in a VM the question is not asked
        for rep in range(1, 7):
            host(_run(tmp_path, "app10_search", nb, rep, 100, cpu=99), 50)
    runs, _ = N.read(str(tmp_path))
    N.part_attribution(runs)
    assert {(r[1], r[3]): r[-1] for r in N.OUT.pop("attribution")[1:]} == {
        ("v2.1", "app05_membw"): "own cgroup", ("v2.1", "membw1"): None, ("v3.3", "app05_membw"): "whole system", ("v3.3", "membw1"): None}
    out = capsys.readouterr().out
    assert "1 of 2 cases" in out and "Not tested, because the host rises by less than 5 points: 2." in out



def _cost_next_to(base: Path, arm: str, rep: int, ops: float, ran: str = "yes", alive: str = "yes", env: str = "container", samples: int = 60) -> None:
    """A run of the overhead stage with a second active cgroup (D70)."""
    d = base / "overhead" / env / arm / "ref_net" / f"rep{rep}"
    d.mkdir(parents=True)
    (d / "throughput.tsv").write_text(f"metric\tvalue\nbogo_ops_per_s_real\t{ops:.3f}\n")
    (d / "profiler.tsv.samples").write_text(f"{0 if arm == '_baseline' else samples}\n")
    if ran:
        (d / "second.tsv").write_text(f"where\tshared\nargs\t--cpu 16\nlead_s\t3\nran_before\t{ran}\nalive_at_end\t{alive}\nbogo_ops_per_s_real\t7000.0\n")


def _two_sets(tmp_path, next_to: dict, rounds: int = 8):
    """The load alone costs 1 % (C) and 2 % (eBPF) in twelve rounds; next to the second cgroup it completes half, with the costs given."""
    alone, shared = tmp_path / "alone", tmp_path / "shared"
    for rep in range(1, 13):
        for arm, f in (("_baseline", 1.0), ("v2.1", 0.99), ("v3.3", 0.98)):
            _cost(alone, arm, rep, f"{1000 * (f + NOISE[rep % 8] / 2000) * (1 + rep / 50):.3f}")
    for rep in range(1, rounds + 1):
        for arm, f in (("_baseline", 1.0), *next_to.items()):
            _cost_next_to(shared, arm, rep, 500 * (f + NOISE[(rep + 3) % 8] / 2000) * (1 - rep / 50))
    return alone, shared


def test_the_cost_next_to_a_second_cgroup(tmp_path, capsys):
    """The sets have no rounds in common and differ in size; C costs the same and eBPF four points more."""
    alone, shared = _two_sets(tmp_path, {"v2.1": 0.99, "v3.3": 0.94})
    N.part_second(str(alone), {"shared": str(shared)})
    rows = {r[3]: r for r in N.OUT.pop("second")[1:]}
    c, e = rows["v2.1"], rows["v3.3"]
    assert c[:3] == ("shared", "container", "ref_net") and (c[4], c[8]) == (8, 12)
    assert c[5] == pytest.approx(1, abs=0.1) and c[9] == pytest.approx(1, abs=0.1) and c[13] < 0 < c[14] and c[15] == "not shown to differ"
    assert e[5] == pytest.approx(6, abs=0.1) and e[12] == pytest.approx(4, abs=0.15) and e[13] > 3 and e[15] == "differs"
    assert c[16] == pytest.approx(50 * (1 - 4.5 / 50) / (1 + 6.5 / 50), abs=0.5)      # what the load completes without a profiler, of alone
    out = capsys.readouterr().out
    assert "Complete rounds: 8" in out and "Left out: 0." in out


def test_a_second_cgroup_that_did_not_work_takes_its_run_out(tmp_path, capsys):
    """One that ended early, one that never started, and a run with no record of it; the round of each is not complete."""
    alone, shared = _two_sets(tmp_path, {"v2.1": 0.99, "v3.3": 0.94})
    for arm, rep, ran, alive in (("v2.1", 2, "yes", "no"), ("v3.3", 5, "no", "yes"), ("_baseline", 7, "", "")):
        d = shared / "overhead/container" / arm / "ref_net" / f"rep{rep}"
        (d / "second.tsv").unlink()
        if ran:
            (d / "second.tsv").write_text(f"ran_before\t{ran}\nalive_at_end\t{alive}\n")
    ratios, left_out = N.costs(str(shared), second=True)
    assert sorted(ratios["container", "v2.1", "ref_net"]) == [1, 3, 4, 5, 6, 8] and sorted(ratios["container", "v3.3", "ref_net"]) == [1, 2, 3, 4, 6, 8]
    assert {(x[1], x[3]): x[4] for x in left_out} == {
        ("v2.1", 2): "the second cgroup ended before the load", ("v3.3", 5): "the second cgroup did not run before the load",
        ("_baseline", 7): "no record of the second cgroup", ("v2.1", 7): "no run without a profiler in this round", ("v3.3", 7): "no run without a profiler in this round"}
    assert N.complete_rounds(N.cost_runs(str(shared), second=True)[0]) == [1, 3, 4, 6, 8]
    N.part_second(str(alone), {"shared": str(shared)})                  # five complete rounds: the place is not used
    assert len(N.OUT.pop("second")) == 1 and "Fewer than 6 complete rounds: this place is not used." in capsys.readouterr().out
    assert len(N.costs(str(shared))[0]["container", "v2.1", "ref_net"]) == 8            # the rule is of D70 only


def test_what_the_load_of_the_second_cgroup_loses(tmp_path, capsys):
    """Against the run of the same round without a profiler: nothing next to C and 3 % next to eBPF. A run whose
    record has no throughput of the second load is left out of this reading only."""
    alone, shared = _two_sets(tmp_path, {"v2.1": 0.99, "v3.3": 0.94})
    for rep in range(1, 9):
        for arm, f in (("_baseline", 1.0), ("v2.1", 1.0), ("v3.3", 0.97)):
            record = shared / "overhead/container" / arm / "ref_net" / f"rep{rep}" / "second.tsv"
            record.write_text(f"ran_before\tyes\nalive_at_end\tyes\nbogo_ops_per_s_real\t{7000 * f * (1 + rep / 100):.3f}\n")
    (shared / "overhead/container/v2.1/ref_net/rep3/second.tsv").write_text("ran_before\tyes\nalive_at_end\tyes\nbogo_ops_per_s_real\tNA\n")
    N.part_second(str(alone), {"shared": str(shared)})
    head, *rows = N.OUT.pop("second")
    assert head[17:] == ("second_rounds", "second_loss_pct", "second_low", "second_high")
    c, e = (next(r for r in rows if r[3] == v) for v in ("v2.1", "v3.3"))
    assert c[17:] == (7, 0.0, 0.0, 0.0) and c[4] == 8                  # the cost of the measured load keeps its eight rounds
    assert e[17] == 8 and e[18] == pytest.approx(3, abs=0.01) and e[19] <= e[18] <= e[20] and e[20] - e[19] < 0.01
    line = next(x for x in capsys.readouterr().out.splitlines() if x.startswith("| Docker | ref_net | eBPF"))
    assert line.endswith("| 8 | 3.0 % | 3.0 to 3.0 |")


def _second_log(base: Path, arm: str, rep: int, done: int, real: float, cpu: float, env: str = "container") -> None:
    """The log of the load of the second cgroup, as stress-ng ends it: what it completed, how long it ran and its CPU time."""
    d = base / "overhead" / env / arm / "ref_net" / f"rep{rep}" / "second"
    d.mkdir()
    (d / "workload.log").write_text(
        "stress-ng: info:  [7] dispatching hogs: 16 cpu\n"
        "stress-ng: metrc: [7] stressor       bogo ops real time  usr time  sys time   bogo ops/s     bogo ops/s\n"
        "stress-ng: metrc: [7]                           (secs)    (secs)    (secs)   (real time) (usr+sys time)\n"
        f"stress-ng: metrc: [7] cpu              {done}     {real:.2f}    {cpu - 0.5:.2f}      0.50      {done / real:.2f}         {done / cpu:.2f}\n"
        "stress-ng: info:  [7] successful run completed in 1 min\n")


def test_how_long_the_second_load_ran_and_what_it_completes_per_second_of_cpu_time(tmp_path, capsys):
    """D74. Next to eBPF the second load runs 2.5 s longer and has more CPU time, so it completes more in all, and yet 2 % less
    per second of CPU time; next to C, the same as without a profiler. A run without the log is out of this reading only."""
    alone, shared = _two_sets(tmp_path, {"v2.1": 0.99, "v3.3": 0.94})
    for rep in range(1, 9):
        for arm, real, cpu, per_cpu in (("_baseline", 64.5, 550.0, 800.0), ("v2.1", 66.0, 574.0, 800.0), ("v3.3", 67.0, 590.0, 784.0)):
            _second_log(shared, arm, rep, round(cpu * per_cpu * (1 + rep / 100)), real, cpu)
    (shared / "overhead/container/v2.1/ref_net/rep4/second/workload.log").write_text("stress-ng: info:  [7] dispatching hogs: 16 cpu\n")
    N.part_second(str(alone), {"shared": str(shared)})
    assert N.OUT.pop("second")[1][4] == 8                                # the cost keeps its eight rounds
    head, *rows = N.OUT.pop("second-time")
    assert head == ("place", "environment", "load", "variant", "rounds", "seconds_without", "seconds_with", "loss_per_cpu_second_pct", "low", "high")
    c, e = (next(r for r in rows if r[3] == v) for v in ("v2.1", "v3.3"))
    assert c[:3] == ("shared", "container", "ref_net") and c[4:7] == (7, 64.5, 66.0) and c[7] == pytest.approx(0, abs=0.01)
    assert e[4:7] == (8, 64.5, 67.0) and e[7] == pytest.approx(2, abs=0.01) and e[8] <= e[7] <= e[9] and e[9] - e[8] < 0.01
    out = capsys.readouterr().out
    assert "D74: defined after the runs were read" in out
    assert next(x for x in out.splitlines() if x.startswith("| Docker | ref_net | eBPF | 8 | 64.5")) == "| Docker | ref_net | eBPF | 8 | 64.5 | 67.0 | 2.0 % | 2.0 to 2.0 |"


def test_runs_without_the_log_of_the_second_load_give_no_number_of_its_time(tmp_path, capsys):
    alone, shared = _two_sets(tmp_path, {"v2.1": 0.99, "v3.3": 0.94})
    N.part_second(str(alone), {"shared": str(shared)})
    N.OUT.pop("second")
    assert N.OUT.pop("second-time")[1:] == []
    assert "| Docker | ref_net | C | 0 | -- | -- | -- | -- |" in capsys.readouterr().out


def _control(tmp_path, costs: dict, rounds: int = 6):
    """The load alone on the day of the second cgroup, with the cost of each variant."""
    control = tmp_path / "control"
    for rep in range(1, rounds + 1):
        for arm, f in (("_baseline", 1.0), *costs.items()):
            _cost(control, arm, rep, f"{900 * (f + NOISE[(rep + 5) % 8] / 2000) * (1 + rep / 40):.3f}")
    return control


def test_the_control_says_whether_the_day_or_the_second_cgroup_explains_a_difference(tmp_path, capsys):
    """D73. In D63 the load alone costs 1 % (C) and 2 % (eBPF); next to the second cgroup, 6 % under both. On the day of
    the second cgroup, the load alone costs 6 % under C, which is then the day, and 2 % under eBPF, which is the second cgroup."""
    alone, shared = _two_sets(tmp_path, {"v2.1": 0.94, "v3.3": 0.94})
    control = _control(tmp_path, {"v2.1": 0.94, "v3.3": 0.98})
    N.part_control(str(alone), str(control), {"shared": str(shared)})
    head, *rows = N.OUT.pop("second-control")
    assert head[:4] == ("environment", "load", "variant", "rounds") and head[-1] == "explains" and len(rows) == 2
    c, e = (next(r for r in rows if r[2] == v) for v in ("v2.1", "v3.3"))
    assert c[:2] == ("container", "ref_net") and c[3] == 6 and c[4] == pytest.approx(6, abs=0.1) and c[7] == pytest.approx(1, abs=0.1)
    assert c[8] == pytest.approx(5, abs=0.15) and c[9] > 4 and (c[11], c[12]) == ("differs", "shared")
    assert c[13] == pytest.approx(6, abs=0.1) and c[15] < 0 < c[16] and c[17:] == ("not shown to differ", "the day")
    assert e[4] == pytest.approx(2, abs=0.1) and e[9] < 0 < e[10] and e[11] == "not shown to differ"
    assert e[14] == pytest.approx(4, abs=0.15) and e[15] > 3 and e[17:] == ("differs", "the second cgroup")
    out = capsys.readouterr().out
    assert "The control of D73" in out and "Complete rounds: 6" in out and "Left out: 0." in out
    assert next(x for x in out.splitlines() if x.startswith("| Docker | ref_net | eBPF | 6 |")).endswith("| differs | the second cgroup |")


@pytest.mark.parametrize("cost, explains", [({"v2.1": 0.965, "v3.3": 0.965}, "not separated"), ({"v2.1": 0.99, "v3.3": 0.99}, "the second cgroup")])
def test_a_control_between_the_two_separates_nothing(tmp_path, cost, explains):
    """D63: 1 % alone; next to the second cgroup: 6 %. A control at 3.5 % differs from both, so nothing is separated."""
    alone, shared = _two_sets(tmp_path, {"v2.1": 0.94, "v3.3": 0.94})
    for rep in range(1, 13):                                             # the same cost alone under both variants
        (alone / "overhead/container/v3.3/ref_net" / f"rep{rep}" / "throughput.tsv").write_text(
            (alone / "overhead/container/v2.1/ref_net" / f"rep{rep}" / "throughput.tsv").read_text())
    N.part_control(str(alone), str(_control(tmp_path, cost)), {"shared": str(shared)})
    assert [r[-1] for r in N.OUT.pop("second-control")[1:]] == [explains] * 2


def test_a_control_with_too_few_rounds_is_not_used(tmp_path, capsys):
    alone, shared = _two_sets(tmp_path, {"v2.1": 0.94, "v3.3": 0.94})
    N.part_control(str(alone), str(_control(tmp_path, {"v2.1": 0.94, "v3.3": 0.98}, rounds=5)), {"shared": str(shared)})
    assert N.OUT.pop("second-control")[1:] == [] and "Fewer than 6 complete rounds: the control is not used." in capsys.readouterr().out


def test_the_control_is_an_option_of_the_second_cgroup(tmp_path, monkeypatch, capsys):
    alone, shared = _two_sets(tmp_path, {"v2.1": 0.94, "v3.3": 0.94})
    control = _control(tmp_path, {"v2.1": 0.94, "v3.3": 0.98})
    monkeypatch.setattr("sys.argv", ["analyze-neighbors.py", "--cost", str(alone), "--second-shared", str(shared), "--second-control", str(control),
                                     "--only", "second", "--tsv", str(tmp_path / "tsv")])
    N.main()
    assert "The control of D73" in capsys.readouterr().out
    lines = (tmp_path / "tsv/second-control.tsv").read_text().splitlines()
    assert len(lines) == 3 and lines[0].split("\t")[-1] == "explains" and lines[1].split("\t")[-1] == "the day"
    for name in ("second", "second-time", "second-control"):
        N.OUT.pop(name)


def test_too_few_rounds_of_the_second_load_give_no_number(tmp_path):
    alone, shared = _two_sets(tmp_path, {"v2.1": 0.99, "v3.3": 0.94})
    for rep in range(1, 4):
        (shared / "overhead/container/_baseline/ref_net" / f"rep{rep}" / "second.tsv").write_text("ran_before\tyes\nalive_at_end\tyes\nbogo_ops_per_s_real\tNA\n")
    N.part_second(str(alone), {"shared": str(shared)})
    rows = N.OUT.pop("second")[1:]
    assert [r[17:] for r in rows] == [(5, None, None, None)] * 2 and all(r[15] in ("differs", "not shown to differ") for r in rows)


def test_the_difference_of_two_medians_resamples_each_set_by_itself():
    rng = N.np.random.default_rng(1)
    a, b = N.np.array([1.0, 1.2, 0.8, 1.1, 0.9, 1.0]), N.np.array([1.0, 1.1, 0.9, 1.2, 0.8, 1.0, 1.05, 0.95, 1.0, 1.1, 0.9, 1.0])
    d, lo, hi = N.difference(a, b, rng)
    assert d == pytest.approx(0) and lo < 0 < hi
    d, lo, hi = N.difference(a + 2, b, rng)
    assert d == pytest.approx(2) and 1.5 < lo < 2 < hi < 2.5
    d, lo, hi = N.difference(N.np.full(6, 3.0), N.np.full(12, 1.0), rng)       # nothing varies: the interval is the difference
    assert (d, lo, hi) == (2, 2, 2)


def test_the_second_cgroup_needs_the_runs_of_the_load_alone(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr("sys.argv", ["analyze-neighbors.py", "--second-shared", str(tmp_path)])
    with pytest.raises(SystemExit):
        N.main()
    assert "need --cost" in capsys.readouterr().err


@pytest.mark.parametrize("name", ["vm", "bare", "cost", "second-shared", "second-apart"])
def test_a_directory_that_is_not_there_is_an_error(tmp_path, monkeypatch, capsys, name):
    """Without it, a wrong path gives empty tables and the exit code of a good run."""
    monkeypatch.setattr("sys.argv", ["analyze-neighbors.py", "--cost", str(tmp_path), f"--{name}", str(tmp_path / "nothing")])
    with pytest.raises(SystemExit) as end:
        N.main()
    assert end.value.code == 2
    assert f"--{name}: not a directory: {tmp_path / 'nothing'}" in capsys.readouterr().err


def test_a_set_with_the_neighbors_of_d78_has_the_cells_that_it_ran(tmp_path, monkeypatch, capsys):
    """D78: five victims next to the idle VM, the disk neighbor and the network neighbor. The tables have these three
    columns and the rounds count over these cells; a set of D63 keeps the six neighbors of its design."""
    monkeypatch.setattr(N, "NEIGHBORS", dict(N.NEIGHBORS))
    monkeypatch.setattr(N, "LOADED", list(N.LOADED))
    before = dict(N.NEIGHBORS)
    old = tmp_path / "d63"
    for nb in ("idle", "membw3"):
        for r in range(1, 7):
            _run(old, "app01_ml_llc", nb, r, 100)
    N.design(N.read(str(old), 5)[0])
    assert N.NEIGHBORS == before and N.LOADED == ["cpu", "membw1", "membw3", "app05_membw"]
    new = tmp_path / "d78"
    for variant in N.VARIANTS:
        for victim in N.VICTIMS:
            for nb, ops, psp in (("idle", 100, 10), ("app13_disk", 99, 10), ("app11_net", 70, 40)):
                for r in range(1, 7):
                    _run(new, victim, nb, r, ops + NOISE[r], variant=variant, psp=psp + NOISE[r])
    runs, out = N.read(str(new), 5)
    N.design(runs)
    assert list(N.NEIGHBORS) == ["idle", "app13_disk", "app11_net"] and N.LOADED == ["app13_disk", "app11_net"]
    N.part_runs(runs, out, "vm", 5)
    assert "Rounds with every one of the 30 cells: 6. Cells without any run: 0." in capsys.readouterr().out
    lost = N.losses(runs)
    assert lost["vm-guest", "v3.3", "app10_search", "app11_net"][3] == "degraded"
    assert lost["vm-guest", "v3.3", "app10_search", "app13_disk"][3] != "degraded"


def test_a_rate_that_falls_with_the_throughput_does_not_respond_per_operation(tmp_path, capsys):
    """D79. Next to `membw3` the victim completes 40 % less. `psp` falls by the same 40 %: per operation it is what it
    was. `membw_est` stays per second, so each operation moves more. Next to `cpu` the victim loses nothing and `psp`
    rises: per second and per operation. Next to `membw1` it loses 20 % and `psp` stays: only per operation."""
    for nb, ops, psp, bw in (("idle", 100, 50, 300), ("membw3", 60, 30, 300), ("cpu", 100, 80, 300), ("membw1", 80, 50, 300)):
        for r in range(1, 9):
            k = 1 + NOISE[r - 1] / 100
            _run(tmp_path, "app01_ml_llc", nb, r, ops * k, psp=psp * k * (1 + NOISE[(r + 3) % 8] / 200), membw_est=bw * (1 + NOISE[(r + 5) % 8] / 200))
    runs = N.read(str(tmp_path), 5)[0]
    by_op = N.per_operation(runs)
    key = ("vm-guest", "v3.3", "app01_ml_llc", "membw3")
    assert N.values(by_op, key, "psp")[0] == pytest.approx(N.values(runs, key, "psp")[0] / N.values(runs, key, "ops")[0])
    assert N.values(by_op, key, "llcmr") == N.values(runs, key, "llcmr")                   # only the rates change
    seen = N.rate_readings(runs)
    assert seen[(*key, "psp")][0] == "degraded" and seen[(*key, "psp")][5] == "follows the throughput"
    assert seen[(*key, "psp")][1] == pytest.approx(-0.4, abs=0.02) and abs(seen[(*key, "psp")][3]) < 0.02
    assert seen[(*key, "membw_est")][5] == "only per operation" and seen[(*key, "membw_est")][3] == pytest.approx(1 / 0.6 - 1, abs=0.03)
    cpu = ("vm-guest", "v3.3", "app01_ml_llc", "cpu")
    assert seen[(*cpu, "psp")][0] == "not degraded" and seen[(*cpu, "psp")][5] == "beyond the throughput"
    assert seen[("vm-guest", "v3.3", "app01_ml_llc", "membw1", "psp")][5] == "only per operation"
    N.part_per_operation(runs)
    out = capsys.readouterr().out
    assert "| VM | eBPF | `psp` | degraded | 2 | 1 | 1 | 1 | 0 | 1 |" in out
    assert "| VM | eBPF | `psp` | not degraded | 1 | 1 | 1 | 0 | 1 | 0 |" in out
    assert dict(N.OUT)["per_operation"][0][-1] == "reading"
    # D80: the fall of `psp` next to `membw3` is what the throughput alone gives; its rise next to `cpu` is not
    way = lambda x: N.direction(x[6], x[2], x[7], x[4])       # the sign is that of Cliff's delta: a baseline may have a median of zero
    assert way(seen[(*key, "psp")]) == "as the throughput allows"
    assert way(seen[(*cpu, "psp")]) == "more per second"
    assert N.direction(-0.5, 0.001, -0.2, 0.001) == "fewer per operation" and N.direction(0.1, 0.5, 0.1, 0.5) is None
    assert "| VM | eBPF | `psp` | degraded | 2 | 0 | 0 | 2 | 0 |" in out
    assert "| VM | eBPF | `psp` | not degraded | 1 | 1 | 0 | 0 | 0 |" in out
