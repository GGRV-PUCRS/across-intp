#!/usr/bin/env python3
"""check-excluded-runs.py -- check provenance/excluded-runs.tsv and
provenance/unmeasured-metrics.tsv against the data.

Usage:
  bench/check-excluded-runs.py <campaign_dir> [<campaign_dir> ...] [--table PATH] [--allow-missing]

Every row of the table names a rule. For each run under the campaign dirs
(<campaign>/<env>/<variant>/<stage>/<workload>/rep*/ with a run.json and a
portable.tsv or profiler.tsv) the rules are evaluated on the data, and the
check fails if the table and the data disagree:

  - a run that matches a rule but is not listed with that rule;
  - a listed run whose data does not match its rule;
  - a listed run found in none of the campaign dirs (unless --allow-missing,
    for checking a subset of campaigns).

Rules:
  target-init-scope  the capture header's target cgroup ends in /init.scope.

unmeasured-metrics.tsv is checked in the same way, on the runs that the first
table keeps. Its rule:
  empty-monitoring-group  llcocc comes from resctrl and is 0 in every sample.
The rule also matches the v2.1 runs of app19 to app22 on the host in campaigns
04 and 05 (C38, F2), which the table does not list: their figure hatches them
(C38_PREFIX_MASK in plot/plot-tierb-fingerprint.py). Do not pass those two.

Exit status 0 when table and data agree, 1 otherwise.
"""

import argparse
import glob
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import intp_metrics as M  # noqa: E402

_SCOPE = re.compile(r"\bscope=cgroup=(\S+)")


def capture_target(rundir):
    """The target cgroup named in the capture's '#' header, or None."""
    for fn in ("portable.tsv", "profiler.tsv"):
        p = os.path.join(rundir, fn)
        if not os.path.exists(p):
            continue
        with open(p, errors="replace") as fh:
            for line in fh:
                if not line.startswith("#"):
                    break
                m = _SCOPE.search(line)
                if m:
                    return m.group(1)
        return None
    return None


def monitoring_group_is_empty(rundir):
    """llcocc comes from resctrl and is 0 in every sample: a group that holds a
    running task has some occupancy."""
    for fn in ("portable.tsv", "profiler.tsv"):
        p = os.path.join(rundir, fn)
        if not os.path.exists(p):
            continue
        with open(p, errors="replace") as fh:
            header = "".join(line for line in fh if line.startswith("#"))
        if not re.search(r"\bllcocc[=:]resctrl", header):
            return False
        xs = [r["llcocc"] for r in M.parse_capture(p) if r.get("llcocc") is not None]
        return bool(xs) and max(xs) == 0
    return False


UNMEASURED_RULES = {
    "empty-monitoring-group": monitoring_group_is_empty,
}

RULES = {
    "target-init-scope": lambda rundir: (capture_target(rundir) or "").endswith("/init.scope"),
}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("campaign_dirs", nargs="+")
    ap.add_argument("--table", default=None, help="default: provenance/excluded-runs.tsv")
    ap.add_argument("--allow-missing", action="store_true",
                    help="do not fail on listed runs absent from the campaign dirs")
    args = ap.parse_args()

    table = M.load_excluded_runs(args.table)
    unknown = sorted({r for r in table.values() if r not in RULES})
    errors = [f"unknown rule {r!r} in the table" for r in unknown]
    found = {k: [] for k in table}
    unmeasured = M.load_unmeasured_metrics()
    errors += [f"unknown rule {r['rule']!r} in unmeasured-metrics.tsv"
               for r in unmeasured if r["rule"] not in UNMEASURED_RULES]
    n_unmeasured = 0
    print(f"excluded-runs table: {len(table)} rows")
    for camp in args.campaign_dirs:
        camp = camp.rstrip("/")
        n_runs = n_listed = 0
        for rundir in sorted(glob.glob(f"{camp}/*/*/*/*/rep*")):
            try:
                with open(os.path.join(rundir, "run.json")) as fh:
                    meta = json.load(fh)
                key = M.run_key(meta)
            except (OSError, ValueError):
                continue
            n_runs += 1
            listed = table.get(key)
            if listed is not None:
                found[key].append(rundir)
                n_listed += 1
            for rule, test in RULES.items():
                hit = test(rundir)
                if hit and listed != rule:
                    errors.append(f"{rundir}: matches rule {rule} but is "
                                  + (f"listed with rule {listed!r}" if listed else "not listed"))
                elif not hit and listed == rule:
                    errors.append(f"{rundir}: listed with rule {rule} but the data does not match it"
                                  f" (target {capture_target(rundir)!r})")
            if listed is not None:
                continue
            row = M.unmeasured_row(meta, unmeasured)
            n_unmeasured += row is not None
            for rule, test in UNMEASURED_RULES.items():
                hit, want = test(rundir), row is not None and row["rule"] == rule
                if hit != want:
                    errors.append(f"{rundir}: " + (f"matches rule {rule} but is not listed" if hit else
                                  f"listed with rule {rule} but the data does not match it"))
        print(f"  {os.path.basename(camp)}: {n_runs} runs, {n_listed} listed")
    if not args.allow_missing:
        for key, dirs in found.items():
            if not dirs:
                errors.append(f"listed run not found in any campaign dir: {dict(zip(M.EXCLUDED_KEYS, key))}")
    if errors:
        for e in errors:
            print(f"MISMATCH: {e}", file=sys.stderr)
        print(f"excluded-runs check FAILED: {len(errors)} disagreement(s)", file=sys.stderr)
        return 1
    print("excluded-runs check OK: every listed run matches its rule and every run that matches a rule is listed")
    print(f"unmeasured-metrics check OK: {len(unmeasured)} row(s), {n_unmeasured} runs")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
