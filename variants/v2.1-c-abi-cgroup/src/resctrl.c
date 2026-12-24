/*
 * resctrl.c -- monitoring group lifecycle and counter aggregation.
 *
 * Every backend that uses resctrl (mbw, llcocc) goes through this module.
 * Multi-domain summing matters: modern Xeon SP and EPYC expose one
 * mon_L3_NN per L3 cache instance (per socket on Xeon, per CCX on EPYC).
 */

#include "resctrl.h"

#include <sys/file.h>
#include <sys/mount.h>
#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "count.h"
#include "detect.h"
#include "perfev.h"
#include "procutil.h"

#define RESCTRL_ROOT "/sys/fs/resctrl"
#define RESCTRL_PATH_MAX 640
#define RDT_GROUP_PREFIX "intp_v2_rdt"

/* Control groups, by the names of their directories. "." is the default one,
 * and the path of a file in it is right with that name too. */
struct ctrl_group {
    char name[NAME_MAX + 1];
    int lock; /* on the monitoring group that IntP has in it */
};

struct ctrl_list {
    struct ctrl_group *v;
    int n;
};

struct pid_list {
    pid_t *v;
    size_t n, cap;
};

/* The kernel lets a thread into the monitoring groups of its own control group
 * only. IntP has one, always of the same name, in each control group that has
 * a thread of the target. For the whole host it makes none, and reads those
 * that are there. */
static struct {
    struct ctrl_list ctrl;
    char name[48];
    char holder[NAME_MAX + 1]; /* of another IntP, with one of the threads */
    bool host;
    int refcount;

    /* The target, as acquire() got it. */
    const pid_t *pids;
    size_t n_pids;
    unsigned long long listed_at;
    const char *cgroup_path;

    /* Its threads when the groups were last looked at, and for a process
     * target the processes of all of them. */
    struct pid_list last, procs;
    unsigned long long last_at; /* in clock ticks since boot */
    bool started;               /* the groups have had all of them */
    bool left_out;              /* one was in none of the groups then */
    unsigned int gaps;          /* so many times one was found out of them */
} g_tgt;

/* The path of a file of a control group, or of the monitoring group in it that
 * has this name. */
static void in_group(char *out, const char *ctrl, const char *name,
                     const char *file)
{
    if (name)
        snprintf(out, RESCTRL_PATH_MAX, "%s/%s/mon_groups/%s/%s", RESCTRL_ROOT,
                 ctrl, name, file);
    else
        snprintf(out, RESCTRL_PATH_MAX, "%s/%s/%s", RESCTRL_ROOT, ctrl, file);
}

static int dir_exists(const char *p)
{
    char buf[RESCTRL_PATH_MAX];
    struct stat s;

    return stat(procutil_path(p, buf, sizeof(buf)), &s) == 0 &&
           S_ISDIR(s.st_mode);
}

/* Mount /sys/fs/resctrl if needed and possible. Returns 0 on success or
 * if already mounted; -1 if not mountable (no perms / no kernel support). */
static int resctrl_ensure_mounted(void)
{
    if (dir_exists(RESCTRL_ROOT "/info") ||
        dir_exists(RESCTRL_ROOT "/mon_groups"))
        return 0;
    if (!dir_exists(RESCTRL_ROOT)) return -1;
    if (geteuid() != 0) return -1;
    if (mount("resctrl", RESCTRL_ROOT, "resctrl", 0, NULL) == 0) return 0;
    return -1;
}

static int ctrl_add(struct ctrl_list *l, const char *name, int lock)
{
    struct ctrl_group *v = realloc(l->v, (size_t)(l->n + 1) * sizeof(*v));

    if (!v) return -1;
    snprintf(v[l->n].name, sizeof(v[l->n].name), "%s", name);
    v[l->n++].lock = lock;
    l->v = v;
    return 0;
}

/* Whether a directory can have monitoring groups. The kernel takes all
 * permissions from those of a pseudo-locked control group, where no thread is,
 * and gives its counters to another group. */
static bool is_control_group(const char *name)
{
    char groups[RESCTRL_PATH_MAX], buf[RESCTRL_PATH_MAX];
    struct stat s;

    in_group(groups, name, NULL, "mon_groups");
    return stat(procutil_path(groups, buf, sizeof(buf)), &s) == 0 &&
           S_ISDIR(s.st_mode) && (s.st_mode & 0777);
}

/* Every control group: the directories that have monitoring groups. The
 * default one is the last. */
static int control_groups(struct ctrl_list *l)
{
    DIR *d = procutil_opendir(RESCTRL_ROOT);
    struct dirent *e;
    int rc = 0;

    if (!d) return -1;
    while (rc == 0 && (e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0 &&
            is_control_group(e->d_name))
            rc = ctrl_add(l, e->d_name, -1);
    }
    closedir(d);
    return rc != 0 ? rc : ctrl_add(l, ".", -1);
}

typedef int (*group_fn)(const char *ctrl, const char *name, void *arg);

/* Call f for each monitoring group and, after those of a control group, for
 * this one, with no name, until it returns other than 0. Returns what it
 * returned last, or -1. */
static int each_group(group_fn f, void *arg)
{
    struct ctrl_list l = {0};
    int rc = control_groups(&l);

    for (int i = 0; rc == 0 && i < l.n; i++) {
        char groups[RESCTRL_PATH_MAX];
        struct dirent *e;

        in_group(groups, l.v[i].name, NULL, "mon_groups");

        DIR *d = procutil_opendir(groups);

        while (rc == 0 && d && (e = readdir(d)) != NULL)
            if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
                rc = f(l.v[i].name, e->d_name, arg);
        if (d) closedir(d);
        if (rc == 0) rc = f(l.v[i].name, NULL, arg);
    }
    free(l.v);
    return rc;
}

static int pid_list_append(struct pid_list *l, const pid_t *v, size_t n)
{
    if (l->cap - l->n < n) {
        size_t cap = 2 * l->cap + n + 256;
        pid_t *bigger = realloc(l->v, cap * sizeof(*bigger));

        if (!bigger) return -1;
        l->v = bigger;
        l->cap = cap;
    }
    if (n > 0) memcpy(l->v + l->n, v, n * sizeof(*v));
    l->n += n;
    return 0;
}

/* Append a process that the list does not have yet. */
static int pid_list_add(struct pid_list *l, pid_t pid)
{
    for (size_t i = 0; i < l->n; i++)
        if (l->v[i] == pid) return 0;
    return pid_list_append(l, &pid, 1);
}

/* A field of the stat of a thread that is a number. Returns whether there is
 * one. */
static bool stat_field(pid_t tid, int field, unsigned long long *v)
{
    char path[64], buf[1024];

    /* Not /proc/<tid>/stat, which adds up all the threads of the process. */
    snprintf(path, sizeof(path), "/proc/%d/task/%d/stat", (int)tid, (int)tid);

    const char *p = procutil_read_file(path, buf, sizeof(buf)) > 0
                        ? strrchr(buf, ')')
                        : NULL;

    for (int i = 2; p && i < field; i++) p = strchr(p + 1, ' ');
    if (p) *v = strtoull(p, NULL, 10);
    return p != NULL;
}

/* Whether a thread runs and has done so since `at`, by field 22 of its stat.
 * If not, it has ended, and its ID may be that of another one. */
static bool runs_since(pid_t tid, unsigned long long at)
{
    unsigned long long start;

    return stat_field(tid, 22, &start) && start <= at;
}

/* Add the processes that a thread has started. One that was there when the
 * processes of a cgroup were listed is one of them, or in another cgroup. */
static int add_children(pid_t pid, pid_t tid, struct pid_list *l)
{
    char path[64];
    int rc = 0, child;

    snprintf(path, sizeof(path), "/proc/%d/task/%d/children", (int)pid,
             (int)tid);

    FILE *f = procutil_open(path);

    while (f && rc == 0 && fscanf(f, "%d", &child) == 1)
        if (g_tgt.listed_at == 0 ||
            !runs_since((pid_t)child, g_tgt.listed_at - 1))
            rc = pid_list_add(l, (pid_t)child);
    if (f) fclose(f);
    return rc;
}

/* Append root and every transitive descendant TGID currently visible in
 * /proc, breadth-first via /proc/<pid>/task/<tid>/children. A process that
 * is in the list already came with its descendants.
 *
 * Why this exists: resctrl auto-inherits the mon_group on fork only AFTER
 * a task is in the group. Workloads such as stress-ng --cache 24 fork
 * their stressor children before the profiler attaches, so writing only
 * the parent PID into tasks misses every child and mbw/llcocc read 0.
 * Walking the pre-existing tree closes that gap. New forks after this
 * point still inherit through the kernel's normal path. */
static int collect_tree_via_proc(pid_t root, struct pid_list *l)
{
    size_t next = l->n;
    int rc = pid_list_add(l, root);

    while (rc == 0 && next < l->n) {
        pid_t pid = l->v[next++];
        char taskdir[64];

        snprintf(taskdir, sizeof(taskdir), "/proc/%d/task", (int)pid);

        DIR *td = procutil_opendir(taskdir);

        if (!td) continue;

        struct pid_list tids = {0};
        struct dirent *e;

        while (rc == 0 && (e = readdir(td)) != NULL) {
            pid_t tid = (pid_t)atoi(e->d_name);

            if (tid > 0) rc = pid_list_append(&tids, &tid, 1);
        }
        closedir(td);
        /* When a thread ends, the first one of its process that lives
         * gets what it has started: read that one last, and when it
         * has ended by now, the next one again. */
        for (size_t i = tids.n; rc == 0 && i > 0; i--)
            rc = add_children(pid, tids.v[i - 1], l);
        for (size_t i = 1;
             rc == 0 && i < tids.n && procutil_has_ended(tids.v[i - 1]); i++)
            rc = add_children(pid, tids.v[i], l);
        free(tids.v);
    }
    return rc;
}

static int cmp_tid(const void *a, const void *b)
{
    pid_t x = *(const pid_t *)a, y = *(const pid_t *)b;

    return (x > y) - (x < y);
}

/* The threads of one cgroup were just listed. When one of them is new, add
 * what the groups hold now: if it ends before all the cgroups are listed, it
 * was there. */
static void see_births(const pid_t *tids, size_t n, void *born)
{
    size_t i = 0;

    while (i < n && bsearch(&tids[i], g_tgt.last.v, g_tgt.last.n, sizeof(*tids),
                            cmp_tid))
        i++;
    if (i == n) return;
    for (int g = 0; g < g_tgt.ctrl.n; g++) {
        char tasks[RESCTRL_PATH_MAX];
        pid_t *have;

        in_group(tasks, g_tgt.ctrl.v[g].name, g_tgt.name, "tasks");

        int n_have = procutil_read_all_ids(tasks, &have);

        if (n_have > 0) (void)pid_list_append(born, have, (size_t)n_have);
        free(have);
    }
}

/* The threads of the target: for a cgroup those of all below it too, for
 * processes those of their descendants too, which it adds to `procs`. What a
 * process of a cgroup started may be in another cgroup by now. */
static int target_threads(struct pid_list *procs, const char *cgroup_path,
                          struct pid_list *born, pid_t **out)
{
    struct pid_list all = {0};
    int rc = 0;

    if (cgroup_path)
        return procutil_list_cgroup_threads(cgroup_path, out,
                                            born ? see_births : NULL, born);
    for (size_t i = 0; rc == 0 && i < procs->n; i++)
        rc = collect_tree_via_proc(procs->v[i], &all);
    if (rc == 0) rc = perfev_target_threads(all.v, (int)all.n, out);
    free(procs->v);
    *procs = all;
    return rc;
}

/* Write one ID to a tasks file, which takes one per write on older kernels.
 * It appends, for the plain files of the unit tests. Returns 1, 0 when the
 * thread is gone, or -1 when the kernel refuses it: only root can move those
 * of another user, and one may have changed to another control group. */
static int write_task(const char *path, pid_t tid)
{
    char buf[RESCTRL_PATH_MAX];

    if (tid <= 0) {
        /* One of another PID namespace; 0 is IntP for the kernel. */
        errno = ESRCH;
        return -1;
    }

    FILE *f = fopen(procutil_path(path, buf, sizeof(buf)), "a");

    if (!f) return -1;
    fprintf(f, "%d\n", (int)tid);
    if (fclose(f) == 0) return 1;
    return errno == ESRCH ? 0 : -1;
}

struct resctrl_counter {
    ino_t id;  /* of its file: no other group or cache gets the same */
    bool none; /* it has no count */
    bool part; /* the count of another one in the list has it too */
    unsigned long long v;
    double late; /* when it was read, after the start of the sample */
};

/* Returns 1, 0 for one that has no count, or -1 with errno: ENOSPC when the
 * kernel has no counter for the group, and nothing counts what it does. */
static int read_counter(const char *path, struct resctrl_counter *c)
{
    FILE *f = procutil_open(path);
    struct stat sb;
    char word[16];
    int rc = -1;

    if (!f) return -1;
    if (fstat(fileno(f), &sb) == 0) {
        c->id = sb.st_ino;
        errno = 0;
        if (fscanf(f, "%llu", &c->v) == 1)
            rc = 1;
        else if (fscanf(f, "%15s", word) != 1)
            /* The group can have gone after the fopen(). */
            errno = ferror(f) && errno ? errno : ENODATA;
        else if (strcmp(word, "Unavailable") == 0)
            rc = 0;
        else /* or "Error" */
            errno = strcmp(word, "Unassigned") == 0 ? ENOSPC : ENODATA;
    }
    fclose(f);
    return rc;
}

/* The counter with this ID, which nearly always has the same place as in the
 * last reading. */
static const struct resctrl_counter *
find_counter(const struct resctrl_event *ev, ino_t id, int place)
{
    if (place < ev->n && ev->v[place].id == id) return &ev->v[place];
    for (int i = 0; i < ev->n; i++)
        if (ev->v[i].id == id) return &ev->v[i];
    return NULL;
}

static int add_counter(struct resctrl_event *ev, struct resctrl_counter c)
{
    struct resctrl_counter *v = realloc(ev->v,
                                        (size_t)(ev->n + 1) * sizeof(*v));

    if (!v) return -1;
    v[ev->n++] = c;
    ev->v = v;
    return 0;
}

struct reading {
    const char *file;
    double start; /* of the sample */
    struct resctrl_event now;
    bool began; /* one has begun to count since it was last asked */
    bool torn;  /* a group came, went or moved while they were read */
    /* The sum of the IDs of its monitoring groups, or 0 without any. */
    unsigned long long parts;
};

/* The counters of one group. Some CPUs (AMD) keep no count for a cache where
 * nothing of the group runs ("Unavailable"). They also say so the first time
 * that they are asked after they have begun to count, or done so again. */
static int read_counters(const char *ctrl, const char *name, struct reading *r)
{
    char base[RESCTRL_PATH_MAX];
    struct dirent *e;
    int rc = 0;

    in_group(base, ctrl, name, "mon_data");

    DIR *d = procutil_opendir(base);

    if (!d) return -1;
    while (rc == 0 && (e = readdir(d)) != NULL) {
        char p[RESCTRL_PATH_MAX + 64];
        struct resctrl_counter c = {0};

        if (strncmp(e->d_name, "mon_L3_", 7) != 0) continue;
        snprintf(p, sizeof(p), "%s/%.32s/%s", base, e->d_name, r->file);

        int got = read_counter(p, &c);

        if (got == 0) {
            got = read_counter(p, &c);
            r->began |= got > 0;
        }
        c.late = intp_now() - r->start;
        c.none = got == 0;
        r->now.counting += got > 0;
        rc = got < 0 ? -1 : add_counter(&r->now, c);
    }
    closedir(d);
    return rc;
}

/* Whether there is a counter for the threads of a control group that are in
 * none of its monitoring groups. "mbm_total_bytes:0=e;1=_" is one that has none
 * for cache 1. AMD CPUs that have no such file give the counter of a group that
 * does not run to another one, and nothing tells it. The default control group
 * runs all the time. */
static bool is_counted(const char *ctrl, const char *event)
{
    char path[RESCTRL_PATH_MAX], line[1024];
    size_t len = strlen(event);
    bool told = false, counted = true;

    in_group(path, ctrl, NULL, "mbm_L3_assignments");

    FILE *f = procutil_open(path);

    while (f && fgets(line, sizeof(line), f))
        if (strncmp(line, event, len) == 0 && line[len] == ':') {
            told = true;
            counted = !strstr(line + len, "=_");
        }
    if (f) fclose(f);
    if (told || strcmp(ctrl, ".") == 0) return counted;
    return detect_cpu_vendor() != VENDOR_AMD;
}

/* The sum of the IDs of the monitoring groups that a control group has now. A
 * new one never gets the ID of a former one. */
static unsigned long long group_ids(const char *ctrl)
{
    char groups[RESCTRL_PATH_MAX];
    unsigned long long sum = 0;
    struct dirent *e;

    in_group(groups, ctrl, NULL, "mon_groups");

    DIR *d = procutil_opendir(groups);

    while (d && (e = readdir(d)) != NULL)
        if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
            sum += e->d_ino;
    if (d) closedir(d);
    return sum;
}

/* The count of a control group has those of its monitoring groups in it, but
 * the kernel leaves out what has no count, and says nothing of it. So these
 * are in the list too: when one goes away, comes back or starts over, so does
 * a part of the other count. Others can remove a group while IntP reads them:
 * then it can be in the list, and not in the other count. */
static int read_host_group(const char *ctrl, const char *name, void *arg)
{
    struct reading *r = arg;
    int first = r->now.n;
    bool occupancy = strcmp(r->file, "llc_occupancy") == 0;

    /* An occupancy is not compared with the last one, so its parts do not
     * matter. And each file takes time on a CPU that IntP measures. */
    if (name && occupancy) return 0;
    if (name && !r->parts) r->parts = group_ids(ctrl);

    bool gone = read_counters(ctrl, name, r) != 0;

    if (gone && ((errno != ENOENT && errno != ENODEV) ||
                 (!name && strcmp(ctrl, ".") == 0)))
        return -1;
    r->torn |= gone && !occupancy;
    for (int i = first; name && i < r->now.n; i++) r->now.v[i].part = true;
    if (name || occupancy) return 0;
    if (!gone && r->parts && !is_counted(ctrl, r->file)) {
        errno = ENOSPC;
        return -1;
    }
    r->torn |= r->parts != group_ids(ctrl);
    r->parts = 0;
    return 0;
}

int resctrl_read_event(const char *file, struct resctrl_event *ev, double began,
                       double interval_sec, unsigned long long *held,
                       double *per_sec)
{
    struct reading r = {
        .file = file, .start = began, .now = {.gaps = g_tgt.gaps}};
    int rc = g_tgt.host ? each_group(read_host_group, &r) : 0;

    for (int i = 0; rc == 0 && i < g_tgt.ctrl.n; i++)
        rc = read_counters(g_tgt.ctrl.v[i].name, g_tgt.name, &r);
    if (rc == 0 && r.now.n == 0 && (g_tgt.host || g_tgt.ctrl.n > 0)) {
        errno = ENODATA;
        rc = -1;
    }
    if (rc != 0) {
        int err = errno;

        free(r.now.v);
        if (err == ENOSPC)
            resctrl_event_free(ev); /* what follows is not of it */
        errno = err;
        return -1;
    }

    int same = 0;

    *held = 0;
    *per_sec = 0;
    for (int i = 0; i < r.now.n; i++) {
        const struct resctrl_counter *now = &r.now.v[i];
        const struct resctrl_counter *c = find_counter(ev, now->id, i);
        unsigned long long from = c ? c->v : 0, n;

        same += c && c->none == now->none;
        if (intp_count(&from, now->v, &n) != 0)
            rc = METRIC_REBASED;
        else if (!now->part && c)
            *per_sec += (double)n / (interval_sec + now->late - c->late);
        if (!now->part) *held += now->v;
    }

    /* What they counted is all of this time, and of no other, only when
     * none of them has come, gone, or got or lost its count. */
    if (r.began || same != ev->n || same != r.now.n || r.now.counting == 0)
        rc = METRIC_REBASED;
    free(ev->v);
    *ev = r.now;
    if (r.torn) {
        /* The next one is not compared with this one. */
        resctrl_event_free(ev);
        rc = METRIC_REBASED;
    }
    return rc;
}

void resctrl_event_free(struct resctrl_event *ev)
{
    free(ev->v);
    *ev = (struct resctrl_event){0};
}

static int resctrl_max_rmids(void)
{
    FILE *f = procutil_open(RESCTRL_ROOT "/info/L3_MON/num_rmids");

    if (!f) return -1;

    long v = 0;
    int n = fscanf(f, "%ld", &v);

    fclose(f);
    return n == 1 ? (int)v : -1;
}

/* ---- the groups that others have left ----------------------------------
 *
 * RMIDs are scarce, and a mon_group leaked by a crashed profiler holds one
 * until someone rmdirs it. The helpers below remove our own stale groups on
 * startup, and refuse to allocate beyond a 75 % budget, so that IntP leaves
 * some to the other users of resctrl.
 */

/* Open a directory and lock it, until that is closed or IntP ends. Returns the
 * descriptor, or -1 with errno: EWOULDBLOCK when somebody else has the lock. */
static int lock_dir(const char *path, int how)
{
    char buf[RESCTRL_PATH_MAX];
    int fd = open(procutil_path(path, buf, sizeof(buf)),
                  O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    if (fd >= 0 && flock(fd, how | LOCK_NB) != 0) {
        int err = errno;

        close(fd);
        errno = err;
        return -1;
    }
    return fd;
}

/* The lock with which the kernel documentation has programs look for groups
 * and make them. Nobody needs it for long. */
static int lock_groups(void)
{
    const struct timespec ms = {.tv_nsec = 1000000};
    int fd, tries = 0;

    while ((fd = lock_dir(RESCTRL_ROOT, LOCK_EX)) < 0 && errno == EWOULDBLOCK &&
           ++tries < 50)
        nanosleep(&ms, NULL);
    if (fd < 0 && errno == EWOULDBLOCK) errno = EBUSY;
    return fd;
}

enum owner { OTHER, INTP_ENDED, INTP_RUNS };

/* Whose a monitoring group is. That of an IntP is "intp_v2_rdt_<pid>_ns<PID
 * namespace>", and locked as long as this one runs, also when it does so in
 * another container. Through intp 0.11.0 and v0.2.8 of this repository there is
 * no lock and no namespace, and intp 0.11.0 removes a group whose name ends in
 * "_<number>" when it finds no process with that number. */
static enum owner owner(const char *ctrl, const char *name)
{
    static const char prefix[] = RDT_GROUP_PREFIX "_", num[] = "0123456789";
    const char *pid = name + sizeof(prefix) - 1;
    char dir[RESCTRL_PATH_MAX];

    if (strncmp(name, prefix, sizeof(prefix) - 1) != 0) return OTHER;

    size_t n = strspn(pid, num);

    if (n == 0 || n > 9) return OTHER;
    if (pid[n] == '\0')
        return atoi(pid) == (int)getpid() || procutil_has_ended(atoi(pid))
                   ? INTP_ENDED
                   : INTP_RUNS;

    const char *ns = pid + n + 3;

    if (strncmp(pid + n, "_ns", 3) != 0 || *ns == '\0' ||
        ns[strspn(ns, num)] != '\0')
        return OTHER;
    in_group(dir, ctrl, name, "");

    int lock = lock_dir(dir, LOCK_SH);

    if (lock < 0) return INTP_RUNS;
    close(lock);
    return INTP_ENDED;
}

/* The threads that are left in it go back to the control group. */
static int remove_group(const char *ctrl, const char *name)
{
    char dir[RESCTRL_PATH_MAX], buf[RESCTRL_PATH_MAX];

    in_group(dir, ctrl, name, "");
    return rmdir(procutil_path(dir, buf, sizeof(buf)));
}

/* Remove a group that a crashed run left, and count the others: each takes an
 * RMID, and so does each control group. In a container the PID in a name
 * without a namespace does not tell for sure that this one has ended: an IntP
 * for the whole host leaves it, since it needs no RMID. */
static int reap(const char *ctrl, const char *name, void *used)
{
    bool sure = name && (!g_tgt.host || strstr(name, "_ns"));

    if (!sure || owner(ctrl, name) != INTP_ENDED ||
        remove_group(ctrl, name) != 0)
        ++*(int *)used;
    return 0;
}

/* Whether one more group stays within 75 % of num_rmids. */
static bool resctrl_rmid_budget_ok(void)
{
    int max = resctrl_max_rmids(), used = 0;

    /* Unknown budget (no info dir / no mon_groups dir): do not
     * block -- the subsequent mkdir simply fails if the kernel is
     * actually out of RMIDs. */
    if (each_group(reap, &used) != 0 || max <= 0) return true;
    return (used + 1) * 4 <= max * 3; /* used+1 ≤ 75 % of max */
}

/* ---- the groups of the target (mbw + llcocc) --------------------------- */

/* Make the group of IntP in a control group, unless there is one. */
static int add_group(const char *ctrl)
{
    char dir[RESCTRL_PATH_MAX], buf[RESCTRL_PATH_MAX];

    for (int i = 0; i < g_tgt.ctrl.n; i++)
        if (strcmp(g_tgt.ctrl.v[i].name, ctrl) == 0) return 0;
    if (!resctrl_rmid_budget_ok()) {
        errno = ENOSPC;
        return -1;
    }
    in_group(dir, ctrl, g_tgt.name, "");
    if (mkdir(procutil_path(dir, buf, sizeof(buf)), 0755) != 0) return -1;

    int lock = lock_dir(dir, LOCK_EX);

    if (lock < 0 || ctrl_add(&g_tgt.ctrl, ctrl, lock) != 0) {
        int err = errno;

        (void)remove_group(ctrl, g_tgt.name);
        if (lock >= 0) close(lock);
        errno = err;
        return -1;
    }
    return 0;
}

static void remove_groups(void)
{
    for (int i = 0; i < g_tgt.ctrl.n; i++) {
        (void)remove_group(g_tgt.ctrl.v[i].name, g_tgt.name);
        close(g_tgt.ctrl.v[i].lock);
    }
    free(g_tgt.ctrl.v);
    g_tgt.ctrl = (struct ctrl_list){0};
}

static void forget_target(void)
{
    remove_groups();
    free(g_tgt.last.v);
    free(g_tgt.procs.v);
    g_tgt.last = g_tgt.procs = (struct pid_list){0};
}

/* Put threads of one control group in the group that IntP has in it. Returns
 * how many joined, or -1 with errno when one that is there cannot. */
static int join(const char *ctrl, const pid_t *tids, size_t n)
{
    char tasks[RESCTRL_PATH_MAX];
    int joined = 0, refused = 0;

    if (add_group(ctrl) != 0) return -1;
    in_group(tasks, ctrl, g_tgt.name, "tasks");
    for (size_t i = 0; i < n; i++) {
        int rc = write_task(tasks, tids[i]);

        if (rc < 0)
            refused = errno;
        else
            joined += rc;
    }
    if (refused) errno = refused;
    return refused ? -1 : joined;
}

struct wanted {
    const pid_t *tids;
    size_t n;
    pid_t *rest; /* has room for all of them */
};

/* Whether a group is that of another IntP, and has one of these threads. */
static int is_held(const char *ctrl, const char *name, void *arg)
{
    const struct wanted *w = arg;
    char tasks[RESCTRL_PATH_MAX];
    pid_t *in;

    if (!name || strcmp(name, g_tgt.name) == 0 ||
        owner(ctrl, name) != INTP_RUNS)
        return 0;
    in_group(tasks, ctrl, name, "tasks");

    int n = procutil_read_all_ids(tasks, &in);

    if (n <= 0) return n < 0 && errno != ENOENT ? -1 : 0;

    size_t rest = procutil_ids_missing(in, (size_t)n, w->tids, w->n, w->rest,
                                       w->n);

    free(in);
    if (rest == w->n) return 0;
    snprintf(g_tgt.holder, sizeof(g_tgt.holder), "%s", name);
    errno = EBUSY;
    return 1;
}

/* The same for threads of any control group. The one of a thread is that whose
 * tasks have it, and the default one for all the others. When another IntP has
 * one of them, it keeps that, and none joins: a part of the target would pass
 * for all of it. */
static int enrol(pid_t *tids, size_t n)
{
    struct ctrl_list l = {0};
    pid_t *others = malloc((n + 1) * sizeof(*others));
    struct wanted w = {tids, n, others};
    int lock = lock_groups();
    int joined = 0, refused = 0;

    if (!others || lock < 0 || each_group(is_held, &w) != 0 ||
        control_groups(&l) != 0) {
        refused = errno;
        n = 0;
    }
    for (int i = 0; i < l.n && n > 0; i++) {
        size_t rest = 0, mine = n;

        if (i < l.n - 1) {
            char tasks[RESCTRL_PATH_MAX];
            pid_t *in;

            in_group(tasks, l.v[i].name, NULL, "tasks");

            int n_in = procutil_read_all_ids(tasks, &in);

            if (n_in <= 0) continue;
            rest = procutil_ids_missing(in, (size_t)n_in, tids, n, others, n);
            mine = procutil_ids_missing(others, rest, tids, n, tids, n);
            free(in);
        }

        int rc = mine ? join(l.v[i].name, tids, mine) : 0;

        if (rc < 0)
            refused = errno;
        else
            joined += rc;
        memcpy(tids, others, rest * sizeof(*tids));
        n = rest;
    }
    /* An empty cgroup has a group too: it counts 0. */
    if (!refused && g_tgt.ctrl.n == 0 && add_group(".") != 0) refused = errno;
    free(others);
    free(l.v);
    if (lock >= 0) close(lock);
    if (refused) errno = refused;
    return refused ? -1 : joined;
}

#define PF_EXITING 4 /* of the flags in linux/sched.h, field 9 of stat */

/* A thread that ends is in no cgroup soon, but in its monitoring group until
 * its parent has looked. */
static bool has_ended(pid_t tid)
{
    unsigned long long flags;

    return stat_field(tid, 9, &flags) && (flags & PF_EXITING);
}

static bool runs(pid_t tid)
{
    unsigned long long flags;

    return stat_field(tid, 9, &flags) && !(flags & PF_EXITING);
}

/* The threads of a group that are not in the cgroup any more, as a login
 * session that sshd started, go back to its control group, and to no other:
 * that would take their allocation away. Leaves them in `have`, and returns
 * how many they are, or -1 with errno when one cannot. */
static int give_back(const char *ctrl, pid_t *have, size_t n, pid_t *want,
                     size_t n_want)
{
    char tasks[RESCTRL_PATH_MAX];
    int back = 0, refused = 0;
    size_t left = 0;
    pid_t *now;

    n = procutil_ids_missing(want, n_want, have, n, have, n);
    if (n == 0) return 0;

    /* One that started after the cgroup was listed is not in that list. */
    int n_now = procutil_read_all_cgroup_threads(g_tgt.cgroup_path, &now);

    if (n_now < 0) return -1;
    n = procutil_ids_missing(now, (size_t)n_now, have, n, have, n);
    free(now);
    for (size_t i = 0; i < n; i++)
        if (!has_ended(have[i])) have[left++] = have[i];
    if (left == 0) return 0;

    /* Another program may have given one a control group of its own by now,
     * as a container runtime does right after it has put it in a cgroup.
     * So look again: what is not in the group any more stays where it is. */
    in_group(tasks, ctrl, g_tgt.name, "tasks");
    n_now = procutil_read_all_ids(tasks, &now);
    if (n_now < 0) return -1;
    if (n_now > 0) qsort(now, (size_t)n_now, sizeof(*now), cmp_tid);
    in_group(tasks, ctrl, NULL, "tasks");
    for (size_t i = 0; i < left; i++) {
        bool in = n_now > 0 &&
                  bsearch(&have[i], now, (size_t)n_now, sizeof(*now), cmp_tid);
        int rc = in ? write_task(tasks, have[i]) : runs(have[i]);

        if (rc < 0)
            refused = errno;
        else if (rc > 0)
            have[back++] = have[i];
    }
    free(now);
    if (refused) errno = refused;
    return refused ? -1 : back;
}

/* Give back what is not in the cgroup, and list what the groups hold then.
 * Returns how many threads went back, or -1 with errno. */
static int read_groups(struct pid_list *in, pid_t *want, size_t n_want)
{
    int back = 0;

    for (int i = 0; i < g_tgt.ctrl.n;) {
        char tasks[RESCTRL_PATH_MAX];
        pid_t *have;

        in_group(tasks, g_tgt.ctrl.v[i].name, g_tgt.name, "tasks");

        int n = procutil_read_all_ids(tasks, &have);

        if (n < 0 && errno == ENOENT) {
            /* It went away with its control group. The threads
             * are in the default one now. */
            close(g_tgt.ctrl.v[i].lock);
            g_tgt.ctrl.n--;
            memmove(g_tgt.ctrl.v + i, g_tgt.ctrl.v + i + 1,
                    (size_t)(g_tgt.ctrl.n - i) * sizeof(*g_tgt.ctrl.v));
            continue;
        }
        if (n < 0 || pid_list_append(in, have, (size_t)n) != 0) {
            free(have);
            return -1;
        }

        int out = g_tgt.cgroup_path ? give_back(g_tgt.ctrl.v[i].name, have,
                                                (size_t)n, want, n_want)
                                    : 0;

        if (out > 0)
            in->n = procutil_ids_missing(have, (size_t)out, in->v, in->n, in->v,
                                         in->n);
        free(have);
        if (out < 0) return -1;
        back += out;
        i++;
    }
    return back;
}

/* Keep the processes that were there the last time and still run. That an ID
 * goes to another process between this and the walk is not noticed: the kernel
 * hands out all the others before it comes to one again. */
static void keep_processes(void)
{
    size_t n = 0;

    for (size_t i = 0; i < g_tgt.procs.n; i++)
        if (runs_since(g_tgt.procs.v[i], g_tgt.last_at))
            g_tgt.procs.v[n++] = g_tgt.procs.v[i];
    g_tgt.procs.n = n;
}

/* Add the processes of the threads that are in the groups, but not among
 * those that were found: the parent of these has ended. */
static int add_orphans(struct pid_list *in, pid_t *found, size_t n_found)
{
    pid_t *tids = malloc((in->n + 1) * sizeof(*tids));
    int rc = tids ? 0 : -1;
    size_t n = tids ? procutil_ids_missing(found, n_found, in->v, in->n, tids,
                                           in->n)
                    : 0;

    for (size_t i = 0; rc == 0 && i < n; i++) {
        pid_t pid = procutil_read_tgid(tids[i]);

        if (pid > 0) rc = pid_list_add(&g_tgt.procs, pid);
    }
    free(tids);
    return rc;
}

/* Look once whether the groups hold the threads of the target and, for a
 * cgroup, no others, and move those that are in the wrong place. For a process
 * target it looks for the threads of its processes, and of what these started.
 * Returns whether to look again, or -1 with errno when a thread that is there
 * cannot join, and adds those that joined and those that went back to *changed.
 * *moved: whether one that joined was in the groups the last time. */
static int sync_once(int *changed, bool *moved, bool again)
{
    struct pid_list in = {0}, born = {0};
    pid_t *want = NULL, *news = NULL;
    int n = 0, back, rc = -1;

    if (again && g_tgt.last.n > 0)
        qsort(g_tgt.last.v, g_tgt.last.n, sizeof(*g_tgt.last.v), cmp_tid);
    /* Listed before the groups: what these threads start in between is in
     * them, and not one that is missing. */
    if (g_tgt.cgroup_path || g_tgt.procs.n > 0)
        n = target_threads(&g_tgt.procs, g_tgt.cgroup_path,
                           again ? &born : NULL, &want);
    if (n < 0 && errno == ESRCH && !g_tgt.cgroup_path && g_tgt.last.n > 0)
        n = 0; /* the last one has just ended */

    size_t n_procs = g_tgt.procs.n;

    back = n < 0 ? -1 : read_groups(&in, want, (size_t)n);
    if (back < 0 ||
        (!g_tgt.cgroup_path && add_orphans(&in, want, (size_t)n) != 0))
        goto out;

    size_t left = procutil_ids_missing(in.v, in.n, want, (size_t)n, want,
                                       (size_t)n);

    news = malloc((left + 1) * sizeof(*news));
    if (!news || pid_list_append(&in, want, left) != 0) goto out;

    size_t n_new = procutil_ids_missing(g_tgt.last.v, g_tgt.last.n, want, left,
                                        news, left);

    n_new = procutil_ids_missing(born.v, born.n, news, n_new, news, n_new);
    rc = left > 0 || g_tgt.ctrl.n == 0 ? enrol(want, left) : 0;
    /* More than the new ones have joined. One that is not new, and has not
     * joined, has ended. */
    *moved |= rc > (int)n_new;
    *changed += back + (rc > 0 ? rc : 0);
    /* A thread can start others before it joins, and these are not in the
     * groups. One that went back may have been about to enter the cgroup:
     * a new thread is in its group first. And one of the cgroup that has
     * started and ended since the last time may have been in no group,
     * and may have left others. What a new orphan has started was not
     * looked for; one that the second look finds is newer than the first,
     * and there can be new ones all the time. */
    rc = rc < 0 ? -1
                : rc > 0 || back > 0 || (g_tgt.cgroup_path && n_new > 0) ||
                      (!again && g_tgt.procs.n > n_procs);
    free(g_tgt.last.v);
    g_tgt.last = in;
    g_tgt.last_at = procutil_ticks_since_boot();
    in = (struct pid_list){0};
out:
    free(in.v);
    free(born.v);
    free(want);
    free(news);
    return rc;
}

#define SYNC_TRIES 10

/* Make the groups hold the threads of the target and, for a cgroup, no others.
 * A task forked inside a group inherits its RMID, but one that enters the
 * cgroup from outside (an exec into a container, a shell that writes
 * cgroup.procs) does not, and mbm_total_bytes and llc_occupancy miss it until
 * it is written. Writes only the TIDs that changed. Returns how many these
 * were, or -1 with errno: EAGAIN when it cannot tell whether they have all of
 * them. What they have stays in them: a new group each time would use up the
 * RMIDs. But one that waits for another IntP to end leaves the threads to it,
 * since they can be of its target, too. */
static int sync_groups(void)
{
    int again = 0, changed = 0, tries = 0;
    bool moved = false;
    static bool told;

    *g_tgt.holder = '\0';
    /* A process target is looked for by its ID once, and from then on as
     * what it had the last time and has started since. Not all of that is
     * in the groups by inheritance: what a thread was about to start when
     * it joined is not, nor what somebody has moved. */
    if (g_tgt.started || g_tgt.last.n > 0) {
        keep_processes();
    } else if (!g_tgt.cgroup_path) {
        g_tgt.procs.n = 0;
        again = pid_list_append(&g_tgt.procs, g_tgt.pids, g_tgt.n_pids);
    }
    if (again == 0) do
            again = sync_once(&changed, &moved, tries > 0);
        while (again > 0 && ++tries < SYNC_TRIES);
    if (again > 0) errno = EAGAIN;
    if (again != 0 && *g_tgt.holder && !g_tgt.started) {
        remove_groups();
        errno = EBUSY;
    }
    if (again != 0) return -1;
    /* One that could not join the last time was not in the groups either. */
    if (moved && g_tgt.started && !g_tgt.left_out && !told) {
        fprintf(stderr, "warning: a thread of the target was taken out of its "
                        "resctrl monitoring group; it is back, and mbw and "
                        "llcocc have no value for that time\n");
        told = true;
    }
    g_tgt.started = true;
    return changed;
}

/* Say why resctrl does not count the target, each reason once. */
static void tell(int err)
{
    enum { HELD, TOO_FAST, REFUSED, N_REASONS };
    static bool told[N_REASONS];
    int why = *g_tgt.holder ? HELD : err == EAGAIN ? TOO_FAST : REFUSED;

    if (told[why]) return;
    told[why] = true;
    if (why == HELD)
        fprintf(stderr,
                "warning: another IntP measures a thread of the target "
                "(resctrl monitoring group %s); mbw and llcocc have no "
                "value as long as it does\n",
                g_tgt.holder);
    else
        fprintf(stderr,
                "warning: the threads of the target cannot be kept in a "
                "resctrl monitoring group (%s); mbw and llcocc %s\n",
                why == TOO_FAST ? "they start and end faster than IntP "
                                  "can look"
                                : strerror(err),
                g_tgt.left_out ? "have no value until they can"
                               : "do not use resctrl");
}

/* Several IntPs can have the same PID, each in a container of its own. */
static void set_name(void)
{
    char buf[RESCTRL_PATH_MAX];
    struct stat ns;

    if (stat(procutil_path("/proc/self/ns/pid", buf, sizeof(buf)), &ns) != 0)
        ns.st_ino = 0;
    snprintf(g_tgt.name, sizeof(g_tgt.name), "%s_%d_ns%llu", RDT_GROUP_PREFIX,
             (int)getpid(), (unsigned long long)ns.st_ino);
}

int resctrl_target_group_acquire(const pid_t *pids, size_t n_pids,
                                 unsigned long long listed_at,
                                 const char *cgroup_path)
{
    if (g_tgt.refcount > 0) {
        /* Reuse the groups that the first backend already created so
         * mbw and llcocc read the same RMIDs instead of stealing the
         * target's tasks from each other. */
        g_tgt.refcount++;
        return 0;
    }
    if (resctrl_ensure_mounted() != 0) return -1;

    g_tgt.host = n_pids == 0 && !cgroup_path;
    g_tgt.pids = pids;
    g_tgt.n_pids = n_pids;
    g_tgt.listed_at = listed_at;
    g_tgt.cgroup_path = cgroup_path;
    g_tgt.started = false;
    g_tgt.left_out = false;
    set_name();
    if (g_tgt.host) {
        /* One that is left in a control group can keep mbw away, see
         * is_counted(). */
        int lock = lock_groups(), used = 0;

        if (lock >= 0) {
            (void)each_group(reap, &used);
            close(lock);
        }
    } else if (sync_groups() < 0) {
        int err = errno;

        /* Another IntP has a thread, somebody has the lock, RMIDs are
         * not free yet, or a thread has just got another control group
         * (EINVAL): that ends, and rescan() waits for it. */
        g_tgt.left_out = err == EBUSY || err == EAGAIN || err == EINVAL;
        tell(err);
        if (!g_tgt.left_out) {
            forget_target();
            errno = err;
            return -1;
        }
    }
    g_tgt.refcount = 1;
    return 0;
}

int resctrl_target_group_rescan(const struct resctrl_event *ev)
{
    if (g_tgt.refcount <= 0 || g_tgt.host) return 0;

    bool was_out = g_tgt.left_out;
    int changed = sync_groups();

    g_tgt.left_out = changed < 0;
    if (g_tgt.left_out) tell(errno);
    if (was_out || changed != 0) g_tgt.gaps++;
    return ev->gaps == g_tgt.gaps ? 0 : -1;
}

void resctrl_target_group_release(void)
{
    if (g_tgt.refcount > 0 && --g_tgt.refcount == 0) forget_target();
}
