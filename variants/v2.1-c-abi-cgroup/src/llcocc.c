/*
 * llcocc.c -- LLC occupancy.
 *
 *   1. llcocc_resctrl   resctrl llc_occupancy summed across L3 domains
 *   2. llcocc_proxy     reuse llcmr value as a coarse occupancy indicator
 *                       (status PROXY, backend_id "proxy_from_miss_ratio")
 *
 * The proxy is only a directional signal: a process with many LLC misses
 * is contending for cache, but the value is not directly comparable to
 * occupancy in bytes. It exists so consumers always receive a non-NaN
 * value when at least perf is available.
 */

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "backend.h"
#include "detect.h"
#include "resctrl.h"

static struct {
    int valid;
    struct resctrl_event occupancy;
    long llc_size_bytes;
} st;

static long resolve_llc_bytes(void)
{
    const intp_target_t *t = intp_target_get();

    if (t && t->llc_size_bytes_override > 0) return t->llc_size_bytes_override;

    /* The occupancy is a sum over every L3 domain, so the capacity is the
     * sum over every L3: a socket of an AMD EPYC has several (D34). */
    return detect_cached()->llc_size_bytes;
}

/* ---- backend 1: resctrl llc_occupancy ---------------------------------- */

static int resctrl_probe(void)
{
    const system_capabilities_t *c = detect_cached();

    if (!c->resctrl_usable) return -1;
    if (!c->has_rdt_cmt && !c->has_amd_qos && !c->has_arm_mpam) return -1;
    if (resolve_llc_bytes() <= 0) return -1;
    return 0;
}

/* What the lines of the target take in every L3 cache. */
static int read_occupancy(unsigned long long *bytes)
{
    double per_sec; /* of no meaning for an occupancy */

    return resctrl_read_event("llc_occupancy", &st.occupancy, 0, 1, bytes,
                              &per_sec) < 0
               ? -1
               : 0;
}

static int resctrl_init_(void)
{
    /* Share the per-target mon_groups with the mbw backend: both read
     * the same RMIDs' mon_data (llc_occupancy here, mbm_total_bytes
     * there), and a cgroup/PID target's tasks can be in only one RMID,
     * so a private group would steal them from mbw (or vice versa). */
    const intp_target_t *t = intp_target_get();
    unsigned long long b;

    if (resctrl_target_group_acquire(t ? t->pids : NULL,
                                     t ? (size_t)t->n_pids : 0, 0,
                                     t ? t->cgroup_path : NULL) != 0)
        return -1;
    if (read_occupancy(&b) != 0) {
        resctrl_target_group_release();
        return -1;
    }
    st.llc_size_bytes = resolve_llc_bytes();
    st.valid = 1;
    return 0;
}

static int resctrl_read_(metric_sample_t *out, double interval_sec)
{
    (void)interval_sec;
    if (!st.valid || st.llc_size_bytes <= 0) return -1;

    /* Re-sync the shared mon_groups with the target's live members (no-op
     * for the whole host). The lines that a thread brought in outside the
     * group are not in its occupancy. */
    int held = resctrl_target_group_rescan(&st.occupancy);
    unsigned long long b;

    if (read_occupancy(&b) != 0 || st.occupancy.counting == 0 || held != 0)
        return -1;

    double v = (double)b / (double)st.llc_size_bytes * 100.0;

    if (v < 0.0) v = 0.0;
    if (v > 99.0) v = 99.0;
    out->value = v;
    out->status = METRIC_STATUS_OK;
    out->backend_id = "resctrl";
    out->note = NULL;
    return 0;
}

static void resctrl_cleanup_(void)
{
    if (st.valid) {
        resctrl_event_free(&st.occupancy);
        resctrl_target_group_release();
        st.valid = 0;
    }
}

/* ---- backend 2: proxy from llcmr --------------------------------------- */

static int proxy_probe(void)
{
    /* Proxy is usable when llcmr's primary backend is. We avoid
     * reaching into llcmr's probe directly; instead we require perf
     * availability, which is necessary for any miss-ratio backend. */
    const system_capabilities_t *c = detect_cached();

    return c->perf_usable ? 0 : -1;
}

static int proxy_init(void)
{
    /* The proxy has nothing to repeat unless llcmr opened perf counters.
     * It initialises first (metric order). */
    if (metric_llcmr()->active) return 0;
    errno = ENODATA;
    return -1;
}

/* Repeats the llcmr value read earlier in the same sample (llcmr comes
 * before llcocc in the metric order). The proxy used to read the counters of
 * llcmr a second time and consume their deltas, so it measured only the
 * microseconds since llcmr had read them (D29). */
static int proxy_read(metric_sample_t *out, double interval_sec)
{
    (void)interval_sec;

    double miss = metric_llcmr()->last;

    if (isnan(miss)) return -1;
    if (miss < 0.0) miss = 0.0;
    if (miss > 99.0) miss = 99.0;
    out->value = miss;
    out->status = METRIC_STATUS_PROXY;
    out->backend_id = "proxy_from_miss_ratio";
    out->note = "directional_only";
    return 0;
}

static void proxy_cleanup(void)
{
}

static backend_t b_resctrl = {
    .backend_id  = "resctrl",
    .description = "resctrl llc_occupancy summed across L3 domains",
    .probe = resctrl_probe, .init = resctrl_init_,
    .read  = resctrl_read_, .cleanup = resctrl_cleanup_,
};

static backend_t b_proxy = {
    .backend_id  = "proxy_from_miss_ratio",
    .note        = "repeats llcmr, it is not the occupancy of the cache",
    .description = "directional-only proxy: llcmr percentage",
    .probe = proxy_probe, .init = proxy_init,
    .read  = proxy_read, .cleanup = proxy_cleanup,
};

static metric_t m = {
    .metric_name = "llcocc",
    .backends    = { &b_resctrl, &b_proxy },
    .n_backends  = 2,
};

metric_t *metric_llcocc(void) { return &m; }
