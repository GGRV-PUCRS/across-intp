"""plot-validity-figures.py (DECISIONS.md D62): what its figures take from the tables."""
from __future__ import annotations

import importlib.util
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

PLOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(PLOT))
spec = importlib.util.spec_from_file_location("validity_figures", PLOT / "plot-validity-figures.py")
P = importlib.util.module_from_spec(spec)
spec.loader.exec_module(P)

HEADER = "env\tvariant\tworkload\tmetric\tclass\tinterval_s\tcadence_tag\tmedian\tdref"


class Intervals(unittest.TestCase):
    def deviations(self, *lines: str, start: float = 0.0):
        with TemporaryDirectory() as d:
            f = Path(d) / "cadence.tsv"
            f.write_text("\n".join([HEADER, *lines]) + "\n")
            return P.deviations(f, start)

    def test_the_largest_deviation_keeps_its_sign(self):
        dev = self.deviations(*(f"bare\tv2.1\tapp05_streaming\tpsp\tdescriptive\t{i}\tx\t{v}\t" for i, v in ((0.1, 100), (1, 120), (5, 40))))
        self.assertEqual(dev, {("app05_streaming", "bare", "v2.1", "psp"): -60.0})

    def test_from_a_longer_interval_on(self):
        lines = [f"bare\tv2.1\tapp05_streaming\tpsp\tdescriptive\t{i}\tx\t{v}\t" for i, v in ((0.1, 100), (1, 50), (2, 48), (5, 46))]
        self.assertAlmostEqual(self.deviations(*lines)[("app05_streaming", "bare", "v2.1", "psp")], -54)
        self.assertAlmostEqual(self.deviations(*lines, start=1.0)[("app05_streaming", "bare", "v2.1", "psp")], -8)

    def test_environments_stay_apart(self):
        dev = self.deviations(*(f"{e}\tv3.3\tapp05_streaming\tcpu\tabsolute\t{i}\tx\t{v}\t"
                                for e, a, b in (("bare", 25, 25), ("vm-guest", 6, 69)) for i, v in ((0.1, a), (5, b))))
        self.assertEqual(dev["app05_streaming", "bare", "v3.3", "cpu"], 0)
        self.assertAlmostEqual(dev["app05_streaming", "vm-guest", "v3.3", "cpu"], 1050)

    def test_metrics_near_zero_are_left_out(self):
        self.assertEqual(self.deviations("bare\tv2.1\tapp05_streaming\tblk\tdescriptive\t0.1\tx\t1\t"), {})


class Levels(unittest.TestCase):
    def test_every_metric_has_a_level(self):
        for m in P.METRICS:
            self.assertIn(P.V.M.CLAIM_CLASS[m].split("(")[0], P.LEVEL)
        self.assertEqual(sorted(P.METRICS), sorted(P.V.M.METRICS_ALL))


class Neighbors(unittest.TestCase):
    """plot-neighbors.py (D63) draws what analyze-neighbors.py writes, also when cells are missing."""

    def test_it_draws(self):
        spec = importlib.util.spec_from_file_location("neighbors", PLOT / "plot-neighbors.py")
        n = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(n)
        loss = [dict(environment="vm-guest", variant="v2.1", victim="app01_ml_llc", neighbor=nb, loss=x, verdict=v)
                for nb, x, v in (("cpu", "-0.001", "not degraded"), ("app05_membw", "0.55", "degraded"))]
        response = [dict(environment="vm-guest", variant="v2.1", victim="app01_ml_llc", neighbor="app05_membw", metric=m,
                         change=c, cliffs_delta=d, responds=r) for m, c, d, r in (("llcmr", "12.0", "1.0", "True"), ("steal", "0.0", "0.0", "False"))]
        with TemporaryDirectory() as d:
            out = Path(d) / "fig.pdf"
            n.draw(loss, response, "vm-guest", out)
            self.assertGreater(out.stat().st_size, 1000)

    def test_the_cost_draws(self):
        spec = importlib.util.spec_from_file_location("cost", PLOT / "plot-cost.py")
        n = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(n)
        cost = [dict(environment=e, load=load, variant="v3.3", loss_pct="1.5", low="-0.5", high="3.0")
                for e, load in (("bare", "ref_cpu"), ("vm-guest", "ref_net"))]
        with TemporaryDirectory() as d:
            out = Path(d) / "fig.pdf"
            n.draw(cost, out)
            self.assertGreater(out.stat().st_size, 1000)


if __name__ == "__main__":
    unittest.main()
