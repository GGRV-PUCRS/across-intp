/*
 * llcmr.c -- LLC miss ratio.
 *
 *   1. llcmr_perf_hwcache  PERF_TYPE_HW_CACHE LL access/miss: one pair per
 *                          thread of the target's processes; system-wide, one
 *                          per online CPU
 *   2. llcmr_perf_raw      raw codes of Intel, with the same slots
 */

#include <linux/perf_event.h>

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "backend.h"
#include "detect.h"
#include "perfev.h"

typedef struct {
    struct perfev_set loads;
    struct perfev_set misses;
    int valid;
    int generic;     /* the events are those that Linux has for every CPU */
    int lower_level; /* ... or not those of the last level */
    const char *backend_id;
} llcmr_state_t;

static llcmr_state_t st;

static void free_state(void)
{
    perfev_set_free(&st.loads);
    perfev_set_free(&st.misses);
    memset(&st, 0, sizeof(st));
}

/* Take the baseline of the counters that perfev_open_target() opened with the
 * result `family`. */
static int start(const char *backend_id, int family)
{
    if (family < 0 || perfev_pair_start(&st.loads, &st.misses) != 0) {
        free_state();
        return -1;
    }
    /* The generic events are those of the last level on Intel only. On AMD
     * the last-level events of Linux, where it has them, count the L2 too
     * (D39). */
    cpu_vendor_t v = detect_cached()->vendor;

    st.generic = family == PERFEV_LLC_ARCH;
    st.lower_level = v == VENDOR_AMD || (v != VENDOR_INTEL && st.generic);
    st.backend_id = backend_id;
    st.valid = 1;
    return 0;
}

/* A pair for each thread of the target, or for each online CPU. */
static int start_target(const char *backend_id, perfev_open_fn open_pair)
{
    const intp_target_t *t = intp_target_get();

    return start(backend_id,
                 perfev_open_target(t->pids, t->n_pids, open_pair, &st.loads,
                                    &st.misses));
}

/* ---- backend 1: PERF_TYPE_HW_CACHE generic ----------------------------- */

static int hwcache_probe(void)
{
    const system_capabilities_t *c = detect_cached();

    if (!c->perf_usable) return -1;
    /* Inside a VM without PMU passthrough, perf_event_open succeeds
     * but counters never increment -- reject here so the fallback
     * chain can run a degraded backend instead. */
    if (c->env == ENV_VM && !c->pmu_passthrough) return -1;

    /* per-task counters allowed when paranoid <= 1, system-wide
     * needs <= 0 */
    const intp_target_t *t = intp_target_get();
    int needs_sys = t->n_pids == 0;

    if (c->perf_paranoid > (needs_sys ? 0 : 1) && !perfev_privileged())
        return -1;
    return 0;
}

static int hwcache_init(void)
{
    return start_target("perf_hwcache", perfev_open_llc_cache);
}

static int generic_read(metric_sample_t *out, double interval_sec)
{
    (void)interval_sec;
    if (!st.valid) return -1;

    double loads, misses, v;
    int rc = perfev_pair_read(&st.loads, &st.misses, &loads, &misses);

    if (perfev_set_outdated(&st.misses)) return METRIC_REOPEN;
    if (rc != 0) return -1;
    perfev_set_advance(&st.loads);
    perfev_set_advance(&st.misses);

    if (loads <= 0.0) {
        v = 0.0;
        out->note = "no_cache_activity";
    } else {
        v = misses / loads * 100.0;
        out->note = NULL;
    }
    if (v < 0.0) v = 0.0;
    if (v > 99.0) v = 99.0;
    out->value = v;
    out->status = METRIC_STATUS_OK;
    out->backend_id = st.backend_id;
    /* A guest has only the generic cache-references/misses, a different event
     * family from the LL-read events: never compare its llcmr with that of a
     * host. intp_print_caveats() says so. */
    if (st.lower_level) {
        out->status = METRIC_STATUS_DEGRADED;
        if (!out->note) out->note = "arch_cache_refs";
    }
    return 0;
}

static void hwcache_cleanup(void)
{
    free_state();
}

/* ---- backend 2: raw event codes ---------------------------------------- */

/* LONGEST_LAT_CACHE.REFERENCE and .MISS are the same on all CPUs of Intel.
 * Through v0.2.8 there were codes for the others, too. Those for AMD are of the
 * PMU of the L3, and something else in that of a core. On ARM perf_hwcache has
 * the same events, but only where the CPU has them: with a raw code Linux opens
 * them on all, and they stay at 0 (D39). */
#define RAW_LOADS 0x4F2E
#define RAW_MISSES 0x412E

static int raw_probe(void)
{
    const system_capabilities_t *c = detect_cached();

    if (c->vendor != VENDOR_INTEL || !c->perf_usable) return -1;
    if (c->env == ENV_VM && !c->pmu_passthrough) return -1;
    return 0;
}

static int raw_open(pid_t pid, int cpu, int *fd_loads, int *fd_misses)
{
    *fd_misses = -1;
    *fd_loads = perfev_open(PERF_TYPE_RAW, RAW_LOADS, pid, cpu);
    if (*fd_loads < 0) return -1;
    *fd_misses = perfev_open(PERF_TYPE_RAW, RAW_MISSES, pid, cpu);
    if (*fd_misses < 0) {
        int saved = errno;

        perfev_close(*fd_loads);
        *fd_loads = -1;
        errno = saved;
        return -1;
    }
    return PERFEV_LLC_LL;
}

static int raw_init(void)
{
    return start_target("perf_raw", raw_open);
}

static void raw_cleanup(void)
{
    free_state();
}

static backend_t b_hwcache = {
    .backend_id  = "perf_hwcache",
    .description = "perf_event_open PERF_TYPE_HW_CACHE LL access/miss",
    .probe = hwcache_probe, .init = hwcache_init,
    .read  = generic_read, .cleanup = hwcache_cleanup,
};

static backend_t b_raw = {
    .backend_id  = "perf_raw",
    .description = "perf_event_open vendor raw codes (fallback)",
    .probe = raw_probe, .init = raw_init,
    .read  = generic_read, .cleanup = raw_cleanup,
};

static metric_t m = {
    .metric_name = "llcmr",
    .backends    = { &b_hwcache, &b_raw },
    .n_backends  = 2,
};

metric_t *metric_llcmr(void) { return &m; }

bool intp_llcmr_is_generic(void)
{
    return st.valid && (st.generic || strcmp(st.backend_id, "perf_raw") == 0);
}

bool intp_llcmr_is_of_lower_level(void)
{
    return st.valid && st.lower_level;
}
