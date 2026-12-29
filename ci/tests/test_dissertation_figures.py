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


def test_the_speeds_compute(tmp_path):
    """The archive of release v0.2.1 is not in the repository. Here every victim
    of the first host halves its speed; the runs of the second host are real."""
    table = [line.split("\t") for line in (HERE / "victim-speed.tsv").read_text().splitlines()]
    for variant in ("v2.1", "v3.3"):
        for load in (line[1] for line in table[1:]):
            for stage, name, speed in (("solo", load, 200), ("pairwise", f"{load}__vs__app05_membw", 100)):
                rep = tmp_path / "final/02-w5-colocation/bare" / variant / stage / name / "rep1"
                rep.mkdir(parents=True)
                (rep / "workload.log").write_text(
                    f"stress-ng: metrc: [7] cache 17000 85.01 208.19 1.57 {speed}.00 80.00\n")
    out = run("victim-speed.py", tmp_path)
    assert out.returncode == 0, out.stderr
    again = [line.split("\t") for line in out.stdout.splitlines()]
    assert again == [table[0]] + [line[:2] + ["0.50", "0.50"] + line[4:] for line in table[1:]]


def test_the_job_durations_compute(tmp_path):
    """The archive of release v0.1.0 is not in the repository. Here every job takes 20 s alone and 25 s with
    any additional workload; the rows and the columns are those of the table."""
    table = [line.split("\t") for line in (HERE / "hibench-jobs.tsv").read_text().splitlines()]
    profiles = ("standard", "nets-extreme", "cache-extreme", "cpu-extreme", "mem-extreme", "netp-extreme", "disk-extreme")
    for profile in profiles:
        for variant in ("v0.2", "v2", "v3.2"):
            for job in table[0][2:]:
                rep = (tmp_path / "sbac_results-publish/hibench" / f"{profile}-large-20260523_000000" / "bare" / variant
                       / "hibench" / job / "rep1")
                rep.mkdir(parents=True)
                (rep / "run.json").write_text(f'{{"elapsed_s": {20 if profile == "standard" else 25}}}')
    out = run("hibench-jobs.py", tmp_path)
    assert out.returncode == 0, out.stderr
    again = [line.split("\t") for line in out.stdout.splitlines()]
    assert again == [table[0]] + [line[:2] + ["25"] * 6 for line in table[1:]]


def test_the_command_names_files_that_the_scripts_draw():
    """render-dissertation-figures.sh copies the figures by name."""
    bench = PLOT.parent
    text = (bench / "render-dissertation-figures.sh").read_text()
    first = [line.split()[0] for line in text.split("<<'FILES'\n")[1].split("\nFILES\n")[0].splitlines()]
    second = text.split("for name in ")[1].split("; do")[0].replace("\\\n", " ").split()
    assert (len(first), len(second)) == (9, 16)
    sys.path.insert(0, str(PLOT))
    try:
        import fig_names
    finally:
        sys.path.pop(0)
    heads = tuple(fig_names.head(stem) for stem in fig_names.FIGURES)
    assert [name for name in first if not name.startswith(heads)] == []
    article = (bench / "render-jsa-paper-figures.sh").read_text().split()
    assert [name for name in second if name not in article and f"{name}.pdf" not in article] == []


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
    assert len(changed) == 7
    for name in changed:
        compile((tree / name).read_text(encoding="utf-8"), name, "exec")
    # The second run finds none of its texts, and must leave the files alone.
    before = {p.name: p.read_bytes() for p in tree.iterdir()}
    assert run("labels.py", tmp_path).returncode == 1
    assert {p.name: p.read_bytes() for p in tree.iterdir()} == before
