#!/usr/bin/env python3
# Tests for the marks of the colocation figures.
#
# A filled marker says that at least half of the victims change significantly.
# The analysis (bench/analyze-cross-deployment.py --w5) writes "n.s." for a
# change that is not significant and "n/a" where no test is possible, and none
# of the two may count.
#
# Run:  python3 -m unittest bench/plot/tests/test_colocation_marks.py

from __future__ import annotations

import importlib.util
import sys
import tempfile
import unittest
from pathlib import Path

PLOT = Path(__file__).resolve().parent.parent
SCRIPTS = ("jsa-fig-w5.py", "plot-fig11-fig12-jsa.py", "plot-w5-victim-delta.py")
MARKS = ("***", "n.s.", "n/a", "**", "n/a")     # one per victim, two significant


def load(name: str):
    sys.path.insert(0, str(PLOT))
    spec = importlib.util.spec_from_file_location(name.replace("-", "_")[:-3], PLOT / name)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class ColocationMarksTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = tempfile.TemporaryDirectory(prefix="colocation-marks-")
        cls.tsv = Path(cls.tmp.name) / "w5.tsv"
        rows = ["variant\tenv\tpair\tmetric\tcliffs_delta\tsignif"]
        rows += [f"v2.1\tbare\tvictim{i}\tschedlat\t0.5\t{m}" for i, m in enumerate(MARKS)]
        cls.tsv.write_text("\n".join(rows) + "\n")

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def test_only_significant_changes_count(self) -> None:
        for name in SCRIPTS:
            with self.subTest(script=name):
                mod = load(name)
                cells = mod.load(self.tsv)[0]
                self.assertEqual(mod.agg(cells, "bare", "v2.1", "schedlat")[1], 0.4)

    def test_every_metric_has_one_group(self) -> None:
        for name in SCRIPTS:
            with self.subTest(script=name):
                mod = load(name)
                self.assertEqual(mod.CANON | mod.PORTABLE, set(mod.ORDER))
                self.assertFalse(mod.CANON & mod.PORTABLE)


if __name__ == "__main__":
    unittest.main()
