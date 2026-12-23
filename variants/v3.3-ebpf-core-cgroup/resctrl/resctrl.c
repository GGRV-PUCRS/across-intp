/*
 * resctrl.c -- V3 resctrl helper.
 *
 * Same operational model as V2: one mon_group per run, the threads of the
 * target in it, counters summed across every mon_L3_* domain. The
 * difference is the API shape: V3 consumers want a group *handle* so the
 * helper can track the previous MBM sample and compute a delta each
 * interval without the caller holding state.
 */

#include "resctrl.h"
#include "idset.h"

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define RESCTRL_ROOT "/sys/fs/resctrl"

struct resctrl_group {
    char                name[64];
    char                dir[RESCTRL_PATH_MAX];
    long long           prev_mbm_bytes;   /* -1 = none to compare with */
    int                 is_root;          /* 1 = handle points at RESCTRL_ROOT (no rmdir on destroy) */
};

static int dir_exists(const char *p)
{
    struct stat s;
    return stat(p, &s) == 0 && S_ISDIR(s.st_mode);
}

int resctrl_ensure_mounted(void)
{
    if (dir_exists(RESCTRL_ROOT "/info") ||
        dir_exists(RESCTRL_ROOT "/mon_groups"))
        return 0;
    if (!dir_exists(RESCTRL_ROOT)) return -1;
    if (geteuid() != 0)            return -1;
    if (mount("resctrl", RESCTRL_ROOT, "resctrl", 0, NULL) == 0) return 0;
    return -1;
}

static resctrl_group_t *create_group(const char *name)
{
    if (!name || !*name)             return NULL;
    if (resctrl_ensure_mounted() != 0) return NULL;

    resctrl_group_t *g = calloc(1, sizeof(*g));
    if (!g) return NULL;
    snprintf(g->name, sizeof(g->name), "%s", name);
    snprintf(g->dir,  sizeof(g->dir),
             "%s/mon_groups/%s", RESCTRL_ROOT, name);

    /* A run that was killed left its group behind, with its threads in it. */
    rmdir(g->dir);
    if (mkdir(g->dir, 0755) != 0) {
        free(g);
        return NULL;
    }
    g->prev_mbm_bytes = -1;
    g->is_root = 0;
    return g;
}

resctrl_group_t *resctrl_use_root_group(void)
{
    if (resctrl_ensure_mounted() != 0) return NULL;
    /* Root group must already have mon_data populated by the kernel. */
    if (!dir_exists(RESCTRL_ROOT "/mon_data")) return NULL;
    resctrl_group_t *g = calloc(1, sizeof(*g));
    if (!g) return NULL;
    snprintf(g->name, sizeof(g->name), "%s", "<root>");
    snprintf(g->dir,  sizeof(g->dir),  "%s", RESCTRL_ROOT);
    g->prev_mbm_bytes = -1;
    g->is_root = 1;
    return g;
}

/* Write one ID to a tasks file, which takes one per write on older kernels.
 * Returns 1, 0 when the thread is gone, or -1 when the kernel refuses it: a
 * thread of another control group cannot join a monitoring group of this one.
 * The stream is buffered, so only fclose() tells. */
static int write_task(const char *path, pid_t tid)
{
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "%d\n", (int)tid);
    if (fclose(f) == 0) return 1;
    return errno == ESRCH ? 0 : -1;
}

/* Put every thread of the processes, and of all that they started, in the
 * group. resctrl is per thread, and only a fork inside the group inherits it:
 * the children that a workload such as stress-ng has already started do not. */
static int assign_processes(resctrl_group_t *g, const pid_t *pids, size_t n_pids)
{
    char   tasks[RESCTRL_PATH_MAX + 16];
    pid_t *all;
    int    accepted = 0, refused = 0;
    int    n = idset_read_tree(pids, n_pids, &all);
    snprintf(tasks, sizeof(tasks), "%s/tasks", g->dir);

    for (int i = 0; i < n; i++) {
        char taskdir[64];
        snprintf(taskdir, sizeof(taskdir), "/proc/%d/task", (int)all[i]);
        DIR *td = opendir(taskdir);
        if (!td) {
            refused += errno != ENOENT && errno != ESRCH;   /* else it ended */
            continue;
        }
        struct dirent *e;
        while ((e = readdir(td)) != NULL) {
            int tid = atoi(e->d_name);
            int rc  = tid > 0 ? write_task(tasks, tid) : 0;
            accepted += rc > 0;
            refused  += rc < 0;
        }
        closedir(td);
    }
    free(all);
    return accepted > 0 && !refused ? 0 : -1;
}

int resctrl_rescan_cgroup(resctrl_group_t *g, const char *cgroup)
{
    if (!g || !cgroup || g->is_root) return 0;

    char   tasks[RESCTRL_PATH_MAX + 16];
    pid_t *have, *want, *diff = NULL;
    int    refused = 0;
    snprintf(tasks, sizeof(tasks), "%s/tasks", g->dir);

    /* The group first: a thread that starts in between is in the second list
     * too, and does not look like one that left. */
    int n_have = idset_read_file(tasks, &have);
    int n_want = idset_read_cgroup(cgroup, "cgroup.threads", &want);
    if (n_have >= 0 && n_want >= 0)
        diff = malloc((size_t)(n_have + n_want + 1) * sizeof(*diff));
    if (diff) {
        size_t h = (size_t)n_have, w = (size_t)n_want;
        size_t n = idset_missing(have, h, want, w, diff, w);
        /* 0 is a thread of another PID namespace; writing it would add the
         * profiler itself. */
        for (size_t i = 0; i < n; i++)
            refused += diff[i] <= 0 || write_task(tasks, diff[i]) < 0;
        n = idset_missing(want, w, have, h, diff, h);
        for (size_t i = 0; i < n; i++)
            write_task(RESCTRL_ROOT "/tasks", diff[i]);
    }
    int rc = diff && !refused ? 0 : -1;
    free(diff);
    free(want);
    free(have);
    return rc;
}

resctrl_group_t *resctrl_target_group(const char *name, const char *cgroup,
                                      const pid_t *pids, size_t n_pids)
{
    resctrl_group_t *g = create_group(name);
    if (!g) return NULL;
    /* A cgroup is read directly, not through its processes: what one of them
     * started may be in another cgroup by now. */
    if ((cgroup ? resctrl_rescan_cgroup(g, cgroup)
                : assign_processes(g, pids, n_pids)) == 0)
        return g;
    fprintf(stderr, "warning: a thread of the target cannot join a resctrl "
                    "monitoring group; mbw and llcocc are not available\n");
    resctrl_destroy_group(g);
    return NULL;
}

static int enumerate_domains(const resctrl_group_t *g,
                             const char *filename,
                             char paths[][RESCTRL_PATH_MAX],
                             int max_domains)
{
    char base[RESCTRL_PATH_MAX + 16];
    snprintf(base, sizeof(base), "%s/mon_data", g->dir);

    DIR *d = opendir(base);
    if (!d) return 0;

    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && n < max_domains) {
        if (strncmp(e->d_name, "mon_L3_", 7) != 0) continue;
        char p[RESCTRL_PATH_MAX];
        snprintf(p, sizeof(p), "%.200s/%.32s/%.64s",
                 base, e->d_name, filename);
        struct stat st;
        if (stat(p, &st) != 0) continue;
        snprintf(paths[n], RESCTRL_PATH_MAX, "%s", p);
        n++;
    }
    closedir(d);
    return n;
}

static long sum_paths(char paths[][RESCTRL_PATH_MAX], int n_paths)
{
    unsigned long long sum = 0;
    int seen = 0;
    for (int i = 0; i < n_paths; i++) {
        FILE *f = fopen(paths[i], "r");
        if (!f) continue;
        unsigned long long v = 0;
        if (fscanf(f, "%llu", &v) == 1) { sum += v; seen = 1; }
        fclose(f);
    }
    return seen ? (long)sum : -1;
}

static long sum_counter(const resctrl_group_t *g, const char *file)
{
    char paths[RESCTRL_MAX_DOMAINS][RESCTRL_PATH_MAX];
    int  n = enumerate_domains(g, file, paths, RESCTRL_MAX_DOMAINS);
    if (n == 0) return -1;
    return sum_paths(paths, n);
}

long resctrl_raw_llcocc(const resctrl_group_t *g)
{
    if (!g) return -1;
    return sum_counter(g, "llc_occupancy");
}

long resctrl_raw_mbm_total(const resctrl_group_t *g)
{
    if (!g) return -1;
    return sum_counter(g, "mbm_total_bytes");
}

/* The bytes since the last call, 0 when the counter went back, or -1 when it
 * cannot be read now or could not then. */
static long long mbm_delta(resctrl_group_t *g, const system_capabilities_t *caps)
{
    if (!caps->has_rdt_mbm && !caps->has_amd_qos && !caps->has_arm_mpam)
        return -1;
    long long prev = g->prev_mbm_bytes;
    long long now  = g->prev_mbm_bytes = sum_counter(g, "mbm_total_bytes");
    if (now < 0 || prev < 0) return -1;
    return now > prev ? now - prev : 0;
}

double resctrl_read_mbm_delta(resctrl_group_t *g,
                              const system_capabilities_t *caps,
                              double interval_sec)
{
    long long delta = g && caps ? mbm_delta(g, caps) : -1;
    if (delta < 0 || interval_sec <= 0.0 || caps->mem_bw_max_bps <= 0) return NAN;

    double bw_bps = (double)delta / interval_sec;
    double util  = bw_bps / (double)caps->mem_bw_max_bps * 100.0;
    if (util > 100.0) util = 100.0;
    return util;
}

int resctrl_read_mbm_pct_and_raw(resctrl_group_t *g,
                                 const system_capabilities_t *caps,
                                 double interval_sec,
                                 int clip_at_100,
                                 double *out_pct,
                                 double *out_mbps)
{
    if (!out_pct || !out_mbps) return -1;
    *out_pct = *out_mbps = NAN;

    long long delta = g && caps ? mbm_delta(g, caps) : -1;
    if (delta < 0 || interval_sec <= 0.0) return -1;

    double bw_bps = (double)delta / interval_sec;
    *out_mbps = bw_bps / 1e6;

    if (caps->mem_bw_max_bps > 0) {
        double pct = bw_bps / (double)caps->mem_bw_max_bps * 100.0;
        /* V3.2: only cap when clip_at_100 is explicitly set (--clip-mbw).
         * Default is unclipped so analysts see the real reading. The
         * legacy cap value is 99 (not 100) to preserve the V3 behavior
         * exactly when --clip-mbw is requested. */
        if (clip_at_100 && pct > 100.0) pct = 99.0;
        *out_pct = pct;
    }
    return 0;
}

double resctrl_read_llcocc(resctrl_group_t *g,
                           const system_capabilities_t *caps)
{
    if (!g || !caps) return NAN;
    if (!caps->has_rdt_cmt && !caps->has_amd_qos && !caps->has_arm_mpam)
        return NAN;
    if (caps->llc_size_bytes <= 0) return NAN;

    long bytes = sum_counter(g, "llc_occupancy");
    if (bytes < 0) return NAN;

    /* sum_counter() adds the occupancy of every L3 domain, and llc_size_bytes
     * is the size of every L3 of the host, as in v2.1 and intp. It used to be
     * the L3 of CPU 0 times the socket count, and an AMD EPYC has an L3 for
     * each core complex (D34). */
    double pct = (double)bytes / (double)caps->llc_size_bytes * 100.0;
    if (pct < 0.0)   pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    return pct;
}

void resctrl_destroy_group(resctrl_group_t *g)
{
    if (!g) return;
    if (!g->is_root) rmdir(g->dir);   /* never rmdir RESCTRL_ROOT */
    free(g);
}

int resctrl_max_rmids(void)
{
    FILE *f = fopen(RESCTRL_ROOT "/info/L3_MON/num_rmids", "r");
    if (!f) return -1;
    long v = 0;
    int n = fscanf(f, "%ld", &v);
    fclose(f);
    return n == 1 ? (int)v : -1;
}

int resctrl_rmids_in_use(void)
{
    DIR *d = opendir(RESCTRL_ROOT "/mon_groups");
    if (!d) return -1;
    int count = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        count++;
    }
    closedir(d);
    return count;
}
