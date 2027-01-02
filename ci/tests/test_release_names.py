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


def test_the_doi_of_the_citation_file_is_not_that_of_another_release():
    """`doi:` is the concept DOI until the release has its version DOI, and then the one that
    the README gives for that release. The commit that named v0.5.0 still had the version DOI
    of v0.4.0 there (DECISIONS.md D82)."""
    citation = (REPO / "CITATION.cff").read_text(encoding="utf-8")
    version = re.search(r'^version: "(.+)"$', citation, re.M)[1]
    doi = re.search(r'^doi: "(.+)"$', citation, re.M)[1]
    concept = re.search(r'value: "(\S+)"\n\s+description: "Concept DOI', citation)[1]
    row = next(line for line in (REPO / "README.md").read_text(encoding="utf-8").splitlines()
               if line.startswith(f"| [`v{version}`]"))
    assert doi == concept or f"Version DOI {doi};" in row
