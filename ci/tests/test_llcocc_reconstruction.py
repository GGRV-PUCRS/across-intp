"""An llcocc that came from the miss-ratio proxy is rebuilt from the row's llcmr.

Up to v0.2.4 the proxy of v2 and v2.1 read a window of microseconds
(DECISIONS.md D29). The fixed proxy repeats the sample's llcmr, clamped to
[0, 99], so every reader of captures rebuilds that value from the archived row
(D31); INTP_LLCOCC_RAW=1 keeps the archived reading.

The fixture holds the first rows of a v2.1 capture taken inside the KVM guest
(JSA archive, final/01-tier-a-cross-deployment/vm-guest/v2.1/solo/
app05_streaming/rep1/portable.tsv). Its header declares
llcocc=proxy_from_miss_ratio, and its rows have no leading timestamp.
"""
from __future__ import annotations

import csv
import importlib.util
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
FIXTURES = Path(__file__).resolve().parent / "fixtures"
PROXY = FIXTURES / "v2.1-guest-proxy.tsv"
NATIVE = FIXTURES / "v2.tsv"            # llcocc=resctrl

# (llcmr, archived llcocc) of the fixture's six rows, the warm-up row first.
ROWS = [(89, 89), (89, 93), (89, 89), (89, 86), (89, 92), (87, 90)]
LLCMR = [m for m, _ in ROWS]
ARCHIVED = [o for _, o in ROWS]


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


@pytest.fixture
def raw(monkeypatch):
    monkeypatch.setenv("INTP_LLCOCC_RAW", "1")


@pytest.fixture(autouse=True)
def _default_env(monkeypatch):
    monkeypatch.delenv("INTP_LLCOCC_RAW", raising=False)


def test_fixed_proxy_value():
    M = _load("bench/intp_metrics.py")
    assert M.llcocc_from_llcmr(42.5) == 42.5
    assert M.llcocc_from_llcmr(99.6) == 99.0
    assert M.llcocc_from_llcmr(100) == 99.0
    assert M.llcocc_from_llcmr(-1) == 0.0
    assert M.llcocc_from_llcmr(None) is None
    assert M.llcocc_from_llcmr(float("nan")) is None


def test_parse_capture_rebuilds_the_proxy():
    M = _load("bench/intp_metrics.py")
    assert M.llcocc_is_reconstructed(PROXY)
    rows = M.parse_capture(PROXY)            # warm-up row dropped
    assert [r["llcmr"] for r in rows] == LLCMR[1:]
    assert [r["llcocc"] for r in rows] == LLCMR[1:]
    assert all(r["cpu"] == 75 and r["mbw"] is None for r in rows)


def test_parse_capture_raw_keeps_the_archive(raw):
    M = _load("bench/intp_metrics.py")
    assert not M.llcocc_is_reconstructed(PROXY)
    assert [r["llcocc"] for r in M.parse_capture(PROXY)] == ARCHIVED[1:]


def test_native_backend_is_not_rebuilt():
    M = _load("bench/intp_metrics.py")
    assert not M.llcocc_is_reconstructed(NATIVE)
    rows = M.parse_capture(NATIVE)
    assert any(r["llcocc"] != r["llcmr"] for r in rows)


@pytest.mark.parametrize("script", ["bench/plot/plot-fig2-3-4-6-8-jsa.py",
                                    "bench/plot/plot-p2-15metric.py"])
def test_figure_loaders(script, monkeypatch):
    mod = _load(script)
    assert mod.load_capture(PROXY)["llcocc"] == 89
    monkeypatch.setenv("INTP_LLCOCC_RAW", "1")
    assert mod.load_capture(PROXY)["llcocc"] == 89.5


def test_trainset_reader(monkeypatch):
    mod = _load("bench/iada/scripts/campaign-to-trainsets.py")
    assert [r["llcocc"] for r in mod.parse_portable(str(PROXY))] == LLCMR
    monkeypatch.setenv("INTP_LLCOCC_RAW", "1")
    assert [r["llcocc"] for r in mod.parse_portable(str(PROXY))] == ARCHIVED


def test_meyer_converter(tmp_path, monkeypatch):
    mod = _load("bench/convert-profiler-to-meyer.py")
    src = tmp_path / "vm-guest" / "v2.1" / "solo" / "app05_streaming" / "rep1" / "portable.tsv"
    src.parent.mkdir(parents=True)
    shutil.copy(PROXY, src)
    llcocc = mod.METRICS.index("llcocc")

    def converted():
        out = mod.convert_one(src, None, force=True, dry_run=False).output
        return [int(r[llcocc]) for r in csv.reader(out.open(), delimiter=";")]

    assert converted() == LLCMR
    monkeypatch.setenv("INTP_LLCOCC_RAW", "1")
    assert converted() == ARCHIVED


def _aggregate(tmp_path, env=None):
    cap = tmp_path / "camp" / "vm-guest" / "v2.1" / "solo" / "app05_streaming" / "rep1" / "portable.tsv"
    cap.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy(PROXY, cap)
    out = tmp_path / "aggregate-means.tsv"
    subprocess.run([sys.executable, str(REPO / "bench/plot/make-aggregate-means.py"),
                    str(tmp_path / "camp"), "--out", str(out)],
                   check=True, env=env, capture_output=True)
    (row,) = csv.DictReader(out.open(), delimiter="\t")
    return row


def test_aggregate_means(tmp_path):
    import os
    env = {k: v for k, v in os.environ.items() if k != "INTP_LLCOCC_RAW"}
    row = _aggregate(tmp_path, env)
    assert float(row["llcocc"]) == float(row["llcmr"]) == pytest.approx(sum(LLCMR) / 6, abs=1e-3)
    row = _aggregate(tmp_path, dict(env, INTP_LLCOCC_RAW="1"))
    assert float(row["llcocc"]) == pytest.approx(sum(ARCHIVED) / 6, abs=1e-3)
