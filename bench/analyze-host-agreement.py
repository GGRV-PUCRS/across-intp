#!/usr/bin/env python3
"""analyze-host-agreement.py -- profiler against the host reference, over the
host deployments of a cross-deployment campaign.

Usage:
  bench/analyze-host-agreement.py <campaign_dir> [--min-gt-cpu 5]

Cells are (env, variant, workload) over the deployments that share the host
kernel (bare, container, container-podman, container-lxc, container-k8s), with
the per-cell median of every rep's summary (intp_metrics.rep_summary, so the
runs in provenance/excluded-runs.tsv are left out unless INTP_ALL_RUNS=1).
Prints:

  - cpu: the range of profiler cpu / reference cpu over the cells whose
    reference cpu is above --min-gt-cpu percent;
  - llcmr: Spearman's rho between the profiler's llcmr and the reference
    miss ratio (100 * cache-misses / cache-references) over all cells.

These are the two host-agreement statements of the JSA article (Section 6.1.1).
"""

import argparse
import glob
import os
import statistics
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import intp_metrics as M  # noqa: E402

try:
    from scipy.stats import spearmanr
except ImportError:
    spearmanr = None

HOST_ENVS = ("bare", "container", "container-podman", "container-lxc", "container-k8s")


def _median(xs):
    xs = [x for x in xs if x is not None]
    return statistics.median(xs) if xs else None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("campaign_dir")
    ap.add_argument("--min-gt-cpu", type=float, default=5.0)
    args = ap.parse_args()
    base = args.campaign_dir.rstrip("/")

    cells = {}
    for env in HOST_ENVS:
        for vdir in sorted(glob.glob(f"{base}/{env}/v*")):
            var = os.path.basename(vdir)
            for wdir in sorted(glob.glob(f"{vdir}/solo/*")):
                reps = [M.rep_summary(r) for r in sorted(glob.glob(f"{wdir}/rep*"))]
                reps = [r for r in reps if r]
                if reps:
                    cells[(env, var, os.path.basename(wdir))] = reps
    if not cells:
        sys.exit(f"no solo cells under {base}/<host env>/<variant>/solo/<workload>/rep*")

    med = lambda reps, k: _median([r.get(k) for r in reps])
    ratios, xs, ys = [], [], []
    for key, reps in sorted(cells.items()):
        cpu, gcpu = med(reps, "cpu"), med(reps, "gt_cpu")
        if cpu is not None and gcpu and gcpu > args.min_gt_cpu:
            ratios.append((cpu / gcpu, key))
        llcmr, gllcmr = med(reps, "llcmr"), med(reps, "gt_llcmr")
        if llcmr is not None and gllcmr is not None:
            xs.append(llcmr)
            ys.append(gllcmr)

    scope = "all runs (INTP_ALL_RUNS=1)" if os.environ.get("INTP_ALL_RUNS") == "1" \
        else "without provenance/excluded-runs.tsv"
    print(f"# Host agreement -- {base} ({scope})")
    print(f"host cells: {len(cells)}")
    if ratios:
        lo, hi = min(ratios), max(ratios)
        print(f"cpu / reference cpu, {len(ratios)} cells with reference above {args.min_gt_cpu:g} %: "
              f"{lo[0]:.3f} ({'/'.join(lo[1])}) to {hi[0]:.3f} ({'/'.join(hi[1])}); "
              f"rounded {lo[0]:.2f} to {hi[0]:.2f}")
    if spearmanr and len(xs) >= 3:
        rho = spearmanr(xs, ys)[0]
        print(f"llcmr vs reference miss ratio, Spearman rho over {len(xs)} cells: {rho:.3f} (rounded {rho:.2f})")
    elif not spearmanr:
        print("llcmr: scipy not installed, rho not computed")


if __name__ == "__main__":
    main()
