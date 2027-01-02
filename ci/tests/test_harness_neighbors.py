"""The neighbor stage of the harness (DECISIONS.md D63), on a made-up host: what runs in a
round and in which order, what a pair starts, and what the host counts for each VM."""
from __future__ import annotations

import re
import subprocess
from collections import Counter
from pathlib import Path

import pytest

HARNESS = Path(__file__).resolve().parents[2] / "bench" / "run-intp-bench.sh"
TEXT = HARNESS.read_text()


def _function(name: str) -> str:
    m = re.search(rf"^{name}\(\) *\{{ [^\n]*\}}\n|^{name}\(\) \{{[^\n]*\n.*?^\}}\n", TEXT, re.S | re.M)
    assert m, f"{name} not found"
    return m.group(0)


def _array(name: str) -> str:
    m = re.search(rf"^{name}=\(\n.*?^\)\n", TEXT, re.S | re.M)
    assert m, f"{name} not found"
    return m.group(0)


def _bash(script: str, **env: str) -> str:
    r = subprocess.run(["bash", "-c", "set -euo pipefail\n" + script], capture_output=True, text=True, env={"PATH": "/usr/bin:/bin", **env})
    assert r.returncode == 0, r.stderr
    return r.stdout


STAGE = "".join(map(_function, ("log", "warn", "workload_selected", "_overhead_subseed", "_overhead_shuffle_into", "stage_neighbors"))) \
    + _array("NEIGHBOR_VICTIMS") + _array("NEIGHBORS") + _array("NEIGHBORS_BY_NAME")


def _stage(out: Path, envs="vm-guest", reps=2, seed=63, only="", stop_in_round=0) -> list[list[str]]:
    """The pairs that the stage starts, as (environment, variant, pair, victim, neighbor, round, boot only)."""
    text = _bash(f"""{STAGE}
OUTPUT_DIR={out} RUN_SEED={seed} REPS={reps} ENVS=({envs}) VARIANTS=(v2.1 v3.3) WORKLOAD_NAMES=({only})
_run_pair() {{
    printf 'PAIR;%s;%s;%s;%s;%s;%s;%s\\n' "$1" "$2" "$3" "$4" "$5" "$7" "${{INTP_VMG_BOOT_ONLY:-0}}"
    [ "$7" != {stop_in_round} ] || touch {out}/STOP
}}
stage_neighbors""")
    return [line.split(";")[1:] for line in text.splitlines() if line.startswith("PAIR")]


def test_a_round_has_every_cell_once(tmp_path):
    runs = _stage(tmp_path)
    for r in "12":
        cells = Counter((x[1], x[2]) for x in runs if x[5] == r)
        assert len(cells) == 2 * 5 * 6 and set(cells.values()) == {1}
    assert {x[6] for x in runs} == {"1"}                # the victim's load waits for the neighbor


def test_the_order_is_random_and_comes_back(tmp_path):
    (tmp_path / "a").mkdir()
    (tmp_path / "b").mkdir()
    first = _stage(tmp_path / "a")
    assert first == _stage(tmp_path / "b")
    assert [x[1:3] for x in first if x[5] == "1"] != [x[1:3] for x in first if x[5] == "2"]
    order = (tmp_path / "a/neighbors-order.tsv").read_text().splitlines()
    assert order[0].split("\t") == ["round", "position", "env", "variant", "pair"]
    assert [x.split("\t")[2:] for x in order[1:]] == [x[:3] for x in first]
    _stage(tmp_path / "a", reps=3)                       # going on with more rounds writes each cell once
    assert len((tmp_path / "a/neighbors-order.tsv").read_text().splitlines()) == 1 + 3 * 60


def test_an_idle_neighbor_is_a_vm(tmp_path):
    runs = _stage(tmp_path, envs="bare", reps=1)
    assert {x[2].split("__vs__")[1] for x in runs} == {"none", "cpu", "membw1", "membw3", "app05_membw"}
    assert {x[6] for x in runs} == {"0"}


def test_the_disk_and_network_neighbors_run_only_by_name(tmp_path):
    """D78: without --workloads the stage is that of D63; a pair with one of the two runs when it is named."""
    (tmp_path / "a").mkdir()
    (tmp_path / "b").mkdir()
    assert not [x for x in _stage(tmp_path / "a", reps=1) if "app13_disk" in x[2] or "app11_net" in x[2]]
    victims = ("app01_ml_llc", "app07_ordering", "app10_search", "app11_sort_net", "app13_query_scan")
    only = " ".join(f"{v}__vs__{n}" for v in victims for n in ("idle", "app13_disk", "app11_net"))
    runs = _stage(tmp_path / "b", reps=2, seed=78, only=only)
    assert Counter(x[5] for x in runs) == {"1": 30, "2": 30}
    assert Counter(x[4] for x in runs) == {"IDLE": 20, "--hdd 8 --hdd-bytes 4G --hdd-write-size 1M": 20, "--sock 16 --sock-port 23520": 20}
    assert not [x for x in _stage(tmp_path / "a", envs="bare", reps=1, only="app10_search") if "app13_disk" in x[2]]   # a victim's name alone does not select them


def test_stop_ends_after_the_round_that_runs(tmp_path):
    assert Counter(x[5] for x in _stage(tmp_path, reps=5, stop_in_round=2)) == {"1": 60, "2": 60}


def test_only_the_pairs_that_were_asked_for(tmp_path):
    runs = _stage(tmp_path, reps=1, only="app10_search app13_query_scan__vs__cpu")
    assert Counter(x[2].split("__vs__")[0] for x in runs) == {"app10_search": 12, "app13_query_scan": 2}


def _pair(tmp_path: Path, env: str, neighbor: str) -> list[str]:
    out = _bash(f"""{_function('log')}{_function('warn')}{_function('_run_pair')}
OUTPUT_DIR={tmp_path} DURATION=60 WARMUP=15 COOLDOWN=10 DRY_RUN=0 CPUSET_B=16-31
sleep() {{ :; }}
launch_workload() {{
    echo "launch;$1;$4;${{INTP_CPUSET:-}};boot=${{INTP_VMG_BOOT_ONLY:-0}}" >> {tmp_path}/calls
    printf 'INTP_VMG_TMPDIR=/n INTP_VMG_SSHPORT=12201 INTP_VMG_GUEST_CGROUP=/cg\\n' > "$(dirname "$2")/.vmg-state"
    echo 4242
}}
run_one() {{ echo "victim;$5;neighbor=${{INTP_NEIGHBOR_PID:-}};attack=${{INTP_VMG_ATTACK_ARGS:-}}" >> {tmp_path}/calls; }}
PORTABLE_METRICS=1
_vmg_collect_log() {{ echo "log;$1;$2;$(basename "$3")" >> {tmp_path}/calls; }}
stop_workload() {{ echo "stop;$2" >> {tmp_path}/calls; }}
_run_pair {env} v2.1 victim__vs__x "--cache 1" "{neighbor}" neighbor 1
cat {tmp_path}/calls""")
    return [x for x in out.splitlines() if not x.startswith("[")]


@pytest.mark.parametrize("env", ["bare", "vm-guest"])
def test_alone_means_that_nothing_else_starts(tmp_path, env):
    assert _pair(tmp_path, env, "NONE") == ["victim;--cache 1;neighbor=0;attack="]


def test_an_idle_vm_gets_no_load(tmp_path):
    assert _pair(tmp_path, "vm-guest", "IDLE") == [
        "launch;vm-guest;IDLE;16-31;boot=1", "victim;--cache 1;neighbor=4242;attack=", "stop;4242"]


def test_a_neighbor_in_a_vm(tmp_path):
    assert _pair(tmp_path, "vm-guest", "--stream 3") == [
        "launch;vm-guest;--stream 3;16-31;boot=1", "victim;--cache 1;neighbor=4242;attack=--stream 3",
        "log;/n;12201;antagonist-guest.log", "stop;4242"]


def test_going_on_starts_no_neighbor_for_a_pair_that_is_done(tmp_path):
    """The neighbor would cost its boot for nothing, and its empty log would replace the first."""
    done = tmp_path / "vm-guest/v2.1/pairwise/victim__vs__x/rep1"
    done.mkdir(parents=True)
    (done / "portable.tsv.samples").write_text("60\n")
    (done / "run.json").write_text('{"notes": ""}')
    (done / "antagonist-guest.log").write_text("operations of the neighbor\n")
    (tmp_path / "calls").write_text("")
    assert _pair(tmp_path, "vm-guest", "--stream 3") == []
    assert (done / "antagonist-guest.log").read_text() == "operations of the neighbor\n"
    (done / "run.json").write_text('{"notes": "workload_not_running"}')         # no load: once more
    assert "victim;--cache 1;neighbor=4242;attack=--stream 3" in _pair(tmp_path, "vm-guest", "--stream 3")


@pytest.mark.parametrize("files, again", [({"portable.tsv.samples": "60\n", "run.json": '{"notes": ""}'}, False),
                                          ({"portable.tsv.samples": "31\n"}, True),               # stopped by hand, or a crash
                                          ({"portable.tsv": "netp\n1\n2\n"}, True)])
def test_a_run_that_was_cut_short_runs_again(tmp_path, files, again):
    done = tmp_path / "vm-guest/v2.1/pairwise/victim__vs__x/rep1"
    done.mkdir(parents=True)
    for name, text in files.items():
        (done / name).write_text(text)
    (tmp_path / "calls").write_text("")
    assert bool(_pair(tmp_path, "vm-guest", "--stream 3")) == again
    text = _function("run_one")
    guard = text[text.index("    local _samples_check="):text.index('    if ! variant_kernel_ok "$variant"; then')]
    out = _bash(f"{_function('log')}\nf() {{\nlocal env=vm-guest variant=v2.1 stage=pairwise wl_id=victim__vs__x rep=1\n"
                f"local _outdir_check={done} _prof_check={done}/portable.tsv\n{guard}echo runs\n}}\nf")
    assert (out.split()[-1] == "runs") == again


def test_a_guest_that_resists_ends_no_campaign(tmp_path):
    """stop_workload returns 2 when it needed SIGKILL, and the harness runs under set -e."""
    out = _bash(f"""{_function('log')}{_function('warn')}{_function('_run_pair')}
OUTPUT_DIR={tmp_path} DURATION=60 WARMUP=15 COOLDOWN=10 DRY_RUN=0 CPUSET_B=16-31 PORTABLE_METRICS=1
sleep() {{ :; }}; run_one() {{ :; }}; _vmg_collect_log() {{ :; }}; launch_workload() {{ echo 4242; }}; stop_workload() {{ return 2; }}
_run_pair vm-guest v2.1 victim__vs__x "--cache 1" "--stream 3" neighbor 1 2>&1
echo goes on""")
    assert "did not stop by itself" in out and out.rstrip().endswith("goes on")


@pytest.mark.parametrize("env, asks", [({}, True), ({"INTP_BENCH_VM_PACKAGES": "0"}, False)])
def test_what_a_guest_fetches_when_it_boots(tmp_path, env, asks):
    text = _function("launch_workload_vm_guest")
    part = text[text.index('    local packages="package_update'):text.index('    cat > "$tmpdir/meta-data"')]
    _bash(f"f() {{\nlocal tmpdir={tmp_path} pubkey=ssh-ed25519\n{part}}}\nf", **env)
    data = (tmp_path / "user-data").read_text()
    assert data.startswith("#cloud-config\npackage_update: ") and ("packages: [stress-ng" in data) == asks
    assert ("package_update: true" in data) == asks and "\nusers:\n  - name: intp\n" in data
    assert ("apt-daily-upgrade.timer" in data) != asks


def test_the_checkout_goes_into_a_guest_once(tmp_path):
    """The second copy would be part of the load that is measured."""
    (tmp_path / "key").write_text("")
    out = _bash(f"""{_function('log')}{_function('warn')}{_function('_vmg_stage_checkout')}
VMG_SSH_OPTS=(-q) REPO_ROOT=/r; ssh() {{ :; }}; rsync() {{ echo copied; return "${{FAILS:-0}}"; }}
FAILS=1 _vmg_stage_checkout {tmp_path} 12200 2>/dev/null; echo again; _vmg_stage_checkout {tmp_path} 12200; _vmg_stage_checkout {tmp_path} 12200""")
    assert out.split() == ["copied", "again", "copied"]


@pytest.mark.parametrize("env, nodes", [({"INTP_BENCH_MEMS": "0"}, "0"), ({}, None)])
def test_the_memory_nodes_of_the_loads(env, nodes):
    online = Path("/sys/devices/system/node/online")
    host = online.read_text().strip() if online.exists() else "0"
    assert _bash(f"{_function('_bench_mems')}_bench_mems", **env) == (nodes or host)
    assert TEXT.count('mems="$(_bench_mems)"') == 2 and TEXT.count('--cpuset-mems="$INTP_BENCH_MEMS"') == 2


def test_the_disk_of_a_guest_is_in_the_work_directory(tmp_path):
    """/tmp is in memory on many systems, and the disk of a guest is not to be."""
    functions = _function("_workdir_common") + _function("_vm_mktemp")
    d = Path(_bash(f"{functions}\nWORKDIR_HOST={tmp_path}\n_vm_mktemp intp-vmg").strip())
    assert d.parent == tmp_path and d.is_dir()
    other = tmp_path / "tmp"
    other.mkdir()
    d = Path(_bash(f"{functions}\nWORKDIR_HOST=engine\n_vm_mktemp intp-vmg", TMPDIR=str(other)).strip())
    assert d.parent == other
    assert len(re.findall(r'tmpdir="\$\(_vm_mktemp intp-vm[gf]?\)"', TEXT)) == 3 and "mktemp -d -t intp" not in TEXT


def test_the_cost_in_a_container_has_a_throughput(tmp_path):
    """workload.log has only the id of the container; its log ends a moment after it."""
    out = _bash(f"""{''.join(map(_function, ('log', 'warn', '_overhead_parse_stressng', '_overhead_run_arm')))}
OUTPUT_DIR={tmp_path} OVH_WARMUP=0 OVERHEAD_DURATION=0 OVERHEAD_VOLPERT=0 OVERHEAD_SECOND= OVERHEAD_SECOND_LEAD=0 OVERHEAD_SECOND_TAIL=0 OVERHEAD_RELEASES=() DRY_RUN=0 WAIT_TIMEOUT_S=1 RUN_SEED=1
launch_workload() {{
    echo 8908c8c7 > "$2"
    ( sleep 0.5; echo 'stress-ng: metrc: [7] cpu 324138 25.00 399.81 0.07 12964.03 810.59' > "$(dirname "$2")/workload-container.log" ) > /dev/null 2>&1 &
    echo 4242
}}
wait_pid_timeout() {{ :; }}; stop_workload() {{ :; }}; record_index() {{ :; }}
_overhead_proc_stat_snapshot() {{ :; }}; _overhead_cgroup_cpustat_snapshot() {{ :; }}; _overhead_proc_stat_delta_tsv() {{ :; }}
_overhead_run_arm container _baseline ref_cpu "--cpu 24" 1
cat {tmp_path}/overhead/container/_baseline/ref_cpu/rep1/throughput.tsv""")
    assert "bogo_ops_per_s_real\t12964.030" in out


@pytest.mark.parametrize("targeting, scope", [("1", "/sys/fs/cgroup/intp-bench-intp-bench-ovh-v2.1-ref_cpu-1-"), ("0", "")])
def test_the_cost_on_bare_metal_is_read_in_the_cgroup_of_the_load(tmp_path, targeting, scope):
    """The launcher runs in a subshell, so the name of the cgroup does not come back from it."""
    out = _bash(f"""{''.join(map(_function, ('log', 'warn', '_overhead_parse_stressng', '_overhead_run_arm')))}
OUTPUT_DIR={tmp_path} OVH_WARMUP=0 OVERHEAD_DURATION=0 OVERHEAD_VOLPERT=0 OVERHEAD_SECOND= OVERHEAD_SECOND_LEAD=0 OVERHEAD_SECOND_TAIL=0 OVERHEAD_RELEASES=() DRY_RUN=0 WAIT_TIMEOUT_S=1 RUN_SEED=1 USE_CGROUP_TARGETING={targeting}
launch_workload() {{ CURRENT_WORKLOAD_CGROUP=lost; echo 4242; }}; run_profiler() {{ echo "scope=$5;" >&3; }}
wait_pid_timeout() {{ :; }}; stop_workload() {{ echo "stopped=$4;" >&3; }}; record_index() {{ :; }}
_overhead_proc_stat_snapshot() {{ :; }}; _overhead_cgroup_cpustat_snapshot() {{ :; }}; _overhead_proc_stat_delta_tsv() {{ :; }}; _overhead_cgroup_cpustat_delta_tsv() {{ :; }}
_overhead_run_arm bare v2.1 ref_cpu "--cpu 24" 1 3>&1 > /dev/null 2>&1""")
    seen = dict(x.split("=", 1) for x in out.replace("\n", "").split(";") if x)
    assert seen["scope"] == seen["stopped"] and seen["scope"].startswith(scope) and bool(seen["scope"]) == bool(scope)


def test_another_release_runs_in_the_same_rounds_with_its_own_binaries(tmp_path):
    """Every round has the load alone and both variants of both releases, in a random order, and
    the next arm has the binaries of this checkout again."""
    out = _bash(f"""{''.join(map(_function, ('log', 'warn', 'workload_selected', 'variant_selected', 'release_bin', '_overhead_subseed', '_overhead_shuffle_into',
                                             '_overhead_parse_stressng', '_overhead_run_arm', 'stage_overhead')))}
OUTPUT_DIR={tmp_path} OVH_WARMUP=0 OVERHEAD_DURATION=0 OVERHEAD_VOLPERT=0 OVERHEAD_SECOND= OVERHEAD_SECOND_LEAD=0 OVERHEAD_SECOND_TAIL=0 DRY_RUN=0 WAIT_TIMEOUT_S=1 RUN_SEED=1 USE_CGROUP_TARGETING=1 REPS=3
OVERHEAD_RELEASES=(old=/srv/old) OVERHEAD_REFS=("ref_cpu|--cpu 1") ENVS=(bare) VARIANTS=(v2.1 v3.3) WORKLOAD_NAMES=()
V2_1_BIN=/here/v2.1 V3_3_BIN=/here/v3.3
variant_kernel_ok() {{ :; }}; launch_workload() {{ echo "load $5" >&3; echo 4242; }}
run_profiler() {{ echo "arm $1 $V2_1_BIN $V3_3_BIN" >&3; }}
wait_pid_timeout() {{ :; }}; stop_workload() {{ :; }}; record_index() {{ echo "index $2" >&3; }}
_overhead_proc_stat_snapshot() {{ :; }}; _overhead_cgroup_cpustat_snapshot() {{ :; }}; _overhead_proc_stat_delta_tsv() {{ :; }}; _overhead_cgroup_cpustat_delta_tsv() {{ :; }}
stage_overhead 3>&1 > /dev/null 2>&1""")
    lines = [x.split() for x in out.splitlines()]
    assert Counter(x[1] for x in lines if x[0] == "index") == dict.fromkeys(("_baseline", "v2.1", "v3.3", "v2.1@old", "v3.3@old"), 3)
    arms = Counter(tuple(x[1:]) for x in lines if x[0] == "arm")
    old = "/srv/old/variants/v2.1-c-abi-cgroup/intp-c-abi-cgroup", "/srv/old/variants/v3.3-ebpf-core-cgroup/intp-ebpf-core-cgroup"
    assert arms == {("v2.1", "/here/v2.1", "/here/v3.3"): 3, ("v3.3", "/here/v2.1", "/here/v3.3"): 3, ("v2.1", *old): 3, ("v3.3", *old): 3}
    assert not any("@" in x[1] for x in lines if x[0] == "load")          # docker does not take the sign in a name
    assert len({tuple(x[1] for x in lines if x[0] == "index")[i:i + 5] for i in (0, 5, 10)}) > 1


@pytest.mark.parametrize("rel, envs, wrong", [("old=TREE", "bare,container", ""), ("old", "bare", "wants NAME=/PATH"), ("old=TREE", "bare,vm-guest", "a guest gets"),
                                              ("old=/nowhere", "bare", "no binary at /nowhere/variants/v2.1-c-abi-cgroup/intp-c-abi-cgroup")])
def test_a_release_that_cannot_run_ends_the_harness_at_once(tmp_path, rel, envs, wrong):
    for f in ("v2.1-c-abi-cgroup/intp-c-abi-cgroup", "v3.3-ebpf-core-cgroup/intp-ebpf-core-cgroup"):
        b = tmp_path / "variants" / f
        b.parent.mkdir(parents=True)
        b.touch(0o755)
    out = _bash(f"""{''.join(map(_function, ('log', 'die', 'variant_selected', 'release_bin', 'check_overhead_releases')))}
OVERHEAD_RELEASES=({rel.replace("TREE", str(tmp_path))}) ENVS_CSV={envs} VARIANTS=(v2.1 v3.3)
(check_overhead_releases && echo fine) 2>&1 || true""")
    assert wrong in out if wrong else out.strip() == "fine"


def test_the_time_of_a_guest_counts_once():
    """The kernel has it in `user` and again in `guest`."""
    out = _bash(_function("_overhead_proc_stat_delta_tsv") + '_overhead_proc_stat_delta_tsv "0 0 0 0 0 0 0 0 0 0" "700 0 100 1000 50 0 0 0 600 0"')
    x = dict(line.split("\t") for line in out.splitlines())
    assert (x["guest"], x["busy"], x["total"]) == ("600", "800", "1850")


def test_a_capture_that_did_not_come_back_is_one_failed_run(tmp_path):
    """The harness runs under set -e, and a copy out of a guest can fail."""
    text = _function("run_one")
    scope = text[text.index("    local _hdr_scope\n"):text.index('    [ "$DRY_RUN" -eq 0 ] && sleep "$COOLDOWN"')]
    count = text[text.index("    local samples=0\n"):text.index("    local elapsed=$((")]
    (tmp_path / "portable.tsv.samples").write_text("")
    out = _bash(f"f() {{\nlocal prof={tmp_path}/portable.tsv target_scope=pid:7\n{scope}{count}echo $target_scope $samples\n}}\nf")
    assert out.split() == ["pid:7", "0"]


def test_a_process_that_ends_during_the_idle_check_stops_nothing(tmp_path):
    """awk fails when a file of /proc is gone by the time it opens it, and the harness runs under set -e."""
    text = _function("_proc_ticks").replace("/proc/[0-9]*/stat", f"{tmp_path}/7/stat {tmp_path}/8/stat")
    (tmp_path / "7").mkdir()
    (tmp_path / "7/stat").write_text("7 (a b) S 1 7 7 0 -1 0 0 0 0 0 30 12 0 0 20 0 1 0 5 0 0\n")
    assert _bash(f'{text}p0="$(_proc_ticks)"\necho "$p0"').split()[-2:] == ["a_b", "42"]


def test_the_vms_of_a_harness_that_dies_end_with_it(tmp_path):
    """The shell that started them was another one; the VMs of another campaign stay."""
    vm = lambda where: subprocess.Popen(["bash", "-c", f"exec -a 'qemu-stand-in file={where}/intp-vmg-ab12/disk.qcow2,if=virtio' sleep 60"])
    mine, other = vm(tmp_path / "a"), vm(tmp_path / "b")
    try:
        _bash(f"sleep 0.3\n{_function('_workdir_common')}{_function('_vm_kill_orphan_qpids')}\nVM_HOST_PIDS=()\nWORKDIR_HOST={tmp_path}/a _vm_kill_orphan_qpids")
        assert mine.wait(timeout=5) != 0 and other.poll() is None
    finally:
        mine.kill()
        other.kill()


def test_what_rdt_counts_for_each_vm(tmp_path):
    """Two caches per host; the counters of both add up. A thread that ends meanwhile is no error."""
    root = tmp_path / "resctrl/mon_groups"
    root.mkdir(parents=True)
    functions = "".join(map(_function, ("_host_rdt_group", "_host_rdt_read", "_host_rdt_cleanup"))) + _function("start_host_rdt")
    functions = functions.replace("/sys/fs/resctrl", str(tmp_path / "resctrl"))
    out = _bash(f"""{_function('warn')}{functions}
DRY_RUN=0 INTERVAL=1
mkdir() {{ command mkdir "$@" && for l in 00 01; do command mkdir -p "$1/mon_data/mon_L3_$l"
    echo 1000 > "$1/mon_data/mon_L3_$l/mbm_total_bytes"; echo 600 > "$1/mon_data/mon_L3_$l/mbm_local_bytes"; echo 7 > "$1/mon_data/mon_L3_$l/llc_occupancy"; done; }}
start_host_rdt {tmp_path} 1 $$ $$
wait
cat {tmp_path}/host-rdt.tsv; cat {root}/intp-victim/tasks""").splitlines()
    assert out[0].split("\t") == ["ts", *(f"{vm}_{c}" for vm in ("victim", "neighbor") for c in ("mbm_total_bytes", "mbm_local_bytes", "llc_occupancy"))]
    assert out[1].split("\t")[1:] == ["2000", "1200", "14"] * 2
    assert out[-1].isdigit()


def test_the_throughput_of_a_guest(tmp_path):
    import importlib.util
    spec = importlib.util.spec_from_file_location("intp_metrics", HARNESS.parent / "intp_metrics.py")
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    line = "stress-ng: metrc: [7] cpu  9  1.0  1.0  1.0  {}  1.0\n"
    (tmp_path / "workload.log").write_text("[   2.2] systemd[1]: console of the guest\n")
    assert m.ops_per_second(tmp_path) is None
    (tmp_path / "workload-guest.log").write_text(line.format("12.50"))
    assert m.ops_per_second(tmp_path) == 12.5
    (tmp_path / "workload-guest.log").write_text("")
    (tmp_path / "workload.log").write_text(line.format("3.00"))
    assert m.ops_per_second(tmp_path) == 3
    (tmp_path / "workload.log").write_text("8908c8c74c5a\n")             # a container
    (tmp_path / "workload-container.log").write_text(line.format("7.25"))
    assert m.ops_per_second(tmp_path) == 7.25


@pytest.mark.parametrize("knob, line", [("", ":"), ("0", ":"), ("1", "sudo sh -c 'echo +io > /sys/fs/cgroup/cgroup.subtree_control'")])
def test_the_io_controller_of_a_load_in_a_guest(tmp_path, knob, line):
    """The cgroup of a load in a guest has no io controller unless the harness hands it down
    first; the campaigns ran without it, so that stays the default (D71)."""
    out = _bash(f"""{''.join(map(_function, ('log', 'warn', '_vmg_start_workload')))}
VMG_SSH_OPTS=() INTP_BENCH_GUEST_IO={knob}
ssh() {{ case "${{@: -1}}" in "cat > /tmp/intp-wl-launch.sh") cat > {tmp_path}/launch.sh ;; "cat /tmp/intp-wl.pid 2>/dev/null") echo 77 ;; esac; }}
_vmg_start_workload {tmp_path} 22 /sys/fs/cgroup/intp-vmg-wl "--hdd 8" 60""")
    launch = (tmp_path / "launch.sh").read_text().splitlines()
    assert out.strip() == "77" and launch[:3] == ["#!/bin/sh", line, "sudo mkdir -p /sys/fs/cgroup/intp-vmg-wl 2>/dev/null"]
