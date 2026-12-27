"""The README tells a reader of the article which release to get, so it must name
the one that CITATION.cff describes. In v0.3.0 it still named v0.2.8 (DECISIONS.md D54)."""
from __future__ import annotations

import re
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]


def test_the_readme_names_the_release_of_the_citation_file():
    readme = (REPO / "README.md").read_text(encoding="utf-8")
    version = re.search(r'^version: "(.+)"$', (REPO / "CITATION.cff").read_text(encoding="utf-8"), re.M)[1]
    assert re.findall(r"^## JSA artifact \(release v(.+)\)$", readme, re.M) == [version]
    assert re.findall(r"git clone --branch v(\S+) ", readme) == [version]
    code = next(line for line in readme.splitlines() if line.startswith("| The JSA article's code |"))
    assert f"releases/tag/v{version})" in code
