"""Every profiler the harness runs must get the harness's mbw ceiling.

mbw is a percentage of a memory-bandwidth ceiling. A variant left to detect
its own ceiling may pick a different one, and its mbw then lands on another
scale than the other variants' (C34). The harness resolves one ceiling
(`resolve_mem_bw_max_bps`, from shared/intp-detect.sh) and must hand it to
every variant that accepts one, through that variant's own knob.
"""
from __future__ import annotations

import re
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
HARNESS = REPO / "bench" / "run-intp-bench.sh"

CLI = "--mem-bw-max-bps"            # binaries and the v3.1 wrapper
HELPER_ENV = "INTP_HELPER_DRAM_BW_MBPS"  # v0.2/v1.1 SystemTap helpers

# harness function -> (variant directory, knob the variant reads)
CASES = {
    "run_profiler_systemtap_v0_2": ("v0.2-legacy-intp-baseline", HELPER_ENV),
    "run_profiler_systemtap_v1_1": ("v1.1-stap-modern", HELPER_ENV),
    "run_profiler_v2": ("v2-c-abi", CLI),
    "run_profiler_v2_1": ("v2.1-c-abi-cgroup", CLI),
    "run_profiler_v3": ("v3-ebpf-ring", CLI),
    "run_profiler_v3_1": ("v3.1-bpftrace", CLI),
    "run_profiler_v3_2": ("v3.2-ebpf-core", CLI),
    "run_profiler_v3_3": ("v3.3-ebpf-core-cgroup", CLI),
}

# Known gaps, kept visible: strict xfail turns into a failure once fixed, so
# the entry has to be removed together with the fix.
KNOWN_GAPS = {
    "run_profiler_v2": "v2 detects its own ceiling; in SBAC-PAD 2026 it used 1.5x the harness ceiling",
    "run_profiler_v3_1": "v3.1 detects its own ceiling",
}


def _function_body(name: str) -> str:
    text = HARNESS.read_text()
    m = re.search(rf"^{name}\(\) \{{\n(.*?)^\}}\n", text, re.S | re.M)
    assert m, f"{name} not found in {HARNESS.name}"
    return m.group(1)


def _variant_reads(variant: str, knob: str) -> bool:
    for path in (REPO / "variants" / variant).rglob("*"):
        if path.suffix in {".c", ".h", ".sh", ".py", ".template"} and path.is_file():
            if knob in path.read_text(errors="ignore"):
                return True
    return False


@pytest.mark.parametrize("func", sorted(CASES))
def test_variant_reads_the_knob(func):
    variant, knob = CASES[func]
    assert _variant_reads(variant, knob), f"{variant} no longer reads {knob}; update CASES"


@pytest.mark.parametrize("func", [
    pytest.param(f, marks=pytest.mark.xfail(strict=True, reason=KNOWN_GAPS[f])) if f in KNOWN_GAPS else f
    for f in sorted(CASES)
])
def test_harness_passes_the_ceiling(func):
    variant, knob = CASES[func]
    body = _function_body(func)
    assert knob in body, f"{func} does not pass {knob} to {variant}"
    if knob == CLI:
        assert "resolve_mem_bw_max_bps" in body, f"{func} passes {CLI} but not the resolved ceiling"
