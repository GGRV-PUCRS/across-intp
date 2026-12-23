/*
 * cpu.c -- CPU utilization, three backends (v2.1: c-abi-cgroup first).
 *
 *   cpu_cgroup         native per-cgroup CPU via cgroup v2 cpu.stat usage_usec.
 *                      Selected when --cgroup names a cgroup v2 path. Counts
 *                      all current+future tasks in the cgroup (no PID snapshot).
 *   cpu_procfs_pid     per-PID via /proc/<pid>/stat utime+stime, normalized
 *                      by /proc/stat total jiffies delta. Selected when
 *                      target has PIDs but no usable cgroup.
 *   cpu_procfs_system  system-wide /proc/stat (1 - idle/total). Always
 *                      probeable; the fallback when no target given.
 */

#include "backend.h"
#include "procutil.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct {
    int valid;
    unsigned long jiffies[INTP_MAX_PIDS];   /* utime+stime, by PID */
    unsigned long total_jiffies;
} pid_state;

static struct {
    int valid;
    unsigned long total_jiffies;
    unsigned long idle_jiffies;
} sys_state;

/* ---- cgroup backend: native per-cgroup CPU via cgroup v2 cpu.stat --------
 *
 * v2.1's distinguishing feature: attribute by cgroup, not by a PID snapshot.
 * cpu.stat's usage_usec is the cumulative CPU time of every task currently in
 * the cgroup (and its descendants), so children spawned after startup are
 * counted automatically -- no cgroup.procs re-scan, no churn. Selected ahead
 * of the PID/system backends whenever --cgroup names a cgroup v2 path.
 */
static struct {
    int                valid;
    unsigned long long usage_usec;   /* cumulative cgroup CPU time (usec)  */
    double             ncpus;    /* normalization basis, may be fractional */
} cg_state;

static int cpu_cgroup_usage(const char *cgpath, unsigned long long *out)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/cpu.stat", cgpath);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[128];
    int rc = -1;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "usage_usec %llu", out) == 1) { rc = 0; break; }
    }
    fclose(f);
    return rc;
}

static int cpu_cgroup_probe(void)
{
    const intp_target_t *t = intp_target_get();
    if (!t || !t->cgroup_path) return -1;
    char path[512];
    snprintf(path, sizeof(path), "%s/cpu.stat", t->cgroup_path);
    return (access(path, R_OK) == 0) ? 0 : -1;
}

static int cpu_cgroup_init(void)
{
    const intp_target_t *t = intp_target_get();
    if (cpu_cgroup_usage(t->cgroup_path, &cg_state.usage_usec) != 0)
        return -1;
    cg_state.ncpus = (double)sysconf(_SC_NPROCESSORS_ONLN);
    if (t->cpu_norm_cgroup) {
        /* --cpu-norm=cgroup: share of what the cgroup may use (cpuset and
         * cpu.max), so a pinned container and a guest of the same size read
         * the same value. Read once at init. */
        double cap = procutil_cgroup_cpu_capacity(t->cgroup_path);
        if (cap > 0.0) cg_state.ncpus = cap;
    }
    if (cg_state.ncpus < 1e-3) cg_state.ncpus = 1.0;
    cg_state.valid = 1;
    return 0;
}

static int cpu_cgroup_read(metric_sample_t *out, double interval_sec)
{
    if (!cg_state.valid) return -1;
    const intp_target_t *t = intp_target_get();
    unsigned long long now = 0;
    if (cpu_cgroup_usage(t->cgroup_path, &now) != 0) return -1;

    /* A cgroup that was removed and created again, as when a service
     * restarts, counts from zero: the plain difference wrapped, and cpu read
     * 100 for one sample (D34). */
    double d_usec = (double)(now >= cg_state.usage_usec
                                 ? now - cg_state.usage_usec : now);
    cg_state.usage_usec = now;

    /* % of total machine CPU over the window -- same normalization basis as
     * procfs_pid (target CPU time / total available CPU time across cores). */
    double avail_usec = cg_state.ncpus * interval_sec * 1e6;
    double v = (avail_usec > 0.0) ? (d_usec / avail_usec) * 100.0 : 0.0;
    if (v < 0.0)   v = 0.0;
    if (v > 100.0) v = 100.0;
    out->value      = v;
    out->status     = METRIC_STATUS_OK;
    out->backend_id = "cgroup";
    out->note       = NULL;
    return 0;
}

static void cpu_cgroup_cleanup(void) { cg_state.valid = 0; }

static backend_t cpu_cgroup_backend = {
    .backend_id  = "cgroup",
    .description = "native per-cgroup CPU time via cgroup v2 cpu.stat",
    .probe       = cpu_cgroup_probe,
    .init        = cpu_cgroup_init,
    .read        = cpu_cgroup_read,
    .cleanup     = cpu_cgroup_cleanup,
};

static int cpu_pid_probe(void)
{
    const intp_target_t *t = intp_target_get();
    return (t && t->n_pids > 0) ? 0 : -1;
}

/* CPU time that the target's processes used since the last call. Taken
 * process by process: over their sum, one that ends hides the others (D34). */
static unsigned long pid_jiffies_used(void)
{
    const intp_target_t *t = intp_target_get();
    unsigned long used = 0;
    for (int i = 0; i < t->n_pids; i++) {
        unsigned long u = 0, s = 0;
        if (procutil_read_proc_stat(t->pids[i], &u, &s) != 0)
            continue;                               /* ended */
        if (u + s > pid_state.jiffies[i])
            used += u + s - pid_state.jiffies[i];
        pid_state.jiffies[i] = u + s;
    }
    return used;
}

static int cpu_pid_init(void)
{
    memset(&pid_state, 0, sizeof(pid_state));
    (void)pid_jiffies_used();
    if (procutil_read_stat_total(&pid_state.total_jiffies, NULL) != 0)
        return -1;
    pid_state.valid = 1;
    return 0;
}

static int cpu_pid_read(metric_sample_t *out, double interval_sec)
{
    (void)interval_sec;
    if (!pid_state.valid) return -1;

    unsigned long tj = 0;
    if (procutil_read_stat_total(&tj, NULL) != 0) return -1;

    unsigned long dpj = pid_jiffies_used();     /* takes new baselines */
    long dtj = (long)(tj - pid_state.total_jiffies);
    pid_state.total_jiffies = tj;

    double v = 0.0;
    if (dtj > 0)
        v = ((double)dpj / (double)dtj) * 100.0 *
            (double)(intp_target_get()->n_pids ? 1 : 1);
    /* Per-PID fraction is relative to all CPUs; scale by num_cores so the
     * value is "% of one CPU" consistent with V0 (which is per-task time).
     * Actually V0 reports per-CPU%; but here we report system-relative. Keep
     * as fraction of total CPU time; document in DESIGN.md. */

    if (v < 0.0)   v = 0.0;
    if (v > 100.0) v = 100.0;
    out->value      = v;
    out->status     = METRIC_STATUS_OK;
    out->backend_id = "procfs_pid";
    out->note       = NULL;
    return 0;
}

static void cpu_pid_cleanup(void)
{
    pid_state.valid = 0;
}

static int cpu_sys_probe(void)
{
    unsigned long t = 0, i = 0;
    return procutil_read_stat_total(&t, &i) == 0 ? 0 : -1;
}

static int cpu_sys_init(void)
{
    if (procutil_read_stat_total(&sys_state.total_jiffies,
                                 &sys_state.idle_jiffies) != 0)
        return -1;
    sys_state.valid = 1;
    return 0;
}

static int cpu_sys_read(metric_sample_t *out, double interval_sec)
{
    (void)interval_sec;
    if (!sys_state.valid) return -1;
    unsigned long total = 0, idle = 0;
    if (procutil_read_stat_total(&total, &idle) != 0) return -1;
    long dt = (long)(total - sys_state.total_jiffies);
    long di = (long)(idle  - sys_state.idle_jiffies);
    sys_state.total_jiffies = total;
    sys_state.idle_jiffies  = idle;
    double v = (dt > 0) ? (1.0 - (double)di / (double)dt) * 100.0 : 0.0;
    if (v < 0.0)   v = 0.0;
    if (v > 100.0) v = 100.0;
    out->value      = v;
    out->status     = METRIC_STATUS_OK;
    out->backend_id = "procfs_system";
    out->note       = NULL;
    return 0;
}

static void cpu_sys_cleanup(void) { sys_state.valid = 0; }

static backend_t cpu_pid_backend = {
    .backend_id  = "procfs_pid",
    .description = "per-PID utime+stime via /proc/<pid>/stat",
    .probe       = cpu_pid_probe,
    .init        = cpu_pid_init,
    .read        = cpu_pid_read,
    .cleanup     = cpu_pid_cleanup,
};

static backend_t cpu_sys_backend = {
    .backend_id  = "procfs_system",
    .description = "system-wide /proc/stat (1 - idle/total)",
    .probe       = cpu_sys_probe,
    .init        = cpu_sys_init,
    .read        = cpu_sys_read,
    .cleanup     = cpu_sys_cleanup,
};

static metric_t m = {
    .metric_name = "cpu",
    .backends    = { &cpu_cgroup_backend, &cpu_pid_backend, &cpu_sys_backend },
    .n_backends  = 3,
};

metric_t *metric_cpu(void) { return &m; }
