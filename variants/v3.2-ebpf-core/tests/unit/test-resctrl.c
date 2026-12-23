/*
 * test-resctrl.c -- the monitoring group holds the threads of the target, all
 * of them and no others, or mbw and llcocc are not available.
 *
 * This file stands in for the resctrl file system of the kernel: it defines
 * fopen(), mkdir() and rmdir() for the files of the groups, with what the
 * kernel does when an ID is written to "tasks". The rest of /sys, /proc and
 * the cgroups are files from sandbox.h. Ported from intp 0.11.0 (D34).
 */

#include "idset.h"
#include "resctrl.h"
#include "sandbox.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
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

/* ---- the kernel side ---------------------------------------------------- */

#define RDT     "/sys/fs/resctrl"
#define MAX_TID 200000

static char groups[8][64];              /* names; 0 is the default group */
static int  n_groups = 1;
static int  group_of[MAX_TID];
static int  self_group;                 /* where the profiler itself is */
static pid_t refused, ended;            /* a thread of another control group,
                                         * and one that is gone */
static int  zeros;                      /* readings of cgroup.threads that
                                         * still show a thread that ended */

static FILE *real_fopen(const char *path, const char *mode)
{
    static FILE *(*next)(const char *, const char *);
    if (!next) *(void **)&next = dlsym(RTLD_NEXT, "fopen");
    return next(path, mode);
}

struct tasks_file {
    int  group;
    int  next;                          /* the first TID not yet read */
};

static ssize_t tasks_read(void *cookie, char *buf, size_t size)
{
    struct tasks_file *f = cookie;
    size_t n = 0;
    while (f->next < MAX_TID && n + 16 < size) {
        int tid = f->next++;
        if (group_of[tid] == f->group)
            n += (size_t)snprintf(buf + n, size - n, "%d\n", tid);
    }
    return (ssize_t)n;
}

static ssize_t tasks_write(void *cookie, const char *buf, size_t size)
{
    struct tasks_file *f = cookie;
    int tid = atoi(buf);
    if (tid == 0) {                     /* the writer */
        self_group = f->group;
        return (ssize_t)size;
    }
    errno = tid < 0 || tid >= MAX_TID || tid == refused ? EINVAL
          : tid == ended ? ESRCH : 0;
    if (errno) return 0;
    group_of[tid] = f->group;
    return (ssize_t)size;
}

static int tasks_close(void *cookie)
{
    int err = errno;
    free(cookie);
    errno = err;
    return 0;
}

static int find_group(const char *name, size_t len)
{
    for (int i = 1; i < n_groups; i++)
        if (strlen(groups[i]) == len && strncmp(groups[i], name, len) == 0) return i;
    return -1;
}

/* The group whose "tasks" file `path` is, or -1. */
static int tasks_group(const char *path)
{
    size_t root = strlen(RDT "/mon_groups/"), n = strlen(path);
    if (strcmp(path, RDT "/tasks") == 0) return 0;
    if (strncmp(path, RDT "/mon_groups/", root) != 0 || n < root + 6 ||
        strcmp(path + n - 6, "/tasks") != 0)
        return -1;
    return find_group(path + root, n - 6 - root);
}

/* Weak: gcc -O3 warns about what it inlines or clones. */
__attribute__((weak)) FILE *fopen(const char *path, const char *mode)
{
    static const cookie_io_functions_t io = {
        .read = tasks_read, .write = tasks_write, .close = tasks_close };
    int g = tasks_group(path);
    if (g >= 0) {
        struct tasks_file *f = calloc(1, sizeof(*f));
        if (!f) return NULL;
        f->group = g;
        f->next  = 1;
        return fopencookie(f, mode, io);
    }
    const char *base = strrchr(path, '/');
    if (zeros > 0 && base && strcmp(base, "/cgroup.threads") == 0) {
        zeros--;
        FILE *f = tmpfile();
        if (f) { fputs("0\n", f); rewind(f); }
        return f;
    }
    return real_fopen(path, mode);
}

static void put_counter(int g, const char *name, long v)
{
    char p[256];
    snprintf(p, sizeof(p), RDT "/%s%s/mon_data/mon_L3_00/%s",
             g ? "mon_groups/" : "", groups[g], name);
    FILE *f = real_fopen(p, "w");
    if (f) { fprintf(f, "%ld\n", v); fclose(f); }
}

__attribute__((weak)) int mkdir(const char *path, mode_t mode)
{
    static const char root[] = RDT "/mon_groups/";
    if (mkdirat(AT_FDCWD, path, mode) != 0) return -1;
    if (strncmp(path, root, sizeof(root) - 1) == 0 &&
        !strchr(path + sizeof(root) - 1, '/')) {
        char p[256];
        snprintf(groups[n_groups], sizeof(groups[0]), "%s", path + sizeof(root) - 1);
        snprintf(p, sizeof(p), "%s/mon_data", path);
        mkdirat(AT_FDCWD, p, mode);
        snprintf(p, sizeof(p), "%s/mon_data/mon_L3_00", path);
        mkdirat(AT_FDCWD, p, mode);
        put_counter(n_groups, "mbm_total_bytes", 0);
        put_counter(n_groups, "llc_occupancy", 0);
        n_groups++;
    }
    return 0;
}

int rmdir(const char *path)
{
    static const char *const in[] = { "/mon_data/mon_L3_00/mbm_total_bytes",
        "/mon_data/mon_L3_00/llc_occupancy", "/mon_data/mon_L3_00", "/mon_data", "" };
    int g = find_group(path + strlen(RDT "/mon_groups/"),
                       strlen(path) - strlen(RDT "/mon_groups/"));
    char p[256];
    for (int i = 0; i < 5; i++) {
        snprintf(p, sizeof(p), "%s%s", path, in[i]);
        if (unlinkat(AT_FDCWD, p, i < 2 ? 0 : AT_REMOVEDIR) != 0) return -1;
    }
    for (int i = 0; i < MAX_TID; i++)       /* back to the default group */
        if (group_of[i] == g) group_of[i] = 0;
    if (self_group == g) self_group = 0;
    if (g > 0) groups[g][0] = '\0';
    return 0;
}

static int put_resctrl(void)
{
    ASSERT(sandbox_dir("/sys/fs") == 0);
    sandbox_mkdir(RDT "/info/L3_MON");
    sandbox_mkdir(RDT "/mon_groups");
    sandbox_mkdir(RDT "/mon_data/mon_L3_00");
    sandbox_write(RDT "/info/L3_MON/mon_features",
                  "llc_occupancy\nmbm_total_bytes\nmbm_local_bytes\n");
    put_counter(0, "mbm_total_bytes", 0);
    put_counter(0, "llc_occupancy", 0);
    return 0;
}

/* ---- processes ---------------------------------------------------------- */

/* A process with the threads pid, pid + 1, ... and the children first,
 * first + step, ... of its last thread. */
static void put_process(pid_t pid, int n_threads, pid_t first, int n_children, int step)
{
    char p[96];
    for (int i = 0; i < n_threads; i++) {
        snprintf(p, sizeof(p), "/proc/%d/task/%d", (int)pid, (int)pid + i);
        sandbox_mkdir(p);
        snprintf(p + strlen(p), sizeof(p) - strlen(p), "/children");
        FILE *f = fopen(p, "w");
        if (!f) abort();
        for (int c = 0; i == n_threads - 1 && c < n_children; c++)
            fprintf(f, "%d ", (int)first + c * step);
        fclose(f);
    }
}

/* How many of the TIDs first, first + 1, ... are in a monitoring group. */
static int held(pid_t first, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++) k += group_of[first + i] > 0;
    return k;
}

static int n_dirs(const char *path)
{
    int n = 0;
    struct dirent *e;
    DIR *d = opendir(path);
    while (d && (e = readdir(d)) != NULL) n += e->d_name[0] != '.';
    if (d) closedir(d);
    return n;
}

static int near(double a, double b) { return fabs(a - b) < 0.01; }

static const system_capabilities_t caps = { .has_rdt_cmt = 1, .has_rdt_mbm = 1,
                                            .mem_bw_max_bps = 1000000,
                                            .llc_size_bytes = 1000000 };

/* mbw of an interval of 1 s; the counters go to 1000000. */
static double mbw(resctrl_group_t *g)
{
    double pct, raw;
    int rc = resctrl_read_mbm_pct_and_raw(g, &caps, 1.0, 0, &pct, &raw);
    if (rc != 0 && isnan(pct) && isnan(raw)) return NAN;
    return rc == 0 && near(100.0 * raw, pct) ? pct : -1.0;
}
static double llcocc(resctrl_group_t *g) { return resctrl_read_llcocc(g, &caps); }

#define GROUP "intp-test"

/* A server that started 5000 processes of two threads each. */
static int test_process_tree(void)
{
    ASSERT(put_resctrl() == 0 && sandbox_dir("/proc") == 0);
    put_process(1000, 70, 2000, 5000, 2);
    for (int i = 0; i < 5000; i++) put_process(2000 + 2 * i, 2, 0, 0, 0);
    const pid_t tree[] = { 1000, 2000 };    /* the second is in the first's */
    resctrl_group_t *g = resctrl_target_group(GROUP, NULL, tree, 2);
    ASSERT(g && n_dirs(RDT "/mon_groups") == 1);
    ASSERT(held(1000, 70) == 70 && held(2000, 10000) == 10000);
    ASSERT(held(1, MAX_TID - 1) == 10070 && self_group == 0);

    ASSERT(isnan(mbw(g)));                  /* nothing to compare with yet */
    put_counter(group_of[1000], "mbm_total_bytes", 250000);
    put_counter(group_of[1000], "llc_occupancy", 400000);
    ASSERT(near(mbw(g), 25.0) && near(llcocc(g), 40.0));

    /* The run is killed: its group stays, and the next one does not get the
     * threads that are in it. */
    const pid_t one[] = { 2002 };
    g = resctrl_target_group(GROUP, NULL, one, 1);
    ASSERT(g && n_dirs(RDT "/mon_groups") == 1);
    ASSERT(held(2002, 2) == 2 && held(1, MAX_TID - 1) == 2);
    resctrl_destroy_group(g);
    ASSERT(n_dirs(RDT "/mon_groups") == 0);

    /* One that ends in between is no longer of the target. */
    ended = 2100;
    g = resctrl_target_group(GROUP, NULL, tree, 2);
    ASSERT(g && held(1, MAX_TID - 1) == 10069);
    resctrl_destroy_group(g);

    /* The kernel refuses one: the counters would not be the target's. */
    refused = 9001;
    ASSERT(!resctrl_target_group(GROUP, NULL, tree, 2));
    ASSERT(n_dirs(RDT "/mon_groups") == 0 && held(1, MAX_TID - 1) == 0);
    refused = 0;

    /* None is left. */
    const pid_t gone[] = { 150000 };
    ASSERT(!resctrl_target_group(GROUP, NULL, gone, 1));
    ASSERT(n_dirs(RDT "/mon_groups") == 0);

    /* The whole system is the default group. */
    g = resctrl_use_root_group();
    ASSERT(g && isnan(mbw(g)));
    put_counter(0, "mbm_total_bytes", 500000);
    ASSERT(near(mbw(g), 50.0) && n_dirs(RDT "/mon_groups") == 0);
    resctrl_destroy_group(g);
    return 0;
}

/* The threads first, first + 1, ... in the file of a cgroup. */
static void put_threads(const char *path, pid_t first, int n)
{
    FILE *f = real_fopen(path, "w");
    if (!f) abort();
    for (int i = 0; i < n; i++) fprintf(f, "%d\n", (int)first + i);
    fclose(f);
}

static int test_cgroup(void)
{
    ASSERT(put_resctrl() == 0 && sandbox_dir("/proc") == 0);
    sandbox_mkdir("/tmp/cg/a");
    sandbox_mkdir("/tmp/cg/b");
    put_threads("/tmp/cg/cgroup.threads", 0, 0);
    put_threads("/tmp/cg/a/cgroup.threads", 10000, 9000);
    put_threads("/tmp/cg/b/cgroup.threads", 30000, 10);
    /* A process of the cgroup started one that is in another cgroup now, as
     * sshd does for a login. */
    put_process(30000, 10, 40000, 1, 1);
    put_process(40000, 1, 0, 0, 0);

    /* While a thread ends, newer kernels list it as 0. */
    zeros = 4;
    resctrl_group_t *g = resctrl_target_group(GROUP, "/tmp/cg", NULL, 0);
    ASSERT(g && zeros == 0 && self_group == 0);
    ASSERT(held(10000, 9000) == 9000 && held(30000, 10) == 10);
    ASSERT(held(1, MAX_TID - 1) == 9010);

    /* One thread leaves the cgroup and one joins: the group follows. */
    put_threads("/tmp/cg/b/cgroup.threads", 30001, 10);
    ASSERT(resctrl_rescan_cgroup(g, "/tmp/cg") == 0);
    ASSERT(group_of[30000] == 0 && group_of[30010] > 0);
    ASSERT(held(1, MAX_TID - 1) == 9010);

    /* The kernel refuses one that joins, until it is gone. */
    refused = 30011;
    put_threads("/tmp/cg/b/cgroup.threads", 30001, 11);
    ASSERT(resctrl_rescan_cgroup(g, "/tmp/cg") != 0);
    put_threads("/tmp/cg/b/cgroup.threads", 30001, 10);
    ASSERT(resctrl_rescan_cgroup(g, "/tmp/cg") == 0);
    refused = 0;

    /* The cgroup cannot be read. */
    ASSERT(rename("/tmp/cg", "/tmp/old") == 0 &&
           symlink("cg", "/tmp/cg") == 0);
    ASSERT(resctrl_rescan_cgroup(g, "/tmp/cg") != 0);
    ASSERT(unlink("/tmp/cg") == 0 && rename("/tmp/old", "/tmp/cg") == 0);
    ASSERT(resctrl_rescan_cgroup(g, "/tmp/cg") == 0);

    /* The counters cannot be read for one sample: the bytes of that time are
     * not added to the next. */
    int  n = group_of[30001];
    char p[256];
    snprintf(p, sizeof(p), RDT "/mon_groups/" GROUP "/mon_data/mon_L3_00/mbm_total_bytes");
    ASSERT(isnan(mbw(g)));
    put_counter(n, "mbm_total_bytes", 100000);
    ASSERT(near(mbw(g), 10.0) && unlink(p) == 0 && isnan(mbw(g)));
    put_counter(n, "mbm_total_bytes", 900000);
    ASSERT(isnan(mbw(g)));
    put_counter(n, "mbm_total_bytes", 950000);
    ASSERT(near(mbw(g), 5.0));
    resctrl_destroy_group(g);

    /* One of another PID namespace, listed as 0 for good. */
    put_threads("/tmp/cg/b/cgroup.threads", 0, 1);
    ASSERT(!resctrl_target_group(GROUP, "/tmp/cg", NULL, 0));
    ASSERT(self_group == 0 && n_dirs(RDT "/mon_groups") == 0);
    return 0;
}

int main(void)
{
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        { "process tree", test_process_tree },
        { "cgroup", test_cgroup },
    };
    int n = (int)(sizeof(cases) / sizeof(cases[0])), skipped = 0;
    for (int i = 0; i < n; i++) {
        int rc = sandbox_run(cases[i].fn);
        if (rc == SANDBOX_SKIP) {
            skipped++;
        } else if (rc != 0) {
            fprintf(stderr, "FAIL test-resctrl: %s\n", cases[i].name);
            return 1;
        }
    }
    if (skipped)
        printf("test-resctrl: SKIP %d of %d cases (no unprivileged namespaces)\n",
               skipped, n);
    else
        printf("test-resctrl: OK (%d cases)\n", n);
    return 0;
}
