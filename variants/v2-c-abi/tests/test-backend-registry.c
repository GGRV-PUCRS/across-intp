/*
 * test-backend-registry.c -- unit tests for the per-metric backend list,
 * ordering invariants, and a basic fd-leak check on probe+init+cleanup.
 *
 * Does not require root; backends whose probe() fails (e.g. resctrl on a
 * host where it isn't mounted) are simply skipped.
 */

#include "backend.h"
#include "clock.h"
#include "intp.h"

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ASSERT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr,                                             \
                    "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                   \
        }                                                               \
    } while (0)

/* Return the number of open fds in /proc/self/fd, or -1 if /proc is not
 * available (e.g. on a stripped-down CI image). */
static int count_open_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        n++;
    }
    closedir(d);
    return n;
}

/* Each row encodes the expected backend-id sequence for one metric. The
 * order is the priority ordering in the .backends array declarations. */
typedef struct {
    const char *metric;
    int         n;
    const char *backend_ids[4];
} expected_order_t;

static const expected_order_t EXPECTED[] = {
    { "netp",   2, { "procfs", "sysfs" } },
    { "nets",   2, { "procfs_softirq", "procfs_throughput" } },
    { "blk",    2, { "diskstats", "sysfs" } },
    { "mbw",    4, { "perf_uncore_imc", "perf_amd_df",
                     "perf_arm_cmn", "resctrl_mbm" } },
    { "llcmr",  2, { "perf_hwcache", "perf_raw" } },
    { "llcocc", 2, { "resctrl", "proxy_from_miss_ratio" } },
    { "cpu",    2, { "procfs_pid", "procfs_system" } },
};

static metric_t *find_metric(metric_t **all, int n, const char *name)
{
    for (int i = 0; i < n; i++)
        if (strcmp(all[i]->metric_name, name) == 0) return all[i];
    return NULL;
}

static int test_metric_accessors_return_valid(void)
{
    int n = 0;
    metric_t **all = intp_all_metrics(&n);
    ASSERT(all != NULL);
    ASSERT(n == 7);
    for (int i = 0; i < n; i++) {
        ASSERT(all[i] != NULL);
        ASSERT(all[i]->metric_name != NULL);
        ASSERT(all[i]->metric_name[0] != '\0');
        ASSERT(all[i]->n_backends > 0);
        ASSERT(all[i]->n_backends <= INTP_MAX_BACKENDS_PER_METRIC);
        for (int j = 0; j < all[i]->n_backends; j++) {
            ASSERT(all[i]->backends[j] != NULL);
            ASSERT(all[i]->backends[j]->backend_id != NULL);
        }
    }
    return 0;
}

static int test_backend_priority_order(void)
{
    int n = 0;
    metric_t **all = intp_all_metrics(&n);
    for (size_t i = 0; i < sizeof(EXPECTED)/sizeof(EXPECTED[0]); i++) {
        metric_t *m = find_metric(all, n, EXPECTED[i].metric);
        ASSERT(m != NULL);
        ASSERT(m->n_backends == EXPECTED[i].n);
        for (int j = 0; j < m->n_backends; j++) {
            const char *got = m->backends[j]->backend_id;
            const char *want = EXPECTED[i].backend_ids[j];
            if (strcmp(got, want) != 0) {
                fprintf(stderr,
                        "FAIL order: metric=%s pos=%d want=%s got=%s\n",
                        EXPECTED[i].metric, j, want, got);
                return 1;
            }
        }
    }
    return 0;
}

/* For each backend, run probe() + (if it probed ok) init() + cleanup() and
 * confirm no file descriptors leaked. Backends whose probe() returns nonzero
 * are not a failure: they simply aren't available here. */
static int test_probe_init_cleanup_no_leak(void)
{
    int baseline = count_open_fds();
    if (baseline < 0) {
        printf("  SKIP leak check: /proc/self/fd not readable\n");
        return 0;
    }

    /* Use a single-PID synthetic target so backends that require PIDs can
     * probe. n_pids can stay zero for the system-wide backends. */
    intp_target_t tgt;
    memset(&tgt, 0, sizeof(tgt));
    tgt.n_pids  = 1;
    tgt.pids[0] = getpid();
    intp_target_set(&tgt);

    int n = 0;
    metric_t **all = intp_all_metrics(&n);
    for (int i = 0; i < n; i++) {
        metric_t *m = all[i];
        for (int j = 0; j < m->n_backends; j++) {
            backend_t *b = m->backends[j];
            if (!b || !b->probe) continue;
            if (b->probe() != 0) continue;
            if (b->init && b->init() == 0) {
                if (b->cleanup) b->cleanup();
            } else if (b->cleanup) {
                b->cleanup();
            }
        }
    }

    int after = count_open_fds();
    if (after < 0) return 0;
    /* Allow a small slack (+1) for directory handles opened briefly by the
     * kernel during probing; a leak of one fd per backend would dwarf this. */
    if (after > baseline + 2) {
        fprintf(stderr,
                "FAIL fd leak: baseline=%d after=%d (delta=%d)\n",
                baseline, after, after - baseline);
        return 1;
    }
    return 0;
}

/* ---- a counter that counts 10 % of the time ---------------------------- */

static double counted_from;
static int    answer;           /* what read() returns */

static int fake_probe(void) { return 0; }

static int fake_init(void)
{
    counted_from = clock_sec;
    return 0;
}

static int fake_read(metric_sample_t *out, double interval_sec)
{
    if (answer < 0) return answer;
    out->value   = (clock_sec - counted_from) * 10.0 / interval_sec;
    out->status  = METRIC_STATUS_OK;
    counted_from = clock_sec;
    return answer;
}

static backend_t fake = {
    .backend_id = "fake", .probe = fake_probe, .init = fake_init, .read = fake_read,
};

/* A sample `sec` after the last one, and what it must be: -1 for no value. */
static int reads(metric_t *m, double sec, int returned, double want)
{
    metric_sample_t s;
    clock_sec += sec;
    answer = returned;
    metric_read(m, &s);
    if (want < 0) return s.status == METRIC_STATUS_UNAVAILABLE;
    return s.status == METRIC_STATUS_OK && fabs(s.value - want) < 0.01;
}

/* A value is divided by the time that it covers, not by one interval (D35). */
static int test_time_of_a_value(void)
{
    metric_t m = { .metric_name = "fake", .backends = { &fake }, .n_backends = 1 };
    ASSERT(metric_init(&m) == 0);
    ASSERT(reads(&m, 1, 0, 10.0));
    ASSERT(reads(&m, 0.5, 0, 10.0));        /* early, or late */
    ASSERT(reads(&m, 7, 0, 10.0));

    /* Readings that fail leave their time to the next value. */
    ASSERT(reads(&m, 1, -1, -1) && reads(&m, 1, -1, -1));
    ASSERT(reads(&m, 1, 0, 10.0));

    /* One that takes a new baseline does not. */
    ASSERT(reads(&m, 3, METRIC_REBASED, -1));
    ASSERT(reads(&m, 1, 0, 10.0));
    return 0;
}

/* A backend that reads a file of the cgroup has no value once that is gone, nor
 * when another one has its path: the processes of the target are not in it. */
static int test_cgroup_gone(void)
{
    static backend_t of_cgroup;
    char dir[] = "/tmp/intp-cgroup-XXXXXX", old[sizeof(dir) + 4];
    metric_t m = { .metric_name = "fake", .backends = { &of_cgroup }, .n_backends = 1 };
    of_cgroup = fake;
    of_cgroup.scope = "cgroup";
    ASSERT(mkdtemp(dir));
    intp_target_t t = { .cgroup_path = dir };
    intp_target_set(&t);
    ASSERT(metric_init(&m) == 0);
    ASSERT(reads(&m, 1, 0, 10.0));
    snprintf(old, sizeof(old), "%s.old", dir);
    int away = rename(dir, old) == 0 && reads(&m, 1, 0, -1);
    int another = mkdir(dir, 0755) == 0 && reads(&m, 1, 0, -1);
    int same = rmdir(dir) == 0 && rename(old, dir) == 0 && reads(&m, 1, 0, 10.0);
    rmdir(dir);
    memset(&t, 0, sizeof(t));
    intp_target_set(&t);
    ASSERT(away && another && same);
    return 0;
}

/* Once all processes of the target have ended, what is measured of them has no
 * value: 0 is what a target at rest reads (D49). */
static int test_target_ended(void)
{
    static const struct { const char *scope; double want; } of[] = {
        { NULL, -1 }, { "cgroup", -1 }, { "system", 10.0 },
    };
    static intp_target_t t;
    t.n_pids = 1;
    for (size_t i = 0; i < sizeof(of) / sizeof(of[0]); i++) {
        backend_t b = fake;
        metric_t  m = { .metric_name = "fake", .backends = { &b }, .n_backends = 1 };
        b.scope = of[i].scope;
        t.ended = false;
        intp_target_set(&t);
        ASSERT(metric_init(&m) == 0 && reads(&m, 1, 0, 10.0));
        t.ended = true;
        intp_target_set(&t);
        ASSERT(reads(&m, 1, 0, of[i].want));
    }
    memset(&t, 0, sizeof(t));
    intp_target_set(&t);
    return 0;
}

int main(void)
{
    if (test_time_of_a_value()             != 0) return 1;
    if (test_target_ended()                != 0) return 1;
    if (test_cgroup_gone()                 != 0) return 1;
    if (test_metric_accessors_return_valid() != 0) return 1;
    if (test_backend_priority_order()      != 0) return 1;
    if (test_probe_init_cleanup_no_leak()  != 0) return 1;
    int n = 0, total = 0;
    metric_t **all = intp_all_metrics(&n);
    for (int i = 0; i < n; i++) total += all[i]->n_backends;
    printf("test-backend-registry: OK (%d metrics, %d backends in spec order)\n",
           n, total);
    return 0;
}
