"""bench/plot/dissertation: the two tables draw, and the labels of the
dissertation still fit the plotting scripts that they change."""
from __future__ import annotations

import shutil
import subprocess
import sys
from pathlib import Path

PLOT = Path(__file__).resolve().parents[2] / "bench/plot"
HERE = PLOT / "dissertation"


def run(script: str, *args: object) -> subprocess.CompletedProcess[str]:
    return subprocess.run([sys.executable, str(HERE / script), *map(str, args)],
                          capture_output=True, text=True)


def test_the_tables_draw(tmp_path):
    assert run("plot-causes.py", tmp_path).returncode == 0
    drawn = {p.name: p.read_bytes()[:5] for p in tmp_path.iterdir()}
    assert drawn == {"tool-vs-system.pdf": b"%PDF-", "victim-speed.pdf": b"%PDF-"}


def test_the_first_study_script_says_what_it_needs():
    """Its data are in no release, so CI can only load it."""
    out = run("plot-first-study.py")
    assert out.returncode == 1
    assert "PUBLISHED EXPLORATORY RERUNS OUTDIR" in out.stderr


def test_the_labels_fit(tmp_path):
    """A label that changes in bench/plot must change in labels.py too."""
    tree = tmp_path / "bench/plot"
    tree.mkdir(parents=True)
    for script in PLOT.glob("*.py"):
        shutil.copy(script, tree)
    out = run("labels.py", tmp_path)
    assert out.returncode == 0, out.stderr
    changed = {p.name for p in tree.iterdir() if p.read_bytes() != (PLOT / p.name).read_bytes()}
    assert changed == {line.split(":")[0] for line in out.stdout.splitlines()}
    assert len(changed) == 9
    for name in changed:
        compile((tree / name).read_text(encoding="utf-8"), name, "exec")
    # The second run finds none of its texts, and must leave the files alone.
    before = {p.name: p.read_bytes() for p in tree.iterdir()}
    assert run("labels.py", tmp_path).returncode == 1
    assert {p.name: p.read_bytes() for p in tree.iterdir()} == before
