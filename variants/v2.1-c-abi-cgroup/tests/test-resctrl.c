/*
 * test-resctrl.c -- the monitoring group holds the threads of the target, all
 * of them and no others, or mbw and llcocc do not use it.
 *
 * This file stands in for the resctrl file system of the kernel: it defines
 * fopen(), mkdir() and rmdir() for the files of the groups, with what the
 * kernel does when an ID is written to "tasks". The rest of /sys, /proc and
 * the cgroups are files from sandbox.h. Ported from intp 0.11.0 (D34).
 */

#include "backend.h"
#include "clock.h"
#include "procutil.h"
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
static const char *fresh = "0\n";       /* the counts of a new group */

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

/* The file of a counter in one L3 domain of a group. */
static void put_domain(int g, int domain, const char *name, const char *text)
{
    char p[256];
    snprintf(p, sizeof(p), RDT "/%s%s/mon_data/mon_L3_%02d",
             g ? "mon_groups/" : "", groups[g], domain);
    mkdirat(AT_FDCWD, p, 0755);
    snprintf(p + strlen(p), sizeof(p) - strlen(p), "/%s", name);
    FILE *f = real_fopen(p, "w");
    if (f) { fputs(text, f); fclose(f); }
}

static void put_text(int g, const char *name, const char *text)
{
    put_domain(g, 0, name, text);
}

static void put_counter(int g, const char *name, long v)
{
    char text[32];
    snprintf(text, sizeof(text), "%ld\n", v);
    put_text(g, name, text);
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
        put_text(n_groups, "mbm_total_bytes", fresh);
        put_text(n_groups, "llc_occupancy", fresh);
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

static metric_t *start(metric_t *m, const char *id)
{
    if (metric_force_backend(m, id) != 0 || metric_init(m) != 0) return NULL;
    return strcmp(m->active->backend_id, id) == 0 ? m : NULL;
}

/* One sample, `sec` after the last one of either metric; NAN when it is
 * unavailable. */
static double sample(metric_t *m, double sec)
{
    metric_sample_t s;
    clock_sec += sec;
    metric_read(m, &s);
    return s.status == METRIC_STATUS_UNAVAILABLE ? NAN : s.value;
}

static int near(double a, double b) { return fabs(a - b) < 0.01; }

static intp_target_t target = { .mem_bw_max_bps_override = 1000000,
                                .llc_size_bytes_override = 1000000 };

/* A server that started 5000 processes of two threads each. */
static int test_process_tree(void)
{
    ASSERT(put_resctrl() == 0 && sandbox_dir("/proc") == 0);
    put_process(1000, 70, 2000, 5000, 2);
    for (int i = 0; i < 5000; i++) put_process(2000 + 2 * i, 2, 0, 0, 0);
    target.pids[0] = 1000;
    target.pids[1] = 2000;              /* in the tree of the first already */
    target.n_pids  = 2;
    intp_target_set(&target);

    /* Both metrics read one group: a thread can be in only one. */
    metric_t *bw = start(metric_mbw(), "resctrl_mbm");
    metric_t *oc = start(metric_llcocc(), "resctrl");
    ASSERT(bw && oc && n_dirs(RDT "/mon_groups") == 1);
    ASSERT(held(1000, 70) == 70 && held(2000, 10000) == 10000);
    ASSERT(held(1, MAX_TID - 1) == 10070 && self_group == 0);
    put_counter(group_of[1000], "mbm_total_bytes", 250000);
    put_counter(group_of[1000], "llc_occupancy", 400000);
    ASSERT(near(sample(bw, 1), 25.0) && near(sample(oc, 0), 40.0));

    /* The kernel gives no count for one sample. The next one has 600000 bytes
     * of 2 s: 30 % of the memory bandwidth, not 60 (D35). */
    put_text(group_of[1000], "mbm_total_bytes", "Unavailable\n");
    ASSERT(isnan(sample(bw, 1)));
    put_counter(group_of[1000], "mbm_total_bytes", 850000);
    ASSERT(near(sample(bw, 1), 30.0));
    metric_cleanup(bw);
    ASSERT(n_dirs(RDT "/mon_groups") == 1 && near(sample(oc, 0), 40.0));
    metric_cleanup(oc);
    ASSERT(n_dirs(RDT "/mon_groups") == 0);

    /* One that ends in between is no longer of the target. */
    ended = 2100;
    ASSERT(start(bw, "resctrl_mbm") != NULL);
    ASSERT(held(2000, 10000) == 9999);
    metric_cleanup(bw);

    /* The kernel refuses one: the counters would not be the target's. */
    refused = 9001;
    ASSERT(start(bw, "resctrl_mbm") == NULL && isnan(sample(bw, 1)));
    ASSERT(start(oc, "resctrl") == NULL);
    ASSERT(n_dirs(RDT "/mon_groups") == 0 && held(1, MAX_TID - 1) == 0);
    refused = 0;

    /* None is left. */
    target.pids[0] = target.pids[1] = 150000;
    intp_target_set(&target);
    ASSERT(start(bw, "resctrl_mbm") == NULL);
    ASSERT(n_dirs(RDT "/mon_groups") == 0);

    /* The whole system is the default group. */
    target.n_pids = 0;
    intp_target_set(&target);
    ASSERT(start(bw, "resctrl_mbm") != NULL && n_dirs(RDT "/mon_groups") == 0);
    return 0;
}

/* An EPYC has several L3, and the kernel can be without the count of one:
 * "Unavailable" while the CPU has given the counter to another group. */
static int test_domains(void)
{
    ASSERT(put_resctrl() == 0);
    for (int i = 0; i < 4; i++) {
        put_domain(0, i, "mbm_total_bytes", "9000000\n");
        put_domain(0, i, "llc_occupancy", "100000\n");
    }
    intp_target_set(&target);
    metric_t *bw = start(metric_mbw(), "resctrl_mbm");
    metric_t *oc = start(metric_llcocc(), "resctrl");
    ASSERT(bw && oc);
    for (int i = 0; i < 4; i++) put_domain(0, i, "mbm_total_bytes", "9050000\n");
    ASSERT(near(sample(bw, 1), 20.0) && near(sample(oc, 0), 40.0));

    /* Not a bandwidth of 0, and not one of 99 when the count is back. */
    for (int i = 0; i < 3; i++) put_domain(0, i, "mbm_total_bytes", "9100000\n");
    put_domain(0, 3, "mbm_total_bytes", "Unavailable\n");
    put_domain(0, 3, "llc_occupancy", "Unavailable\n");
    ASSERT(isnan(sample(bw, 1)));
    ASSERT(isnan(sample(oc, 0)));
    for (int i = 0; i < 4; i++) put_domain(0, i, "mbm_total_bytes", "9150000\n");
    put_domain(0, 3, "llc_occupancy", "100000\n");
    ASSERT(isnan(sample(bw, 1)) && near(sample(oc, 0), 40.0));
    for (int i = 0; i < 4; i++) put_domain(0, i, "mbm_total_bytes", "9200000\n");
    ASSERT(near(sample(bw, 1), 20.0));

    /* The default group counts what its monitoring groups do, and loses the
     * bytes of one that somebody removes. */
    put_domain(0, 0, "mbm_total_bytes", "8200000\n");
    ASSERT(isnan(sample(bw, 1)));
    put_domain(0, 0, "mbm_total_bytes", "8400000\n");
    ASSERT(near(sample(bw, 1), 20.0));
    metric_cleanup(bw);
    metric_cleanup(oc);
    return 0;
}

/* On AMD a new group has no counts before its first traffic. */
static int test_idle_target(void)
{
    ASSERT(put_resctrl() == 0 && sandbox_dir("/proc") == 0);
    put_process(1000, 1, 0, 0, 0);
    target.pids[0] = 1000;
    target.n_pids  = 1;
    intp_target_set(&target);
    fresh = "Unavailable\n";
    metric_t *bw = start(metric_mbw(), "resctrl_mbm");
    metric_t *oc = start(metric_llcocc(), "resctrl");
    ASSERT(bw && oc);
    ASSERT(isnan(sample(bw, 1)) && isnan(sample(oc, 0)));
    put_counter(group_of[1000], "mbm_total_bytes", 250000);
    put_counter(group_of[1000], "llc_occupancy", 400000);
    ASSERT(isnan(sample(bw, 1)) && near(sample(oc, 0), 40.0));
    put_counter(group_of[1000], "mbm_total_bytes", 500000);
    ASSERT(near(sample(bw, 1), 25.0));
    metric_cleanup(bw);
    metric_cleanup(oc);

    /* The default group always has counts. */
    target.n_pids = 0;
    intp_target_set(&target);
    put_text(0, "mbm_total_bytes", fresh);
    ASSERT(start(bw, "resctrl_mbm") == NULL);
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
    target.pids[0]     = 30000;
    target.n_pids      = 1;
    target.cgroup_path = "/tmp/cg";
    intp_target_set(&target);

    /* While a thread ends, newer kernels list it as 0. */
    zeros = 4;
    metric_t *bw = start(metric_mbw(), "resctrl_mbm");
    metric_t *oc = start(metric_llcocc(), "resctrl");
    ASSERT(bw && oc && zeros == 0 && self_group == 0);
    ASSERT(held(10000, 9000) == 9000 && held(30000, 10) == 10);
    ASSERT(held(1, MAX_TID - 1) == 9010);
    put_counter(group_of[30000], "mbm_total_bytes", 250000);
    put_counter(group_of[30000], "llc_occupancy", 400000);
    ASSERT(near(sample(bw, 1), 25.0) && near(sample(oc, 0), 40.0));

    /* One thread leaves the cgroup and one joins: the group follows. */
    put_threads("/tmp/cg/b/cgroup.threads", 30001, 10);
    ASSERT(!isnan(sample(bw, 1)));
    ASSERT(group_of[30000] == 0 && group_of[30010] > 0);
    ASSERT(held(1, MAX_TID - 1) == 9010);

    /* The kernel refuses one that joins: no value until it is gone, and the
     * bytes of that time are not added to the next sample. */
    refused = 30011;
    put_threads("/tmp/cg/b/cgroup.threads", 30001, 11);
    put_counter(group_of[30001], "mbm_total_bytes", 700000);
    ASSERT(isnan(sample(bw, 1)) && isnan(sample(oc, 0)));
    put_threads("/tmp/cg/b/cgroup.threads", 30001, 10);
    put_counter(group_of[30001], "mbm_total_bytes", 800000);
    ASSERT(near(sample(bw, 1), 10.0) && near(sample(oc, 0), 40.0));
    refused = 0;

    /* The cgroup cannot be read. */
    ASSERT(rename("/tmp/cg", "/tmp/old") == 0 &&
           symlink("cg", "/tmp/cg") == 0);
    ASSERT(isnan(sample(bw, 1)) && isnan(sample(oc, 0)));
    ASSERT(unlink("/tmp/cg") == 0 && rename("/tmp/old", "/tmp/cg") == 0);
    ASSERT(near(sample(bw, 1), 0.0));

    metric_cleanup(bw);
    metric_cleanup(oc);

    /* One of another PID namespace, listed as 0 for good. */
    put_threads("/tmp/cg/b/cgroup.threads", 0, 1);
    ASSERT(start(bw, "resctrl_mbm") == NULL);
    ASSERT(start(oc, "resctrl") == NULL);
    ASSERT(self_group == 0 && n_dirs(RDT "/mon_groups") == 0);
    return 0;
}

int main(void)
{
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        { "process tree", test_process_tree },
        { "L3 domains", test_domains },
        { "idle target", test_idle_target },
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
