"""The harness says when the connection table of the kernel was full, because loads
that open connections then stand still without an error (DECISIONS.md D57)."""
from __future__ import annotations

import json
import os
import re
import subprocess
from pathlib import Path

import pytest

BENCH = Path(__file__).resolve().parents[2] / "bench" / "run-intp-bench.sh"
FULL = "[{:12.6f}] nf_conntrack: nf_conntrack: table full, dropping packet\n"


def _function(name: str) -> str:
    # An empty line follows a function, and not the brace that ends the text of run.json.
    m = re.search(rf"^{name}\(\) \{{\n.*?^\}}\n(?=\n)", BENCH.read_text(), re.S | re.M)
    assert m, f"{name} not found"
    return m.group(0)


def _bash(tmp_path: Path, script: str) -> subprocess.CompletedProcess:
    for name, body in (("dmesg", f'cat "{tmp_path}/log"'),
                       ("stress-ng", f'cat "{tmp_path}/version"')):
        (tmp_path / name).write_text(f"#!/bin/sh\n{body}\n")
        (tmp_path / name).chmod(0o755)
    env = {**os.environ, "HOST": str(tmp_path), "PATH": f"{tmp_path}:{os.environ['PATH']}"}
    return subprocess.run(["bash", "-c", script], env=env, capture_output=True, text=True, timeout=60)


@pytest.mark.parametrize("before, during, full", [
    ("", "", False),
    ("", FULL.format(120), True),
    (FULL.format(20), "", False),           # of an earlier run
    (FULL.format(20), FULL.format(120), True),
    (FULL.format(20), None, False),         # the log no longer has it
], ids=["never", "now", "earlier", "again", "forgotten"])
def test_a_run_with_a_full_table_carries_a_note(tmp_path, before, during, full):
    (tmp_path / "log").write_text("[    1.000000] boot\n" + before)
    change = ': >"$HOST/log"' if during is None else f"printf '%s' '{during}' >>\"$HOST/log\""
    out = _bash(tmp_path, f"""set -euo pipefail
OUTPUT_DIR="$HOST" DRY_RUN=0 WARMUP=0 COOLDOWN=0 PORTABLE_METRICS=0 USE_CGROUP_TARGETING=0 V_USE_PID_FILTER=0
BENCH_CPUS= BENCH_MEM= CPU_NORM=online _MEM_BW_MAX_BPS_RESOLVED= _MEM_BW_SOURCE= WORKDIR_HOST="$HOST" MAX_DURATION=1
log() {{ :; }}; warn() {{ echo "$*" >&2; }}; record_index() {{ echo "$*"; }}
variant_kernel_ok() {{ :; }}; variant_env_ok() {{ :; }}; launch_workload() {{ echo $$; }}; _workload_running() {{ :; }}
_cgroup_limits() {{ echo "- - -"; }}; _workdir_of_run() {{ printf 'a\\tb\\tc\\n'; }}
start_groundtruth() {{ :; }}; stop_groundtruth() {{ :; }}; stop_workload() {{ :; }}
start_host_rdt() {{ :; }}; stop_host_rdt() {{ :; }}; _vmg_collect_log() {{ :; }}
run_profiler() {{ {change}; echo 5 | tee "$2" >"$2.samples"; }}
{_function("_connection_table_message")}{_function("run_one")}
run_one pairwise bare v0.2 net_v_net "--sock 8" 1 1
""")
    assert out.returncode == 0, out.stderr
    run = json.loads((tmp_path / "bare/v0.2/pairwise/net_v_net/rep1/run.json").read_text())
    assert ("connection_table_full" in run["notes"], "D57" in out.stderr) == (full, full)
    assert ("connection_table_full" in out.stdout) == full, "index.tsv"


@pytest.mark.parametrize("entries, version, pair, warns", [
    ("262144", "0.13.12", "net_v_net", True),
    ("262144", "0.17.06", "net_v_net", False),
    ("262144", "0.20.01", "net_v_net", False),
    ("1048576", "0.13.12", "net_v_net", False),
    ("262144", "0.13.12", "cpu_v_cpu", False),
    (None, "0.13.12", "net_v_net", False),
])
def test_a_campaign_with_a_small_table_warns_at_its_start(tmp_path, entries, version, pair, warns):
    (tmp_path / "version").write_text(f"stress-ng, version {version} (gcc 11.2.0, x86_64 Linux 5.15.0)\n")
    if entries:
        (tmp_path / "nf_conntrack_max").write_text(entries + "\n")
    preflight = _function("preflight_connection_table")
    assert preflight.count("/proc/sys/net/netfilter/nf_conntrack_max") == 1
    out = _bash(tmp_path, f"""set -euo pipefail
PAIRWISE=("cpu_v_cache|--cpu 8|--cache 4|llcmr" "{pair}|--sock 8|--sock 16|netp")
warn() {{ echo "$*" >&2; }}; stage_enabled() {{ [ "$1" = pairwise ]; }}; workload_selected() {{ :; }}
{preflight.replace("/proc/sys/net/netfilter", str(tmp_path))}
preflight_connection_table
echo goes on
""")
    assert out.stdout == "goes on\n", out.stderr
    assert ("sysctl -w net.netfilter.nf_conntrack_max" in out.stderr) == warns
