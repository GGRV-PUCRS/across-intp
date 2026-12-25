/*
 * cpu.c -- CPU utilization, three backends (v2.1: c-abi-cgroup first).
 *
 *   cpu_cgroup         native per-cgroup CPU via cgroup v2 cpu.stat usage_usec.
 *                      Selected when --cgroup names a cgroup v2 path. Counts
 *                      all current+future tasks in the cgroup (no PID snapshot).
 *                      cpuacct.usage of a cgroup v1 directory is the same.
 *   cpu_procfs_pid     per-PID via /proc/<pid>/stat utime+stime. Selected when
 *                      the target is a set of PIDs.
 *   cpu_procfs_system  system-wide: what is not idle in /proc/stat. The
 *                      fallback when no target given.
 *
 * All three divide by the time that has passed on the online CPUs. Through
 * v0.2.8 the last two divided by the sum of the fields of /proc/stat, which is
 * another time: most of them go by what runs at a timer tick. They also served
 * a cgroup without the first one. The processes that it had at the start do not
 * follow a restart, and the whole host is not the cgroup, unless that is the
 * root: now cpu has no value then (D45).
 */

#include <sys/stat.h>

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend.h"
#include "perfev.h"
#include "procutil.h"

/* A time in /proc is a sum of two that are cut to whole ticks each, so a
 * difference can be this far off. */
#define ROUNDING 2.0

static struct {
    int valid;
    unsigned long ticks[INTP_MAX_PIDS]; /* utime+stime, by PID */
    bool ended[INTP_MAX_PIDS];
    double cpus;
    double left;
} pid_state;

static struct {
    int valid;
    unsigned long long idle;
    double cpus;
    unsigned long long cpus_id;
    double left;
} sys_state;

/* How many ticks a sample can have too many or too few of: the clock tick of
 * the kernel can bring the time of all CPUs up to date at once. */
static double most_left(double cpus)
{
    return ROUNDING + procutil_ticks(INTP_CLOCK_TICK) * cpus;
}

/* ---- cgroup backend: native per-cgroup CPU via cgroup v2 cpu.stat ----
 *
 * v2.1's distinguishing feature: attribute by cgroup, not by a PID
 * snapshot. cpu.stat's usage_usec is the cumulative CPU time of every
 * task currently in the cgroup (and its descendants), so children
 * spawned after startup are counted automatically -- no cgroup.procs
 * re-scan, no churn. Selected ahead of the PID/system backends
 * whenever the target names a cgroup v2 path.
 */
static struct {
    int valid;
    unsigned long long usage_usec; /* cumulative cgroup CPU time */
    double ncpus;                  /* normalization basis, see intp_cpus() */
    double left;                   /* see intp_share() */
} cg_state;

static int cpu_cgroup_probe(void)
{
    const intp_target_t *t = intp_target_get();

    unsigned long long used;

    /* The kernel makes the cpu.stat of the root from the fields of
     * /proc/stat that go by the timer tick. */
    return t && t->cgroup_path && !procutil_cgroup_is_root(t->cgroup_path)
               ? procutil_cgroup_cpu_usec(t->cgroup_path, &used)
               : -1;
}

static int cpu_cgroup_init(void)
{
    const intp_target_t *t = intp_target_get();

    if (procutil_cgroup_cpu_usec(t->cgroup_path, &cg_state.usage_usec) != 0)
        return -1;
    if (intp_cpus(&cg_state.ncpus, t->cpu_norm_cgroup) < 0) {
        errno = EOPNOTSUPP; /* cgroup v1 */
        return -1;
    }
    cg_state.left = 0;
    cg_state.valid = 1;
    return 0;
}

static int cpu_cgroup_read(metric_sample_t *out, double interval_sec)
{
    if (!cg_state.valid) return -1;

    const intp_target_t *t = intp_target_get();
    unsigned long long now = 0, used = 0;

    if (procutil_cgroup_cpu_usec(t->cgroup_path, &now) != 0) return -1;

    /* --cpu-norm=cgroup: share of what the cgroup may use (cpuset,
     * cpu.max), so a pinned container and a guest of the same size read
     * the same value. The limits can change, and a cgroup that is created
     * again gets them a moment after its directory. */
    int rc = intp_cpus(&cg_state.ncpus, t->cpu_norm_cgroup);

    if (rc < 0) return -1;
    if (intp_count(&cg_state.usage_usec, now, &used) != 0 || rc != 0) {
        cg_state.left = 0;
        return METRIC_REBASED;
    }

    /* % of total machine CPU over the window -- same normalization
     * basis as procfs_pid (target CPU time / total available CPU
     * time across cores). */
    double cpus_usec = cg_state.ncpus * 1e6;

    out->value = intp_share((double)used, cpus_usec * interval_sec,
                            cpus_usec * INTP_CLOCK_TICK, &cg_state.left);
    out->status = METRIC_STATUS_OK;
    out->backend_id = "cgroup";
    out->note = NULL;
    return 0;
}

static void cpu_cgroup_cleanup(void)
{
    cg_state.valid = 0;
}

static backend_t cpu_cgroup_backend = {
    .backend_id  = "cgroup",
    .description = "native per-cgroup CPU time via cpu.stat (cgroup v2) or "
                   "cpuacct.usage (v1)",
    .scope       = "cgroup",
    .probe = cpu_cgroup_probe, .init = cpu_cgroup_init,
    .read  = cpu_cgroup_read, .cleanup = cpu_cgroup_cleanup,
};

static int cpu_pid_probe(void)
{
    const intp_target_t *t = intp_target_get();

    return t && !t->cgroup_path && t->n_pids > 0 ? 0 : -1;
}

/* CPU time that the target's processes used since the last call. Taken
 * process by process: over their sum, one that ends hides the others. When
 * one that did not end cannot be read, returns -1 and leaves the time of
 * all of them to the next call. METRIC_REBASED when one has ended: nobody
 * knows what it used since then. */
static int pid_ticks_used(unsigned long *used)
{
    static unsigned long now[INTP_MAX_PIDS];
    const intp_target_t *t = intp_target_get();
    int rc = 0;

    *used = 0;
    for (int i = 0; i < t->n_pids; i++) {
        unsigned long u = 0, s = 0;

        now[i] = pid_state.ticks[i];
        errno = 0;
        if (procutil_read_proc_stat(t->pids[i], &u, &s) == 0) {
            now[i] = u + s;
        } else if (!procutil_gone() || procutil_is_hidden(t->pids[i])) {
            return -1;
        } else if (!pid_state.ended[i]) {
            pid_state.ended[i] = true;
            rc = METRIC_REBASED;
        }
        if (now[i] > pid_state.ticks[i]) *used += now[i] - pid_state.ticks[i];
    }
    memcpy(pid_state.ticks, now, (size_t)t->n_pids * sizeof(now[0]));
    return rc;
}

static int cpu_pid_init(void)
{
    unsigned long before;

    memset(&pid_state, 0, sizeof(pid_state));
    if (pid_ticks_used(&before) < 0) return -1;
    (void)intp_cpus(&pid_state.cpus, false);
    pid_state.valid = 1;
    return 0;
}

static int cpu_pid_read(metric_sample_t *out, double interval_sec)
{
    unsigned long used;

    if (!pid_state.valid || interval_sec <= 0) return -1;

    int rc = pid_ticks_used(&used);

    if (rc < 0) return -1;
    if (intp_cpus(&pid_state.cpus, false) != 0 || rc != 0) {
        pid_state.left = 0;
        return METRIC_REBASED;
    }

    /* Target CPU time as a fraction of total CPU time across all
     * cores (system-relative; see DESIGN.md). */
    out->value = intp_share((double)used,
                            procutil_ticks(interval_sec) * pid_state.cpus,
                            most_left(pid_state.cpus), &pid_state.left);
    out->status = METRIC_STATUS_OK;
    out->backend_id = "procfs_pid";
    out->note = NULL;
    return 0;
}

static void cpu_pid_cleanup(void)
{
    pid_state.valid = 0;
}

static int cpu_sys_probe(void)
{
    const intp_target_t *t = intp_target_get();
    unsigned long long idle;

    if (t && t->cgroup_path && !procutil_cgroup_is_root(t->cgroup_path))
        return -1;
    return procutil_read_stat_idle(&idle);
}

/* A number that changes when a CPU goes offline or comes back, also when it
 * is back before the next call: the kernel makes a directory of it anew. */
static unsigned long long cpus_id(void)
{
    unsigned long long id = 0;
    int *cpus, n = perfev_online_cpus(&cpus);

    for (int i = 0; i < n; i++) {
        char dir[64], buf[256];
        struct stat sb;

        snprintf(dir, sizeof(dir), "/sys/devices/system/cpu/cpu%d/topology",
                 cpus[i]);
        id *= 31;
        if (stat(procutil_path(dir, buf, sizeof(buf)), &sb) == 0)
            id += sb.st_ino;
    }
    free(cpus);
    return id;
}

static int cpu_sys_init(void)
{
    memset(&sys_state, 0, sizeof(sys_state));
    if (procutil_read_stat_idle(&sys_state.idle) != 0) return -1;
    (void)intp_cpus(&sys_state.cpus, false);
    sys_state.cpus_id = cpus_id();
    sys_state.valid = 1;
    return 0;
}

static int cpu_sys_read(metric_sample_t *out, double interval_sec)
{
    unsigned long long now;

    if (!sys_state.valid || interval_sec <= 0 ||
        procutil_read_stat_idle(&now) != 0)
        return -1;

    /* The rounding can also take a tick back. */
    double idle = (double)(long long)(now - sys_state.idle);
    unsigned long long id = cpus_id();
    bool other = id != sys_state.cpus_id;

    /* The time that a CPU was offline is not in the idle time. */
    sys_state.idle = now;
    sys_state.cpus_id = id;
    if (intp_cpus(&sys_state.cpus, false) != 0 || other || idle < -ROUNDING) {
        sys_state.left = 0;
        return METRIC_REBASED;
    }

    /* What was not idle. */
    double all = procutil_ticks(interval_sec) * sys_state.cpus;

    out->value = intp_share(all - idle, all, most_left(sys_state.cpus),
                            &sys_state.left);
    out->status = METRIC_STATUS_OK;
    out->backend_id = "procfs_system";
    out->note = NULL;
    return 0;
}

static void cpu_sys_cleanup(void)
{
    sys_state.valid = 0;
}

static backend_t cpu_pid_backend = {
    .backend_id  = "procfs_pid",
    .description = "per-PID utime+stime via /proc/<pid>/stat",
    .scope       = "pid",
    .probe = cpu_pid_probe, .init = cpu_pid_init,
    .read  = cpu_pid_read, .cleanup = cpu_pid_cleanup,
};

static backend_t cpu_sys_backend = {
    .backend_id  = "procfs_system",
    .description = "system-wide: the time that is not idle in /proc/stat",
    .scope       = "system",
    .probe = cpu_sys_probe, .init = cpu_sys_init,
    .read  = cpu_sys_read, .cleanup = cpu_sys_cleanup,
};

static metric_t m = {
    .metric_name = "cpu",
    .backends    = { &cpu_cgroup_backend, &cpu_pid_backend, &cpu_sys_backend },
    .n_backends  = 3,
};

metric_t *metric_cpu(void) { return &m; }
