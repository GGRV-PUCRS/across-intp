"""Every run of a campaign divides `mbw` by the same bandwidth (DECISIONS.md D57).

The SystemTap variants call shared/intp-detect.sh again before each run. Up to
v0.2.2 that script lost the memory speed in some of its calls, although
dmidecode had printed it, and answered with a placeholder. Nothing said so.
"""
from __future__ import annotations

import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[2]
DETECT = REPO / "shared" / "intp-detect.sh"
BENCH = REPO / "bench" / "run-intp-bench.sh"
HIBENCH = REPO / "bench" / "hibench" / "run-hibench-subset.sh"
DIMM = "Memory Device\n\tSize: 32 GB\n\tData Width: 64 bits\n\tConfigured Memory Speed: 4400 MT/s\n\n"

ANSWERS = 'cat "$HOST/dimms"'
SLOW = 'head -n 5 "$HOST/dimms"; sleep 0.3; tail -n +6 "$HOST/dimms"'
FAILS = "exit 1"
ONCE = f'[ ! -e "$HOST/asked" ] || exit 1; : >"$HOST/asked"; {ANSWERS}'


@pytest.fixture
def host(tmp_path):
    """Two sockets, eight modules of 4400 MT/s (281,600 MB/s), and a user that seems to be root."""
    (tmp_path / "bin").mkdir()
    for cpu in (0, 1):
        topology = tmp_path / "sys" / "devices" / "system" / "cpu" / f"cpu{cpu}" / "topology"
        topology.mkdir(parents=True)
        (topology / "physical_package_id").write_text(f"{cpu}\n")
    (tmp_path / "dimms").write_text(DIMM * 8)
    _tool(tmp_path, "id", "echo 0")
    _tool(tmp_path, "stap", "exit 0")
    return tmp_path


def _tool(host: Path, name: str, body: str) -> Path:
    path = host / "bin" / name
    path.write_text(f"#!/bin/bash\n{body}\n")
    path.chmod(0o755)
    return path


def _bash(host: Path, dmidecode: str, script: str, **env) -> subprocess.CompletedProcess:
    _tool(host, "dmidecode", dmidecode)
    clean = {k: v for k, v in os.environ.items() if not k.startswith(("INTP_", "MEM_BW"))}
    env = {**clean, "HOST": str(host), "PATH": f"{host}/bin:{os.environ['PATH']}",
           "INTP_DETECT_SYSFS": str(host / "sys"), **env}
    return subprocess.run(["bash", "-c", script], env=env, capture_output=True, text=True, timeout=60)


def _detect(host: Path, dmidecode: str, **env) -> dict[str, str]:
    out = _bash(host, dmidecode, f'exec "{DETECT}"', **env)
    assert out.returncode == 0, out.stderr
    return dict(line.split("=", 1) for line in out.stdout.splitlines() if line.startswith("INTP_MEM_BW"))


def _functions(script: Path, *names: str) -> str:
    text = script.read_text()
    found = []
    for name in names:
        m = re.search(rf"^{name}\(\) *\{{ [^\n]*\}}\n|^{name}\(\) \{{\n.*?^\}}\n", text, re.S | re.M)
        assert m, f"{name} not found in {script.name}"
        found.append(m.group(0))
    return "".join(found)


def test_detection_waits_for_all_that_dmidecode_prints(host):
    assert _detect(host, SLOW)["INTP_MEM_BW_MBPS"] == "281600"


def test_detection_answers_with_the_ceiling_that_it_is_given(host):
    answer = _detect(host, FAILS, INTP_BENCH_MEM_BW_MAX_BPS="281600000000")
    assert answer["INTP_MEM_BW_MBPS"] == "281600"
    assert answer["INTP_MEM_BW_FALLBACK"] == "0"


@pytest.mark.parametrize("user", ["0", "1000"])
def test_a_placeholder_does_not_end_the_eval_of_the_callers(host, user):
    # The generators of v0 and v0.2 evaluate all lines at once, so one bad value loses them all.
    _tool(host, "id", f"echo {user}")
    out = _bash(host, FAILS, f'set -eu; eval "$("{DETECT}" 2>/dev/null)"; echo "$INTP_MEM_BW_MBPS $INTP_MEM_BW_FALLBACK"')
    assert (out.returncode, out.stdout) == (0, "42656 1\n"), out.stderr


def _copy(host: Path, variant: str) -> Path:
    """The generator of a variant, in a tree of its own because it writes next to itself."""
    there = host / "variants" / variant
    there.mkdir(parents=True)
    for name in ("generate-stp.sh", "intp.stp.template"):
        shutil.copy(REPO / "variants" / variant / name, there)
    (host / "shared").mkdir(exist_ok=True)
    detect = host / "shared" / "intp-detect.sh"
    detect.write_text(f'#!/bin/bash\n"{DETECT}" && echo INTP_IMC_PMU_TYPE=14 && echo INTP_IMC_CHANNEL_COUNT=2\n')
    detect.chmod(0o755)
    return there / "generate-stp.sh"


SETUP = """set -euo pipefail
REPO_ROOT="$HOST" DETECT_SH="$HOST/shared/intp-detect.sh" OUTPUT_DIR="$HOST" DRY_RUN=0 INTERVAL=1
MEM_BW_MAX_BPS= _MEM_BW_MAX_BPS_RESOLVED= _MEM_BW_SOURCE= ALLOW_MBW_FALLBACK=0
STAP_TARGET=x STAP_WAIT_MAX=1 STAP_RUN_COUNT=0 STAP_DEEP_CLEANUP_EVERY=5
log() { :; }; warn() { echo "$*" >&2; }; die() { echo "$*" >&2; exit 1; }; stap_deep_cleanup() { :; }
_detect_stap_target() { echo x; }
run_profiler_systemtap() { :; }
"""

# What starts each SystemTap variant in the two scripts.
LAUNCHES = {
    "v0.2": (BENCH, "preflight_mem_bw_ceiling", "run_profiler_systemtap_v0_2", "V0_2"),
    "v1.1": (BENCH, "preflight_mem_bw_ceiling", "run_profiler_systemtap_v1_1", "V1_1"),
    "v0.2 with HiBench": (HIBENCH, "resolve_mem_bw_ceiling", "_start_v0_2_profiler", "V0_2"),
    "v1.1 with HiBench": (HIBENCH, "resolve_mem_bw_ceiling", "_start_v1_1_profiler", "V1_1"),
}


@pytest.mark.parametrize("case", LAUNCHES)
def test_the_helper_gets_the_ceiling_of_the_campaign(host, case):
    script, start, launch, name = LAUNCHES[case]
    needs = ("resolve_mem_bw_max_bps", start, launch) if script == BENCH else (start, launch)
    generator = _copy(host, "v0.2-legacy-intp-baseline")
    helper = _tool(host, "helper", 'echo "$INTP_HELPER_DRAM_BW_MBPS" >"$HOST/new"; mv "$HOST/new" "$HOST/got"; exec sleep 20')
    functions = _functions(script, *needs).replace("/tmp/intp", f"{host}/intp")  # not the files of a real run
    out = _bash(host, ONCE, f"""{SETUP}
VARIANTS_CSV={case[:4]} {name}_HELPER="{helper}" {name}_GENERATOR="{generator}" {name}_RECAL_STP=x {name}_STP=x
{functions}
{start}
{launch} "$HOST/profiler.tsv" 1 $$ || true
for _ in $(seq 40); do [ -e "$HOST/got" ] && break; sleep 0.05; done
cat "$HOST/got"
""", INTP_HELPER_DRAM_BW_MBPS="34000")
    assert out.stdout == "281600\n", out.stderr


def test_v0_divides_by_the_ceiling_in_bytes(host):
    # Its frozen generator multiplies the MB/s of intp-detect.sh by the factor of Mbit/s.
    generator = _copy(host, "v0-stap-2022")
    needs = ("resolve_mem_bw_max_bps", "preflight_mem_bw_ceiling", "run_profiler_systemtap_v0")
    out = _bash(host, ONCE, f"""{SETUP}
VARIANTS_CSV=v0 V0_GENERATOR="{generator}" V0_RECAL_STP=x
{_functions(BENCH, *needs)}
preflight_mem_bw_ceiling
run_profiler_systemtap_v0 "$HOST/profiler.tsv" 1 $$
""")
    assert out.returncode == 0, out.stderr
    assert "SUBST_MEM_BW_BYTES_PER_SEC=281600000000\n" in (host / "profiler.v0-calibration.kv").read_text()
    assert "/281600000000)" in (generator.parent / "intp.recal.stp").read_text()


@pytest.mark.parametrize("variants", ["v0", "v0.2", "v1.1", "v0.2,v2"])
def test_a_campaign_does_not_start_with_a_placeholder(host, variants):
    script = f"""set -euo pipefail
DETECT_SH="{DETECT}" VARIANTS_CSV={variants} DRY_RUN=0 MEM_BW_MAX_BPS= _MEM_BW_MAX_BPS_RESOLVED= _MEM_BW_SOURCE=
ALLOW_MBW_FALLBACK=${{ALLOW:-0}}
{_functions(BENCH, "log", "warn", "die", "resolve_mem_bw_max_bps", "preflight_mem_bw_ceiling")}
preflight_mem_bw_ceiling >/dev/null
echo "$INTP_BENCH_MEM_BW_MAX_BPS"
"""
    out = _bash(host, FAILS, script)
    assert out.returncode and "placeholder" in out.stderr
    assert _bash(host, FAILS, script, ALLOW="1").stdout == "42656000000\n"
    assert _bash(host, ANSWERS, script).stdout == "281600000000\n"


def test_hibench_does_not_start_with_a_placeholder(host):
    script = f"""set -euo pipefail
REPO_ROOT={REPO} DRY_RUN=${{DRY:-0}} MEM_BW_MAX_BPS=${{GIVEN:-}}
{_functions(HIBENCH, "warn", "die", "resolve_mem_bw_ceiling")}
log() {{ echo "$*" >&2; }}
resolve_mem_bw_ceiling
bash -c 'echo "$INTP_BENCH_MEM_BW_MAX_BPS"'
"""
    out = _bash(host, FAILS, script)
    assert out.returncode and "placeholder" in out.stderr
    assert _bash(host, FAILS, script, INTP_BENCH_ALLOW_MBW_FALLBACK="1").stdout == "42656000000\n"
    assert _bash(host, FAILS, script, DRY="1").returncode == 0
    assert _bash(host, FAILS, script, GIVEN="281600000000").stdout == "281600000000\n"
    assert _bash(host, ANSWERS, script).stdout == "281600000000\n"
    assert _bash(host, ANSWERS, script, GIVEN="281600").returncode, "a ceiling in MB/s"


def test_the_batch_gives_its_values_to_both_scripts(host):
    text = (REPO / "run-big-batch.sh").read_text()
    knobs = text[text.index("# ── Calibration knobs"):text.index("# ── V1 guard")]
    given = {"MEM_BW": "281600000000", "NIC_SPEED": "125000000"}
    out = _bash(host, FAILS, f"set -u -o pipefail\n{knobs}\nenv", MEM_BW_MAX_BPS=given["MEM_BW"], NIC_SPEED_BPS=given["NIC_SPEED"])
    assert f"INTP_BENCH_MEM_BW_MAX_BPS={given['MEM_BW']}\n" in out.stdout
    assert f"INTP_BENCH_NIC_SPEED_BPS={given['NIC_SPEED']}\n" in out.stdout
    assert "INTP_BENCH_" not in _bash(host, FAILS, f"set -u -o pipefail\n{knobs}\nenv").stdout


def test_the_harness_refuses_a_ceiling_in_another_unit(host):
    out = _bash(host, ANSWERS, f'bash "{BENCH}" --help', INTP_BENCH_MEM_BW_MAX_BPS="281600")
    assert out.returncode == 2 and "bytes per second" in out.stderr
    assert _bash(host, ANSWERS, f'bash "{BENCH}" --help', INTP_BENCH_MEM_BW_MAX_BPS="281600000000").returncode == 0
