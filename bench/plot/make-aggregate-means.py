#!/usr/bin/env python3
"""make-aggregate-means.py -- the F7 input adapter.

The two F7 renderers (plot-pca-correlation-circle.py, plot_pca_dendro.py)
consume ``aggregate-means.tsv``: one row per (env, variant, stage, workload,
rep) with per-metric means over the rep window. That file was produced by the
old bench-full pipeline and survives only under ``results/_superseded/`` --
predating the regime metrics, so it stops at 13 columns. The canonical
campaign tree instead holds 1008 per-rep ``portable.tsv`` captures. This
adapter closes that gap: walk the tree, average each rep, emit the schema the
renderers already parse, now with the full 15-metric set.

Per-rep format quirks handled here: ``#`` comment lines; a header of 15 metric
names over data rows that carry an unlabelled leading epoch timestamp on the
host (16 fields, the first mapped to the index) and none inside the guest (15
fields, every one a metric; DECISIONS.md D32); ``--`` for source-unavailable
(kept as NaN, so a metric absent in an environment stays absent rather than
becoming zero).

Where a capture's ``llcocc`` came from the miss-ratio proxy, the column is
rebuilt from ``llcmr`` as in ``intp_metrics.reconstruct_llcocc`` (DECISIONS.md
D31); ``INTP_LLCOCC_RAW=1`` keeps the archived readings.

    python3 bench/plot/make-aggregate-means.py results/p2-15metric-xdeploy-1of3
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

import pandas as pd

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import intp_metrics as M  # noqa: E402


def leading_timestamp(cap: Path) -> bool:
    """True when the data rows have one field more than the header names, the
    unlabelled timestamp of host captures. Guest captures have none."""
    widths = []
    with open(cap, errors="ignore") as fh:
        for line in fh:
            if line.strip() and not line.startswith("#"):
                widths.append(len(line.rstrip("\n").split("\t")))
                if len(widths) == 2:
                    break
    return len(widths) == 2 and widths[1] == widths[0] + 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("campaign_dir", type=Path)
    ap.add_argument("--capture-name", default="portable.tsv")
    ap.add_argument("--out", type=Path, default=None,
                    help="default: <campaign_dir>/aggregate-means.tsv")
    args = ap.parse_args()

    rows = []
    caps = sorted(args.campaign_dir.glob(f"*/*/*/*/*/{args.capture_name}"))
    for cap in caps:
        # <campaign>/<env>/<variant>/<stage>/<workload>/<rep>/portable.tsv
        rep_dir, workload, stage, variant, env = (p.name for p in cap.parents[:5])
        if M.excluded_rule(str(cap.parent)):        # provenance/excluded-runs.tsv
            continue
        try:
            df = pd.read_csv(cap, sep="\t", comment="#", na_values=["--"],
                             index_col=0 if leading_timestamp(cap) else False)
        except Exception as e:                      # unreadable capture: report, keep going
            print(f"[skip] {cap}: {e}", file=sys.stderr)
            continue
        if ({"llcocc", "llcmr"} <= set(df.columns)
                and M.llcocc_is_reconstructed(str(cap))):   # DECISIONS.md D31
            df["llcocc"] = df["llcmr"].clip(0, M.LLCOCC_PROXY_MAX)
        # provenance/unmeasured-metrics.tsv: no value, not a 0
        df = df.drop(columns=list(M.unmeasured_metrics(str(cap.parent))), errors="ignore")
        rows.append({"env": env, "variant": variant, "stage": stage,
                     "workload": workload, "rep": rep_dir.replace("rep", ""),
                     **df.mean(numeric_only=True).round(3).to_dict()})
    if not rows:
        print(f"no {args.capture_name} under {args.campaign_dir}", file=sys.stderr)
        return 1

    out = args.out or (args.campaign_dir / "aggregate-means.tsv")
    pd.DataFrame(rows).to_csv(out, sep="\t", index=False)
    print(f"wrote {out}: {len(rows)} rows "
          f"({len({r['env'] for r in rows})} envs x "
          f"{len({r['variant'] for r in rows})} variants)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
