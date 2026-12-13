#!/usr/bin/env python3
"""check-excluded-runs.py -- check provenance/excluded-runs.tsv against the data.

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
    print(f"excluded-runs table: {len(table)} rows")
    for camp in args.campaign_dirs:
        camp = camp.rstrip("/")
        n_runs = n_listed = 0
        for rundir in sorted(glob.glob(f"{camp}/*/*/*/*/rep*")):
            try:
                with open(os.path.join(rundir, "run.json")) as fh:
                    key = M.run_key(json.load(fh))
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
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
