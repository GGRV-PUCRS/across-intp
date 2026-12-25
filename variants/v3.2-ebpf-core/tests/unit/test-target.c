/*
 * test-target.c -- which processes --pids and --cgroup name, and that the
 * kernel side's list gets all of them.
 *
 * /proc and the cgroups are files of the test; this file stands in for the BPF
 * map, for kill() and for what the fork and free programs do to the map.
 */

#include "target.h"

#include <bpf/bpf.h>
#include <errno.h>

#include "check.h"
#include "files.h"

/* ---- the kernel side ----------------------------------------------------- */

#define MAX_PID 200000
#define MAP_FD  99

static char map[MAX_PID];               /* descendant_tgids */
static int  n_map, map_size;
static int  hidden;                     /* it runs, but /proc does not show it */
static int  adds;                       /* updates so far */
static void (*on_add)(int pid);         /* what happens right before one */

static int alive(int pid)
{
    char p[128];
    snprintf(p, sizeof(p), "%s/proc/%d", g_dir, pid);
    return access(p, F_OK) == 0;
}

int kill(pid_t pid, int sig)
{
    (void)sig;
    if (pid != hidden && (pid == 0 || alive(pid))) return 0;
    errno = pid == hidden ? EPERM : ESRCH;
    return -1;
}

int bpf_map_lookup_elem(int fd, const void *key, void *value)
{
    unsigned pid = *(const unsigned *)key;
    if (fd != MAP_FD || pid >= MAX_PID || !map[pid]) { errno = ENOENT; return -1; }
    *(unsigned char *)value = 1;
    return 0;
}

int bpf_map_update_elem(int fd, const void *key, const void *value, __u64 flags)
{
    unsigned pid = *(const unsigned *)key;
    (void)flags;
    if (fd != MAP_FD || pid >= MAX_PID || *(const unsigned char *)value != 1) abort();
    if (on_add) on_add((int)pid);
    adds++;
    if (map[pid]) return 0;
    if (n_map == map_size) { errno = E2BIG; return -1; }
    map[pid] = 1;
    n_map++;
    return 0;
}

int bpf_map_delete_elem(int fd, const void *key)
{
    unsigned pid = *(const unsigned *)key;
    if (fd != MAP_FD || pid >= MAX_PID || !map[pid]) { errno = ENOENT; return -1; }
    map[pid] = 0;
    n_map--;
    return 0;
}

/* Every process from `first` on, `n` of them, is in the map. */
static int tracked(int first, int n)
{
    for (int i = 0; i < n; i++)
        if (!map[first + i]) return 0;
    return 1;
}

/* ---- files --------------------------------------------------------------- */

/* The process `pid`, or its thread `id`. */
static void add_task(int id, int pid)
{
    char p[96];
    snprintf(p, sizeof(p), "/proc/%d/task/%d/children", pid, id);
    put_file(p, "%s", "");
    snprintf(p, sizeof(p), "/proc/%d/status", id);
    put_file(p, "Name:\tx\nTgid:\t%d\nPid:\t%d\n", pid, id);
}

/* The thread `tid` of the process `pid` has started first, first + 1, ... */
static void add_children(int pid, int tid, int first, int n)
{
    char p[96], text[64000] = "", *end = text;
    for (int i = 0; i < n; i++) {
        end += sprintf(end, "%d ", first + i);
        add_task(first + i, first + i);
    }
    snprintf(p, sizeof(p), "/proc/%d/task/%d/children", pid, tid);
    put_file(p, "%s", text);
}

static void move_away(const char *path)
{
    static int n;
    char from[128], to[128];
    snprintf(from, sizeof(from), "%s%s", g_dir, path);
    snprintf(to, sizeof(to), "%s/old-%d", g_dir, n++);
    (void)rename(from, to);
}

static void end_task(int pid)
{
    char p[64];
    snprintf(p, sizeof(p), "/proc/%d", pid);
    move_away(p);
}

/* A new case, without processes or cgroups. */
static void start(void)
{
    move_away("/proc");
    move_away("/sys");
    memset(map, 0, sizeof(map));
    n_map    = adds = 0;
    map_size = TARGET_MAX_PROCESSES;
    hidden   = -1;
    on_add   = NULL;
}

/* first, first + 1, ... with a separator, in a buffer of its own */
static char *id_list(int first, int n, char sep)
{
    char *s = malloc((size_t)n * 8 + 1), *p = s;
    if (!s) abort();
    *s = '\0';
    for (int i = 0; i < n; i++) p += sprintf(p, "%d%c", first + i, sep);
    return s;
}

/* ---- what is tested ------------------------------------------------------- */

static target_t t;
static char said[4096];     /* by the last call, on stderr */

static int hear(int (*call)(const char *, const char *), const char *a,
                const char *b)
{
    FILE *f = tmpfile();
    const int fd = dup(2);
    if (!f || fd < 0) abort();
    fflush(stderr);
    dup2(fileno(f), 2);
    int rc = call(a, b);
    fflush(stderr);
    dup2(fd, 2);
    close(fd);
    rewind(f);
    said[fread(said, 1, sizeof(said) - 1, f)] = '\0';
    fclose(f);
    return rc;
}

static int do_set(const char *pids, const char *cgroup)
{
    target_free(&t);
    return target_set(&t, pids, cgroup);
}

static int do_follow(const char *a, const char *b)
{
    (void)a, (void)b;
    return target_follow(&t, MAP_FD);
}

static int set(const char *pids, const char *cgroup) { return hear(do_set, pids, cgroup); }
static int follow(void) { return hear(do_follow, NULL, NULL); }

static int pids_are(int n, int first)
{
    if (t.n != n) return 0;
    for (int i = 0; i < n; i++)
        if (t.pids[i] != first + i) return 0;
    return 1;
}

static int refused(const char *why)
{
    return strstr(said, why) != NULL && t.n == 0 && !t.pids;
}

static void test_pid_list(void)
{
    start();
    for (int i = 0; i < TARGET_MAX_PROCESSES + 1; i++) add_task(1000 + i, 1000 + i);
    add_task(70000, 1002);              /* a thread */

    CHECK(set(NULL, NULL) == 0 && t.n == 0);
    CHECK(set("1000,1001", "/no/such/cgroup") == 0);
    CHECK(pids_are(2, 1000) && !t.cgroup && t.listed_at == 0 && !*said);
    /* The output of pgrep, a process named twice, and one by its thread. */
    CHECK(set("1000\n1001\n1000\n70000\n", NULL) == 0 && pids_are(3, 1000));
    /* The filter had room for 64. */
    char *list = id_list(1000, TARGET_MAX_PROCESSES, ',');
    CHECK(set(list, NULL) == 0 && pids_are(TARGET_MAX_PROCESSES, 1000));
    free(list);
    list = id_list(1000, TARGET_MAX_PROCESSES + 1, ',');
    CHECK(set(list, NULL) == -1 && refused("more than"));
    free(list);

    /* One that ended does not matter, unless there is no other. */
    CHECK(set("99999,1000", NULL) == 0 && pids_are(1, 1000));
    CHECK(strstr(said, "no such process: 99999") != NULL);
    CHECK(set("99999", NULL) == -1 && refused("no process left"));
    hidden = 99999;
    CHECK(set("99999,1000", NULL) == -1 && refused("does not show"));

    /* A bad item used to end the list, or to stand for the whole host. */
    static const char *const bad[] = { "", ",", "x", "1000,x", "1000x", "1000.5",
                                       "0", "-5", "1000,0", "99999999999" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        CHECK(set(bad[i], NULL) == -1 && refused("bad --pids list"));
}

#define CG "/sys/fs/cgroup/cg"

static void test_cgroup(void)
{
    start();
    for (int i = 0; i < 300; i++) add_task(1000 + i, 1000 + i);
    put_file("/sys/fs/cgroup/dir/file", "%s", "");

    CHECK(set(NULL, "/sys/fs/cgroup/none") == -1 && refused("no such cgroup"));
    CHECK(set(NULL, "/sys/fs/cgroup/dir") == -1 && refused("no such cgroup"));
    CHECK(set(NULL, "") == -1 && refused("no such cgroup"));

    /* The whole host used to be measured for a cgroup that lists none. */
    put_file(CG "/cgroup.procs", "%s", "");
    put_file(CG "/.lxc/cgroup.procs", "%s", "");
    put_file(CG "/.lxc/app/cgroup.procs", "%s", "");
    CHECK(set(NULL, CG) == -1 && refused("no process left"));

    /* The kernel may show a process twice while it moves. */
    char *list = id_list(1000, 299, '\n');
    put_file(CG "/.lxc/cgroup.procs", "%s", "1000\n1001\n");
    put_file(CG "/.lxc/app/cgroup.procs", "%s", list);
    free(list);
    CHECK(set(NULL, CG) == 0 && pids_are(299, 1000) && !*said);
    CHECK(t.cgroup && strcmp(t.cgroup, CG) == 0);
    CHECK(t.listed_at == (unsigned long long)procutil_ticks(g_now));

    /* A child that is in another cgroup is not of the target. */
    add_children(1000, 1000, 1299, 1);
    CHECK(follow() == 0 && pids_are(299, 1000));
    CHECK(n_map == 299 && tracked(1000, 299));

    /* The kernel shows as 0 a process of another PID namespace. */
    put_file(CG "/.lxc/cgroup.procs", "%s", "0\n1001\n");
    CHECK(set(NULL, CG) == -1 && refused("does not show"));
}

/* The process 2000 starts one more while its children are being read, and the
 * fork program does not know the parent yet. 2001 ends. */
static void start_and_end(int pid)
{
    if (pid == 2000 && !alive(90000)) add_children(2000, 2000, 90000, 1);
    if (pid == 2001 && alive(2001)) end_task(2001);
}

static void test_follow(void)
{
    start();
    add_task(1000, 1000);
    add_children(1000, 1000, 2000, 5000);   /* the queue held 4096 */
    add_task(70500, 3000);                  /* the thread of one of them */
    add_children(3000, 70500, 60000, 100);
    CHECK(set("1000", NULL) == 0);
    on_add = start_and_end;
    CHECK(follow() == 5101);
    CHECK(tracked(1000, 1) && tracked(2000, 1) && tracked(2002, 4998));
    CHECK(tracked(60000, 100) && tracked(90000, 1) && !map[2001]);
    CHECK(n_map == 5101 && !*said);

    /* Nothing to do the second time. */
    adds = 0;
    CHECK(follow() == 0 && adds <= 1 && n_map == 5101);

    /* What starts later comes at the end, also when the fork program was
     * faster. */
    const pid_t *list = t.pids;
    const int n = t.n;
    add_children(60000, 60000, 91000, 2);
    map[91000] = 1;
    n_map++;
    CHECK(follow() == 2 && t.n == n + 2 && t.pids == list);
    CHECK(t.pids[0] == 1000 && t.pids[n] == 91000 && t.pids[n + 1] == 91001);
    CHECK(tracked(91000, 2) && n_map == 5103);

    /* Nothing is silently left out. */
    memset(map, 0, sizeof(map));
    n_map    = 0;
    map_size = 5000;
    CHECK(follow() == -1 && strstr(said, "cannot follow") != NULL);
    map_size = TARGET_MAX_PROCESSES;
    add_children(91001, 91001, 100000, TARGET_MAX_PROCESSES);
    CHECK(follow() == -1 && strstr(said, "more than") != NULL);
}

/* The IDs of a container are not those that the BPF programs see. */
static void test_other_namespace(void)
{
    start();
    add_task(1000, 1000);
    put_file(CG "/cgroup.procs", "%s", "1000\n");
    put_file("/proc/self/ns/pid", "%s", "");    /* not the first one */
    CHECK(set("1000", NULL) == -1 && refused("PID namespace"));
    CHECK(set(NULL, CG) == -1 && refused("PID namespace"));
    CHECK(set(NULL, NULL) == 0);
}

int main(void)
{
    files_start();
    test_pid_list();
    test_cgroup();
    test_follow();
    test_other_namespace();
    target_free(&t);
    files_end();
    return report("test-target");
}
