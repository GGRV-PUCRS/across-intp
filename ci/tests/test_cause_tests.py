"""bench/cause-tests: the archived readings give the numbers that the texts
quote (DECISIONS.md D25, D26, D34 to D36, D40, D43, D44, D46, D51, D53, D55 to D57, D63 and D71), and the
helper reads what the tools write."""
from __future__ import annotations

import importlib.util
import json
import statistics
import subprocess
import sys
from pathlib import Path

import pytest

BENCH = Path(__file__).resolve().parents[2] / "bench"


def _module(name: str, path: str):
    spec = importlib.util.spec_from_file_location(name, BENCH / path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


helper = _module("cause_helper", "cause-tests/helper.py")
analysis = _module("cause_analysis", "analyze-cause-tests.py")


@pytest.fixture(scope="module")
def tables() -> dict[str, dict[str, list[str]]]:
    return _printed()


def _printed(*directory: object) -> dict[str, dict[str, list[str]]]:
    """The tables that the script prints for a directory, or for the archived readings."""
    return _parsed(subprocess.run([sys.executable, str(BENCH / "analyze-cause-tests.py"), *map(str, directory)],
                                  check=True, capture_output=True, text=True).stdout)


def _parsed(out: str) -> dict[str, dict[str, list[str]]]:
    """Title -> first cells joined -> the other cells, for every table."""
    found: dict[str, dict[str, list[str]]] = {}
    rows: dict[str, list[str]] = {}
    for line in out.splitlines():
        if line.startswith("## "):
            rows = found.setdefault(line[3:], {})
        elif line.startswith("| ") and "---" not in line:
            c = [x.strip() for x in line.strip("|\n ").split(" | ")]
            for n in (1, 2, 3, 4):
                rows.setdefault(" / ".join(c[:n]), c[n:])
    return found


def _per_run(cell: str) -> list[float]:
    """The values of a cell with one value per run, thousands with a comma."""
    return [float(x.replace(",", "")) for x in cell.split(", ")]


def _table(tables, start: str) -> dict[str, list[str]]:
    return next(rows for title, rows in tables.items() if title.startswith(start))


def _lines(tables, start: str) -> dict[str, list[str]]:
    """A table whose first cell names the line, and whose second one is a number."""
    return {k: v for k, v in _table(tables, start).items() if " / " not in k and v[0].isdigit()}


def test_incus_preempts_because_of_its_cookie(tables):
    t = _table(tables, "Incus")
    psp = {place: _per_run(t[f"cpu12 / {place}"][0]) for place in ("host", "incus", "incus-no-cookie")}
    assert psp == {"host": [23, 12], "incus": [1232, 1231], "incus-no-cookie": [20, 14]}
    speed = [x for place in psp for x in _per_run(t[f"cpu12 / {place}"][2])]
    assert max(speed) / min(speed) < 1.005


def test_a_cookie_elsewhere_changes_the_network_load(tables):
    t = _table(tables, "Network of the container: preemptions")
    own = ("netns", "netns-conntrack", "netns-rules")
    psp = {case: _per_run(t[case][0]) for case in ("host", *own, "host-cookie", "netns-cookie")}
    assert {len(x) for x in psp.values()} == {3}
    # a network stack of its own does not double the rate, and a cookie elsewhere divides it by three
    alone = [x for case in ("host", *own) for x in psp[case]]
    assert max(alone) < 1.4 * min(alone)
    assert max(psp["host-cookie"] + psp["netns-cookie"]) < 0.4 * min(alone)
    # the containers of the Incus test have cookies, and next to them the rate is as low
    assert max(_per_run(_table(tables, "Incus")["app11 / host"][0])) < 0.5 * min(alone)


def test_kernel_5_15_counts_whole_ticks(tables):
    """There, a disk that small reads hardly use is busy all the time."""
    t = _table(tables, "Busy time of the disk")
    old, new = ({load: [_per_run(x) for x in t[f"{load} / {kernel}"][:2]] for load in ("mixed", "paced")}
                for kernel in ("5.15.0-217-generic", "6.8.0-163-generic"))
    assert {len(x) for k in (old, new) for load in k.values() for x in load} == {3}
    assert min(old["mixed"][0] + old["paced"][0]) > 99
    # a disk cannot be busy for longer than its requests take
    assert max(old["paced"][1]) < 25
    assert all(busy < requests + 1 for load in new.values() for busy, requests in zip(*load))
    assert max(new["mixed"][0]) < 65


def test_socket_load_holds_more_cache_on_the_older_system(tables):
    """The older kernel and the older stress-ng each raise it, whatever the other is."""
    t = _table(tables, "Socket load alone")
    kernels, programs = ("5.15.0-217-generic", "6.8.0-163-generic"), ("0.13.12", "0.17.06")
    held = {(k, p): _per_run(t[f"{p} / {k} / --"][0]) for k in kernels for p in programs}
    assert {len(x) for x in held.values()} == {8}
    assert [round(statistics.median(held[k, p])) for k in kernels for p in programs] == [83, 70, 67, 57]
    # in each pair, every run of the older one is above every run of the newer one
    for p in programs:
        assert min(held[kernels[0], p]) > max(held[kernels[1], p])
    for k in kernels:
        assert min(held[k, programs[0]]) > max(held[k, programs[1]])
    # Linux 5.19 returns network buffers to the CPU that allocated them. It is not that
    for p in programs:
        off = _per_run(t[f"{p} / {kernels[1]} / net.core.skb_defer_max=0"][0])
        assert abs(statistics.median(off) - statistics.median(held[kernels[1], p])) < 2


def test_the_script_next_to_v0_2_takes_a_cpu(tables):
    """The one of the study does. That of now takes 2 to 5 s in the 50 s of a run."""
    t = _table(tables, "Script that ran next to v0.2: the whole host")
    for load in ("cpu", "stream"):
        cpu_time, switches = ({case: _per_run(t[f"{load} / {case}"][n]) for case in ("none", "published", "present")} for n in (1, 2))
        assert {len(x) for x in (*cpu_time.values(), *switches.values())} == {3}
        alone = statistics.fmean(cpu_time["none"])
        assert min(cpu_time["published"]) > alone + 42 and max(cpu_time["present"]) < alone + 5
        assert min(switches["published"]) > 400_000 and max(switches["present"]) < 50_000


@pytest.mark.parametrize("load, mean", [("cpu", "-2.9"), ("stream", "-1.2")])
def test_the_load_is_slower_while_that_script_works(tables, load, mean):
    t = _table(tables, "Script that ran next to v0.2, working and standing still")[load]
    difference = _per_run(t[3])
    assert len(difference) == 4 and max(difference) < -1 and t[4] == mean


def test_v3_2_divided_by_the_speed_of_one_interface(tables):
    t = _table(tables, "Stream between two network namespaces")
    speeds = {"found": 1000, "pair": 10000, "limit": 1000}
    read, counted = ({(load, case): _per_run(t[f"{load} / {case} / {speed}"][n]) for load in ("tcp", "udp") for case, speed in speeds.items()} for n in (0, 1))
    assert {len(x) for x in read.values()} == {3}
    assert [read["tcp", case] for case in speeds] == [[100] * 3, [19.17] * 3, [100] * 3]
    # what the counters of the interfaces say, where that is less than 100 %
    for run in (("tcp", "pair"), ("udp", "found"), ("udp", "pair"), ("udp", "limit")):
        assert read[run] == pytest.approx(counted[run], rel=0.01)


def test_the_network_pair_stands_still_when_the_table_is_full(tables):
    """The kernel takes its end of a connection from 14,116 port numbers, so the number of
    ports that the loads listen on says how many entries they can leave (D57, item 2)."""
    size, numbers = 262_144, 14_116
    t = _table(tables, "Network pair without a profiler")
    kept, full, busy, after, still = map(_per_run, t["pair / 0.13.12 / 262,144"])
    assert kept == [size] * 3 and full == [21] * 3
    assert min(busy) > 63 and max(after) < 1.5 and still == [97] * 3
    for case, least in (("pair-not-kept / 0.13.12", 64), ("one / 0.13.12", 42), ("pair-later / 0.17.06", 67)):
        cells = t[f"{case} / 262,144"]
        assert min(_per_run(cells[2])) > least and cells[1] == cells[3] == cells[4] == "--"
    one = _per_run(t["one / 0.13.12 / 262,144"][0])
    assert 0.99 * 16 * numbers < min(one) and max(one) <= 16 * numbers < size < 24 * numbers
    assert max(_per_run(t["pair-later / 0.17.06 / 262,144"][0])) < 400


def test_the_clock_falls_with_the_busy_cores_only_where_the_others_rest_deep(tables):
    """The host of the readings has its deep idle state (C6) off. The base clock as a limit holds in both cases."""
    t = _table(tables, "Clock of the processor against the number of busy cores")
    for load in ("cpu", "stream"):
        clock = {(limit, idle): [float(x) for x in t[f"{limit} / {idle} / {load}"]]
                 for limit in ("3.40", "2.00") for idle in ("C1E", "C6")}
        assert all(len(c) == 5 for c in clock.values())
        assert min(clock["3.40", "C1E"]) >= 2.58 and max(clock["3.40", "C1E"]) <= 2.59
        assert min(clock["3.40", "C6"][:4]) >= 3.30 and clock["3.40", "C6"][4] <= 2.59
        assert all(1.98 <= x <= 2.00 for idle in ("C1E", "C6") for x in clock["2.00", idle])


def _next_to(tables, case: str, sockets) -> tuple[list[float], list[float], list[float]]:
    """What all groups have in the cache, and one access of the neighbor after its rest
    and without its data in the cache: the lowest and the highest value of the runs."""
    rows = [_table(tables, "Cache of a socket while one program uses the disk")[f"{case} / {s}"] for s in sockets]
    counts = [float(x) for r in rows for x in r[2].split(" to ")]
    access, not_in_cache = ([x for r in rows for x in _per_run(r[n])] for n in (3, 4))
    assert len(access) == (5 if case == "read-and-use" else 10) * len(rows)
    return tuple([min(x), max(x)] for x in (counts, access, not_in_cache))


@pytest.mark.parametrize("case, counted, access", [
    ("alone", [27.5, 30.0], [28, 29]),
    ("read", [0.4, 8.6], [91, 102]),
    ("read-and-use", [11.4, 29.0], [51, 71]),
    ("read-direct", [20.9, 29.9], [31, 34]),
    ("read-memory", [28.0, 29.9], [98, 100]),
    ("write", [28.5, 30.0], [94, 104]),
])
def test_the_cache_looks_free_only_next_to_disk_reads(tables, case, counted, access):
    measured = _next_to(tables, case, (0, 1))
    assert measured[:2] == (counted, access) and 98 <= measured[2][0] <= measured[2][1] <= 107


def test_disk_reads_into_the_memory_of_another_socket(tables):
    assert _next_to(tables, "read-far", [0])[:2] == ([1.0, 10.5], [98, 98])
    counted, access, _ = _next_to(tables, "read-far", [1])
    assert counted == [28.3, 29.9] and access[1] <= 34


def test_which_programs_read_from_the_disk(tables):
    t = _table(tables, "Cache of a socket while one program uses the disk")
    read = {c: sorted(x for s in (0, 1) for x in _per_run(t[f"{c} / {s}"][5]))
            for c in ("alone", "read", "read-far", "read-direct", "read-and-use", "read-memory", "write")}
    assert read["read"][:3] == [1271, 1279, 6480]
    assert min(read["read-far"] + read["read-direct"]) > 5600 and read["read-and-use"][0] > 3300
    assert max(read["alone"] + read["read-memory"] + read["write"]) == 0


def test_reference_preempts_at_every_sample(tables):
    t = _table(tables, "Reference")
    with_it = [x for v in ("v2.1", "v3.3") for x in _per_run(t[f"app05 / {v} / 100 ms / with"][0])]
    without = [x for v in ("v2.1", "v3.3") for x in _per_run(t[f"app05 / {v} / 100 ms / without"][0])]
    assert (min(with_it), max(with_it)) == (119, 148) and (min(without), max(without)) == (10, 30)
    bandwidth = {q: round(statistics.fmean(_per_run(t[f"app16 / v2.1 / 100 ms / {q}"][2]))) for q in ("without", "with")}
    assert bandwidth == {"without": 188, "with": 197}


def _difference(cells: list[str]) -> tuple[int, ...]:
    """The difference and its interval, in percent."""
    return tuple(int(x.replace("%", "")) for x in (cells[1], *cells[2].split(" to ")))


@pytest.mark.parametrize("case, misses, operations, traffic, operations_alone", [
    ("v2.1", (-22, -23, -21), (9, 8, 11), (-13, -15, -11), (6, 5, 7)),
    ("v2.1 without its cache counters", (-2, -2, -1), (1, 0, 2), (-2, -5, 2), (0, -1, 2)),
    ("cache counters of v2.1 alone", (-20, -22, -18), (9, 7, 10), (-6, -8, -5), (3, 2, 4)),
    ("the same counters for an empty cgroup", (-18, -19, -17), (7, 6, 9), (-4, -6, -3), (1, 0, 2)),
    ("the same counters for whole CPUs", (-1, -2, 1), (0, 0, 1), (0, -1, 0), (0, -1, 0)),
    ("v3.3", (-6, -10, -2), (1, 0, 2), (4, -1, 9), (-2, -3, -1)),
    ("v3.3 without sampling", (-3, -4, -1), (-3, -4, -2), (-2, -5, 1), (-3, -4, -2)),
    ("v3.3 without network programs", (-2, -6, 3), (4, 3, 5), (3, 0, 6), (1, 0, 2)),
])
def test_the_network_load_against_the_load_alone(tables, case, misses, operations, traffic, operations_alone):
    for table, expected in (("with the reference: cache misses", misses), ("with the reference: operations", operations),
                            ("without the reference: memory traffic", traffic), ("without the reference: operations", operations_alone)):
        cells = _table(tables, f"Network load, {table}")[f"{case}, against no profiler"]
        assert cells[0] == "6" and _difference(cells) == expected


def test_the_two_variants_on_the_network_load(tables):
    t = _table(tables, "Network load, with the reference: cache misses")
    assert t["v3.3, against v2.1"][3:] == ["+17 %", "+24 %"]                            # on bare metal and in Docker
    assert _difference(t["network programs, on against off"]) == (-3, -4, -3)
    switches = [_difference(_table(tables, f"Network load, {q} the reference: context switches")[f"{v}, against no profiler"])[0]
                for q in ("with", "without") for v in ("v2.1", "v3.3")]
    assert switches == [-28, -49, -17, -43]


@pytest.mark.parametrize("case, rounds, misses, operations", [
    ("v2.1", 3, (-6, -13, 2), (7, 4, 10)),
    ("cache counters of v2.1 alone", 3, (-3, -8, 1), (7, 5, 9)),
    ("v3.3", 7, (30, 26, 33), (-2, -3, -1)),
    ("v3.3 without sampling", 3, (-6, -14, 3), (-4, -5, -3)),
    ("v3.3 without network programs", 3, (30, 21, 39), (1, -1, 3)),
])
def test_the_network_load_after_a_restart(tables, case, rounds, misses, operations):
    for what, expected in (("cache misses", misses), ("operations", operations)):
        cells = _table(tables, f"Network load, after restart, with the reference: {what}")[f"{case}, against no profiler"]
        assert cells[0] == str(rounds) and _difference(cells) == expected


@pytest.mark.parametrize("case, misses, operations", [
    ("v2.1", (-12, -14, -10), (6, 5, 8)),
    ("cache counters of v2.1 alone", (-12, -14, -10), (7, 6, 7)),
    ("v3.3", (11, 4, 19), (-1, -2, 0)),
])
def test_the_network_load_with_the_governor_of_the_harness(tables, case, misses, operations):
    for what, expected in (("cache misses", misses), ("operations", operations)):
        cells = _table(tables, f"Network load, performance governor, with the reference: {what}")[f"{case}, against no profiler"]
        assert cells[0] == "3" and _difference(cells) == expected


def test_the_samples_add_misses_only_where_the_load_has_few(tables):
    """The network programs add none in either state of the host."""
    before, after = (_table(tables, f"Network load{state}, with the reference: cache misses") for state in ("", ", after restart"))
    assert _difference(before["sampled cache events, on against off"]) == (-3, -6, 1)
    assert _difference(after["sampled cache events, on against off"]) == (34, 31, 37)
    assert _difference(after["network programs, on against off"]) == (-3, -8, 2)
    assert (_difference(before["v3.3, against v2.1"])[0], _difference(after["v3.3, against v2.1"])[0]) == (21, 38)
    alone = [_table(tables, f"Network load{state}: median")["with / bare / none"][1].split()[0] for state in ("", ", after restart")]
    assert alone == ["312.7", "135.7"]


def test_the_memory_that_others_used_changes_the_load(tables):
    """The load alone, the two variants since D45, and v3.3 of v0.2.8, whose samples add misses in some states only."""
    rounds = _table(tables, "Network load, after memory use, each round")
    assert [rounds[f"bare / {n}"][::2] for n in (13, 14)] == [["173", "-12 %"], ["405", "-13 %"]]
    found = [[int(x.rstrip(" %")) for x in rounds[f"bare / {n}"]] for n in range(1, 7)]
    assert found == [[143, -3, -10, 27], [410, -7, -19, 0], [124, -4, -19, 31],
                     [249, -17, -26, 17], [251, -19, -26, 14], [364, -8, -14, 8]]
    of = {what: _table(tables, f"Network load, after memory use, with the reference: {what}") for what in ("cache misses", "operations")}
    every = {v: tuple(_difference(of[what][f"{v}, against no profiler"]) for what in of) for v in ("v2.1", "v3.3", "v3.3 of v0.2.8")}
    assert every == {"v2.1": ((-10, -17, -3), (9, 7, 11)), "v3.3": ((-18, -23, -12), (3, 2, 5)),
                     "v3.3 of v0.2.8": ((16, 4, 28), (-3, -5, -1))}


def test_a_new_block_of_memory_then_costs_more_misses(tables):
    rounds = _table(tables, "Memory of the host used by another program")
    later = {int(n): [float(x.replace(",", "")) for x in rounds[str(n)][1:]] for n in range(7, 13)}
    after_file = {n: later.pop(n) for n in (7, 9)}
    assert [c[3] for c in after_file.values()] == [51, 52] and [c[1] for c in after_file.values()] == [175, 185]
    assert (min(c[3] for c in later.values()), max(c[3] for c in later.values())) == (88, 134)     # misses to clear a block
    assert (min(c[1] for c in later.values()), max(c[1] for c in later.values())) == (368, 445)    # M/s
    assert max(c[2] for c in later.values()) < min(c[2] for c in after_file.values())              # blocks allocated
    shares = [c[4] for c in (*after_file.values(), *later.values())]
    assert (min(shares), max(shares)) == (78, 90)
    assert rounds["14"][2] == "238"                                    # and 405 M/s two runs before
    free = {program: [float(r[1]) for n, r in rounds.items() if n.isdigit() and r[0] == program] for program in ("file", "pipes")}
    assert (min(free["file"]), max(free["file"])) == (0.4, 1.2) and min(free["pipes"]) >= 11


def test_the_network_load_on_32_cpus(tables):
    found = {(v, q): _difference(_table(tables, f"Network load, 32 cpus, {q} the reference: operations")[f"{v}, against no profiler"])
             for v in ("v2.1", "v3.3") for q in ("with", "without")}
    assert found == {("v2.1", "without"): (2, -2, 7), ("v2.1", "with"): (6, 3, 8),
                     ("v3.3", "without"): (-5, -5, -4), ("v3.3", "with"): (-3, -5, 0)}


def test_the_defects_of_the_conference_releases(tables):
    """Table 2 of the JSA article. It quotes the means of all samples, and for the ceiling and the CPU time
    those without the first one."""
    t = _table(tables, "Defects of the conference releases")
    every, later, reference = 3, 4, 5                                      # after the variants, the releases and the unit

    def read(what: str, case: str, column: int) -> list[float]:
        return _per_run(t[f"{what} / {case}"][column])

    events, cases = "memory-controller event encoding / stream, 32 workers", ("before", "encoding alone", "after")
    assert [t[f"{events} / {case}"][0] for case in cases] == ["v0.2, v1.1, v2, v2.1", "v2, v2.1", "v0.2, v1.1, v2, v2.1"]
    assert [read(events, case, every) for case in cases] == [[28.2] * 4, [56.3] * 2, [114.0, 114.0, 112.7, 112.7]]
    counted = [x for case in cases for x in read(events, case, reference)]
    assert (min(counted), statistics.median(counted), max(counted)) == (113.0, 113.1, 113.2)

    ceiling = "auto-detected bandwidth ceiling / stream, 4 workers"
    assert read(ceiling, "its own ceiling, 422.4 GB/s", later) == [13.00]
    assert read(ceiling, "a given ceiling, 281.6 GB/s", later) == [20.07, 19.93]                     # v2.1 and v3.3

    block, cache, time = ("block request attribution / app13", "cache events of the target / one process with 8 threads", "CPU time of the target / app10")
    assert [read(block, "before", n) for n in (every, later, reference)] == [[14.45], [15.21], [100]]
    assert read(block, "after", every) == [100, 100]                                                 # v3.2 and v3.3
    assert read(cache, "before", every) == [0] and read(cache, "after", every) == read(cache, "after", reference) == [20.20]
    assert read(time, "before", later) == [32.23, 26.63, 20.33]
    assert read(time, "after", later) == read(time, "after", reference) == read(time, "before", reference) == [37.5] * 3


def test_the_disk_loads_of_the_conference_study(tables):
    """The victim of the pair of disk loads, and the mixed load, which v3.2 read at 0 there as well."""
    t = _table(tables, "Defects of the conference releases")
    found = {case: [_per_run(t[f"block request attribution / {load} / {case}"][3])[0] for load in
                    ("disk_v_disk, victim alone", "disk_v_disk, with its neighbor", "app15")] for case in ("before", "after", "not affected")}
    assert found == {"before": [3.9, 1.6, 0.05], "after": [100, 100, 24.25], "not affected": [97.65, 99, 35.4]}


def test_rdt_in_incus_before_and_after_the_correction(tables):
    """The two variants agree on mbw in each pair of runs. llcocc changes more from run to run."""
    t = _table(tables, "RDT for a load in an Incus container")
    assert (t["v0.2.0 / v2.1"], t["v0.2.7 / v2.1"], t["v0.2.7 / v3.3"]) == (["0.0", "0.0"], ["44.9", "62.8"], ["43.0", "64.7"])
    pairs = [[[float(x) for x in t[f"{release} / {v}"]] for v in ("v2.1", "v3.3")] for release in ("v0.2.7", "ad34169", "v0.2.8")]
    assert max(abs(c[0] - e[0]) for c, e in pairs) < 2.5
    assert [round(c[1] - e[1]) for c, e in pairs] == [-2, -7, 15]


def test_v3_3_lost_cache_events_of_the_network_load(tables):
    t = _table(tables, "Cache events that v3.3 samples")
    assert t["app11"] == ["19.9", "30.7", "22 to 50", "12.4"]
    assert all(abs(float(t[load][0]) - float(t[load][1])) < 0.2 for load in ("app17", "app05"))


def test_the_clock_did_not_fall_next_to_the_aggressor(tables):
    """In the four victims that keep their CPUs busy. app13 hardly uses the CPU, so its clock means nothing."""
    t = {k: v for k, v in _table(tables, "Victims on the second host").items() if len(v) == 4 and k.startswith("the ")}
    assert len(t) == 20
    change = {k: int(v[2].rstrip(" %")) for k, v in t.items()}
    disk = {k for k in t if "app13" in k}
    assert min(change[k] for k in t if k not in disk) == -1 and max(change[k] for k in disk) == -15
    alone = {k: float(v[3].split(" / ")[1]) for k, v in t.items()}
    assert max(alone[k] for k in disk) < 1 and min(alone[k] for k in t if k not in disk) >= 5
    assert [t[f"the same processor / {load} / v2.1"][0] for load in ("app01_ml_llc", "app11_sort_net", "app10_search", "app07_ordering")] \
        == ["0.18", "0.59", "0.99", "0.56"]


def test_the_kernel_ended_workers_of_the_memory_victim(tables):
    """Next to app05 on the other processor as many as alone, so they do not explain what the victim loses on the same one."""
    assert _lines(tables, "Workers of app07 that the kernel ended") == {
        "none": ["12", "13", "12 to 14"], "on the same processor": ["6", "7", "6 to 8"], "on the other processor": ["6", "14", "12 to 15"]}


def test_the_misses_of_the_network_load_in_each_state_of_the_host(tables):
    lines = _lines(tables, "Network load alone on bare metal, with the reference")
    assert {state: float(v[3]) for state, v in lines.items()} == {
        "before the restart": 2.3, "after memory use, file": 1.3, "after memory use, pipes": 2.9, "after restart": 1.0, "performance governor": 1.4}


# ---------------------------------------------- the tables, on made-up readings

def _rows(columns: str, *lines: tuple) -> list[dict[str, str]]:
    """Rows as the script reads them from a file."""
    return [dict(zip(columns.split(), map(str, line), strict=True)) for line in lines]


def _shown(capsys, show, *readings) -> dict[str, dict[str, list[str]]]:
    show(*readings)
    return _parsed(capsys.readouterr().out)


def test_a_defect_with_and_without_the_first_sample(capsys):
    """One value per run, one decimal for GB/s and two for %, and no reference where the run has none."""
    rows = _rows("defect load case variant release run unit reference samples",
                 ("event", "stream", "before", "v0.2", "r1", 1, "GB/s", 100.04, "10 20 30"),
                 ("event", "stream", "before", "v2", "r1", 1, "GB/s", 99.96, "40 60 80"),
                 ("event", "stream", "after", "v2", "r2", 1, "GB/s", "--", "100 100"),
                 ("time", "cpu", "before", "v3.2", "r1", 1, "%", 37.5, "0 29 28.8"),
                 ("time", "cpu", "before", "v3.2", "r1", 2, "%", 37.5, "7 14"))
    t = _table(_shown(capsys, analysis.conference_defects, rows), "Defects of the conference releases")
    assert t["event / stream / before"] == ["v0.2, v2", "r1", "GB/s", "20.0, 60.0", "25.0, 70.0", "100.0, 100.0"]
    assert t["event / stream / after"] == ["v2", "r2", "GB/s", "100.0", "100.0", "--"]
    assert t["time / cpu / before"] == ["v3.2", "r1", "%", "19.27, 10.50", "28.90, 14.00", "37.50, 37.50"]


def test_rdt_in_incus_without_the_first_sample(capsys):
    rows = _rows("release variant mbw_samples llcocc_samples", ("r1", "v2.1", "0 0 0", "0 0 0"), ("r2", "v3.3", "0 43 45 44", "9 1 4 2"))
    t = _table(_shown(capsys, analysis.incus_rdt, rows), "RDT for a load in an Incus container")
    assert (t["r1 / v2.1"], t["r2 / v3.3"]) == (["0.0", "0.0"], ["44.0", "2.0"])


def test_sampled_events_against_a_count_of_all(capsys):
    """The count comes from the run of v3.3 alone; that of v2.1 has none."""
    rows = _rows("load variant cache_reads cache_read_misses llcmr_samples",
                 ("app", "v2.1", "--", "--", "50 12 14 13"), ("app", "v3.3", 1000, 200, "99 30 32 31"))
    t = _table(_shown(capsys, analysis.sampled_events, rows), "Cache events that v3.3 samples")
    assert t["app"] == ["20.0", "31.0", "30 to 32", "13.0"]


def test_the_victims_against_themselves_alone(capsys):
    rows = _rows("sockets variant workload next_to operations_per_s busy_cpus clock_ghz killed_workers",
                 ("one", "v2.1", "app07", "none", 90, 8, 2.4, 14), ("one", "v2.1", "app07", "none", 100, 8, 2.5, 12),
                 ("one", "v2.1", "app07", "none", 120, 9, 2.6, 13), ("one", "v2.1", "app07", "app05", 40, 20, 2.4, 6),
                 ("one", "v2.1", "app07", "app05", 50, 21, 2.3, 9), ("one", "v2.1", "app07", "app05", 70, 20, 2.45, 7),
                 ("two", "v3.3", "app10", "none", 200, 16, 2.6, "--"), ("two", "v3.3", "app10", "app05", 198, 28, 2.6, "--"),
                 ("two", "v3.3", "app07", "none", 100, 8, 2.6, 13), ("two", "v3.3", "app07", "app05", 99, 20, 2.6, 15))
    shown = _shown(capsys, analysis.victims, rows)
    t = _table(shown, "Victims on the second host")
    assert t["the same processor / app07 / v2.1"] == ["0.50", "2.40 / 2.50", "-4 %", "20.0 / 8.0"]
    assert t["the other processor / app10 / v3.3"] == ["0.99", "2.60 / 2.60", "0 %", "28.0 / 16.0"]
    assert _lines(shown, "Workers of app07 that the kernel ended") == {
        "none": ["4", "13", "12 to 14"], "on the same processor": ["3", "7", "6 to 9"], "on the other processor": ["1", "15", "15 to 15"]}


def test_the_states_of_the_host_against_the_restart(capsys):
    """Only the load alone, on 16 CPUs, on bare metal and with the reference counts, and each round once."""
    columns = "environment reference profiler rep cache_misses_per_s"
    misses = {"cache-misses": _rows(columns, ("bare", "with", "none", 1, 300e6), ("bare", "with", "v2.1", 1, 900e6), ("container", "with", "none", 1, 900e6),
                                    ("bare", "without", "none", 1, "--")),
              "cache-misses-32-cpus": _rows(columns, ("bare", "with", "none", 1, 1e6)),
              "cache-misses-after-memory-use": _rows(columns + " memory_used_by", ("bare", "with", "none", 1, 200e6, "file"), ("bare", "with", "none", 2, 400e6, "pipes"))}
    used = _rows("round memory_used_by cache_misses_per_s", (1, "file", 900e6), (2, "pipes", "--"), (3, "pipes", 410e6), (4, "pipes", "--"))
    assert _shown(capsys, analysis.states, misses, used) == {}                      # without the restart, nothing to compare with
    misses["cache-misses-after-restart"] = _rows(columns, *(("bare", "with", "none", i, x) for i, x in enumerate((90e6, 100e6, 120e6))))
    assert _lines(_shown(capsys, analysis.states, misses, used), "Network load alone on bare metal") == {
        "before the restart": ["1", "300", "300 to 300", "3.0"], "after memory use, file": ["1", "200", "200 to 200", "2.0"],
        "after memory use, pipes": ["2", "405", "400 to 410", "4.0"], "after restart": ["3", "100", "90 to 120", "1.0"]}


def test_a_directory_has_only_its_own_tables(tmp_path):
    """The runs of the victims belong to the archived readings, whichever way these are named."""
    (tmp_path / "incus-rdt.tsv").write_text("release\tvariant\tmbw_samples\tllcocc_samples\nr1\tv2.1\t0 1\t0 2\n")
    assert [title.split(",")[0] for title in _printed(tmp_path)] == ["RDT for a load in an Incus container"]
    assert any(title.startswith("Victims on the second host") for title in _printed(f"{BENCH}/../bench/cause-tests/readings"))


def _seconds(tmp_path, as_run_still, no_flush_still, writes="0"):
    """Twenty seconds of each case of guest-disk-pauses.sh, with the load standing still in some."""
    still = ["1", "0", "99", writes, "0", "4", "0", "0", "8", "0", "8", "wait_transaction_locked:8", "bit_wait_io", "1", "3", "950", "9000"]
    works = ["150", "30", "80", "500", "1000", "3", "1", "40", "8", "3", "0", "balance_dirty_pages:5", "kjournald2", "0", "9", "950", "9000"]
    lines = ["\t".join(("case",) + helper.PAUSE_COLUMNS)]
    for case, n in (("as-run", as_run_still), ("no-flush", no_flush_still)):
        lines += ["\t".join([case, str(i + 1)] + (still if i < n else works)) for i in range(20)]
    (tmp_path / "guest-disk-pauses-seconds.tsv").write_text("\n".join(lines) + "\n")
    return {k: v[0] for k, v in _table(_printed(tmp_path), "Disk load in a guest: the rule of D71").items() if "/" not in k and k != "question"}


def test_the_rule_for_the_pauses_of_the_disk_load_in_a_guest(tmp_path):
    """D71: held below the guest when no write ends with requests on their way, and by the flush of the journal
    when the tasks are in the journal, the process of the guest is in a sync call, and few pauses stay without flushes."""
    assert _seconds(tmp_path, 10, 1) == {"requests held below the guest": "yes", "held by the flush of the journal": "yes"}
    assert _seconds(tmp_path, 10, 4) == {"requests held below the guest": "yes", "held by the flush of the journal": "no"}
    assert _seconds(tmp_path, 10, 1, writes="300") == {"requests held below the guest": "no", "held by the flush of the journal": "no"}
    tables = _printed(tmp_path)
    assert _table(tables, "Disk load in a guest under v3.3, second by second")["as-run / stands still"][:5] == ["10", "0", "99", "300", "4"]
    assert _table(tables, "Disk load in a guest: where the tasks")["as-run / wait_transaction_locked"] == ["80"]


def test_the_pauses_of_the_disk_load_in_a_guest_on_the_second_host(tables):
    """D75. Without the flushes of the journal the load never stands still, and v3.3 reads 90 % or more in every sample. With
    them it stands still in half of the seconds, its tasks wait for the journal, and a thread of the guest's process is in a
    sync call. The rule of D71 gives no reason: its counter of requests on their way reads 0 in every second of the three runs."""
    runs = _table(tables, "Disk load in a guest under v3.3: what the profiler read")
    assert (runs["as-run"], runs["no-flush"], runs["io-controller"]) == (["on", "no", "60", "25", "33"], ["off", "no", "60", "60", "0"], ["on", "yes", "60", "24", "35"])
    seconds = _table(tables, "Disk load in a guest under v3.3, second by second")
    assert seconds["as-run / stands still"] == ["41", "0", "100", "0", "0", "2", "86", "97", "0", "1024"]
    assert seconds["as-run / works"][:4] == ["42", "26", "82", "860"]
    assert seconds["no-flush / stands still"][0] == "0" and seconds["no-flush / works"] == ["83", "49", "91", "1698", "0", "0", "1", "0", "100", "0"]
    assert seconds["io-controller / stands still"] == ["43", "0", "100", "0", "0", "2", "83", "100", "0", "1024"]
    where = _table(tables, "Disk load in a guest: where the tasks")
    assert (where["as-run / jbd2_log_wait_commit"], where["as-run / wb_wait_for_completion"], where["io-controller / jbd2_log_wait_commit"]) == (["281"], ["36"], ["285"])
    rule = _table(tables, "Disk load in a guest: the rule of D71")
    assert rule["requests held below the guest"][0] == "no" and "writes that ended 0, requests on their way 0 (medians)" in rule["requests held below the guest"][1]
    assert rule["held by the flush of the journal"][0] == "no"                                    # the rule asks it of requests that are held
    assert all(x in rule["held by the flush of the journal"][1] for x in ("stack 86 %", "sync call 97 %", "49 % with flushes and 0 % without"))
    more = _table(tables, "Disk load in a guest: the counter of the requests on their way")
    assert more["as-run"] == ["83", "0", "1502", "76", "62.8", "41", "17", "4", "17", "17"]             # every pause ends when a flush ends
    assert more["no-flush"] == ["83", "0", "2321", "0", "0.0", "0", "0", "0", "0", "0"]
    assert more["io-controller"] == ["83", "0", "1752", "72", "61.7", "43", "18", "4", "17", "17"]      # the last pause is cut by the end of the run


def test_the_pauses_of_made_up_seconds(tmp_path):
    """Ten seconds standing still at the start of twenty are one pause of 10 s, which ends when a flush ends; a counter that
    moves is counted. A run that stands still to its last second has a pause that does not end within it."""
    _seconds(tmp_path, 10, 1)
    more = _table(_printed(tmp_path), "Disk load in a guest: the counter of the requests on their way")
    assert more["as-run"] == ["20", "20", "500", "10", "0.4", "10", "1", "10", "1", "1"]
    assert more["no-flush"] == ["20", "20", "500", "19", "0.8", "1", "1", "1", "1", "1"]
    _seconds(tmp_path, 20, 0)
    assert _table(_printed(tmp_path), "Disk load in a guest: the counter of the requests on their way")["as-run"][5:] == ["20", "1", "20", "0", "0"]


# ----------------------------------------------------------------- the helper

def _lscpu(sockets: int, cores: int, cpu) -> str:
    rows = [(cpu(s, c, t), s, s * cores + c) for s in range(sockets) for c in range(cores) for t in (0, 1)]
    return "# SOCKET,CORE,CPU,NODE\n" + "\n".join(f"{s},{c},{n},{s}" for n, s, c in sorted(rows)) + "\n"


def test_cpus_of_the_two_hosts():
    two = helper.cpus({}, _lscpu(2, 16, lambda s, c, t: 2 * c + s + 32 * t)).splitlines()
    assert two[0] == "LOAD_CPUS='0,2,4,6,8,10,12,14,16,18,20,22,24,26,28,30'"
    assert two[1].startswith("SIBLINGS='32 34 36") and two[2] == "PROFILER_CPUS='25,27,29,31,57,59,61,63'"
    one = helper.cpus({"NODE": "1"}, _lscpu(1, 24, lambda s, c, t: c + 24 * t)).splitlines()
    assert one[2:] == ["PROFILER_CPUS='20,21,22,23,44,45,46,47'", "NODE='1'"]


def test_cpus_refuses_a_small_host():
    small = _lscpu(1, 16, lambda s, c, t: c + 16 * t)
    with pytest.raises(SystemExit):
        helper.cpus({}, small)
    chosen = {"LOAD_CPUS": "0-7", "SIBLINGS": "16", "PROFILER_CPUS": "15"}
    assert helper.cpus(chosen, small).startswith("LOAD_CPUS='0-7'\n")


@pytest.mark.parametrize("cell", [lambda v: v, lambda v: {"v": v, "status": "na" if v is None else "ok"}], ids=["v3.3", "v2.1"])
def test_samples_of_a_run(tmp_path, cell):
    run = tmp_path / "run.jsonl"
    lines = [json.dumps({"t": i, "psp": cell(v), "llcmr": cell(None)}) for i, v in enumerate((900, 10, 20, 60, 900))]
    run.write_text("a line of the tool\n" + "\n".join(lines).replace("60", "nan") + "\n")
    assert helper.summary(statistics.median, str(run), 1, 1, "psp", "llcmr") == ["15.00", "--"]


def test_logs_of_a_run(tmp_path):
    log = tmp_path / "run.log"
    log.write_text("stress-ng: metrc: [7] stressor       bogo ops real time  usr time  sys time   bogo ops/s     bogo ops/s\n"
                   "stress-ng: metrc: [7] stream            1000      5.00      4.00      1.00       200.50          200.00\n"
                   "stress-ng: metrc: [7] vm                2000      5.00      4.00      1.00       400.25          400.00\n")
    assert helper.ops(str(log)) == ["600.75"]


def _intervals(*rows) -> str:
    """perf stat -I 1000 --per-socket, with the counts of cache-misses of the two sockets."""
    return "# started on Wed Dec 23 23:04:08 2026\n\n" + "".join(
        f"{t:.9f};S{socket};32;{n};;{event};32000000000;{share};;\n"
        for t, *both in rows for socket, n in enumerate(both) for event, share in (("cycles", "100.00"), ("cache-misses", "99.40")))


def test_counts_of_a_socket(tmp_path):
    perf = tmp_path / "run.perf"
    # the third and the fourth interval lie in the seconds 2 to 4.5
    perf.write_text(_intervals((1.001, 900, 5), (2.002, 900, 5), (3.002, 200, 5), (4.002, 400, 5), (5.003, 900, 5)))
    assert helper.counts(str(perf), "S0", 2, 4.5, "cache-misses", "cycles") == ["300", "300", "99"]
    assert helper.counts(str(perf), "S1", "0", "9", "cache-misses") == ["5", "99"]
    assert helper.counts(str(perf), "S0", 2, 4.5, "cache-misses", "instructions") == ["--"] * 3
    perf.write_text(perf.read_text().replace(";400;;", ";<not counted>;;"))
    assert helper.counts(str(perf), "S0", 2, 4.5, "cache-misses", "cycles") == ["--"] * 3


def test_a_load_next_to_a_script_in_turns(tmp_path):
    """The load has 100e9 instructions per second alone, 96e9 next to the script, and grows by 1e9 from time to time."""
    perf = tmp_path / "run.perf"

    def write(*times):
        rows, now, base = ["# started on Mon Dec 28 09:00:00 2026", ""], 0.0, 100
        for works in times:
            for i in range(6):
                now += 0.5
                forks = 60 if i == 0 else 600 if works else 3     # the state changes within the first interval
                rows += [f"{now:.9f};{(base * (0.96 if works else 1)) * 0.5e9:.0f};;instructions;1;100.00;;", f"{now:.9f};{forks};;sched:sched_process_fork;1;100.00;;"]
            base += 1
        perf.write_text("\n".join(rows) + "\n")

    write(True, False, True, False, True, False, True)
    times, slow, alone, difference, sd = helper.turns(str(perf))
    assert (times, slow, alone) == ("2", "99.84", "104.00")     # without the first time, which has the start of the load
    assert float(difference) == pytest.approx(-4, abs=0.01) and float(sd) < 0.01     # the growth is not in it
    write(True, False, True, False, True)
    assert helper.turns(str(perf)) == ["1"] + ["--"] * 4


def test_rates_without_resctrl(monkeypatch):
    now = iter((10.0, 12.0))
    monkeypatch.setattr(helper.time, "monotonic", lambda: next(now))
    monkeypatch.setattr(helper.time, "sleep", lambda s: None)
    switches = iter((1000, 5000))
    monkeypatch.setattr(helper, "context_switches", lambda: next(switches))
    monkeypatch.setattr(helper, "memory_bytes", lambda l3: None)
    assert helper.rates("0", "2") == ["--", "2000"]


@pytest.mark.parametrize("event, occupancy, bandwidth", [
    ("miss ratio", (0.65, 0.20, 0.90), (0.73, 0.32, 0.91)),
    ("llcmr", (0.63, 0.14, 0.91), (0.81, 0.48, 0.96)),
    ("stalled cycles", (-0.27, -0.72, 0.33), (0.27, -0.32, 0.73)),
    ("cycles stalled on the memory", (0.30, -0.28, 0.76), (0.66, 0.18, 0.91)),
    ("read misses x 64 B", (0.57, 0.04, 0.90), (0.86, 0.55, 0.99)),
    ("all misses x 64 B", (0.68, 0.21, 0.94), (1.00, 0.94, 1.00)),
])
def test_common_events_rank_the_loads_like_rdt_or_not(tables, event, occupancy, bandwidth):
    t = _table(tables, "Common events against RDT: rank correlation over the 17 loads alone")
    for rdt, (rho, low, high) in (("occupancy", occupancy), ("bandwidth", bandwidth)):
        cells = t[f"{event} / {rdt}"]
        assert float(cells[0]) == rho
        # the random numbers behind the interval may differ between versions of Python
        assert [float(x) for x in cells[1].split(" to ")] == pytest.approx([low, high], abs=0.05)


def test_the_miss_ratio_rises_when_a_load_loses_cache(tables):
    t = _table(tables, "Common events against RDT: the change next to app05")
    change = {load: dict(zip(("occupancy", "bandwidth", "miss ratio", "llcmr", "stalled", "stalled on memory", "read", "all"), t[load]))
              for load in ("app01", "app07", "app10", "app11", "app13")}
    loses = [load for load in change if change[load]["occupancy"] == "falls"]
    assert loses == ["app01", "app07", "app10", "app11"] and change["app13"]["occupancy"] == "none"
    assert {change[load]["miss ratio"] for load in loses} == {"rises"}
    assert {c["stalled"] for c in change.values()} == {"rises"}
    assert {load: c["bandwidth"] for load, c in change.items() if c["bandwidth"] != "none"} == {"app01": "falls", "app07": "falls", "app11": "rises"}
    same = {event: sum(c[event] == c["bandwidth"] != "none" for c in change.values()) for event in ("miss ratio", "stalled", "read", "all")}
    assert same == {"miss ratio": 1, "stalled": 1, "read": 3, "all": 2}


def test_how_much_of_the_bandwidth_the_misses_are(tables):
    rows = _table(tables, "Common events against RDT: medians")
    alone = {k: [float(x) for x in v[1:]] for k, v in rows.items() if k.endswith(" / alone")}
    assert len(alone) == 17 and {v[0] for k, v in rows.items() if k.endswith((" / alone", " / beside"))} == {"3"}
    above = [v for v in alone.values() if v[1] > 1]
    every, reads = ([v[n] / v[1] for v in above] for n in (7, 6))
    assert len(above) == 14 and 0.46 <= min(every) and max(every) < 0.86 and 0.004 < min(reads) and max(reads) < 0.55


def _guest_and_host(tmp_path):
    """Three seconds of a guest, whose clock is 2 s ahead of that of the host: the load works, stands still, and works."""
    disk = lambda writes, sectors, way, busy, flushes, flush_ms: "\t".join(map(str, (9, 0, 90, 5, writes, 0, sectors, 70, way, busy, 0, 0, 0, 0, 0, flushes, flush_ms)))
    asleep = "__schedule<schedule<wait_transaction_locked<add_transaction_credits<start_this_handle<jbd2__journal_start"
    commit = "__schedule<schedule<io_schedule<bit_wait_io<__wait_on_bit<out_of_line_wait_on_bit<jbd2_journal_commit_transaction<kjournald2"
    tasks = {1010: ["R\t--", "S\t__schedule<schedule<io_schedule_timeout<balance_dirty_pages"], 1011: ["R\t--", "D\t__schedule<schedule<io_schedule_timeout<balance_dirty_pages"],
             1012: ["S\t" + asleep] * 2, 1013: ["R\t--"] * 2}
    counters = {1010: (disk(100, 0, 3, 5000, 7, 100), 1_000_000, 0), 1011: (disk(600, 2_000_000, 3, 5800, 7, 100), 2_500_000, 300_000),
                1012: (disk(600, 2_000_000, 2, 6800, 7, 100), 2_510_000, 300_000), 1013: (disk(900, 3_000_000, 5, 7700, 8, 1900), 3_510_000, 500_000)}
    lines = ["#\tclock\t1000.0\t1002.0\t1000.0", "#\tkernel\t7.0.0", "#\tmount\trw,relatime,nobarrier", "#\tcontrollers\tcpuset cpu io memory"]
    for t, (d, usage, pressure) in counters.items():
        lines += [f"disk\t{t}.0\t{d}", f"cgroup\t{t}.0\t{usage}\t{pressure}", f"task\t{t}.0\tstress-ng\tS\t__schedule<schedule<do_wait"]
        lines += [f"task\t{t}.0\tstress-ng-hdd\t{x}" for x in tasks[t]]
        lines += [f"task\t{t}.0\tjbd2/vda1-8\tS\t{commit if t == 1012 else '__schedule<schedule<kjournald2<kthread'}"]
    lines += ["disk\t1014.0\t" + disk(900, 3_000_000, 0, 7700, 8, 1900), "cgroup\t1014.0\t3510000\t500000"]        # the load is gone
    guest = tmp_path / "guest.txt"
    guest.write_text("\n".join(lines) + "\n")
    lines = ["#\tdrive\tfile=/x/overlay.qcow2,if=virtio,format=qcow2"]
    for i, (t, calls) in enumerate(((1007.5, ["296"]), (1008.5, ["296", "running"]), (1009.5, ["75", "296", "296", "16"]), (1010.5, ["running", "202"]))):
        lines += [f"memory\t{t}\t{9216 * 1024}\t{512 * 1024}", f"disk\t{t}\t" + disk(0, 2_000_000 * i, 9, 1000 * i, 0, 0)]
        lines += [f"thread\t{t}\tqemu-system-x86\t{c}\tfolio_wait_bit_common<folio_wait_writeback" for c in calls]
    host = tmp_path / "host.txt"
    host.write_text("\n".join(lines) + "\n")
    return guest, host


def test_the_seconds_of_a_run_in_a_guest(tmp_path):
    guest, host = _guest_and_host(tmp_path)
    rows = [dict(zip(helper.PAUSE_COLUMNS, r)) for r in helper.pauses(str(guest), str(host))]
    assert [r["second"] for r in rows] == ["1", "2", "3"]
    assert [r["cgroup_cpu_pct"] for r in rows] == ["150", "1", "100"] and [r["io_wait_pct"] for r in rows] == ["30", "0", "20"]
    assert [(r["disk_busy_pct"], r["writes_ended"], r["write_mb"], r["on_the_way"]) for r in rows] == [("80", "500", "1024", "3"), ("100", "0", "0", "2"), ("90", "300", "512", "5")]
    assert [(r["flushes_ended"], r["flush_ms"]) for r in rows] == [("0", "0"), ("0", "0"), ("1", "1800")]
    # the parent of the workers does not count, and a task that runs sleeps nowhere
    assert [(r["load_tasks"], r["load_running"], r["load_in_journal"], r["load_sleeps_in"]) for r in rows] == [
        ("2", "1", "0", "balance_dirty_pages:1"), ("2", "0", "2", "wait_transaction_locked:2"), ("2", "2", "0", "--")]
    assert rows[1]["journal_thread"] == "bit_wait_io<__wait_on_bit<out_of_line_wait_on_bit<jbd2_journal_commit_transaction<kjournald2"
    assert rows[0]["journal_thread"] == "kjournald2<kthread"
    # the samples of the host by the clock of the guest: 1010.5, 1011.5 and 1012.5
    assert [(r["guest_threads_in_sync"], r["guest_threads_in_write"]) for r in rows] == [("0", "1"), ("1", "2"), ("0", "0")]
    assert [(r["host_write_mb_per_s"], r["host_dirty_mb"]) for r in rows] == [("1024", "9216")] * 3
    assert len(helper.pauses(str(guest))) == 3 and helper.pauses(str(guest))[1][-4:] == ["--"] * 4


@pytest.mark.parametrize("first", ["", "1798559518.3\t"], ids=["guest", "host"])
def test_what_the_profiler_read_in_that_run(tmp_path, first):
    guest, _ = _guest_and_host(tmp_path)
    run = tmp_path / "portable.tsv"
    run.write_text("# v3.3\nnetp\tnets\tblk\tmbw\nnote: blk: a note\n" + "".join(f"{first}0\t0\t{b}\t--\n" for b in (100, 0, 96.5, 5, 50, "--")))
    assert helper.pause_run(str(guest), str(run)) == ["off", "yes", "5", "2", "2"]
    guest.write_text(guest.read_text().replace(",nobarrier", "").replace("cpuset cpu io memory", "cpuset cpu memory pids"))
    assert helper.pause_run(str(guest), str(tmp_path / "none.tsv")) == ["on", "no", "0", "0", "0"]
