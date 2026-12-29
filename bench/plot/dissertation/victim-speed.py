#!/usr/bin/env python3
"""Compute victim-speed.tsv and print it.

    python3 victim-speed.py JSA

JSA is IntP-JSA-consolidated-data/, from IntP-JSA-complete-data-20260918.tar.xz
(release v0.2.1), for the first host. The runs on the second host are in
second-host-runs.tsv, in this directory. README.md says what the table holds.
bench/analyze-cause-tests.py prints the rest of what is known of these runs: the
clock, and the workers of the memory victim that the kernel ended.
"""
import csv
import os
import sys
from statistics import median

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", ".."))
import intp_metrics as M  # noqa: E402

VICTIMS = {"cache": "app01_ml_llc", "network": "app11_sort_net", "CPU": "app10_search",
           "memory": "app07_ordering", "disk": "app13_query_scan"}
VARIANTS = {"v2.1": "c", "v3.3": "ebpf"}


def first_host(archive):
    """{(variant, workload, next to the aggressor): [operations per second of each run]}"""
    base = os.path.join(archive, "final", "02-w5-colocation", "bare")
    runs = {}
    for variant in VARIANTS:
        for load in VICTIMS.values():
            for stage, name in (("solo", load), ("pairwise", f"{load}__vs__app05_membw")):
                parent = os.path.join(base, variant, stage, name)
                speeds = [M.ops_per_second(os.path.join(parent, rep)) for rep in sorted(os.listdir(parent))]
                runs[variant, load, stage == "pairwise"] = [x for x in speeds if x]
    return runs


def second_host(sockets):
    runs = {}
    with open(os.path.join(HERE, "second-host-runs.tsv")) as f:
        for r in csv.DictReader(f, delimiter="\t"):
            if r["sockets"] == sockets:
                key = r["variant"], r["workload"], r["next_to"] != "none"
                runs.setdefault(key, []).append(float(r["operations_per_s"]))
    return runs


def table(archive):
    sets = {"first_host_cgroup": first_host(archive), "one_socket": second_host("one"),
            "two_sockets": second_host("two")}
    columns = [(f"{name}_{suffix}".replace("cgroup_ebpf", "ebpf"), runs, variant)
               for name, runs in sets.items() for variant, suffix in VARIANTS.items()]
    yield "victim", "workload", *(name for name, _, _ in columns)
    for victim, load in VICTIMS.items():
        yield victim, load, *(f"{median(runs[v, load, True]) / median(runs[v, load, False]):.2f}"
                              for _, runs, v in columns)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    for line in table(sys.argv[1]):
        print(*line, sep="\t")
