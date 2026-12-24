/*
 * caveats.c -- what the values of the selected backends are not (D45).
 *
 * A value can be right and still not be what its column seems to say: of the
 * whole host although there is a target, a share of a guess, or another
 * quantity. The profiler says so once, at the start, on stderr.
 */

#include "backend.h"
#include "detect.h"
#include "netp.h"
#include "procutil.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define MAX_METRICS 16

static bool is(const metric_t *m, const char *metric, const char *backend)
{
    return m->active && strcmp(m->metric_name, metric) == 0 &&
           (!backend || strcmp(m->active->backend_id, backend) == 0);
}

/* "note: a, b" of the metrics for which `yes` holds. Returns how many. */
static int print_names(FILE *f, metric_t *const *all, int n,
                       bool (*yes)(const metric_t *m))
{
    int found = 0;

    for (int i = 0; i < n; i++)
        if (all[i]->active && yes(all[i]))
            fprintf(f, "%s%s", found++ ? ", " : "note: ", all[i]->metric_name);
    return found;
}

static bool is_system_wide(const intp_target_t *t)
{
    return !t->cgroup_path && t->n_pids == 0;
}

/* The root cgroup has all processes. */
bool metric_of_host(const metric_t *m)
{
    const intp_target_t *t = intp_target_get();
    const char *scope = m->active ? m->active->scope : NULL;

    if (!m->active || (is_system_wide(t) && t->kind != INTP_TARGET_VM) ||
        (t->cgroup_path && procutil_cgroup_is_root(t->cgroup_path)))
        return false;
    return scope ? strcmp(scope, "system") == 0 : is_system_wide(t);
}

/* While a CPU has counters of a cgroup, the kernel does extra work at each
 * change of cgroup there, and with those of a process at each change to or
 * from one of its threads. This changes a load that goes idle very often (D40).
 * Counters of the whole host do not. */
static bool has_target_counters(const metric_t *m)
{
    return !is_system_wide(intp_target_get()) &&
           (is(m, "llcmr", NULL) || is(m, "membw_est", NULL));
}

static bool is_blk_by_kernel(const metric_t *m)
{
    return is(m, "blk", "diskstats") || is(m, "blk", "sysfs");
}

static bool disk_has(const char *disk, const char *file)
{
    char path[128];

    return detect_disk_path(path, sizeof(path), disk, file) == 0 &&
           procutil_access(path, F_OK) == 0;
}

/* What the kernel knows only by its clock tick: the time in softirqs, how long
 * a disk was busy, and with nohz=off how long a CPU was idle. Where blk goes by
 * the time of the requests, the kernel counts only that of what has no queue of
 * its own so, such as a volume or an array. */
static bool is_by_tick(const metric_t *m)
{
    const char *disk = intp_target_get()->disk;

    if (is(m, "cpu", "procfs_system")) return detect_nohz_off();
    if (is(m, "nets", "procfs_softirq")) return true;
    return is_blk_by_kernel(m) &&
           (!detect_disk_time_late() ||
            (disk && disk[0] && !disk_has(disk, "mq") &&
             !disk_has(disk, "../mq")));
}

/* What 100 % of the metric is, when that is a guess. */
static void print_guess(FILE *f, const metric_t *m)
{
    const intp_target_t *t = intp_target_get();

    if (is(m, "netp", NULL) && t->nic_speed_bps_override <= 0) {
        const char *iface = t->iface && t->iface[0] ? t->iface
                                                    : detect_default_iface();

        if (detect_nic_speed_bps(iface) <= 0)
            fprintf(f,
                    "note: netp: 100 %% is a guess, 1 Gbit/s: the speed of %s "
                    "is not known (--nic-speed-bps sets it)\n",
                    iface[0] ? iface : "the network");
    }
    if (is(m, "blk", "cgroup") && t->disk_bw_max_bps_override <= 0) {
        long bps = detect_disk_max_bps(t->disk);

        fprintf(f,
                "note: blk: 100 %% is a guess, %ld MB/s%s (--disk-bw-max-bps "
                "sets it)\n",
                bps > 0 ? bps / 1000000 : 500,
                bps > 0 ? " for this kind of disk" : "");
    }
    if (is(m, "mbw", NULL) && t->mem_bw_max_bps_override <= 0 &&
        detect_memory_bandwidth_is_fallback())
        fprintf(f, "note: mbw: 100 %% is a guess, %s (--mem-bw-max-bps sets it)\n",
                detect_memory_bandwidth_source());
}

/* Where the busy time that the kernel has of a disk is wrong (D43). */
static void print_disk_time(FILE *f, const char *disk)
{
    if (detect_disk_time_old()) {
        fprintf(f, "note: blk: can be far too high or far too low on Linux "
                   "before 5.0\n");
        return;
    }
    if (detect_disk_time_late()) {
        fprintf(f, "note: blk: can be too high for short requests that come "
                   "several at a time, too low for long ones, and too high when "
                   "these end\n");
        return;
    }
    if (!detect_kernel_before(5, 18) && detect_kernel_before(6, 10))
        fprintf(f, "note: blk: can be far too high or far too low on Linux 5.18 "
                   "to 6.9 without the stable updates of mid-2024\n");
    if (disk && disk[0] && disk_has(disk, "partition"))
        fprintf(f, "note: blk: too high when several requests start at the same "
                   "moment after a pause\n");
    else
        fprintf(f, "note: blk: too low while several partitions of a disk are in "
                   "use at a time, and too high or too low when several requests "
                   "start at the same moment after a pause\n");
}

/* When a backend counts all disks or interfaces although one is given, or only
 * one disk although none is. */
static void print_all_counted(FILE *f, const metric_t *m)
{
    const intp_target_t *t = intp_target_get();
    char first[64];

    if (is(m, "blk", "cgroup") && t->disk && t->disk[0])
        fprintf(f, "note: blk: of all disks, --disk does not pick one\n");
    if (is(m, "blk", "sysfs") && (!t->disk || !t->disk[0]) &&
        detect_default_disk(first, sizeof(first)) == 0)
        fprintf(f, "note: blk: only of %s (--disk picks another one)\n", first);
    if (is(m, "netp", "cgroup") && t->iface && t->iface[0])
        fprintf(f, "note: netp: of all interfaces, --iface does not pick one\n");
}

void intp_print_caveats(FILE *f, metric_t **all, int n, metric_t **port,
                        int n_port)
{
    const intp_target_t *t = intp_target_get();
    metric_t *both[MAX_METRICS];
    int n_both = 0;

    for (int i = 0; i < n && n_both < MAX_METRICS; i++) both[n_both++] = all[i];
    for (int i = 0; i < n_port && n_both < MAX_METRICS; i++)
        both[n_both++] = port[i];

    if (print_names(f, both, n_both, metric_of_host))
        fprintf(f, ": of the whole host, not only of the target\n");
    if (print_names(f, both, n_both, has_target_counters))
        fprintf(f, ": the counters can change a network load, and then read too "
                   "low\n");
    if (print_names(f, all, n, is_by_tick))
        fprintf(f, ": by the clock tick of the kernel: short work in step with "
                   "it can read 0 or far too much (v3.3 measures it)\n");
    for (int i = 0; i < n; i++) {
        const metric_t *m = all[i];

        if (!m->active) continue;
        print_guess(f, m);
        print_all_counted(f, m);
        if (m->active->note)
            fprintf(f, "note: %s: %s\n", m->metric_name, m->active->note);
        if (is(m, "llcmr", NULL) && intp_llcmr_is_of_lower_level())
            fprintf(f, "note: llcmr: not of the last-level cache, which the "
                       "cores of this CPU do not count\n");
        else if (is(m, "llcmr", NULL) && intp_llcmr_is_generic())
            fprintf(f, "note: llcmr: from the generic cache events, not "
                       "comparable with other hosts\n");
        if (is_blk_by_kernel(m)) print_disk_time(f, t->disk);
        /* When the kernel does not bring the CPU time of all tasks up to date in
         * time for a sample. That of the whole host goes by the idle time. */
        if (is(m, "cpu", NULL) && !is(m, "cpu", "procfs_system") &&
            detect_nohz_full())
            fprintf(f, "note: cpu: brought up to date only about once a second "
                       "on the CPUs with nohz_full\n");
    }
    for (int i = 0; i < n_port; i++) {
        const char *note = intp_portable_note(port[i]);

        if (note) fprintf(f, "note: %s: %s\n", port[i]->metric_name, note);
    }
}
