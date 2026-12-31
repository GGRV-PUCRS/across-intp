"""The rules of bench/check-excluded-runs.py on the first line of a capture (DECISIONS.md C42, D66)."""
import importlib.util
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
_spec = importlib.util.spec_from_file_location("check_excluded_runs", ROOT / "bench" / "check-excluded-runs.py")
C = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(C)


@pytest.mark.parametrize("scope, rule", [
    ("scope=system-wide", "target-system-wide"),
    ("scope=cgroup=/sys/fs/cgroup/lxc.payload.app01/init.scope", "target-init-scope"),
    ("scope=cgroup=/sys/fs/cgroup/system.slice/docker-7af8.scope (resolved from pid=1)", None),
    ("", None),                                       # the captures of the VM name no scope
])
def test_rule_of_a_capture(tmp_path, scope, rule):
    (tmp_path / "profiler.tsv").write_text(f"# variant=v2.1 {scope}\nnetp\tnets\n0\t0\n")
    assert [name for name, test in C.RULES.items() if test(str(tmp_path))] == ([rule] if rule else [])


def test_every_row_of_the_table_has_a_known_rule():
    table = C.M.load_excluded_runs(str(ROOT / "provenance" / "excluded-runs.tsv"))
    assert set(table.values()) == set(C.RULES)
