"""A metric in provenance/unmeasured-metrics.tsv has no value in the listed runs.

v2.1 before v0.2.1 put no task of an Incus container in its resctrl group, so
its mbw and llcocc read 0 without having been measured (DECISIONS-container.md
C38, F2 in Incus). The analysis takes them as unavailable and keeps the other
metrics of the run; INTP_UNMEASURED_RAW=1 keeps the archived readings.
"""
from __future__ import annotations

import importlib.util
import json
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
NAMES = ["netp", "nets", "blk", "mbw", "llcmr", "llcocc", "cpu"]
LISTED = {"env": "container-lxc", "variant": "v2.1", "start_iso": "2026-06-13T07:00:00+02:00"}


def _load(relpath: str):
    path = REPO / relpath
    sys.path.insert(0, str(path.parent))
    try:
        name = path.stem.replace("-", "_")
        spec = importlib.util.spec_from_file_location(name, path)
        mod = importlib.util.module_from_spec(spec)
        sys.modules[name] = mod
        spec.loader.exec_module(mod)
    finally:
        sys.path.pop(0)
    return mod


def _run(root: Path, meta: dict, llcocc: int = 0, mbw: int = 0) -> Path:
    rep = root / meta["env"] / meta["variant"] / "solo" / "app01_ml_llc" / "rep1"
    rep.mkdir(parents=True)
    (rep / "run.json").write_text(json.dumps(
        {"stage": "solo", "workload": "app01_ml_llc", "rep": 1, **meta}))
    rows = "".join(f"{1781320000 + i}\t0\t0\t0\t{mbw}\t7\t{llcocc}\t18\n" for i in range(5))
    (rep / "portable.tsv").write_text(
        "# variant=v2.1 scope=cgroup=/sys/fs/cgroup/lxc.payload.x\n"
        "# v2 backends: netp=sysfs mbw=resctrl_mbm llcmr=cgroup llcocc=resctrl cpu=cgroup\n"
        + "\t".join(NAMES) + "\n" + rows)
    return rep


@pytest.fixture(autouse=True)
def _default_env(monkeypatch):
    for name in ("INTP_UNMEASURED_RAW", "INTP_ALL_RUNS"):
        monkeypatch.delenv(name, raising=False)


def test_listed_metrics_have_no_value_and_the_others_stay(tmp_path):
    M = _load("bench/intp_metrics.py")
    rep = _run(tmp_path, LISTED)
    s = M.rep_summary(str(rep))
    assert (s["mbw"], s["llcocc"]) == (None, None)
    assert (s["avail_mbw"], s["avail_llcocc"]) == (0, 0)
    assert (s["llcmr"], s["cpu"], s["avail_cpu"]) == (7, 18, 1)
    st = M.parse_backend_status(str(rep / "portable.tsv"))
    assert (st["mbw"], st["llcocc"], st["llcmr"]) == ("UNAVAILABLE", "UNAVAILABLE", "OK")


def test_raw_keeps_the_archived_readings(tmp_path, monkeypatch):
    monkeypatch.setenv("INTP_UNMEASURED_RAW", "1")
    M = _load("bench/intp_metrics.py")
    rep = _run(tmp_path, LISTED)
    s = M.rep_summary(str(rep))
    assert (s["mbw"], s["llcocc"]) == (0, 0)
    assert M.parse_backend_status(str(rep / "portable.tsv"))["llcocc"] == "OK"


@pytest.mark.parametrize("change", [
    {"variant": "v3.3"},
    {"env": "container"},
    {"start_iso": "2026-06-13T10:00:00+02:00"},
    {"start_iso": ""},
])
def test_other_runs_keep_their_readings(tmp_path, change):
    M = _load("bench/intp_metrics.py")
    rep = _run(tmp_path, {**LISTED, **change}, llcocc=79, mbw=4)
    s = M.rep_summary(str(rep))
    assert s["llcocc"] == 79 and s["mbw"] is not None


def test_readers_that_open_captures_leave_them_out(tmp_path):
    rep = _run(tmp_path, LISTED)
    for script in ("bench/plot/plot-fig2-3-4-6-8-jsa.py", "bench/plot/plot-p2-15metric.py"):
        cols = _load(script).load_capture(rep / "portable.tsv")
        assert "mbw" not in cols and "llcocc" not in cols and cols["cpu"] == 18


def test_the_graphical_abstract_leaves_them_out():
    """Incus has no mbw of v2.1, and the containers still have the metric."""
    abstract = _load("bench/plot/plot-graphical-abstract-jsa.py")
    cells = {"container": {"v2.1": [{"mbw": 4.0}]}, "container-lxc": {"v2.1": [{"cpu": 18.0}]}}
    pool = cells, {}, list(cells), ["v2.1"], "mbw"
    assert abstract.metric_state(*pool, {("container-lxc", "v2.1", "mbw")}) == abstract.AVAILABLE
    with pytest.raises(SystemExit):
        abstract.metric_state(*pool)


@pytest.mark.parametrize("meta, llcocc, rc", [
    (LISTED, 0, 0),
    (LISTED, 79, 1),                                               # listed, but measured
    ({**LISTED, "start_iso": "2026-06-14T07:00:00+02:00"}, 0, 1),  # empty, but not listed
    ({**LISTED, "start_iso": "2026-06-14T07:00:00+02:00"}, 79, 0),
])
def test_the_table_is_checked_against_the_data(tmp_path, meta, llcocc, rc):
    _run(tmp_path, meta, llcocc=llcocc)
    r = subprocess.run([sys.executable, str(REPO / "bench/check-excluded-runs.py"),
                        str(tmp_path), "--allow-missing"], capture_output=True, text=True)
    assert r.returncode == rc, r.stdout + r.stderr
