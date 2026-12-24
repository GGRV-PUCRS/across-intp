"""A module that several profilers have is the same file in all of them (D45).

Each folder of variants/ can be copied and built alone, so there is one copy per
folder: in common/ of the eBPF variants, and in src/ and include/ of V2.1. A fix
in one copy only would make two profilers measure differently.
"""
from __future__ import annotations

from pathlib import Path

VARIANTS = Path(__file__).resolve().parents[2] / "variants"
V21 = VARIANTS / "v2.1-c-abi-cgroup"
COPIES = sorted(VARIANTS.glob("*/common/*.[ch]"))


def _in_v21(path: Path) -> Path:
    return V21 / ("src" if path.suffix == ".c" else "include") / path.name


def test_the_ebpf_variants_have_the_same_files():
    first: dict[str, Path] = {}
    for path in COPIES:
        other = first.setdefault(path.name, path)
        assert path.read_bytes() == other.read_bytes(), f"{path} and {other} differ"
    assert first


def test_v21_has_the_same_files():
    both = [path for path in COPIES if _in_v21(path).exists()]
    for path in both:
        other = _in_v21(path)
        assert path.read_bytes() == other.read_bytes(), f"{path} and {other} differ"
    assert {"detect.c", "perfev.c", "procutil.c", "resctrl.c"} <= {p.name for p in both}
