"""A second cgroup that works during the runs of the overhead stage (DECISIONS.md D70), on a
made-up host: when it starts and ends, where it runs, and what makes a run count."""
from __future__ import annotations

import re
import subprocess
from pathlib import Path

import pytest

HARNESS = Path(__file__).resolve().parents[2] / "bench" / "run-intp-bench.sh"
TEXT = HARNESS.read_text()


def _function(name: str) -> str:
    m = re.search(rf"^{name}\(\) *\{{ [^\n]*\}}\n|^{name}\(\) \{{[^\n]*\n.*?^\}}\n", TEXT, re.S | re.M)
    assert m, f"{name} not found"
    return m.group(0)


def _bash(script: str, **env: str) -> str:
    r = subprocess.run(["bash", "-c", "set -euo pipefail\n" + script], capture_output=True, text=True, env={"PATH": "/usr/bin:/bin", **env})
    assert r.returncode == 0, r.stderr
    return r.stdout


ARM = "".join(map(_function, ("log", "warn", "_overhead_parse_stressng", "_overhead_second_start", "_overhead_run_arm")))
STUBS = """
OVH_WARMUP=0 OVERHEAD_DURATION=0 OVERHEAD_VOLPERT=0 OVERHEAD_RELEASES=() DRY_RUN=0 WAIT_TIMEOUT_S=1 RUN_SEED=1 USE_CGROUP_TARGETING=1
OVERHEAD_SECOND_ARGS="--cpu 16 --cpu-method matrixprod" OVERHEAD_SECOND_LEAD=0 OVERHEAD_SECOND_TAIL=60 CPUSET_A=0-7 CPUSET_B=8-15
VMG_SECOND_CGROUP=/sys/fs/cgroup/intp-vmg-second
launch_workload() {
    echo "launch $5 cpus=${INTP_CPUSET:-A} seconds=$3 args=$4" >&3
    case "$5" in *ovh2*) echo 'stress-ng: metrc: [7] cpu 1000 60.00 900.00 0.10 16.67 1.11' | tee "$2" > "${2%.log}-container.log" ;; esac
    echo 4242
}
run_profiler() { echo "profiler $1" >&3; }
wait_pid_timeout() { echo "waited" >&3; }
stop_workload() { echo "stop $3" >&3; }
record_index() { echo "index $2 ${12}" >&3; }
_overhead_second_runs() { echo "runs? $2" >&3; echo "$RUNS"; }
_overhead_second_end() { echo "end $2" >&3; }
_overhead_proc_stat_snapshot() { :; }; _overhead_cgroup_cpustat_snapshot() { :; }; _overhead_proc_stat_delta_tsv() { :; }; _overhead_cgroup_cpustat_delta_tsv() { :; }
"""


def _arm(tmp_path: Path, env: str, arm: str, second: str, runs: str = "yes", more: str = "") -> tuple[list[str], Path]:
    out = _bash(f"{ARM}{STUBS}{more}\nOUTPUT_DIR={tmp_path} OVERHEAD_SECOND={second} RUNS={runs}\n"
                f"_overhead_run_arm {env} {arm} ref_cpu '--cpu 24' 1 3>&1 > /dev/null 2>&1")
    return out.splitlines(), tmp_path / "overhead" / env / arm / "ref_cpu" / "rep1"


@pytest.mark.parametrize("arm", ["_baseline", "v2.1", "v3.3"])
@pytest.mark.parametrize("env", ["bare", "container"])
def test_the_second_load_works_before_the_measured_one_and_until_it_is_over(tmp_path, env, arm):
    """In every arm, the one without a profiler included, or the cost would hold its work too."""
    seen, d = _arm(tmp_path, env, arm, "shared")
    words = [x.split()[0] for x in seen]
    first, load = (x for x in seen if x.startswith("launch"))
    assert "ovh2" in first and "cpus=0-7" in first and "args=--cpu 16 --cpu-method matrixprod" in first
    assert "ovh2" not in load and "cpus=A" in load and "args=--cpu 24" in load
    assert "seconds=60" in first and "seconds=0" in load            # the second one would run longer by itself
    assert words.index("runs?") < seen.index(load) < words.index("waited") < len(words) - 1 - words[::-1].index("runs?") < words.index("end") < words.index("stop")
    tsv = dict(x.split("\t") for x in (d / "second.tsv").read_text().splitlines())
    assert tsv == {"where": "shared", "args": "--cpu 16 --cpu-method matrixprod", "lead_s": "0", "ran_before": "yes", "alive_at_end": "yes", "bogo_ops_per_s_real": "16.670"}
    assert "second=shared" in (d / "run.meta").read_text() and (d / "elapsed_s").exists()


def test_apart_is_the_other_cpu_set(tmp_path):
    seen, _ = _arm(tmp_path, "container", "v3.3", "apart")
    assert "cpus=8-15" in next(x for x in seen if "ovh2" in x)


def test_without_the_option_nothing_else_starts(tmp_path):
    seen, d = _arm(tmp_path, "bare", "v2.1", "")
    assert [x.split()[0] for x in seen] == ["launch", "profiler", "waited", "stop", "index"]
    assert not (d / "second.tsv").exists() and "second" not in (d / "run.meta").read_text()


def test_a_second_load_that_does_not_start_leaves_a_run_to_do_again(tmp_path):
    """Without elapsed_s the next start of the campaign measures this arm again."""
    seen, d = _arm(tmp_path, "container", "v2.1", "shared", runs="no")
    assert [x.split()[0] for x in seen] == ["launch", "runs?", "end", "index"]
    assert seen[-1] == "index v2.1 second_failed" and not (d / "elapsed_s").exists()


def test_a_second_load_that_ends_early_is_written_down(tmp_path):
    """The queue leaves out a run whose second load was gone when the measured one ended."""
    more = '_overhead_second_runs() { n=$(cat "$OUTPUT_DIR/n" 2>/dev/null || echo 0); echo $((n + 1)) > "$OUTPUT_DIR/n"; [ "$n" = 0 ] && echo yes || echo no; }'
    _, d = _arm(tmp_path, "bare", "_baseline", "shared", more=more)
    tsv = dict(x.split("\t") for x in (d / "second.tsv").read_text().splitlines())
    assert tsv["ran_before"] == "yes" and tsv["alive_at_end"] == "no"


def test_in_a_guest_the_second_cgroup_is_one_of_the_guest(tmp_path):
    """The profiler of a guest sees only the cgroups of its own kernel, so the second load starts
    inside the same guest, after the boot and before the measured load."""
    more = f"""
launch_workload() {{ printf 'INTP_VMG_TMPDIR=/t\\nINTP_VMG_SSHPORT=22\\nINTP_VMG_GUEST_PID=0\\nINTP_VMG_GUEST_CGROUP=/sys/fs/cgroup/intp-vmg-wl\\n' > "$(dirname "$2")/.vmg-state"; echo "boot $5" >&3; echo 4242; }}
_vmg_stage_checkout() {{ echo "checkout" >&3; }}
_vmg_start_second() {{ echo "second $3 seconds=$5 args=$4" >&3; }}
_vmg_second_runs() {{ echo "runs? $3" >&3; [ "$RUNS" = yes ]; }}
_vmg_start_workload() {{ echo "load $3 args=$4" >&3; echo 77; }}
_vmg_collect_log() {{ echo "collect alone" >&3; }}
_vmg_collect_with_second() {{ echo "collect both $3 $4" >&3; echo 'stress-ng: metrc: [7] cpu 500 60.00 900.00 0.10 8.33 0.55' > "$6"; echo yes; }}
"""
    seen, d = _arm(tmp_path, "vm-guest", "v3.3", "shared", more=more)
    assert [x.split()[0] for x in seen] == ["boot", "checkout", "second", "runs?", "load", "profiler", "collect", "stop", "index"]
    assert seen[2] == "second /sys/fs/cgroup/intp-vmg-second seconds=60 args=--cpu 16 --cpu-method matrixprod" and seen[6] == "collect both /sys/fs/cgroup/intp-vmg-wl /sys/fs/cgroup/intp-vmg-second"
    tsv = dict(x.split("\t") for x in (d / "second.tsv").read_text().splitlines())
    assert tsv["ran_before"] == tsv["alive_at_end"] == "yes" and tsv["bogo_ops_per_s_real"] == "8.330"
    seen, d = _arm(tmp_path / "no", "vm-guest", "v3.3", "shared", runs="no", more=more)
    assert [x.split()[0] for x in seen] == ["boot", "checkout", "second", "runs?", "stop", "index"] and not (d / "elapsed_s").exists()
    seen, _ = _arm(tmp_path / "alone", "vm-guest", "v3.3", "", more=more)
    assert [x.split()[0] for x in seen] == ["boot", "checkout", "load", "profiler", "collect", "stop", "index"] and seen[4] == "collect alone"


@pytest.mark.parametrize("second, envs, targeting, wrong", [
    ("", "bare,container,vm-guest,container-lxc", "0", ""), ("shared", "bare,container,vm-guest", "1", ""), ("apart", "bare,container", "1", ""),
    ("apart", "container,vm-guest", "1", "a guest has no CPUs apart"), ("near", "container", "1", "wants shared or apart"),
    ("shared", "bare", "0", "cgroups of their own"), ("shared", "container-lxc", "1", "not in 'container-lxc'")])
def test_where_the_second_cgroup_can_be(second, envs, targeting, wrong):
    out = _bash(f"""{''.join(map(_function, ('log', 'die', 'check_overhead_second')))}
OVERHEAD_SECOND={second} ENVS_CSV={envs} USE_CGROUP_TARGETING={targeting}
(check_overhead_second && echo fine) 2>&1 || true""")
    assert wrong in out if wrong else out.strip() == "fine"


def test_the_end_of_a_second_load_lets_it_say_what_it_did(tmp_path):
    """stress-ng prints its operations when it ends by SIGTERM, not when it is killed. In a
    container the first process is the shell that started it, which gets no signal."""
    fake = tmp_path / "stress-ng"
    fake.write_text('#!/bin/bash\ntrap "echo said >> $1; exit 0" TERM\nwhile :; do sleep 0.1; done\n')
    fake.chmod(0o755)
    out = _bash(f"""{''.join(map(_function, ('log', 'warn', '_overhead_second_end')))}
DRY_RUN=0
stop_workload() {{ echo "stop $1 $3 cgroup=$4"; }}
{fake} {tmp_path}/bare > /dev/null 2>&1 &
sleep 0.3
_overhead_second_end bare name $!
bash -c 'trap "echo shell >> {tmp_path}/container" TERM; {fake} {tmp_path}/container; echo after >> {tmp_path}/container' > /dev/null 2>&1 &
sleep 0.3
_overhead_second_end container name2 $!""")
    assert out.splitlines() == ["stop bare name cgroup=/sys/fs/cgroup/intp-bench-name", "stop container name2 cgroup="]
    assert (tmp_path / "bare").read_text() == "said\n" and (tmp_path / "container").read_text() == "said\nafter\n"


def test_in_a_guest_the_loads_are_found_by_their_cgroups(tmp_path):
    """Two stress-ng run in the guest, so the name does not tell them apart. Here the guest is
    this machine: ssh runs its command in a shell, and two made-up cgroups hold the pids."""
    bin_ = tmp_path / "bin"
    bin_.mkdir()
    (bin_ / "stress-ng").write_text("#!/usr/bin/python3\nimport signal, sys, time\n"
                                    "def end(*_):\n    open(sys.argv[1], 'a').write('int\\n'); sys.exit(0)\n"
                                    "signal.signal(signal.SIGINT, end)\ntime.sleep(float(sys.argv[2]))\n")
    (bin_ / "sudo").write_text('#!/bin/sh\nexec "$@"\n')
    for f in bin_.iterdir():
        f.chmod(0o755)
    (tmp_path / "key").touch()
    out = _bash(f"""{''.join(map(_function, ('log', 'warn', '_vmg_second_runs', '_vmg_collect_with_second')))}
{re.search(r"^VMG_MAIN_OF=.*$", TEXT, re.M).group(0)}
VMG_SSH_OPTS=(-q)
ssh() {{ sh -c "${{@: -1}}"; }}
cd {tmp_path}; mkdir wl second gone
_vmg_second_runs {tmp_path} 22 {tmp_path}/gone || echo "nothing runs in an empty cgroup"
stress-ng {tmp_path}/wl.said 0.6 > /dev/null 2>&1 & echo $! > wl/cgroup.procs
stress-ng {tmp_path}/second.said 60 > /dev/null 2>&1 & echo $! > second/cgroup.procs
sleep 0.3
_vmg_second_runs {tmp_path} 22 {tmp_path}/second && echo "the second one runs"
echo "alive: $(_vmg_collect_with_second {tmp_path} 22 {tmp_path}/wl {tmp_path}/second {tmp_path}/a.log {tmp_path}/b.log 2> /dev/null)"
kill -0 $(cat second/cgroup.procs) 2> /dev/null || echo "the second one is over"
echo "alive: $(_vmg_collect_with_second {tmp_path} 22 {tmp_path}/wl {tmp_path}/second {tmp_path}/a.log {tmp_path}/b.log 2> /dev/null)"
""", PATH=f"{bin_}:/usr/bin:/bin")
    assert out.splitlines() == ["nothing runs in an empty cgroup", "the second one runs", "alive: yes", "the second one is over", "alive: no"]
    assert (tmp_path / "second.said").read_text() == "int\n" and not (tmp_path / "wl.said").exists()   # the measured load ended by itself
