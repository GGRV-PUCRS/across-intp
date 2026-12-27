#!/usr/bin/env python3
# Tests for the availability figure of the JSA supplement (DECISIONS.md D54).
#
# The figure must show all fifteen metrics, the seven original ones first, and
# its legend must have the marks of its panels.
#
# Run:  python3 -m unittest bench/plot/tests/test_jsa_availability.py

from __future__ import annotations

import importlib.util
import sys
import unittest
from pathlib import Path
from unittest import mock

PLOT = Path(__file__).resolve().parent.parent
SCRIPT = PLOT / "plot-fig2-3-4-6-8-jsa.py"
METRICS = ["netp", "nets", "blk", "mbw", "llcmr", "llcocc", "cpu",
           "schedlat", "psi_mem", "membw_est", "psi_io", "schedthr", "steal", "psp", "idle_preempt"]


def load():
    sys.path.insert(0, str(PLOT))
    spec = importlib.util.spec_from_file_location("jsa_figures", SCRIPT)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class AvailabilityTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.mod = load()
        every = dict.fromkeys(METRICS, 1.0)
        # An estimate and a missing metric, both among the original ones.
        guest = {m: v for m, v in every.items() if m != "mbw"}
        cells = {("bare", "v3.3", "app01"): [every], ("vm-guest", "v3.3", "app01"): [guest]}
        status = {("bare", "v3.3"): {"nets": "PROXY"}}
        with mock.patch.object(cls.mod.style, "save", return_value=(1, 1)) as save:
            cls.mod.fig_availability(cells, Path("."), status)
        cls.fig = save.call_args.args[0]

    def test_the_fifteen_metrics_are_there(self) -> None:
        shown = [t.get_text() for t in self.fig.axes[0].get_xticklabels()]
        self.assertEqual(shown, METRICS)

    def test_the_legend_has_the_marks_of_the_panel(self) -> None:
        def marks(patches):
            return {(p.get_facecolor(), p.get_hatch(), p.get_edgecolor()) for p in patches}

        self.assertEqual(marks(self.fig.legends[0].get_patches()), marks(self.fig.axes[0].patches))


if __name__ == "__main__":
    unittest.main()
