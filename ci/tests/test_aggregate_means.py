"""make-aggregate-means.py keeps every metric of a capture, with or without
the leading timestamp.

Host captures carry an unlabelled epoch timestamp before the 15 metrics, and
guest captures do not. Read with a fixed index column, a guest capture lost
its first metric, netp, to the index (DECISIONS.md D32).

Both layouts are built from the rows of the guest fixture, with netp set to a
value no other column has, so a lost or shifted column shows.
"""
from __future__ import annotations

import csv
import subprocess
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
FIXTURE = Path(__file__).resolve().parent / "fixtures" / "v2.1-guest-proxy.tsv"
NETP = 7
MEMBW_EST = (82963, 82709, 82689, 82703, 82599, 79868)   # the fixture's six rows


def _capture(tmp_path: Path, env: str, timestamp: bool) -> Path:
    lines = []
    ts = 1765000000
    for line in FIXTURE.read_text().splitlines():
        if line.startswith("#") or line.startswith("netp"):
            lines.append(line)
            continue
        fields = line.split("\t")
        fields[0] = str(NETP)
        if timestamp:
            ts += 1
            fields.insert(0, str(ts))
        lines.append("\t".join(fields))
    cap = tmp_path / "camp" / env / "v2.1" / "solo" / "app05_streaming" / "rep1" / "portable.tsv"
    cap.parent.mkdir(parents=True)
    cap.write_text("\n".join(lines) + "\n")
    return cap


def _aggregate(tmp_path: Path) -> dict[str, dict[str, str]]:
    out = tmp_path / "aggregate-means.tsv"
    subprocess.run([sys.executable, str(REPO / "bench/plot/make-aggregate-means.py"),
                    str(tmp_path / "camp"), "--out", str(out)],
                   check=True, capture_output=True)
    return {r["env"]: r for r in csv.DictReader(out.open(), delimiter="\t")}


def test_guest_and_host_layouts_keep_every_metric(tmp_path):
    _capture(tmp_path, "vm-guest", timestamp=False)
    _capture(tmp_path, "bare", timestamp=True)
    rows = _aggregate(tmp_path)
    guest, host = rows["vm-guest"], rows["bare"]
    for row in (guest, host):
        assert float(row["netp"]) == NETP
        assert float(row["cpu"]) == 75
        assert float(row["llcmr"]) == pytest.approx((5 * 89 + 87) / 6, abs=1e-3)
        assert float(row["membw_est"]) == pytest.approx(sum(MEMBW_EST) / 6, abs=1e-3)
        assert row["mbw"] == "" and row["idle_preempt"] == ""    # '--' in every row
    metrics = [c for c in guest if c not in ("env", "variant", "stage", "workload", "rep")]
    assert len(metrics) == 15
    assert [guest[m] for m in metrics] == [host[m] for m in metrics]
