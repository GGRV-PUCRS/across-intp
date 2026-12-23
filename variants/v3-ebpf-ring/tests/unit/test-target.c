/*
 * test-target.c -- which processes --pids and --cgroup name, and that the
 * kernel side's list gets all of them.
 *
 * /proc and the cgroups are files from sandbox.h; this file stands in for the
 * BPF map, for kill() and for what the fork and exit programs do to the map.
 * Ported from the fixes of intp 0.11.0 (D34).
 */

#include "sandbox.h"
#include "target.h"

#include <bpf/bpf.h>
#include <errno.h>

#define ASSERT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr,                                             \
                    "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                   \
        }                                                               \
    } while (0)

/* ---- the kernel side ---------------------------------------------------- */

#define MAX_PID 200000
#define MAP_FD  99

static char map[MAX_PID];               /* descendant_tgids */
static int  n_map, map_size = 8192;
static int  hidden = -1;                /* it runs, but /proc does not show it */
static int  adds;                       /* updates so far */
static void (*on_add)(int pid);         /* what happens right before one */

static int alive(int pid)
{
    char p[64];
    snprintf(p, sizeof(p), "/proc/%d", pid);
    return access(p, F_OK) == 0;
}

int kill(pid_t pid, int sig)
{
    (void)sig;
    if (pid != hidden && alive(pid)) return 0;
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

/* ---- files -------------------------------------------------------------- */

/* The process `pid`, or its thread `id`. */
static void add_task(int id, int pid)
{
    char p[96], text[96];
    snprintf(p, sizeof(p), "/proc/%d/task/%d", id, id);
    sandbox_mkdir(p);
    snprintf(p, sizeof(p), "/proc/%d/status", id);
    snprintf(text, sizeof(text), "Name:\tx\nTgid:\t%d\nPid:\t%d\n", pid, id);
    sandbox_write(p, text);
}

/* The process `parent` has the children first, first + 1, ... */
static void add_children(int parent, int first, int n)
{
    char p[96];
    snprintf(p, sizeof(p), "/proc/%d/task/%d/children", parent, parent);
    FILE *f = fopen(p, "a");
    if (!f) abort();
    for (int i = 0; i < n; i++) {
        fprintf(f, "%d ", first + i);
        add_task(first + i, first + i);
    }
    fclose(f);
}

static void end_task(int pid)
{
    char p[96];
    snprintf(p, sizeof(p), "/proc/%d", pid);
    if (rename(p, "/proc/ended") != 0) abort();
}

/* first, first + step, ... with a separator, in a buffer of its own */
static char *id_list(int first, int step, int n, char sep)
{
    char *s = malloc((size_t)n * 8 + 1), *p = s;
    if (!s) abort();
    *s = '\0';
    for (int i = 0; i < n; i++) p += sprintf(p, "%d%c", first + i * step, sep);
    return s;
}

static target_t t;

static int pids_are(int n, int first)
{
    if (t.n != n) return 0;
    for (int i = 0; i < n; i++)
        if (t.pids[i] != first + i) return 0;
    return 1;
}

/* ---- cases ---------------------------------------------------------------- */

static int test_pid_list(void)
{
    ASSERT(sandbox_dir("/proc") == 0);
    for (int i = 0; i < 5000; i++) add_task(1000 + i, 1000 + i);
    add_task(7000, 1002);               /* a thread */

    ASSERT(target_set(&t, NULL, NULL) == 0 && t.n == 0);
    ASSERT(target_set(&t, "1000,1001", "/no/such/cgroup") == 0);
    ASSERT(pids_are(2, 1000) && !t.cgroup);
    target_free(&t);
    /* The output of pgrep, a process named twice, and one by its thread. */
    ASSERT(target_set(&t, "1000\n1001\n1000\n7000\n", NULL) == 0 && pids_are(3, 1000));
    target_free(&t);
    /* The filter had room for 64. */
    char *list = id_list(1000, 1, TARGET_MAX_PROCESSES, ',');
    ASSERT(target_set(&t, list, NULL) == 0 && pids_are(TARGET_MAX_PROCESSES, 1000));
    target_free(&t);
    free(list);
    list = id_list(1000, 1, TARGET_MAX_PROCESSES + 1, ',');
    ASSERT(target_set(&t, list, NULL) == -1 && t.n == 0);
    free(list);

    /* One that ended does not matter, unless there is no other. */
    ASSERT(target_set(&t, "99999,1000", NULL) == 0 && pids_are(1, 1000));
    target_free(&t);
    ASSERT(target_set(&t, "99999", NULL) == -1);
    hidden = 99999;
    ASSERT(target_set(&t, "99999,1000", NULL) == -1);

    /* A bad item used to end the list, or to stand for the whole host. */
    static const char *const bad[] = { "", ",", "x", "1000,x", "1000x", "1000.5",
                                       "0", "-5", "1000,0", "99999999999" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        ASSERT(target_set(&t, bad[i], NULL) == -1 && t.n == 0 && !t.pids);
    return 0;
}

static int test_cgroup(void)
{
    ASSERT(sandbox_dir("/proc") == 0);
    for (int i = 0; i < 300; i++) add_task(1000 + i, 1000 + i);
    sandbox_mkdir("/tmp/cg/.lxc/app");
    sandbox_mkdir("/tmp/dir");

    ASSERT(target_set(&t, NULL, "/tmp/no-such-cgroup") == -1);
    ASSERT(target_set(&t, NULL, "/tmp/dir") == -1);     /* not a cgroup */
    ASSERT(target_set(&t, NULL, "") == -1);

    /* The whole host used to be measured for a cgroup that lists none. */
    sandbox_write("/tmp/cg/cgroup.procs", "");
    sandbox_write("/tmp/cg/.lxc/cgroup.procs", "");
    sandbox_write("/tmp/cg/.lxc/app/cgroup.procs", "");
    ASSERT(target_set(&t, NULL, "/tmp/cg") == -1);

    /* The kernel may show a process twice while it moves. */
    char *list = id_list(1000, 1, 299, '\n');
    sandbox_write("/tmp/cg/.lxc/cgroup.procs", "1000\n1001\n");
    sandbox_write("/tmp/cg/.lxc/app/cgroup.procs", list);
    free(list);
    ASSERT(target_set(&t, NULL, "/tmp/cg") == 0 && pids_are(299, 1000));
    ASSERT(strcmp(t.cgroup, "/tmp/cg") == 0);

    /* A child that is in another cgroup is not of the target. */
    add_children(1000, 1299, 1);
    ASSERT(target_track(&t, MAP_FD) == 0 && n_map == 299 && tracked(1000, 299));
    target_free(&t);

    /* The kernel shows as 0 a process of another PID namespace. */
    sandbox_write("/tmp/cg/.lxc/cgroup.procs", "0\n1001\n");
    ASSERT(target_set(&t, NULL, "/tmp/cg") == -1);
    return 0;
}

/* The process 2000 starts one more while its children are being read, and the
 * fork program does not know the parent yet. 2001 ends. */
static void start_and_end(int pid)
{
    if (pid == 2000 && !alive(90000)) add_children(2000, 90000, 1);
    if (pid == 2001 && alive(2001)) end_task(2001);
}

static int test_track(void)
{
    ASSERT(sandbox_dir("/proc") == 0);
    add_task(1000, 1000);
    add_children(1000, 2000, 5000);     /* the queue held 4096 */
    add_children(3000, 60000, 100);
    ASSERT(target_set(&t, "1000", NULL) == 0);
    on_add = start_and_end;
    ASSERT(target_track(&t, MAP_FD) == 0);
    ASSERT(tracked(1000, 1) && tracked(2000, 1) && tracked(2002, 4998));
    ASSERT(tracked(60000, 100) && tracked(90000, 1) && !map[2001]);
    ASSERT(n_map == 5101);

    /* Nothing to do the second time, and nothing silently left out. */
    adds = 0;
    ASSERT(target_track(&t, MAP_FD) == 0 && adds <= 1 && n_map == 5101);
    memset(map, 0, sizeof(map));
    n_map    = 0;
    map_size = 5000;
    ASSERT(target_track(&t, MAP_FD) == -1);
    target_free(&t);
    return 0;
}

int main(void)
{
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        { "--pids", test_pid_list },
        { "--cgroup", test_cgroup },
        { "every process of the target", test_track },
    };
    int n = (int)(sizeof(cases) / sizeof(cases[0])), skipped = 0;
    for (int i = 0; i < n; i++) {
        int rc = sandbox_run(cases[i].fn);
        if (rc == SANDBOX_SKIP) {
            skipped++;
        } else if (rc != 0) {
            fprintf(stderr, "FAIL test-target: %s\n", cases[i].name);
            return 1;
        }
    }
    if (skipped)
        printf("test-target: SKIP %d of %d cases (no unprivileged namespaces)\n",
               skipped, n);
    else
        printf("test-target: OK (%d cases)\n", n);
    return 0;
}
