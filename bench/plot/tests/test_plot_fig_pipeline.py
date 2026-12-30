"""The diagram of the automation says what the code of the automation does, or is not drawn."""
from __future__ import annotations

import importlib.util
import re
import subprocess
import sys
from pathlib import Path

import pytest

PLOT = Path(__file__).resolve().parents[1]
REPO = PLOT.parents[1]
sys.path.insert(0, str(PLOT))
spec = importlib.util.spec_from_file_location("plot_fig_pipeline", PLOT / "plot-fig-pipeline.py")
pipeline = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pipeline)


def _repo(top: Path, listed="detect, build, solo, report", ran=("detect", "build", "solo", "report"), files="profiler.tsv groundtruth.tsv run.json index.tsv"):
    """A checkout with the parts that the script reads."""
    for name, text in {
        "run-big-batch.sh": "bash bench/run-intp-bench.sh\n",
        "ub24run.sh": "exec bash bench/run-os-campaign.sh\n",
        "containerun24.sh": "exec bash run-big-batch.sh\n",
        "run-smoke-all.sh": "# not run-big-batch.sh\nbash bench/run-intp-bench.sh --stage solo\n",
        "bench/run-os-campaign.sh": "bash run-big-batch.sh\n",
        "bench/run-intp-bench.sh": f"Stages (--stage CSV, default: all):\n  {listed}\n# writes {files}\n" + "".join(f"    stage_enabled {s} && stage_{s}\n" for s in ran),
        "bench/analyze-x.py": "", "bench/plot/plot-x.py": "",
    }.items():
        (top / name).parent.mkdir(parents=True, exist_ok=True)
        (top / name).write_text(text)
    return top


def test_the_diagram_of_this_repository(tmp_path):
    out = tmp_path / "fig_pipeline.pdf"
    done = subprocess.run([sys.executable, str(PLOT / "plot-fig-pipeline.py"), "--out", str(out)], check=True, capture_output=True, text=True)
    assert out.read_bytes().startswith(b"%PDF") and "started by ub22run.sh, ub24run.sh, containerun24.sh" in done.stdout
    usage = (REPO / "bench/run-intp-bench.sh").read_text(encoding="utf-8").split("Stages (--stage CSV", 1)[1].split("\n")[1]
    assert pipeline.read_automation(REPO)["stages"] == re.findall(r"\w+", usage)


def test_it_is_the_same_file_each_time(tmp_path):
    for name in ("a.pdf", "b.pdf"):
        subprocess.run([sys.executable, str(PLOT / "plot-fig-pipeline.py"), "--out", str(tmp_path / name)], check=True, capture_output=True)
    assert (tmp_path / "a.pdf").read_bytes() == (tmp_path / "b.pdf").read_bytes()


def test_the_names_come_from_the_code(tmp_path):
    assert pipeline.read_automation(_repo(tmp_path)) == {"start": ["ub24run.sh", "containerun24.sh"], "stages": ["detect", "build", "solo", "report"]}


@pytest.mark.parametrize("change, said", [
    (dict(listed="detect, build, solo, verify, report", ran=("detect", "build", "solo", "verify", "report")), "verify"),        # a new stage
    (dict(listed="detect, build, solo, pairwise, report"), "pairwise"),                                                          # listed, never run
    (dict(listed="detect, build, report"), "solo"),                                                                             # run, not listed
    (dict(files="profiler.tsv run.json index.tsv"), "groundtruth.tsv"),                                                         # a file that no run writes
])
def test_it_stops_when_the_code_and_the_diagram_differ(tmp_path, change, said):
    with pytest.raises(SystemExit, match=said):
        pipeline.read_automation(_repo(tmp_path, **change))


def test_it_stops_without_the_driver(tmp_path):
    (_repo(tmp_path) / "run-big-batch.sh").unlink()
    with pytest.raises(SystemExit, match="run-big-batch.sh does not exist"):
        pipeline.read_automation(tmp_path)
