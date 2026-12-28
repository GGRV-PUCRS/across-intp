/*
 * hardware.c -- see hardware.h.
 */

#include "hardware.h"

#include <fcntl.h>
#include <math.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include "count.h"
#include "detect.h"

#define LINE_BYTES 64.0
#define MBM_TOTAL  "mbm_total_bytes"
#define OCCUPANCY  "llc_occupancy"

/* The counters of a cgroup take up to four descriptors per CPU, and those of
 * processes two per thread. */
static void raise_fd_limit(void)
{
    struct rlimit rl;

    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < rl.rlim_max) {
        rl.rlim_cur = rl.rlim_max;
        (void)setrlimit(RLIMIT_NOFILE, &rl);
    }
}

/* ---- cache events -------------------------------------------------------- */

static int open_pairs(struct hw *h)
{
    const struct hw_target *t = &h->target;

    if (!t->cgroup_path)
        return perfev_open_target(t->pids, t->n_pids, NULL,
                                  perfev_open_llc_cache, &h->loads, &h->misses);

    int fd = open(t->cgroup_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    if (fd < 0) return -1;

    int family = perfev_open_cpus(fd, perfev_open_llc_cache_cgroup, &h->loads,
                                  &h->misses);

    /* What the misses move goes by the time that the cgroup ran on each CPU,
     * which the counters do not have (D59). */
    h->timed = family >= 0 && (h->what & HW_MISS_TRAFFIC) &&
               perfev_open_cpus(fd, perfev_open_llc_misses_cgroup, &h->clocks,
                                &h->timed_misses) >= 0;
    close(fd);
    return family;
}

static void close_pairs(struct hw *h)
{
    perfev_set_free(&h->loads);
    perfev_set_free(&h->misses);
    perfev_set_free(&h->clocks);
    perfev_set_free(&h->timed_misses);
    h->timed = false;
}

static void open_cache(struct hw *h)
{
    const system_capabilities_t *c = detect_cached();
    int family = c->perf_usable ? open_pairs(h) : -1;

    if (family < 0 || perfev_pair_start(&h->loads, &h->misses) != 0 ||
        (h->timed && perfev_pair_start(&h->clocks, &h->timed_misses) != 0)) {
        close_pairs(h);
        return;
    }
    /* The generic events are those of the last level on Intel only. On AMD the
     * last-level events of Linux, where it has them, count the L2 too (D39). */
    h->generic     = family == PERFEV_LLC_ARCH;
    h->lower_level = c->vendor == VENDOR_AMD ||
                     (c->vendor != VENDOR_INTEL && h->generic);
    h->cache_at    = intp_now();
    h->cache       = CACHE_OPEN;
}

/* The misses of so many seconds. Without the clocks of a cgroup it leaves them
 * as they are, NAN. */
static int read_traffic(struct hw *h, double sec, double *misses)
{
    if (!(h->what & HW_MISS_TRAFFIC)) return 0;
    if (!h->target.cgroup_path) return perfev_set_read(&h->misses, sec, misses);
    if (!h->timed) return 0;
    return perfev_clocked_read(&h->clocks, &h->timed_misses, sec, misses);
}

static void read_cache(struct hw *h, struct hw_sample *out)
{
    const system_capabilities_t *c = detect_cached();
    double at = intp_now(), traffic = NAN, loads = 0.0, misses = 0.0;

    if (h->cache == CACHE_LOST) open_cache(h);
    if (h->cache != CACHE_OPEN || h->cache_at >= at) return;

    /* The events of a time are an estimate where the counters took turns. Those
     * of a ratio are the ones that were counted. */
    int rc = read_traffic(h, at - h->cache_at, &traffic);

    rc |= perfev_pair_read(&h->loads, &h->misses, &loads, &misses);
    if (perfev_set_outdated(&h->misses)) {
        close_pairs(h);
        h->cache = CACHE_LOST;
        open_cache(h);
        return;
    }
    if (rc != 0) return;
    /* In a guest without a PMU the counters may be there and stand still. */
    if (c->env != ENV_VM || c->pmu_passthrough)
        out->miss_ratio = loads > 0.0 ? fmin(misses / loads * 100.0, 100.0) : 0.0;
    if (!h->lower_level)
        out->miss_bps = traffic * LINE_BYTES / (at - h->cache_at);
    perfev_set_advance(&h->loads);
    perfev_set_advance(&h->misses);
    perfev_set_advance(&h->clocks);
    perfev_set_advance(&h->timed_misses);
    h->cache_at = at;
}

/* ---- resctrl ------------------------------------------------------------- */

static void open_resctrl(struct hw *h)
{
    const system_capabilities_t *c = detect_cached();
    const struct hw_target *t = &h->target;
    const bool other = c->has_amd_qos || c->has_arm_mpam;
    unsigned long long held;
    double bps;

    if (!c->resctrl_usable || !(c->has_rdt_mbm || c->has_rdt_cmt || other) ||
        resctrl_target_group_acquire(t->pids, (size_t)t->n_pids, t->listed_at,
                                     t->cgroup_path) != 0)
        return;
    h->groups = true;
    h->mbm_at = intp_now();
    h->has_mbm = (c->has_rdt_mbm || other) &&
                 resctrl_read_event(MBM_TOTAL, &h->mbm, h->mbm_at, 0, &held,
                                    &bps) >= 0;
    h->has_occupancy = (c->has_rdt_cmt || other) &&
                       resctrl_read_event(OCCUPANCY, &h->occupancy, 0, 1, &held,
                                          &bps) >= 0;
}

static void close_resctrl(struct hw *h)
{
    resctrl_event_free(&h->mbm);
    resctrl_event_free(&h->occupancy);
    if (h->groups) resctrl_target_group_release();
    h->groups = h->has_mbm = h->has_occupancy = false;
}

/* The groups follow the threads of the target. What one did while it was out of
 * them, or in them before it was of the target, is not in the counts or is in
 * them by mistake: no value then. */
static void read_resctrl(struct hw *h, struct hw_sample *out)
{
    unsigned long long held;
    double at = intp_now(), bps;

    if (h->has_mbm) {
        int moved = resctrl_target_group_rescan(&h->mbm);
        int rc = resctrl_read_event(MBM_TOTAL, &h->mbm, at, at - h->mbm_at,
                                    &held, &bps);

        if (rc >= 0) h->mbm_at = at;
        if (rc == 0 && moved == 0) out->mbm_bps = bps;
    }
    if (h->has_occupancy) {
        int moved = resctrl_target_group_rescan(&h->occupancy);
        int rc = resctrl_read_event(OCCUPANCY, &h->occupancy, 0, 1, &held, &bps);

        if (rc >= 0 && h->occupancy.counting > 0 && moved == 0)
            out->occupancy = (double)held;
    }
}

/* ---- both ---------------------------------------------------------------- */

void hw_open(struct hw *h, const struct hw_target *t, int what)
{
    hw_close(h);
    raise_fd_limit();
    h->target = *t;
    h->what   = what;
    if (what & HW_CACHE) open_cache(h);
    if (what & HW_RESCTRL) open_resctrl(h);
}

void hw_read(struct hw *h, struct hw_sample *out)
{
    *out = (struct hw_sample){ NAN, NAN, NAN, NAN };
    read_cache(h, out);
    read_resctrl(h, out);
}

void hw_close(struct hw *h)
{
    close_pairs(h);
    close_resctrl(h);
    memset(h, 0, sizeof(*h));
}
