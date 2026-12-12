"""Every reader of profiler.tsv must decode every variant's format the same way.

The fixtures hold real rows from the SBAC-PAD 2026 tree, one file per format:

  v0.2  header with ts, 8 fields, zero-padded values
  v1.1  header with ts, 9 fields (v1.1 leaks its internal time_ms after ts)
  v2    header without ts, 8 fields (the harness prepends ts to data rows only)
  v3.2  header without ts, 8 fields, extra comment lines, '--' placeholders
"""
from __future__ import annotations

import importlib.util
import math
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
FIXTURES = Path(__file__).resolve().parent / "fixtures"
METRICS = ("netp", "nets", "blk", "mbw", "llcmr", "llcocc", "cpu")


def _row(*vals):
    return dict(zip(METRICS, vals))


EXPECTED = {
    "v0.2": [_row(0, 0, 0, 26, 99, 96, 24), _row(0, 0, 0, 26, 99, 86, 25)],
    "v1.1": [_row(0, 0, 0, 30, 93, 95, 34), _row(0, 0, 0, 30, 99, 95, 25)],
    "v2": [_row(0, 0, 0, 21, 97, 94, 25), _row(0, 0, 0, 20, 97, 96, 25)],
    "v3.2": [_row(0, 0, 0, 0, 96, 98, 1), _row(None, 0, 12, 57, 96, 98, 3)],
}
FORMATS = sorted(EXPECTED)


def _load(relpath: str):
    path = REPO / relpath
    sys.path.insert(0, str(path.parent))
    try:
        name = path.stem.replace("-", "_")
        spec = importlib.util.spec_from_file_location(name, path)
        mod = importlib.util.module_from_spec(spec)
        sys.modules[name] = mod  # dataclasses look the module up here
        spec.loader.exec_module(mod)
    finally:
        sys.path.pop(0)
    return mod


def _same(got, want):
    if want is None:
        return got is None or (isinstance(got, float) and math.isnan(got))
    return got is not None and not (isinstance(got, float) and math.isnan(got)) and float(got) == want


def _assert_rows(got_rows, want_rows):
    assert len(got_rows) == len(want_rows)
    for got, want in zip(got_rows, want_rows):
        bad = {m: (got.get(m), want[m]) for m in METRICS if not _same(got.get(m), want[m])}
        assert not bad, f"metric (got, expected): {bad}"


def _df_rows(df):
    return [{m: row[m] for m in METRICS} for _, row in df.iterrows()]


@pytest.mark.parametrize("fmt", FORMATS)
@pytest.mark.parametrize("script", ["bench/plot/plot-intp-bench.py", "bench/plot/plot-hibench.py"])
def test_dataframe_loaders(script, fmt):
    mod = _load(script)
    _assert_rows(_df_rows(mod.load_profiler_tsv(FIXTURES / f"{fmt}.tsv")), EXPECTED[fmt])


@pytest.mark.parametrize("fmt", FORMATS)
def test_meyer_converter(fmt):
    mod = _load("bench/convert-profiler-to-meyer.py")
    src = FIXTURES / f"{fmt}.tsv"
    header, rows = None, []
    for n, line in enumerate(src.read_text().splitlines(), 1):
        if line.startswith(("ts", "netp")):
            header = line.split("\t")
        vals = mod.parse_metric_row(line, n, src, header)
        if vals is not None:
            rows.append(dict(zip(METRICS, vals)))
    # The converter maps '--' (source unavailable) to 0 by design.
    want = [{m: (0 if v is None else v) for m, v in r.items()} for r in EXPECTED[fmt]]
    _assert_rows(rows, want)


# intp_metrics.parse_capture (JSA aggregates) only recognises a header that
# starts with 'netp'; v0.2/v1.1 headers start with 'ts', so it returns no rows.
# Latent: the JSA campaigns use v2.1/v3.3 only.
@pytest.mark.parametrize("fmt", [
    pytest.param(f, marks=pytest.mark.xfail(strict=True, reason="header starting with ts is not recognised"))
    if f in ("v0.2", "v1.1") else f
    for f in FORMATS
])
def test_intp_metrics_parse_capture(fmt):
    mod = _load("bench/intp_metrics.py")
    # parse_capture drops the first (warm-up) sample by design.
    _assert_rows(mod.parse_capture(FIXTURES / f"{fmt}.tsv"), EXPECTED[fmt][1:])


# plot-aux-rerun.py maps columns by header name with csv.DictReader, so rows
# with one more field than the header shift every metric by one column.
# Latent: the aux reruns it plots carry a header that matches their rows.
@pytest.mark.parametrize("fmt", [
    pytest.param(f, marks=pytest.mark.xfail(strict=True, reason="header/row field-count mismatch shifts columns"))
    if f in ("v1.1", "v2", "v3.2") else f
    for f in FORMATS
])
def test_aux_rerun_reader(fmt):
    mod = _load("bench/plot/plot-aux-rerun.py")
    cols = mod.read_profiler_tsv(FIXTURES / f"{fmt}.tsv")
    rows = [dict(zip(METRICS, vals)) for vals in zip(*(cols[m] for m in METRICS))]
    _assert_rows(rows, EXPECTED[fmt])
