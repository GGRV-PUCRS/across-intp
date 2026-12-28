"""What the harness and the preflight do on the kernels of the first study (DECISIONS.md D58).

v0 does not compile from Linux 4.14 on. The SystemTap variants that a host can run are
compiled before the first load, because a run waits only 30 s for their module.
"""
from __future__ import annotations

import os
import re
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
BENCH = ROOT / "bench" / "run-intp-bench.sh"


def _function(name: str) -> str:
    m = re.search(rf"^{name}\(\) \{{\n.*?^\}}\n(?=\n)", BENCH.read_text(), re.S | re.M)
    assert m, f"{name} not found"
    return m.group(0)


def _program(path: Path, body: str) -> None:
    path.write_text(f"#!/bin/sh\n{body}\n")
    path.chmod(0o755)


def _bash(tmp_path: Path, script: str, kernel: str = "5.15.0-177-generic") -> subprocess.CompletedProcess:
    _program(tmp_path / "uname", f'[ "$1" = -r ] && echo {kernel} || exec /usr/bin/uname "$@"')
    env = {**os.environ, "HOST": str(tmp_path), "PATH": f"{tmp_path}:{os.environ['PATH']}"}
    return subprocess.run(["bash", "-c", script], env=env, capture_output=True, text=True, timeout=60)


@pytest.mark.parametrize("kernel, allow, runs", [
    ("4.4.0-31-generic", 0, True), ("4.13.0-1-generic", 0, True), ("4.14.0-1-generic", 0, False),
    ("5.15.0-177-generic", 0, False), ("6.8.0-111-generic", 0, False), ("5.15.0-177-generic", 1, True)])
def test_v0_runs_only_where_it_compiles(tmp_path, kernel, allow, runs):
    out = _bash(tmp_path, f"""set -euo pipefail
ALLOW_V0_ON_NEW_KERNEL={allow}; warn() {{ echo "$*" >&2; }}
{_function("_kernel_ge")}{_function("_kernel_lt")}{_function("variant_kernel_ok")}
if variant_kernel_ok v0; then echo runs; fi""", kernel)
    assert ("runs" in out.stdout, "does not compile" in out.stderr) == (runs, not runs), out.stderr


@pytest.mark.parametrize("kernel, v0, v02", [("4.4.0-31-generic", True, False), ("5.15.0-177-generic", False, True),
                                             ("6.8.0-111-generic", False, False)])
def test_the_preflight_agrees(tmp_path, kernel, v0, v02):
    # the notes name the kernel only where it is the problem; this host may lack other things
    out = _bash(tmp_path, f'bash "{ROOT}/shared/intp-preflight.sh" --variants v0,v0.2 || true', kernel)
    notes = {x.split()[0]: x for x in out.stdout.splitlines() if x.startswith(("v0 ", "v0.2 "))}
    assert ("does not compile" in notes["v0"], "era:" in notes["v0.2"]) == (not v0, not v02), notes


def _build_ahead(tmp_path: Path, variants: str, kernel: str, dry_run: int = 0) -> subprocess.CompletedProcess:
    _program(tmp_path / "stap", 'for a in "$@"; do echo "$a"; done >>"$HOST/stap.args"; echo -- >>"$HOST/stap.args"; exit ${FAILS:-0}')
    _program(tmp_path / "generate", 'echo generated >>"$HOST/stap.args"')
    (tmp_path / "capabilities.env").write_text("INTP_NIC_SPEED_MBPS=10000\n")
    return _bash(tmp_path, f"""set -euo pipefail
OUTPUT_DIR="$HOST" DRY_RUN={dry_run} ALLOW_V0_ON_NEW_KERNEL=0 SKIP_BUILD=0 REPO_ROOT={ROOT}
V0_STP=/dev/null V0_TEMPLATE=/dev/null V0_GENERATOR=/bin/true V0_1_STP=/v0.1.stp V0_2_RECAL_STP=/v0.2.stp V0_2_GENERATOR="$HOST/generate"
V0_2_TEMPLATE=/dev/null V1_STP=/v1.stp V1_1_STP=/v1.1.stp V0_2_HELPER=/bin/true V1_1_HELPER=/bin/true V2_BIN=/bin/true V2_1_BIN=/bin/true
V3_BIN=/bin/true V3_1_RUNNER=/bin/true V3_2_BIN=/bin/true V3_3_BIN=/bin/true
log() {{ echo "$*"; }}; warn() {{ echo "$*" >&2; }}; run_or_dry() {{ :; }}
variant_selected() {{ case ",{variants}," in *",$1,"*) ;; *) return 1 ;; esac; }}
{"".join(map(_function, ("_kernel_ge", "_kernel_lt", "variant_kernel_ok", "stap_options", "stap_build_ahead", "stage_build")))}
stage_build""", kernel)


def _calls(tmp_path: Path) -> list[list[str]]:
    text = (tmp_path / "stap.args").read_text() if (tmp_path / "stap.args").exists() else ""
    return [c.split("\n")[:-1] for c in text.split("--\n")[:-1]]


@pytest.mark.parametrize("kernel, scripts", [("5.15.0-177-generic", ["/v0.2.stp", "/v1.1.stp"]), ("6.8.0-111-generic", ["/v1.1.stp"])])
def test_the_build_stage_compiles_what_the_kernel_can_run(tmp_path, kernel, scripts):
    out = _build_ahead(tmp_path, "v0,v0.2,v1.1,v2", kernel)
    assert out.returncode == 0, out.stderr
    calls = _calls(tmp_path)
    assert [c[-2:] for c in calls] == [[s, "stress-ng"] for s in scripts]
    assert all("-p4" in c for c in calls)
    assert ("generated" in calls[0]) == (scripts[0] == "/v0.2.stp"), "the script of v0.2 is written first"
    assert "nic_bytes_per_sec=1250000000" in calls[-1], "v1.1 gets the speed of the network interface"


def test_the_runs_use_the_same_options():
    # stap finds the module again only if nothing but -p4 differs
    run, ahead = _function("run_profiler_systemtap"), _function("stap_build_ahead")
    assert 'stap "${STAP_OPTIONS[@]}" "$stp" "$target"' in run and 'stap_options "$variant"' in run
    assert 'stap -p4 "${STAP_OPTIONS[@]}" "$stp" stress-ng' in ahead and 'stap_options "$variant"' in ahead


def test_a_script_that_does_not_compile_is_a_warning(tmp_path):
    os.environ["FAILS"] = "1"
    try:
        out = _build_ahead(tmp_path, "v1.1", "7.3.8-generic")
    finally:
        del os.environ["FAILS"]
    assert out.returncode == 0 and "the script of v1.1 does not compile" in out.stderr


def test_a_dry_run_compiles_nothing(tmp_path):
    assert _build_ahead(tmp_path, "v0.2,v1.1", "5.15.0-177-generic", dry_run=1).returncode == 0
    assert _calls(tmp_path) == []
