"""The JSA graphical abstract: which metrics a deployment keeps, and a page that fits (D61)."""
from __future__ import annotations

import importlib.util
import sys
from pathlib import Path

import pytest

PLOT = Path(__file__).resolve().parents[1]
OK = {"llcocc": 1.0, "cpu": 1.0}


@pytest.fixture(scope="module")
def ga():
    sys.path.insert(0, str(PLOT))
    spec = importlib.util.spec_from_file_location("ga", PLOT / "plot-graphical-abstract-jsa.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def test_an_estimate_in_place_of_the_metric_is_a_loss(ga):
    cells = {"bare": {"v2.1": [OK], "v3.3": [OK]},
             "vm-guest": {"v2.1": [OK], "v3.3": [{"cpu": 1.0}]}}
    status = {("vm-guest", "v2.1"): {"llcocc": "PROXY"}}
    kept = ga.kept_metrics(cells, status, ["vm-guest"], ["v2.1", "v3.3"], ["llcocc", "cpu"])
    assert kept == {"llcocc": False, "cpu": True}


def test_an_estimate_that_bare_metal_has_too_is_no_loss(ga):
    cells = {"bare": {"v3.3": [{"nets": 1.0}]}, "vm-guest": {"v3.3": [{"nets": 1.0}]}}
    status = {(e, "v3.3"): {"nets": "PROXY"} for e in cells}
    assert ga.kept_metrics(cells, status, ["vm-guest"], ["v3.3"], ["nets"]) == {"nets": True}


def test_a_metric_of_one_variant_is_judged_by_that_variant(ga):
    one = {"v2.1": [{"cpu": 1.0}], "v3.3": [{"cpu": 1.0, "idle_preempt": 1.0}]}
    kept = ga.kept_metrics({"bare": one, "vm-guest": one}, {}, ["vm-guest"], ["v2.1", "v3.3"],
                           ["idle_preempt"])
    assert kept == {"idle_preempt": True}


def test_a_metric_that_nobody_reads_stops_the_script(ga):
    with pytest.raises(SystemExit):
        ga.kept_metrics({"bare": {"v2.1": [OK]}}, {}, ["bare"], ["v2.1"], ["mbw"])


def test_every_text_stays_on_the_page_and_in_its_column(ga):
    ga.style.apply()
    if not ga.use_font():
        pytest.skip("needs Arial or Liberation Sans")
    metrics = [m for _f, _c, ms in ga.FAMILIES for m in ms]
    fig = ga.plt.figure(figsize=(ga.WIDTH_PT / 72, ga.HEIGHT_PT / 72), dpi=100)
    ga.draw(fig, [dict.fromkeys(metrics, True)] * len(ga.COLUMNS))
    r = fig.canvas.get_renderer()
    ax = fig.axes[0]
    boxes = {t: t.get_window_extent(r).transformed(ax.transData.inverted()) for t in ax.texts}
    assert all(b.x0 >= 2 and b.x1 <= ga.WIDTH_PT - 2 and b.y0 >= 3 and b.y1 <= ga.HEIGHT_PT
               for b in boxes.values())
    for name, _sub, _envs, finding, x, w in ga.COLUMNS:
        for t, b in boxes.items():
            if t.get_text() in (name, finding):
                assert b.x0 >= x - 3.5 and b.x1 <= x + w + 3.5, t.get_text()
    left = sorted((b for b in boxes.values() if b.x1 < 48), key=lambda b: b.y0)
    assert len(left) == 4 and all(a.y1 < b.y0 for a, b in zip(left, left[1:]))
    assert min(t.get_fontsize() for t in ax.texts) >= 6.9
    ga.plt.close(fig)
