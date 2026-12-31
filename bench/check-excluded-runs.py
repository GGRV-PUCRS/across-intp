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
  target-init-scope   the capture header's target cgroup ends in /init.scope.
  target-system-wide  the capture header says that the profiler had no target and
                      measured the whole system.

unmeasured-metrics.tsv is checked in the same way, on the runs that the first
table keeps. Its rule:
  empty-monitoring-group  llcocc comes from resctrl and is 0 in every sample.
The rule also matches the v2.1 runs of app19 to app22 on the host in campaigns
04 and 05 (C38, F2), which the table does not list: their figure hatches them
(C38_PREFIX_MASK in plot/plot-tierb-fingerprint.py). Do not pass those two.

For each campaign it also prints in how many cells the listed runs are, and what the
metrics read in them (Section S2, item x, of the supplement of the JSA article).

Exit status 0 when table and data agree, 1 otherwise.
"""

import argparse
import collections
import glob
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import intp_metrics as M  # noqa: E402

_SCOPE = re.compile(r"\bscope=(?:cgroup=)?(\S+)")        # a cgroup path, or system-wide


def capture_target(rundir):
    """The target named in the capture's '#' header, a cgroup path or system-wide, or None."""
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
    "target-system-wide": lambda rundir: capture_target(rundir) == "system-wide",
}


def cells_of_the_listed(cells):
    """cells: {(env, variant, stage, workload): [is the run listed?]}. One line for each environment and stage."""
    for env, stage in sorted({(env, stage) for (env, _, stage, _), runs in cells.items() if any(runs)}):
        here = [(sum(runs), len(runs)) for k, runs in cells.items() if (k[0], k[2]) == (env, stage)]
        hit = collections.Counter(x for x in here if x[0])
        listed, runs = map(sum, zip(*here))
        yield (f"{env}, {stage}: {listed} of its {runs} runs, in {sum(hit.values())} cells: "
               + ", ".join(f"{n} with {a} of {b}" for (a, b), n in sorted(hit.items())))


def highest_medians(rundirs):
    """{(metric, variant): its highest median in these runs}, without those that are 0 or have no reading."""
    high = {}
    for d in rundirs:
        capture = next((p for p in (f"{d}/portable.tsv", f"{d}/profiler.tsv") if os.path.exists(p)), None)
        rows = M.parse_capture(capture) if capture else []
        for m in rows[0] if rows else ():
            key = m, d.split("/")[-4]
            high[key] = max(high.get(key, 0), M._median([r[m] for r in rows]) or 0)
    return {k: x for k, x in sorted(high.items()) if x}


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
        cells = collections.defaultdict(list)
        for rundir in sorted(glob.glob(f"{camp}/*/*/*/*/rep*")):
            try:
                with open(os.path.join(rundir, "run.json")) as fh:
                    meta = json.load(fh)
                key = M.run_key(meta)
            except (OSError, ValueError):
                continue
            n_runs += 1
            listed = table.get(key)
            cells[key[:4]].append(listed is not None)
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
        for line in cells_of_the_listed(cells):
            print(f"    {line}")
        if n_listed:
            high = highest_medians(d for dirs in found.values() for d in dirs if d.startswith(f"{camp}/"))
            print("    highest median of a metric in them: " + "".join(f"{m} {x:g} ({var}), " for (m, var), x in high.items()) + "0 or no reading for the others")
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
