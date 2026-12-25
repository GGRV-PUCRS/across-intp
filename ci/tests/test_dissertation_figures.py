"""bench/plot/dissertation: the figures draw, and the labels of the
dissertation still fit the plotting scripts that they change."""
from __future__ import annotations

import shutil
import subprocess
import sys
from pathlib import Path

PLOT = Path(__file__).resolve().parents[2] / "bench/plot"
HERE = PLOT / "dissertation"
EXPLORATORY = HERE / "exploratory"


def run(script: str, *args: object) -> subprocess.CompletedProcess[str]:
    return subprocess.run([sys.executable, str(HERE / script), *map(str, args)],
                          capture_output=True, text=True)


def test_the_tables_draw(tmp_path):
    assert run("plot-causes.py", tmp_path).returncode == 0
    drawn = {p.name: p.read_bytes()[:5] for p in tmp_path.iterdir()}
    assert drawn == {"tool-vs-system.pdf": b"%PDF-", "victim-speed.pdf": b"%PDF-"}


def stand_in(root: Path) -> Path:
    """The archive of release v0.1.0 is not in the repository. The exploratory
    runs take its place here, with its layout and its names for the variants."""
    article, names = root / "sbac_results-publish", {"v3": "v0.2", "v3.1": "v3.2"}
    article.mkdir(parents=True)

    def rows(table: Path, stage: str | None = None) -> list[str]:
        text = table.read_text().replace("app15_query_inerge", "app15_query_merge")
        lines = [line.split("\t") for line in text.splitlines()]
        variant, column = lines[0].index("variant"), lines[0].index("stage")
        for line in lines[1:]:
            line[variant] = names.get(line[variant], line[variant])
            line[column] = stage or line[column]
        return ["\t".join(line) + "\n" for line in lines]

    means = rows(EXPLORATORY / "bench-full/aggregate-means.tsv")
    for profile in (EXPLORATORY / "hibench-merged").iterdir():
        stage = "hibench-" + profile.name.removesuffix("-large-merged")
        means += rows(profile / "aggregate-means.tsv", stage)[1:]
    (article / "aggregate-means.tsv").write_text("".join(means))
    (article / "fragility-summary.tsv").write_text("".join(rows(EXPLORATORY / "bench-full/fragility-summary.tsv")))
    for old, new in (("bare/v3", "bare/v0.2"), ("bare/v3.1", "bare/v1.1")):
        shutil.copytree(EXPLORATORY / "bench-full" / old, article / new)
    for old, new in (("v3-20260518-000631", "v3-20260524-164742"), ("v3.2-20260517-231817", "v3.2-20260524-173601")):
        shutil.copytree(EXPLORATORY / f"intp-aux-rerun-{old}", root / f"extra/intp-aux-rerun-{new}")
    return root


def test_the_first_study_figures_draw(tmp_path):
    out = run("plot-first-study.py", stand_in(tmp_path / "published"), tmp_path / "out")
    assert out.returncode == 0, out.stderr
    drawn = {p.name: p.read_bytes()[:5] for p in (tmp_path / "out").iterdir()}
    assert drawn == dict.fromkeys(
        (f"{name}.pdf" for name in ("sample-loss-all-variants", "ctxsw-amplification", "variant-correlation",
                                    "hibench-llcocc", "profiles-nonmeasured", "traces-nonmeasured",
                                    "hibench-nonmeasured")), b"%PDF-")


def test_the_correlations_compute(tmp_path):
    """Their values need the real archive. The rows and the columns do not."""
    out = run("tool-vs-system.py", stand_in(tmp_path / "published"))
    assert out.returncode == 0, out.stderr
    table = [line.split("\t") for line in (HERE / "tool-vs-system.tsv").read_text().splitlines()]
    again = [line.split("\t") for line in out.stdout.splitlines()]
    assert again[0] == table[0]
    assert [line[0] for line in again] == [line[0] for line in table]
    assert all(-1 <= float(r) <= 1 for line in again[1:] for r in line[1:])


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
