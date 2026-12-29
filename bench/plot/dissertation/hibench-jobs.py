#!/usr/bin/env python3
"""Compute hibench-jobs.tsv and print it.

    python3 hibench-jobs.py PUBLISHED

PUBLISHED is the directory where across-intp-sbac-results-v0.1.0.tar.gz (release
v0.1.0) was extracted. In the HiBench runs the variants had no target, so the
change of a reading shows what the additional workload uses. What it does to
HiBench shows in how long each job takes, which this script reads from the
run.json of every repetition. README.md says what the table holds.
"""
import json
import sys
from pathlib import Path
from statistics import median

ALONE = "standard"
ADDED = {"nets-extreme": "sockets", "cache-extreme": "cache", "cpu-extreme": "CPU", "mem-extreme": "memory bandwidth",
         "netp-extreme": "network device", "disk-extreme": "disk"}
JOBS = ("terasort", "wordcount", "kmeans", "bayes", "pagerank", "dfsioe")
VARIANTS = ("v0.2", "v2", "v3.2")


def duration(published, profile, variant, job):
    """Median duration of a job, in seconds, over its repetitions."""
    runs = Path(published, "sbac_results-publish/hibench").glob(f"{profile}-large-*/bare/{variant}/hibench/{job}/rep*/run.json")
    return median(json.loads(run.read_text())["elapsed_s"] for run in runs)


def table(published):
    yield "added", "variant", *JOBS
    for profile, name in ADDED.items():
        for variant in VARIANTS:
            yield name, variant, *(
                f"{100 * (duration(published, profile, variant, job) / duration(published, ALONE, variant, job) - 1):.0f}" for job in JOBS)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    for row in table(sys.argv[1]):
        print(*row, sep="\t")
