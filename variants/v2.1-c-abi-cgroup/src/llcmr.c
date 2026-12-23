/*
 * llcmr.c -- LLC miss ratio.
 *
 *   1. llcmr_perf_hwcache  PERF_TYPE_HW_CACHE LL access/miss (preferred)
 *   2. llcmr_perf_raw      raw vendor codes (Skylake/EPYC fallback table)
 *
 * One pair of counters per thread of the target's processes; system-wide, one
 * per online CPU.
 */

#include "backend.h"
#include "detect.h"
#include "perfev.h"
#include "procutil.h"

#include <errno.h>
#include <glob.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <linux/perf_event.h>

typedef struct {
    int      *fd_loads;
    int      *fd_misses;
    int       n;
    uint64_t *prev_loads;
    uint64_t *prev_misses;
    int       valid;
    int       lower_level;       /* the events are not those of the LLC */
    const char *backend_id;
} llcmr_state_t;

static llcmr_state_t st;

static int alloc_state(int n)
{
    st.fd_loads     = calloc((size_t)n, sizeof(int));
    st.fd_misses    = calloc((size_t)n, sizeof(int));
    st.prev_loads   = calloc((size_t)n, sizeof(uint64_t));
    st.prev_misses  = calloc((size_t)n, sizeof(uint64_t));
    if (!st.fd_loads || !st.fd_misses ||
        !st.prev_loads || !st.prev_misses) return -1;
    for (int i = 0; i < n; i++) {
        st.fd_loads[i]  = -1;
        st.fd_misses[i] = -1;
    }
    st.n = n;
    return 0;
}

/* The value generic_read returned last, for the llcocc proxy (D29). */
static double last_pct = NAN;

static void free_state(void)
{
    last_pct = NAN;
    if (st.fd_loads)  for (int i = 0; i < st.n; i++) perfev_close(st.fd_loads[i]);
    if (st.fd_misses) for (int i = 0; i < st.n; i++) perfev_close(st.fd_misses[i]);
    free(st.fd_loads);
    free(st.fd_misses);
    free(st.prev_loads);
    free(st.prev_misses);
    memset(&st, 0, sizeof(st));
}

/* ---- backend 1: PERF_TYPE_HW_CACHE generic ----------------------------- */

static int hwcache_probe(void)
{
    const system_capabilities_t *c = detect_cached();
    if (!c->perf_usable) return -1;
    /* Inside a VM without PMU passthrough, perf_event_open succeeds but
     * counters never increment -- reject here so the fallback chain can
     * run a degraded backend instead. */
    if (c->env == ENV_VM && !c->pmu_passthrough) return -1;
    /* per-task counters allowed when paranoid <= 1, system-wide needs <= 0 */
    const intp_target_t *t = intp_target_get();
    int needs_sys = t->n_pids == 0 && !t->cgroup_path;
    if (needs_sys && c->perf_paranoid > 0 && geteuid() != 0) return -1;
    if (!needs_sys && c->perf_paranoid > 1 && geteuid() != 0) return -1;
    return 0;
}

/* The perf slots that cover the target: one per thread of its processes, on
 * any CPU (*tids set), or, system-wide, one per online CPU (*cpus set, pid -1
 * in every slot). This used to open one per PID, which counts the main thread
 * and what it creates later: a process whose workers were already running
 * read low, or 0 (D34). A system-wide perf event counts a single CPU; this
 * used to open one on CPU 0, so system-wide llcmr saw CPU 0 alone. Returns
 * the slot count, or -1. */
static int target_slots(const intp_target_t *t, int **cpus, pid_t **tids)
{
    *cpus = NULL;
    *tids = NULL;
    if (t->cgroup_path)          /* read without root, thread by thread */
        return procutil_read_all_cgroup_threads(t->cgroup_path, tids);
    if (t->n_pids > 0) return perfev_target_threads(t->pids, t->n_pids, tids);
    return perfev_online_cpus(cpus);
}

/* A slot whose CPU went offline, or whose thread ended, after the list was
 * read is left empty (-1 fds, read as 0); any other open failure rejects the
 * backend rather than report a subset of the target. */
static int slot_skippable(const int *cpus)
{
    return errno == (cpus ? ENODEV : ESRCH);
}

/* Whether the events, which rc says were opened, are of a lower level than the
 * last one. On AMD the kernel gives those of the L2 for all of them, and the
 * generic ones are those of the last level on Intel only (D39). */
static int of_a_lower_level(int rc)
{
    cpu_vendor_t v = detect_cached()->vendor;
    return v == VENDOR_AMD || (v != VENDOR_INTEL && rc == PERFEV_LLC_ARCH);
}

/* The TSV has no place for "degraded". */
static void say_lower_level(void)
{
    if (st.lower_level)
        fprintf(stderr, "warning: llcmr: this CPU counts no last-level cache "
                        "events per core; the ratio is that of a lower level\n");
}

static int hwcache_init(void)
{
    const intp_target_t *t = intp_target_get();
    int   *cpus, opened = 0;
    pid_t *tids;
    int n = target_slots(t, &cpus, &tids);
    if (n <= 0 || alloc_state(n) != 0) goto fail;
    st.backend_id = "perf_hwcache";

    for (int i = 0; i < n; i++) {
        pid_t pid = cpus ? -1 : tids[i];
        int   cpu = cpus ? cpus[i] : -1;
        int   rc  = perfev_open_llc_cache(pid, cpu, &st.fd_loads[i],
                                          &st.fd_misses[i]);
        if (rc < 0) {
            if (slot_skippable(cpus)) continue;
            goto fail;
        }
        st.lower_level |= of_a_lower_level(rc);
        perfev_read(st.fd_loads[i],  &st.prev_loads[i]);
        perfev_read(st.fd_misses[i], &st.prev_misses[i]);
        opened++;
    }
    if (opened == 0) goto fail;
    free(cpus);
    free(tids);
    st.valid = 1;
    say_lower_level();
    return 0;

fail:
    free(cpus);
    free(tids);
    free_state();
    return -1;
}

static int generic_read(metric_sample_t *out, double interval_sec)
{
    (void)interval_sec;
    if (!st.valid) return -1;
    uint64_t loads_d = 0, miss_d = 0;
    for (int i = 0; i < st.n; i++) {
        uint64_t l = 0, m = 0;
        /* Skip an empty slot, and a failed read: subtracting its 0 would
         * wrap. */
        if (perfev_read(st.fd_loads[i],  &l) != 0 ||
            perfev_read(st.fd_misses[i], &m) != 0) continue;
        loads_d += (l - st.prev_loads[i]);
        miss_d  += (m - st.prev_misses[i]);
        st.prev_loads[i]  = l;
        st.prev_misses[i] = m;
    }
    double v;
    if (loads_d == 0) {
        v = 0.0;
        out->note = "no_cache_activity";
    } else {
        v = ((double)miss_d / (double)loads_d) * 100.0;
        out->note = NULL;
    }
    if (v < 0.0)  v = 0.0;
    if (v > 99.0) v = 99.0;
    out->value      = v;
    out->status     = METRIC_STATUS_OK;
    out->backend_id = st.backend_id;
    if (st.lower_level) {
        out->status = METRIC_STATUS_DEGRADED;
        if (!out->note) out->note = "arch_cache_refs";
    }
    last_pct        = v;
    return 0;
}

static void hwcache_cleanup(void) { free_state(); }

/* ---- backend 2: raw event codes (vendor table) ------------------------- */

typedef struct {
    cpu_vendor_t vendor;
    uint64_t     loads_config;
    uint64_t     misses_config;
} raw_codes_t;

/* The codes that are the same on all CPUs of a vendor. AMD has none: only the
 * PMU of the L3 counts there, for all the cores that share it. This used to
 * give the codes of that PMU, 0x04 and 0x06, to the one of the core, where they
 * are something else, and to divide the misses of ARM, those of the reads, by
 * the accesses of reads and writes, 0x32 (D39). */
static const raw_codes_t raw_table[] = {
    /* LONGEST_LAT_CACHE.REFERENCE, LONGEST_LAT_CACHE.MISS */
    { VENDOR_INTEL, 0x4F2E, 0x412E },
    /* LL_CACHE_RD, LL_CACHE_MISS_RD */
    { VENDOR_ARM,   0x36,   0x37   },
};

static const raw_codes_t *raw_codes(void)
{
    cpu_vendor_t v = detect_cached()->vendor;
    for (size_t i = 0; i < sizeof(raw_table)/sizeof(raw_table[0]); i++)
        if (raw_table[i].vendor == v) return &raw_table[i];
    return NULL;
}

/* Whether the CPU has the events. On ARM the kernel opens the ones that it does
 * not have as well, and they stay 0, but in sysfs it lists only the others. */
static int raw_codes_exist(void)
{
    static const char *const files[] = {
        "/sys/bus/event_source/devices/*/events/ll_cache_rd",
        "/sys/bus/event_source/devices/*/events/ll_cache_miss_rd",
    };
    int missing = 0;
    for (int i = 0; detect_cached()->vendor == VENDOR_ARM && i < 2; i++) {
        glob_t g = { 0 };
        missing |= glob(files[i], 0, NULL, &g);
        globfree(&g);
    }
    return !missing;
}

static int raw_probe(void)
{
    const system_capabilities_t *c = detect_cached();
    if (!raw_codes() || !c->perf_usable || !raw_codes_exist()) return -1;
    if (c->env == ENV_VM && !c->pmu_passthrough) return -1;
    return 0;
}

static int raw_init(void)
{
    const raw_codes_t *codes = raw_codes();
    if (!codes) return -1;

    const intp_target_t *t = intp_target_get();
    int   *cpus, opened = 0;
    pid_t *tids;
    int n = target_slots(t, &cpus, &tids);
    if (n <= 0 || alloc_state(n) != 0) goto fail;
    st.backend_id = "perf_raw";

    for (int i = 0; i < n; i++) {
        pid_t pid = cpus ? -1 : tids[i];
        int   cpu = cpus ? cpus[i] : -1;
        st.fd_loads[i]  = perfev_open(PERF_TYPE_RAW, codes->loads_config,
                                      pid, cpu);
        if (st.fd_loads[i] >= 0)
            st.fd_misses[i] = perfev_open(PERF_TYPE_RAW,
                                          codes->misses_config, pid, cpu);
        if (st.fd_loads[i] < 0 || st.fd_misses[i] < 0) {
            if (slot_skippable(cpus)) {
                perfev_close(st.fd_loads[i]);
                st.fd_loads[i] = -1;
                continue;
            }
            goto fail;
        }
        perfev_read(st.fd_loads[i],  &st.prev_loads[i]);
        perfev_read(st.fd_misses[i], &st.prev_misses[i]);
        opened++;
    }
    if (opened == 0) goto fail;
    free(cpus);
    free(tids);
    st.valid = 1;
    return 0;

fail:
    free(cpus);
    free(tids);
    free_state();
    return -1;
}

static void raw_cleanup(void) { free_state(); }

/* ---- backend 0 (preferred): cgroup mode via PERF_FLAG_PID_CGROUP --------
 *
 * One LL-cache loads/misses pair per online CPU, scoped to the target cgroup.
 * Continuous: the kernel counts any task in the cgroup while it runs on that
 * CPU, so children spawned after init are included with no PID re-scan.
 * Reuses generic_read for delta aggregation across the per-CPU fds. */
static int cgroup_probe(void)
{
    const intp_target_t *t = intp_target_get();
    if (!t || !t->cgroup_path) return -1;
    const system_capabilities_t *c = detect_cached();
    if (!c->perf_usable) return -1;
    if (c->env == ENV_VM && !c->pmu_passthrough) return -1;
    /* cgroup-scope monitoring observes other tasks -> system-wide privilege. */
    if (c->perf_paranoid > 0 && geteuid() != 0) return -1;
    int fd = open(t->cgroup_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return -1;
    close(fd);
    return 0;
}

static int cgroup_init(void)
{
    const intp_target_t *t = intp_target_get();
    int cgfd = open(t->cgroup_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (cgfd < 0) return -1;
    /* This used to open CPUs 0 to n-1, which misses the last ones when a CPU
     * in the middle is offline, and to skip any that failed (D34). */
    int *cpus, opened = 0;
    int n = perfev_online_cpus(&cpus);
    if (n <= 0 || alloc_state(n) != 0) goto fail;
    st.backend_id = "cgroup";
    for (int i = 0; i < n; i++) {
        int rc = perfev_open_llc_cache_cgroup(cgfd, cpus[i], &st.fd_loads[i],
                                              &st.fd_misses[i]);
        if (rc < 0) {
            if (slot_skippable(cpus)) continue;
            goto fail;
        }
        st.lower_level |= of_a_lower_level(rc);
        perfev_read(st.fd_loads[i],  &st.prev_loads[i]);
        perfev_read(st.fd_misses[i], &st.prev_misses[i]);
        opened++;
    }
    if (opened == 0) goto fail;
    free(cpus);
    close(cgfd);
    st.valid = 1;
    say_lower_level();
    return 0;

fail:
    free(cpus);
    close(cgfd);
    free_state();
    return -1;
}

static void cgroup_cleanup(void) { free_state(); }

static backend_t b_cgroup = {
    .backend_id  = "cgroup",
    .description = "perf_event_open cgroup mode (PERF_FLAG_PID_CGROUP), per-CPU LL$",
    .probe = cgroup_probe, .init = cgroup_init,
    .read  = generic_read, .cleanup = cgroup_cleanup,
};

static backend_t b_hwcache = {
    .backend_id  = "perf_hwcache",
    .description = "perf_event_open PERF_TYPE_HW_CACHE LL access/miss",
    .probe = hwcache_probe, .init = hwcache_init,
    .read  = generic_read,   .cleanup = hwcache_cleanup,
};

static backend_t b_raw = {
    .backend_id  = "perf_raw",
    .description = "perf_event_open vendor raw codes (fallback)",
    .probe = raw_probe, .init = raw_init,
    .read  = generic_read, .cleanup = raw_cleanup,
};

static metric_t m = {
    .metric_name = "llcmr",
    .backends    = { &b_cgroup, &b_hwcache, &b_raw },
    .n_backends  = 3,
};

metric_t *metric_llcmr(void) { return &m; }

/* Public helper for the llcocc proxy backend: the miss ratio percentage
 * llcmr read last. llcmr is read before llcocc in every sample, so this is
 * the value of the same sample. It used to read the counters again and
 * consume their deltas, so the proxy measured only the microseconds since
 * llcmr had read them (D29, intp ADR-0019). */
double intp_llcmr_last_value(void);
double intp_llcmr_last_value(void)
{
    return st.valid ? last_pct : NAN;
}
