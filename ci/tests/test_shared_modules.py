"""A module that several profilers have is the same file in all of them (D45).

Each folder of variants/ can be copied and built alone, so there is one copy per
folder: in common/ of the eBPF variants, and in src/ and include/ of V2.1. A fix
in one copy only would make two profilers measure differently. The same holds for
their tests.
"""
from __future__ import annotations

from pathlib import Path

import pytest

VARIANTS = Path(__file__).resolve().parents[2] / "variants"
V21 = VARIANTS / "v2.1-c-abi-cgroup"
EBPF = ["v3-ebpf-ring", "v3.2-ebpf-core", "v3.3-ebpf-core-cgroup"]
COPIES = sorted(VARIANTS.glob("*/common/*.[ch]"))
TESTS = [
    "unit/check.h", "unit/files.h", "unit/test-hardware.c", "unit/test-stall.c",
    "unit/test-target.c", "integration/simresctrl.c", "integration/test-simulated.sh",
    "integration/forks.c", "integration/test-process-tree.sh",
]


def _in_v21(path: Path) -> Path:
    return V21 / ("src" if path.suffix == ".c" else "include") / path.name


def test_the_ebpf_variants_have_the_same_files():
    first: dict[str, Path] = {}
    for path in COPIES:
        other = first.setdefault(path.name, path)
        assert path.read_bytes() == other.read_bytes(), f"{path} and {other} differ"
    assert {path.parents[1].name for path in COPIES} == set(EBPF)


@pytest.mark.parametrize("name", TESTS)
def test_the_ebpf_variants_have_the_same_tests(name: str):
    copies = [path for v in EBPF if (path := VARIANTS / v / "tests" / name).exists()]
    assert len(copies) > 1
    for path in copies[1:]:
        assert path.read_bytes() == copies[0].read_bytes(), f"{path} and {copies[0]} differ"


def test_v21_has_the_same_files():
    both = [path for path in COPIES if _in_v21(path).exists()]
    for path in both:
        other = _in_v21(path)
        assert path.read_bytes() == other.read_bytes(), f"{path} and {other} differ"
    assert {"detect.c", "perfev.c", "procutil.c", "resctrl.c"} <= {p.name for p in both}
