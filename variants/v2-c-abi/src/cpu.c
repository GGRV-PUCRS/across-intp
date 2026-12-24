/*
 * cpu.c -- CPU utilization, two backends.
 *
 *   cpu_procfs_pid     per-PID via /proc/<pid>/stat utime+stime. Selected when
 *                      the target has PIDs, also those of a cgroup.
 *   cpu_procfs_system  system-wide: what is not idle in /proc/stat. The
 *                      fallback when no target given.
 *
 * Both divide by the time that has passed on the online CPUs. Through v0.2.8
 * they divided by the sum of the fields of /proc/stat, which is another time:
 * most of them go by what runs at a timer tick (D45).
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

static int cpu_pid_probe(void)
{
    const intp_target_t *t = intp_target_get();

    return t && t->n_pids > 0 ? 0 : -1;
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
    (void)intp_cpus(&pid_state.cpus);
    pid_state.valid = 1;
    return 0;
}

static int cpu_pid_read(metric_sample_t *out, double interval_sec)
{
    unsigned long used;

    if (!pid_state.valid || interval_sec <= 0) return -1;

    int rc = pid_ticks_used(&used);

    if (rc < 0) return -1;
    if (intp_cpus(&pid_state.cpus) != 0 || rc != 0) {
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
    unsigned long long idle;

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
    (void)intp_cpus(&sys_state.cpus);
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
    if (intp_cpus(&sys_state.cpus) != 0 || other || idle < -ROUNDING) {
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
    .backends    = { &cpu_pid_backend, &cpu_sys_backend },
    .n_backends  = 2,
};

metric_t *metric_cpu(void) { return &m; }
