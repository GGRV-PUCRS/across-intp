#!/usr/bin/env python3
"""intp_metrics.py -- shared metric model + parsers + stats for the IntP
cross-deployment analysis suite.

Single source of truth fusing the canonical 7-metric fingerprint and the 6
VM-portable metrics (--portable-metrics, C26/C27) into ONE 13-metric model, so
the faithfulness adjudicator (analyze-faithfulness.py), the portable adjudicator
(analyze-portable.py), the cross-env omnibus (plot/plot-cross-environment.py),
and the unified cross-deployment paired-delta generator
(analyze-cross-deployment.py) all agree on metric order, claim classes, parsing,
and the basic statistics.

Dependency discipline: STDLIB ONLY (statistics/os). numpy/scipy live in the
callers that need them (plot-cross-environment.py, the Spearman/MW paths), so any
analyzer can import this module without acquiring a hard numpy dependency.
"""
import glob
import json
import os
import re
import statistics
from collections import OrderedDict
from datetime import datetime

# --------------------------------------------------------------- metric model

# Canonical 7-metric IntP fingerprint (ABI-invariant; Paper 1).
METRICS_CANON = ["netp", "nets", "blk", "mbw", "llcmr", "llcocc", "cpu"]
# 8 portable and regime columns (--portable-metrics; canonical order shared with
# portable.c / intp_portable_metrics() / the v3.3 emitter): 6 VM-portable
# metrics + the scheduling-regime pair.
METRICS_PORTABLE = ["schedlat", "psi_mem", "membw_est", "psi_io", "schedthr", "steal",
                    # scheduling-regime sub-family (events/s) -- psp + idle_preempt,
                    # always counted on the already-attached sched_switch, emitted
                    # only under --portable-metrics (canonical 7 byte-identical).
                    "psp", "idle_preempt"]
# The 15-metric superset captured per-rep by a --portable-metrics campaign.
METRICS_ALL = METRICS_CANON + METRICS_PORTABLE

# RDT metrics that are structurally gapped in a stock KVM guest.
CANON_RDT = ["mbw", "llcocc", "llcmr"]
# resctrl metrics with no independent ground truth (CMT one-RMID-per-task).
UNVERIFIABLE = ["mbw", "llcocc"]

# Per-metric Paper-2 claim tier: one rule for all metrics (DECISIONS.md D62 and D68).
# The tier gates what a claim may assert:
#   absolute    -- a reference of the same quantity exists, and the ratio to it
#                  lies within RATIO_LO to RATIO_HI (ratio claims allowed)
#   directional -- a reference exists, and the metric orders the loads as it does,
#                  with rho >= RHO_OK over the loads in every set that has it,
#                  the real applications included
#   descriptive -- no reference, or one that the metric does not agree with in a
#                  set: report value and change, no faithfulness claim
CLAIM_CLASS = {
    # canonical 7
    "cpu": "absolute",
    "llcmr": "directional",
    "netp": "descriptive",
    "nets": "descriptive",
    "blk": "descriptive",
    "mbw": "descriptive",
    "llcocc": "descriptive",
    # portable 6
    "schedlat": "descriptive",
    "psi_mem": "descriptive",
    "membw_est": "descriptive",
    "psi_io": "descriptive",
    "schedthr": "descriptive(guard)",
    "steal": "descriptive(vm-only)",
    # scheduling-regime sub-family (rates)
    "psp": "descriptive",
    "idle_preempt": "descriptive",
}

# Canonical deployment axis (left->right). Envs not listed sort after, alpha.
DEPLOY_ORDER = [
    "bare", "container", "container-podman", "container-lxc",
    "container-k8s", "vm-guest", "vm",
]
ENVS = list(DEPLOY_ORDER)
VARIANTS = ["v2.1", "v3.3"]

# Metrics STRUCTURALLY unavailable in an env (distinct from a collection miss).
# vm-guest: resctrl is host-only, so RDT occupancy/bandwidth cannot be read in a
# stock KVM guest (llcmr IS available there via the architectural PMU fallback).
UNSUPPORTED = {
    "vm-guest": {"mbw", "llcocc"},
}

# Workload spine (W4 5-class; one representative per interference class). Kept as
# a distinct constant so the faithfulness adjudicator's tables are unchanged.
WORKLOAD_SPINE = OrderedDict([
    ("app01_ml_llc", "LLC/cache"),
    ("app07_ordering", "memory"),
    ("app10_search", "cpu"),
    ("app11_sort_net", "network"),
    ("app13_query_scan", "disk"),
])
# Fused cross-deployment workload set: the spine + the saturating
# memory-bandwidth driver app05_streaming (the §3 bandwidth-blindness driver).
WORKLOAD = OrderedDict([
    ("app01_ml_llc", "LLC/cache"),
    ("app05_streaming", "mem-bandwidth"),
    ("app07_ordering", "memory"),
    ("app10_search", "cpu"),
    ("app11_sort_net", "network"),
    ("app11b_tcp_veth", "network(veth)"),
    ("app13_query_scan", "disk"),
])
CPU_WL = "app10_search"        # env-validity guard workload
DISK_WL = "app13_query_scan"
NET_WL = "app11_sort_net"

MISSING_TOKEN = "--"

# Thresholds (shared across the adjudicators).
RATIO_LO, RATIO_HI = 0.8, 1.25   # FAITHFUL band (cpu vs cpu_busy_pct; llcmr ref)
IDLE_GT = 5.0                     # GT cpu% below which a workload is too idle to ratio
INVALID_CPU_PCT = 10.0           # GT cpu% on the cpu workload below which the env is INVALID
LLCREF_MIN = 1e6                 # median GT llc_ref/interval below which LLC traffic is too low
RHO_OK = 0.6                     # Spearman directional-faithfulness threshold
MEMBW_HI = 1000.0                # MB/s: "high" bandwidth for the psi_mem falsification gate
PSI_LO = 5.0                     # %: psi_mem at/below this is "flat"

# --------------------------------------------------------------- stats helpers

def _median(xs):
    xs = [x for x in xs if x is not None]
    return statistics.median(xs) if xs else None


def _iqr(xs):
    xs = sorted(x for x in xs if x is not None)
    if len(xs) < 2:
        return 0.0
    return xs[(3 * len(xs)) // 4] - xs[len(xs) // 4]


def _fmt(x):
    if x is None:
        return "-"
    if abs(x) >= 100:
        return f"{x:.0f}"
    if abs(x) >= 1:
        return f"{x:.1f}"
    return f"{x:.3f}"


def _fmt_p(p):
    """p/q-value formatter that preserves small magnitudes for the machine-
    readable TSV (a strongly-significant p must not round to '0.000' like _fmt)."""
    if p is None or p != p:
        return "-"
    if 0 < p < 1e-3:
        return f"{p:.2e}"
    return f"{p:.4f}"


def cliffs_delta(a, b):
    """Cliff's delta (float in [-1,1]), None if either side is empty. Pure
    stdlib; matches analyze-faithfulness.py's semantics."""
    a = [x for x in a if x is not None]
    b = [x for x in b if x is not None]
    if not a or not b:
        return None
    gt = sum(1 for x in a for y in b if x > y)
    lt = sum(1 for x in a for y in b if x < y)
    return (gt - lt) / (len(a) * len(b))


def cliffs_mag(d):
    """Vargha-Delaney magnitude label for a Cliff's delta."""
    if d is None:
        return "n/a"
    ad = abs(d)
    if ad < 0.147:
        return "negligible"
    if ad < 0.33:
        return "small"
    if ad < 0.474:
        return "medium"
    return "large"


def bh_adjust(pvals):
    """Benjamini-Hochberg FDR (pure stdlib). Returns q-values in input order;
    None inputs (and NaN) stay None and are excluded from the rank count."""
    idx = [i for i, p in enumerate(pvals) if p is not None and p == p]
    m = len(idx)
    q = [None] * len(pvals)
    if m == 0:
        return q
    order = sorted(idx, key=lambda i: pvals[i])
    prev = 1.0
    for rank in range(m, 0, -1):          # largest p first -> monotone accumulate
        i = order[rank - 1]
        prev = min(prev, pvals[i] * m / rank)
        q[i] = max(0.0, min(1.0, prev))
    return q


def signif_marker(p, threshold=0.05):
    if p is None or p != p:
        return "n/a"
    if p < threshold / 50:
        return "***"
    if p < threshold / 5:
        return "**"
    if p < threshold:
        return "*"
    return "n.s."


def order_envs(envs):
    """Sort envs along DEPLOY_ORDER; unknown envs sort after, alphabetically."""
    rank = {e: i for i, e in enumerate(DEPLOY_ORDER)}
    return sorted(envs, key=lambda e: (rank.get(e, len(DEPLOY_ORDER)), e))


def discover_workloads(base, envs, variants, stage="solo"):
    """Workloads actually present on disk under <base>/<env>/<var>/<stage>/<wl>/,
    ordered canonically (WORKLOAD order first, extras alphabetical after).

    The WORKLOAD constant is a historical snapshot; campaigns have since gained
    workloads it never lists (app16_cpu_oversub, app17_mem_pressure) and dropped
    ones it does (app07_ordering, app11b_tcp_veth on the 15-metric campaign).
    Iterating the constant silently narrows every report to the intersection --
    the p2 reports covered 5 of 7 campaign workloads this way (2026-09 audit).
    Discover instead, and let the caller print the coverage line."""
    found = set()
    for env in envs:
        for var in variants:
            for d in glob.glob(os.path.join(base, env, var, stage, "*")):
                if os.path.isdir(d):
                    found.add(os.path.basename(d))
    canon = [w for w in WORKLOAD if w in found]
    extra = sorted(w for w in found if w not in WORKLOAD)
    return canon + extra


# --------------------------------------------------------------- parsing

def parse_capture(path):
    """Header-aware, ts-agnostic read of a profiler.tsv OR portable.tsv.

    The column-header line (starts with 'netp') names the columns; data rows MAY
    carry a leading host timestamp (host-observer captures prepend one, off=1;
    in-guest captures via docker exec / ssh do NOT, off=0). The offset is derived
    per row from the field-count delta, so 7-col and 13-col, ts and no-ts, all
    parse. Returns per-row dicts keyed by the column names present (whichever of
    the 13 metrics the capture carries), warmup row dropped. '--' -> None.
    Where llcocc came from the miss-ratio proxy it is rebuilt from the row's
    llcmr (reconstruct_llcocc, DECISIONS.md D31).
    """
    names = None
    rows = []
    with open(path) as fh:
        for line in fh:
            s = line.rstrip("\n")
            if not s or s[0] == "#":
                continue
            if s.startswith("netp"):
                names = s.split("\t")
                continue
            if names is None or not (s[0].isdigit() or s[0] == "-"):
                continue
            c = s.split("\t")
            off = len(c) - len(names)        # 1 = leading ts, 0 = none
            if off not in (0, 1):
                continue
            row = {}
            for i, nm in enumerate(names):
                v = c[i + off]
                try:
                    row[nm] = float(v)
                except ValueError:
                    row[nm] = None            # '--'
            rows.append(row)
    # warmup/priming first sample dropped, then the D31 reconstruction
    return reconstruct_llcocc(rows[1:], path)


# metric=backend (v2.x) and metric:backend (v3.x) tokens in a header comment line
_BACKEND_TOKEN_EQ = re.compile(r"\b(\w+)=([\w\[\]./:-]+)")
_BACKEND_TOKEN_COLON = re.compile(r"\b(\w+):([\w\[\]./-]+)")
_METRICS_ALL_SET = set(METRICS_ALL)


def parse_backend_status(path):
    """Read a portable.tsv/groundtruth.tsv's `#`-comment header and classify
    each metric's data-source provenance: 'OK' (a real backend), 'PROXY' (the
    backend string contains "proxy", e.g. v2.1's llcocc->miss-ratio fallback,
    DECISIONS-container.md P5/C26/2026-09), or 'UNAVAILABLE' (backend declared
    `none`, or no backend declared and the data column is `--`).

    Detectable, not guesswork: the backend registry is emitted verbatim in the
    header (`# v2 backends: metric=backend ... | portable: metric=backend ...`
    for v2.x; `metric:backend[...]` tokens in the v3.x eBPF-core line), so this
    only reads what the profiler already recorded about itself.
    """
    declared = {}
    data_seen_null = set()
    data_seen_val = set()
    names = None
    with open(path, errors="ignore") as fh:
        for line in fh:
            s = line.rstrip("\n")
            if not s:
                continue
            if s[0] == "#":
                for rx in (_BACKEND_TOKEN_EQ, _BACKEND_TOKEN_COLON):
                    for key, val in rx.findall(s):
                        if key in _METRICS_ALL_SET and key not in declared:
                            declared[key] = val
                continue
            if s.startswith("netp"):
                names = s.split("\t")
                continue
            if names is None or not (s[0].isdigit() or s[0] == "-"):
                continue
            c = s.split("\t")
            off = len(c) - len(names)
            if off not in (0, 1):
                continue
            for i, nm in enumerate(names):
                if nm not in _METRICS_ALL_SET:
                    continue
                (data_seen_null if c[i + off] == MISSING_TOKEN else data_seen_val).add(nm)

    # Declared backend names the ATTEMPTED source, not a guarantee it produced
    # data here (e.g. v3.3 declares `llcocc:resctrl[mon_group]` even inside a
    # vm-guest where resctrl isn't reachable and every row is `--`). The data
    # column is the authoritative signal for OK vs UNAVAILABLE; the declared
    # string is only trusted to detect an explicit PROXY fallback.
    status = {}
    for m in _METRICS_ALL_SET & (set(declared) | data_seen_null | data_seen_val):
        if m in data_seen_val:
            backend = declared.get(m, "").lower()
            status[m] = "PROXY" if "proxy" in backend else "OK"
        else:
            status[m] = "UNAVAILABLE"
    for m in unmeasured_metrics(os.path.dirname(path)) & status.keys():
        status[m] = "UNAVAILABLE"
    return status


# ----------------------------------------- llcocc proxy reconstruction (D31)
#
# Where resctrl is missing, v2 and v2.1 report llcocc from the LLC miss ratio
# (backend proxy_from_miss_ratio); in the archives that is v2.1 in the KVM
# guest. Up to v0.2.4 the proxy read the LL-cache counters a second time
# within the sample, so its values cover the microseconds between the two
# reads (DECISIONS.md D29). The fixed proxy repeats the sample's llcmr, clamped
# to [0, 99], and llcmr is in the same archived row, so the value the fixed
# proxy reports is rebuilt here from the row, in the one reader the analyses
# share. A capture written by a fixed build already satisfies the identity, so
# rebuilding it changes nothing. The archive itself is never modified.

LLCOCC_PROXY_MAX = 99.0


def llcocc_from_llcmr(llcmr):
    """What the fixed miss-ratio proxy reports for a sample whose llcmr is
    `llcmr`: the same value clamped to [0, 99] (None stays None)."""
    if llcmr is None or llcmr != llcmr:
        return None
    return min(max(llcmr, 0.0), LLCOCC_PROXY_MAX)


def llcocc_is_reconstructed(path):
    """True when this capture's llcocc is rebuilt from its llcmr: its header
    declares a proxy backend for llcocc (parse_backend_status 'PROXY').
    INTP_LLCOCC_RAW=1 keeps every archived reading."""
    if os.environ.get("INTP_LLCOCC_RAW") == "1":
        return False
    return parse_backend_status(path).get("llcocc") == "PROXY"


def reconstruct_llcocc(rows, path):
    """Rebuild llcocc in the rows of a capture read from `path` when
    llcocc_is_reconstructed(path); returns `rows` (changed in place)."""
    if rows and llcocc_is_reconstructed(path):
        for r in rows:
            r["llcocc"] = llcocc_from_llcmr(r.get("llcmr"))
    return rows


def parse_gt(path):
    """groundtruth.tsv -> per-interval dicts. Columns: ts cpu_busy_pct
    disk_read_mb disk_write_mb net_rx_mb net_tx_mb instr cycles llc_ref llc_miss
    resctrl_mbw_bps resctrl_llcocc_bytes. First (cumulative) row dropped."""
    rows = []
    with open(path) as fh:
        for line in fh:
            s = line.rstrip("\n")
            if not s or s.startswith("ts\t"):
                continue
            c = s.split("\t")
            if len(c) < 6:
                continue

            def f(i):
                try:
                    return float(c[i])
                except (ValueError, IndexError):
                    return None
            dr, dw, nr, nt = f(2), f(3), f(4), f(5)
            rows.append({
                "gt_cpu": f(1),
                "gt_disk": (dr + dw) if (dr is not None and dw is not None) else None,
                "gt_net": (nr + nt) if (nr is not None and nt is not None) else None,
                "gt_llc_ref": f(8),     # perf cache-references / interval
                "gt_llc_miss": f(9),    # perf cache-misses / interval (memory-traffic GT)
                "gt_mbw_bps": f(10),    # resctrl MBM bytes/s (often '--' by CMT design)
            })
    return rows[1:]


# ----------------------------------------- mbw ceiling provenance (C34)
#
# mbw is a percentage of a memory-bandwidth ceiling passed to the profiler. The
# banked cross-deployment v3.3 cells were normalized against intp-detect.sh's
# DDR4 placeholder (42 656 MB/s) instead of the audited 281 600 MB/s, while later
# campaigns (W5 colocation pairs, real applications) used the audited value.
# Mixing the two scales inverts every solo-vs-pairwise delta of the v3.3 victim
# mbw, so the rescale is applied here, in the one per-run summary every
# adjudicator shares. Runs that record their own ceiling (run.json
# mbw_ceiling_bps) are trusted as-is.

_MBW_PROVENANCE_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                    "..", "provenance", "mbw-ceiling.tsv")
_MBW_PROVENANCE = None


def _load_mbw_provenance():
    global _MBW_PROVENANCE
    if _MBW_PROVENANCE is not None:
        return _MBW_PROVENANCE
    rows = []
    try:
        with open(_MBW_PROVENANCE_PATH) as fh:
            header = None
            for line in fh:
                s = line.rstrip("\n")
                if not s or s.startswith("#"):
                    continue
                cols = s.split("\t")
                if header is None:
                    header = cols
                    continue
                r = dict(zip(header, cols))
                try:
                    rows.append((r["variant"],
                                 datetime.fromisoformat(r["start_from"]),
                                 datetime.fromisoformat(r["start_to"]),
                                 float(r["used_mbps"]) / float(r["reference_mbps"])))
                except (KeyError, ValueError):
                    continue
    except OSError:
        rows = []
    _MBW_PROVENANCE = rows
    return rows


def mbw_scale(rundir):
    """Factor that brings this run's mbw onto the audited ceiling (1.0 = none)."""
    if os.environ.get("INTP_MBW_RAW") == "1":
        return 1.0
    try:
        with open(os.path.join(rundir, "run.json")) as fh:
            meta = json.load(fh)
    except (OSError, ValueError):
        return 1.0
    if str(meta.get("mbw_ceiling_bps", "")).strip():
        return 1.0
    try:
        start = datetime.fromisoformat(meta["start_iso"])
    except (KeyError, ValueError, TypeError):
        return 1.0
    variant = meta.get("variant")
    for var, t0, t1, factor in _load_mbw_provenance():
        try:
            if var == variant and t0 <= start < t1:
                return factor
        except TypeError:          # naive vs aware timestamp: no match
            continue
    return 1.0


# ----------------------------------------- excluded runs (provenance)
#
# Runs whose capture measured the wrong target are listed, with the rule that
# identifies them, in provenance/excluded-runs.tsv. They are keyed by their
# run.json identity, not by path, so a run copied into another campaign (the W5
# solo baselines) is excluded wherever it appears. bench/check-excluded-runs.py
# verifies the table against the data.

_EXCLUDED_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                              "..", "provenance", "excluded-runs.tsv")
_EXCLUDED = None
EXCLUDED_KEYS = ("env", "variant", "stage", "workload", "rep", "start_iso")


def run_key(meta):
    """A run's identity from its run.json, as compared with excluded-runs.tsv."""
    return tuple(str(meta.get(k, "")).strip() for k in EXCLUDED_KEYS)


def load_excluded_runs(path=None):
    """{run_key: rule} from provenance/excluded-runs.tsv ({} if absent)."""
    global _EXCLUDED
    if path is None and _EXCLUDED is not None:
        return _EXCLUDED
    rows = {}
    try:
        with open(path or _EXCLUDED_PATH) as fh:
            header = None
            for line in fh:
                s = line.rstrip("\n")
                if not s or s.startswith("#"):
                    continue
                cols = s.split("\t")
                if header is None:
                    header = cols
                    continue
                r = dict(zip(header, cols))
                rows[run_key(r)] = r.get("rule", "")
    except OSError:
        rows = {}
    if path is None:
        _EXCLUDED = rows
    return rows


def excluded_rule(rundir):
    """The excluded-runs.tsv rule that drops this run, or '' (kept).
    INTP_ALL_RUNS=1 keeps every run."""
    if os.environ.get("INTP_ALL_RUNS") == "1":
        return ""
    table = load_excluded_runs()
    if not table:
        return ""
    try:
        with open(os.path.join(rundir, "run.json")) as fh:
            meta = json.load(fh)
    except (OSError, ValueError):
        return ""
    return table.get(run_key(meta), "")


# ------------------------------------------ unmeasured metrics (provenance)
#
# provenance/unmeasured-metrics.tsv lists metrics that a set of runs printed as
# a number without having measured them. They count as unavailable; the rest of
# the run is kept, unlike in excluded-runs.tsv.

_UNMEASURED_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "..", "provenance", "unmeasured-metrics.tsv")
_UNMEASURED = None


def load_unmeasured_metrics(path=None):
    """Parse unmeasured-metrics.tsv: a list of rows as dicts, with the times as
    datetimes and the metrics as a frozenset."""
    global _UNMEASURED
    if path is None and _UNMEASURED is not None:
        return _UNMEASURED
    rows = []
    try:
        with open(path or _UNMEASURED_PATH) as fh:
            header = None
            for line in fh:
                s = line.rstrip("\n")
                if not s or s.startswith("#"):
                    continue
                cols = s.split("\t")
                if header is None:
                    header = cols
                    continue
                r = dict(zip(header, cols))
                r["metrics"] = frozenset(r["metrics"].split(","))
                r["start_from"] = datetime.fromisoformat(r["start_from"])
                r["start_to"] = datetime.fromisoformat(r["start_to"])
                rows.append(r)
    except OSError:
        rows = []
    if path is None:
        _UNMEASURED = rows
    return rows


def unmeasured_row(meta, rows):
    """The row of unmeasured-metrics.tsv that matches this run.json, or None."""
    try:
        start = datetime.fromisoformat(meta["start_iso"])
    except (KeyError, TypeError, ValueError):
        return None
    for r in rows:
        if (meta.get("env"), meta.get("variant")) == (r["env"], r["variant"]) \
                and r["start_from"] <= start < r["start_to"]:
            return r
    return None


def unmeasured_metrics(rundir):
    """The metrics of this run that count as unavailable (a frozenset, mostly
    empty). INTP_UNMEASURED_RAW=1 keeps every archived reading."""
    rows = [] if os.environ.get("INTP_UNMEASURED_RAW") == "1" else load_unmeasured_metrics()
    if rows:
        try:
            with open(os.path.join(rundir, "run.json")) as fh:
                row = unmeasured_row(json.load(fh), rows)
        except (OSError, ValueError):
            row = None
        if row:
            return row["metrics"]
    return frozenset()


def _run_notes(rundir):
    """The harness's ';'-separated notes for a run (run.json), or ''."""
    try:
        with open(os.path.join(rundir, "run.json")) as fh:
            return str(json.load(fh).get("notes") or "")
    except (OSError, ValueError):
        return ""


def rep_summary(rundir):
    """Per-run medians for whichever metrics the capture carries (prefers
    portable.tsv's 13-metric superset, else profiler.tsv's 7), plus the GT keys
    and gt_llcmr, plus avail_<metric> flags. Reused by every adjudicator.
    A run the harness flagged workload_not_running (its workload never started
    or died before the measurement), or one listed in
    provenance/excluded-runs.tsv, summarizes to {}, like a run with no files. A
    metric listed in provenance/unmeasured-metrics.tsv is None."""
    out = {}
    if "workload_not_running" in _run_notes(rundir) or excluded_rule(rundir):
        return out
    cap = None
    for fn in ("portable.tsv", "profiler.tsv"):
        p = os.path.join(rundir, fn)
        if os.path.exists(p):
            cap = parse_capture(p)
            break
    if cap is not None:
        present = set()
        for r in cap:
            present.update(r.keys())
        for m in present:
            xs = [r.get(m) for r in cap if r.get(m) is not None]
            out[m] = statistics.median(xs) if xs else None
            out["avail_" + m] = 1 if xs else 0
        for m in unmeasured_metrics(rundir):
            out[m] = None
            out["avail_" + m] = 0
        scale = mbw_scale(rundir)
        if scale != 1.0 and out.get("mbw") is not None:
            out["mbw"] *= scale
    gp = os.path.join(rundir, "groundtruth.tsv")
    if os.path.exists(gp):
        gr = parse_gt(gp)
        mref = _median([r["gt_llc_ref"] for r in gr])
        mmiss = _median([r["gt_llc_miss"] for r in gr])
        out["gt_cpu"] = _median([r["gt_cpu"] for r in gr])
        out["gt_disk"] = _median([r["gt_disk"] for r in gr])
        out["gt_net"] = _median([r["gt_net"] for r in gr])
        out["gt_llc_ref"] = mref
        out["gt_llc_miss"] = mmiss
        out["gt_mbw_bps"] = _median([r["gt_mbw_bps"] for r in gr])
        out["gt_llcmr"] = (100.0 * mmiss / mref) if (mref and mmiss is not None and mref > 0) else None
    return out


# stress-ng: metrc: [pid] stressor  ops  real  usr  sys  ops/s (real)  ops/s (cpu)
_STRESS_NG_METRIC = re.compile(r"\]\s+[a-z][\w-]*\s+\d+\s+[\d.]+\s+[\d.]+\s+[\d.]+\s+([\d.]+)\s+[\d.]+")


def ops_per_second(rundir):
    """Operations per second that stress-ng reports (bogo operations, real time),
    summed over the stressors of the load; None without a metrics line. In a VM,
    workload.log is the console, and in a container its id; the log of the load is then
    workload-guest.log or workload-container.log, which the runs before D63 do not have."""
    for name in ("workload-guest.log", "workload-container.log", "workload.log"):
        try:
            with open(os.path.join(rundir, name), errors="replace") as fh:
                xs = [float(x) for x in _STRESS_NG_METRIC.findall(fh.read())]
        except OSError:
            continue
        if xs:
            return sum(xs)
    return None


def env_validity(envs, variants, cpu_wl, vals):
    """Per-variant env-validity guard: an env whose CPU-workload GT cpu_busy_pct
    is < INVALID_CPU_PCT for ALL variants never loaded the host. `vals(env, var,
    wl, key)` is the caller's accessor. Returns {env: None|value} for INVALID
    envs (None = no GT at all)."""
    invalid = {}
    for env in envs:
        gtcs = [_median(vals(env, v, cpu_wl, "gt_cpu")) for v in variants]
        present = [g for g in gtcs if g is not None]
        # Mark INVALID only when GT is PRESENT but below the load floor (genuinely
        # idle host). NO GT at all is insufficient evidence, NOT "idle" -- keep the
        # env (e.g. a missing app10 GT must not silently drop the bare baseline and
        # disable every paired delta-vs-bare).
        if present and max(present) < INVALID_CPU_PCT:
            invalid[env] = max(present)
    return invalid
