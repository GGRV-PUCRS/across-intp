/*
 * resctrl.c -- monitoring group lifecycle and counter aggregation.
 *
 * Every backend that uses resctrl (mbw, llcocc) goes through this module.
 * Multi-domain summing matters: modern Xeon SP and EPYC expose one
 * mon_L3_NN per L3 cache instance (per socket on Xeon, per CCX on EPYC).
 */

#include "resctrl.h"
#include "procutil.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#define RESCTRL_ROOT "/sys/fs/resctrl"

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
    if (!dir_exists(RESCTRL_ROOT))
        return -1;
    if (geteuid() != 0)
        return -1;
    if (mount("resctrl", RESCTRL_ROOT, "resctrl", 0, NULL) == 0)
        return 0;
    return -1;
}

/* Special sentinel: when name is "<root>", target the resctrl root group
 * itself instead of a child mon_group. The root group's tasks file already
 * contains every task by default, so its mon_data captures system-wide
 * bandwidth/occupancy. Lifecycle ops (create/remove/assign) on "<root>"
 * are no-ops, which lets the rest of the v2 code stay name-keyed. */
#define RESCTRL_ROOT_SENTINEL "<root>"

static int is_root_group(const char *name)
{
    return name && strcmp(name, RESCTRL_ROOT_SENTINEL) == 0;
}

static void group_dir(const char *name, char *out, size_t outsz)
{
    if (is_root_group(name))
        snprintf(out, outsz, "%s", RESCTRL_ROOT);
    else
        snprintf(out, outsz, "%s/mon_groups/%s", RESCTRL_ROOT, name);
}

static void group_mon_data(const char *name, char *out, size_t outsz)
{
    if (is_root_group(name))
        snprintf(out, outsz, "%s/mon_data", RESCTRL_ROOT);
    else
        snprintf(out, outsz, "%s/mon_groups/%s/mon_data", RESCTRL_ROOT, name);
}

int resctrl_create_mongroup(const char *name)
{
    if (!name || !*name) return -1;
    if (resctrl_ensure_mounted() != 0) return -1;
    /* Root group is implicit — never mkdir RESCTRL_ROOT. */
    if (is_root_group(name))
        return dir_exists(RESCTRL_ROOT "/mon_data") ? 0 : -1;

    char dir[RESCTRL_PATH_MAX];
    group_dir(name, dir, sizeof(dir));
    if (mkdir(dir, 0755) == 0) return 0;
    if (errno == EEXIST) return 0;
    return -1;
}

typedef struct {
    pid_t *v;
    size_t n, cap;
} pid_list_t;

/* Append a process that the list does not have yet. */
static int pid_list_add(pid_list_t *l, pid_t pid)
{
    for (size_t i = 0; i < l->n; i++)
        if (l->v[i] == pid) return 0;
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2 * l->cap : 256;
        pid_t *v = realloc(l->v, cap * sizeof(*v));
        if (!v) return -1;
        l->v   = v;
        l->cap = cap;
    }
    l->v[l->n++] = pid;
    return 0;
}

/* Append root and every transitive descendant TGID currently visible in
 * /proc, breadth-first via /proc/<pid>/task/<tid>/children. A process that is
 * in the list already came with its descendants.
 *
 * Why this exists: resctrl auto-inherits the mon_group on fork only AFTER
 * a task is in the group. Workloads such as stress-ng --cache 24 fork
 * their stressor children before the profiler attaches, so writing only
 * the parent PID into tasks misses every child and mbw/llcocc read 0.
 * Walking the pre-existing tree closes that gap. New forks after this
 * point still inherit through the kernel's normal path. */
static int collect_tree_via_proc(pid_t root, pid_list_t *l)
{
    size_t next = l->n;
    int    rc   = pid_list_add(l, root);

    while (rc == 0 && next < l->n) {
        pid_t pid = l->v[next++];
        char  taskdir[64];
        snprintf(taskdir, sizeof(taskdir), "/proc/%d/task", (int)pid);
        DIR *td = opendir(taskdir);
        if (!td) continue;

        struct dirent *e;
        while ((e = readdir(td)) != NULL) {
            if (e->d_name[0] == '.') continue;
            char children_path[320];
            snprintf(children_path, sizeof(children_path),
                     "/proc/%d/task/%s/children", (int)pid, e->d_name);
            FILE *cf = fopen(children_path, "r");
            if (!cf) continue;
            int child;
            while (rc == 0 && fscanf(cf, "%d", &child) == 1)
                rc = pid_list_add(l, (pid_t)child);
            fclose(cf);
        }
        closedir(td);
    }
    return rc;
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

int resctrl_assign_pids(const char *name,
                        const pid_t *pids,
                        size_t n_pids)
{
    if (!name || !pids || n_pids == 0) return -1;
    /* Root group is system-wide by default; nothing to assign. */
    if (is_root_group(name)) return 0;

    char tasks[RESCTRL_PATH_MAX];
    snprintf(tasks, sizeof(tasks),
             "%s/mon_groups/%s/tasks", RESCTRL_ROOT, name);

    /* Expand each input PID to its transitive descendant tree, then write
     * every thread of every process. Threads aren't auto-tracked when only
     * the leader's TID is written (resctrl is per-TID), so we iterate
     * /proc/<pid>/task entries for each process leader. */
    pid_list_t all = { 0 };
    for (size_t i = 0; i < n_pids; i++) {
        if (collect_tree_via_proc(pids[i], &all) != 0) {
            free(all.v);
            return -1;
        }
    }

    int accepted = 0, refused = 0;
    for (size_t i = 0; i < all.n; i++) {
        char taskdir[64];
        snprintf(taskdir, sizeof(taskdir), "/proc/%d/task", (int)all.v[i]);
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
    free(all.v);
    return accepted > 0 && !refused ? 0 : -1;
}

int resctrl_enumerate_domains(const char *name,
                              const char *filename,
                              char paths[][RESCTRL_PATH_MAX],
                              int max_domains)
{
    char base[RESCTRL_PATH_MAX];
    group_mon_data(name, base, sizeof(base));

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

long resctrl_sum_paths(char paths[][RESCTRL_PATH_MAX], int n_paths, int *without)
{
    unsigned long long sum = 0;
    int seen = 0;
    for (int i = 0; i < n_paths; i++) {
        FILE *f = fopen(paths[i], "r");
        if (!f) continue;
        unsigned long long v = 0;
        if (fscanf(f, "%llu", &v) == 1) {
            sum += v;
            seen++;
        }
        fclose(f);
    }
    *without = n_paths - seen;
    return seen ? (long)sum : -1;
}

static long sum_counter(const char *name, const char *file, int *without)
{
    char paths[RESCTRL_MAX_DOMAINS][RESCTRL_PATH_MAX];
    int  n = resctrl_enumerate_domains(name, file, paths, RESCTRL_MAX_DOMAINS);
    *without = 0;
    if (n == 0) return -1;
    return resctrl_sum_paths(paths, n, without);
}

long resctrl_read_llc_occupancy(const char *name, int *without)
{
    return sum_counter(name, "llc_occupancy", without);
}

long resctrl_read_mbm_total(const char *name, int *without)
{
    return sum_counter(name, "mbm_total_bytes", without);
}

long resctrl_read_mbm_local(const char *name, int *without)
{
    return sum_counter(name, "mbm_local_bytes", without);
}

int resctrl_remove_mongroup(const char *name)
{
    /* Never rmdir the root resctrl mountpoint. */
    if (is_root_group(name)) return 0;
    char dir[RESCTRL_PATH_MAX];
    group_dir(name, dir, sizeof(dir));
    if (rmdir(dir) == 0) return 0;
    if (errno == ENOENT) return 0;
    return -1;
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

/* Every call makes the group hold the threads of the cgroup subtree and no
 * others (D27 item 9, D34). A task forked inside the group inherits its RMID,
 * but one that enters the cgroup from outside (an exec into a container, a
 * shell that writes cgroup.procs) does not, and the old cadence (first 5
 * calls, then every 5th) missed most of a loop of short-lived processes. One
 * that leaves the cgroup takes the RMID along, as a login session that sshd
 * starts, and goes back to the default group. Writes only the TIDs that
 * changed. */
int resctrl_rescan_cgroup(const char *name, const char *cgroup_path, int sample_idx)
{
    (void)sample_idx;
    if (!name || !cgroup_path || is_root_group(name)) return 0;

    char   tasks[RESCTRL_PATH_MAX];
    pid_t *have, *want, *diff = NULL;
    int    refused = 0;
    snprintf(tasks, sizeof(tasks), "%s/mon_groups/%s/tasks", RESCTRL_ROOT, name);

    /* The group first: a thread that starts in between is in the second list
     * too, and does not look like one that left. */
    int n_have = procutil_read_all_ids(tasks, &have);
    int n_want = procutil_read_all_cgroup_threads(cgroup_path, &want);
    if (n_have >= 0 && n_want >= 0)
        diff = malloc((size_t)(n_have + n_want + 1) * sizeof(*diff));
    if (diff) {
        size_t h = (size_t)n_have, w = (size_t)n_want;
        size_t n = procutil_ids_missing(have, h, want, w, diff, w);
        /* 0 is a thread of another PID namespace; writing it would add the
         * profiler itself. */
        for (size_t i = 0; i < n; i++)
            refused += diff[i] <= 0 || write_task(tasks, diff[i]) < 0;
        n = procutil_ids_missing(want, w, have, h, diff, h);
        for (size_t i = 0; i < n; i++)
            write_task(RESCTRL_ROOT "/tasks", diff[i]);
    }
    int rc = diff && !refused ? 0 : -1;
    free(diff);
    free(want);
    free(have);
    return rc;
}

/* ---- shared per-target monitoring group (mbw + llcocc, D12) ------------ */

#define RDT_GROUP_PREFIX "intp_v2_rdt"
#define RESCTRL_ROOT_SENTINEL_ "<root>"

static struct {
    char name[64];
    int  refcount;
    int  is_root;
    int  rescan_n;
} g_tgt;

int resctrl_target_group_acquire(const pid_t *pids, size_t n_pids,
                                 const char *cgroup_path,
                                 char *out, size_t out_sz)
{
    if (g_tgt.refcount > 0) {
        /* Reuse the group the first backend created so mbw and llcocc read
         * the same RMID instead of stealing the target's tasks from each
         * other. */
        snprintf(out, out_sz, "%s", g_tgt.name);
        g_tgt.refcount++;
        return 0;
    }
    if (n_pids > 0 || cgroup_path) {
        snprintf(g_tgt.name, sizeof(g_tgt.name), "%s_%d",
                 RDT_GROUP_PREFIX, (int)getpid());
        if (resctrl_create_mongroup(g_tgt.name) != 0) return -1;
        /* A cgroup is read directly, not through the PIDs: what one of its
         * processes started may be in another cgroup by now, and the startup
         * PID list of a parent slice may be empty (C38). rescan() keeps the
         * members current. */
        if ((cgroup_path ? resctrl_rescan_cgroup(g_tgt.name, cgroup_path, 0)
                         : resctrl_assign_pids(g_tgt.name, pids, n_pids)) != 0) {
            static int told;
            if (!told)
                fprintf(stderr, "warning: a thread of the target cannot join a "
                                "resctrl monitoring group; mbw and llcocc do "
                                "not use resctrl\n");
            told = 1;
            resctrl_remove_mongroup(g_tgt.name);
            return -1;
        }
        g_tgt.is_root = 0;
    } else {
        snprintf(g_tgt.name, sizeof(g_tgt.name), "%s", RESCTRL_ROOT_SENTINEL_);
        if (resctrl_create_mongroup(g_tgt.name) != 0) return -1;
        g_tgt.is_root = 1;
    }
    g_tgt.rescan_n = 0;
    g_tgt.refcount = 1;
    snprintf(out, out_sz, "%s", g_tgt.name);
    return 0;
}

int resctrl_target_group_rescan(const char *cgroup_path)
{
    if (g_tgt.refcount <= 0 || g_tgt.is_root) return 0;
    return resctrl_rescan_cgroup(g_tgt.name, cgroup_path, g_tgt.rescan_n++);
}

void resctrl_target_group_release(void)
{
    if (g_tgt.refcount <= 0) return;
    if (--g_tgt.refcount == 0) {
        if (!g_tgt.is_root) resctrl_remove_mongroup(g_tgt.name);
        g_tgt.name[0]  = '\0';
        g_tgt.rescan_n = 0;
    }
}
