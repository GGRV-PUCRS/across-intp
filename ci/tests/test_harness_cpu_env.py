"""What the harness does with the clock of the processor, on a made-up host.

For its runs it sets the frequency governor to `performance`, and it puts the
old ones back at the end. It leaves turbo alone, unless it is told to limit the
clock. It records both, the deepest idle state that is on, and how often the CPUs
slowed down because of heat while the runs went on.
"""
from __future__ import annotations

import re
import subprocess
from pathlib import Path

import pytest

HARNESS = Path(__file__).resolve().parents[2] / "bench" / "run-intp-bench.sh"
FUNCTIONS = ("log", "warn", "die", "turbo_state", "deepest_idle", "throttle_events", "setup_cpu_env",
             "restore_cpu_env")


def _function(name: str) -> str:
    text = HARNESS.read_text()
    m = re.search(rf"^{name}\(\) *\{{ [^\n]*\}}\n|^{name}\(\) \{{\n.*?^\}}\n", text, re.S | re.M)
    assert m, f"{name} not found in {HARNESS.name}"
    return m.group(0)


@pytest.fixture
def host(tmp_path):
    cpu = tmp_path / "cpu"
    for i in range(2):
        for part in ("cpufreq", "thermal_throttle"):
            (cpu / f"cpu{i}" / part).mkdir(parents=True)
        (cpu / f"cpu{i}" / "cpufreq" / "scaling_governor").write_text("schedutil\n")
        (cpu / f"cpu{i}" / "cpufreq" / "scaling_max_freq").write_text("3400000\n")
        for kind in ("core", "package"):
            (cpu / f"cpu{i}" / "thermal_throttle" / f"{kind}_throttle_count").write_text("3\n")
    (cpu / "intel_pstate").mkdir()
    (cpu / "intel_pstate" / "no_turbo").write_text("0\n")
    (tmp_path / "autogroup").write_text("1\n")
    (tmp_path / "metadata.txt").write_text("")
    return tmp_path


def _run(host: Path, during: str = "", limit: str = "", check: bool = True) -> subprocess.CompletedProcess:
    body = "".join(map(_function, FUNCTIONS)).replace("/sys/devices/system/cpu", f"{host}/cpu")
    body = body.replace("/proc/sys/kernel/sched_autogroup_enabled", f"{host}/autogroup")
    script = f"""set -euo pipefail
DRY_RUN=0 SET_CPU_GOVERNOR=1 CPU_MAX_KHZ={limit} OUTPUT_DIR={host} _ORIG_GOVERNORS= _ORIG_MAX_KHZ= _ORIG_AUTOGROUP= _ORIG_THROTTLE=
{body}
trap restore_cpu_env EXIT
setup_cpu_env
echo "during: $(cat {host}/cpu/cpu*/cpufreq/scaling_governor | tr '\\n' ' ')turbo $(turbo_state)"
echo "limit: $(cat {host}/cpu/cpu*/cpufreq/scaling_max_freq | tr '\\n' ' ')"
{during}
restore_cpu_env
restore_cpu_env
"""
    return subprocess.run(["bash", "-c", script], capture_output=True, text=True, check=check)


def _values(host: Path, name: str) -> list[str]:
    return [p.read_text().strip() for p in sorted(host.glob(f"cpu/cpu*/cpufreq/{name}"))]


def test_the_governor_is_performance_during_the_runs_only(host):
    out = _run(host).stdout
    assert "during: performance performance turbo on" in out
    assert _values(host, "scaling_governor") == ["schedutil"] * 2


def test_the_clock_has_no_limit_by_default(host):
    assert "limit: 3400000 3400000" in _run(host).stdout


def test_a_limit_of_the_clock_holds_during_the_runs_only(host):
    out = _run(host, limit="2100000").stdout
    assert "limit: 2100000 2100000" in out and "during: performance performance" in out
    assert _values(host, "scaling_max_freq") == ["3400000"] * 2
    assert _values(host, "scaling_governor") == ["schedutil"] * 2


def test_a_host_that_does_not_take_the_limit_ends_the_run(host):
    for p in host.glob("cpu/cpu*/cpufreq/scaling_max_freq"):
        p.unlink()
    run = _run(host, limit="2100000", check=False)
    assert run.returncode == 1 and "does not take INTP_BENCH_CPU_MAX_KHZ=2100000" in run.stderr
    assert _values(host, "scaling_governor") == ["schedutil"] * 2


def test_a_run_that_a_preflight_ends_puts_the_clock_back():
    main = _function("main")
    assert main.index("trap restore_cpu_env EXIT") < main.index("setup_cpu_env\n") < main.index("preflight_workdir")


def test_a_cool_host_records_no_thermal_event(host):
    run = _run(host)
    assert (host / "metadata.txt").read_text() == "cpu_throttle_events=0\n"
    assert "WARN" not in run.stderr


def test_a_hot_host_is_reported(host):
    run = _run(host, f"echo 5 >{host}/cpu/cpu1/thermal_throttle/core_throttle_count")
    assert (host / "metadata.txt").read_text() == "cpu_throttle_events=2\n"
    assert "counted 2 slowdowns because of heat" in run.stderr


@pytest.mark.parametrize(("switch", "value", "state"), [
    ("intel_pstate/no_turbo", "1", "off"), ("cpufreq/boost", "1", "on"), ("cpufreq/boost", "0", "off"), (None, "", "unknown")])
def test_the_state_of_turbo(host, switch, value, state):
    (host / "cpu" / "intel_pstate" / "no_turbo").unlink()
    if switch:
        (host / "cpu" / switch).parent.mkdir(exist_ok=True)
        (host / "cpu" / switch).write_text(value + "\n")
    assert f"turbo {state}\n" in _run(host).stdout


@pytest.mark.parametrize(("off", "deepest"), [((), "C6"), (("C6",), "C1E"), (None, "unknown")])
def test_the_deepest_idle_state_that_is_on(host, off, deepest):
    for i, name in enumerate(("POLL", "C1E", "C6") if off is not None else ()):
        state = host / "cpu" / "cpu0" / "cpuidle" / f"state{i}"
        state.mkdir(parents=True)
        (state / "name").write_text(name + "\n")
        (state / "disable").write_text("1\n" if name in off else "0\n")
    assert f"idle {deepest}\n" in _run(host, "echo idle $(deepest_idle)").stdout


def test_a_host_without_the_counters(host):
    for p in host.glob("cpu/cpu*/thermal_throttle/*"):
        p.unlink()
    _run(host)
    assert (host / "metadata.txt").read_text() == "cpu_throttle_events=unknown\n"
