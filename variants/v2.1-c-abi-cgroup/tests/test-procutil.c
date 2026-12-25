/*
 * test-procutil.c -- exercise procutil parsers against the live /proc.
 *
 * Ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/tests/test-procutil.c @ 2e87b30fc762
 * adapted to the in-tree assertion macros and struct-tag type names.
 */

#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "procutil.h"
#include "intp-test.h"

static void write_procs(const char *dir, const char *body)
{
    char p[512];

    snprintf(p, sizeof(p), "%s/cgroup.procs", dir);

    FILE *f = fopen(p, "w");

    if (f) {
        fputs(body, f);
        fclose(f);
    }
}

static void write_cg_file(const char *dir, const char *name, const char *body)
{
    char p[512];

    snprintf(p, sizeof(p), "%s/%s", dir, name);

    FILE *f = fopen(p, "w");

    if (f) {
        fputs(body, f);
        fclose(f);
    }
}

/* Remove a directory and the files write_cg_file() made in it. */
static void rm_cg_dir(const char *dir)
{
    static const char *const names[] = {
        "cgroup.controllers",
        "cpu.max",
        "cpuset.cpus.effective",
    };
    char p[512];

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        snprintf(p, sizeof(p), "%s/%s", dir, names[i]);
        unlink(p);
    }
    INTP_EXPECT(rmdir(dir) == 0);
}

static int near(double a, double b)
{
    double d = a - b;

    return d < 1e-9 && d > -1e-9;
}

/* --cpu-norm=cgroup divisor: cpuset.cpus.effective count of the cgroup or
 * the nearest ancestor that has the file, capped by the tightest cpu.max
 * quota on the path or an ancestor. */
static void test_cpu_capacity(void)
{
    INTP_EXPECT_EQ(procutil_count_cpulist("0-15\n"), 16);
    INTP_EXPECT_EQ(procutil_count_cpulist("0-3,8,10-11"), 7);
    INTP_EXPECT_EQ(procutil_count_cpulist("5"), 1);
    INTP_EXPECT_EQ(procutil_count_cpulist("3-1"), -1);
    INTP_EXPECT_EQ(procutil_count_cpulist("a-b"), -1);

    char top[] = "/tmp/intp-cputest-XXXXXX";

    if (!mkdtemp(top)) {
        INTP_EXPECT(0 && "mkdtemp failed");
        return;
    }

    char child[96], leaf[128];

    snprintf(child, sizeof(child), "%s/child", top);
    snprintf(leaf, sizeof(leaf), "%s/leaf", child);
    INTP_EXPECT(mkdir(child, 0755) == 0);
    INTP_EXPECT(mkdir(leaf, 0755) == 0);

    write_cg_file(top, "cpuset.cpus.effective", "0-15\n");
    write_cg_file(top, "cpu.max", "max 100000\n");
    INTP_EXPECT(near(procutil_cgroup_cpu_capacity(top), 16.0));

    write_cg_file(child, "cpuset.cpus.effective", "0-3,8,10-11\n");
    INTP_EXPECT(near(procutil_cgroup_cpu_capacity(child), 7.0));

    write_cg_file(leaf, "cpuset.cpus.effective", "0-3,8,10-11\n");
    write_cg_file(leaf, "cpu.max", "150000 100000\n");
    INTP_EXPECT(near(procutil_cgroup_cpu_capacity(leaf), 1.5));

    write_cg_file(child, "cpu.max", "100000 100000\n"); /* tighter */
    INTP_EXPECT(near(procutil_cgroup_cpu_capacity(leaf), 1.0));

    /* Without the cpuset controller. */
    char p[160];

    snprintf(p, sizeof(p), "%s/cpuset.cpus.effective", leaf);
    unlink(p);
    write_cg_file(leaf, "cpu.max", "max 100000\n");
    write_cg_file(child, "cpu.max", "max 100000\n");
    INTP_EXPECT(near(procutil_cgroup_cpu_capacity(leaf), 7.0));
    write_cg_file(top, "cpu.max", "50000 100000\n");
    INTP_EXPECT(near(procutil_cgroup_cpu_capacity(leaf), 0.5));
    write_cg_file(top, "cpu.max", "max 100000\n");

    INTP_EXPECT(procutil_cgroup_cpu_capacity(NULL) <= 0.0);

    rm_cg_dir(leaf);
    rm_cg_dir(child);
    rm_cg_dir(top);
}

static void test_cgroup_procs_recursion(void)
{
    char top[] = "/tmp/intp-cgtest-XXXXXX";

    if (!mkdtemp(top)) {
        INTP_EXPECT(0 && "mkdtemp failed");
        return;
    }

    char leaf[64], sub[96], dotlxc[96];

    snprintf(leaf, sizeof(leaf), "%s/leaf", top);
    snprintf(sub, sizeof(sub), "%s/sub", leaf);
    snprintf(dotlxc, sizeof(dotlxc), "%s/.lxc", top);

    INTP_EXPECT(mkdir(leaf, 0755) == 0);
    INTP_EXPECT(mkdir(sub, 0755) == 0);
    INTP_EXPECT(mkdir(dotlxc, 0755) == 0);

    write_procs(top, "");              /* no internal processes */
    write_procs(leaf, "1001\n1002\n"); /* payload in the child */
    write_procs(sub, "1003\n");        /* and a grandchild */
    write_procs(dotlxc, "1004\n");     /* ".lxc" payload (incus) */

    pid_t pids[16];
    int flat = procutil_read_cgroup_procs(top, pids, 16);

    INTP_EXPECT_EQ(flat, 0); /* non-recursive misses payload */

    int rec = procutil_read_cgroup_procs_rec(top, pids, 16);

    INTP_EXPECT_EQ(rec, 4); /* subtree incl. .lxc captured */

    int got1001 = 0, got1003 = 0, got1004 = 0;

    for (int i = 0; i < rec; i++) {
        if (pids[i] == 1001) got1001 = 1;
        if (pids[i] == 1003) got1003 = 1;
        if (pids[i] == 1004) got1004 = 1;
    }
    INTP_EXPECT(got1001 && got1003 && got1004);

    /* However many there are. */
    char many[5001];
    pid_t *all;

    for (int i = 0; i < 1000; i++)
        snprintf(many + (size_t)i * 5, 6, "%d\n", 2000 + i);
    write_procs(leaf, many);
    rec = procutil_read_all_cgroup_procs(top, &all);
    INTP_EXPECT_EQ(rec, 1002);
    free(all);

    /* A 0 that stays is a task of another PID namespace, and the caller
     * has to see it. */
    write_procs(dotlxc, "0\n");
    rec = procutil_read_all_cgroup_procs(top, &all);
    INTP_EXPECT_EQ(rec, 1002);

    int zeros = 0;

    for (int i = 0; i < rec; i++) zeros += all[i] == 0;
    INTP_EXPECT_EQ(zeros, 1);
    free(all);

    /* cgroup v1 has the threads in "tasks". */
    char rmpath[1024];

    snprintf(rmpath, sizeof(rmpath), "%s/tasks", leaf);
    FILE *f = fopen(rmpath, "w");

    if (f) {
        fputs(many, f);
        fclose(f);
    }
    INTP_EXPECT_EQ(procutil_read_all_cgroup_threads(top, &all), 1000);
    free(all);
    INTP_EXPECT_EQ(procutil_read_all_ids(rmpath, &all), 1000);
    INTP_EXPECT_EQ((int)all[999], 2999);
    free(all);
    unlink(rmpath);
    INTP_EXPECT_EQ(procutil_read_all_ids(rmpath, &all), -1);

    /* A subtree that cannot be read is not left out without a word: here
     * its path gets too long. */
    char deep[1300];
    size_t at[6], len = strlen(top);

    memcpy(deep, top, len + 1);
    for (int i = 0; i < 6; i++) {
        at[i] = len;
        memset(deep + len, 'd', 201);
        deep[len] = '/';
        len += 201;
        deep[len] = '\0';
        INTP_EXPECT(mkdir(deep, 0755) == 0);
        if (i != 3) continue;
        INTP_EXPECT_EQ(procutil_read_all_cgroup_procs(top, &all), 1002);
        free(all);
    }
    INTP_EXPECT_EQ(procutil_read_all_cgroup_procs(top, &all), -1);
    INTP_EXPECT_EQ(procutil_read_cgroup_procs_rec(top, pids, 16), 16);
    for (int i = 5; i >= 0; i--) {
        rmdir(deep);
        deep[at[i]] = '\0';
    }

    snprintf(rmpath, sizeof(rmpath), "%s/cgroup.procs", sub);
    unlink(rmpath);
    snprintf(rmpath, sizeof(rmpath), "%s/cgroup.procs", leaf);
    unlink(rmpath);
    snprintf(rmpath, sizeof(rmpath), "%s/cgroup.procs", dotlxc);
    unlink(rmpath);
    snprintf(rmpath, sizeof(rmpath), "%s/cgroup.procs", top);
    unlink(rmpath);
    rmdir(sub);
    rmdir(leaf);
    rmdir(dotlxc);
    rmdir(top);
}

/* The kernel is asked for the ones that if_nametoindex() has no room for: it
 * says EINVAL when it does not understand the question. */
static void test_iface_name(void)
{
    char name[IF_NAMESIZE], many[200];

    INTP_EXPECT_EQ(procutil_iface_name("lo", name), 0);
    INTP_EXPECT_STREQ(name, "lo");
    for (size_t len = 14; len < sizeof(many); len++) {
        memset(many, 'n', len);
        many[len] = '\0';
        errno = 0;
        INTP_EXPECT_EQ(procutil_iface_name(many, name), -1);
        INTP_EXPECT_EQ(errno, ENODEV);
    }
    INTP_EXPECT_EQ(procutil_iface_name("", name), -1);
}

/* cgroup.threads walks the same subtree as cgroup.procs (C38): a fake
 * tree whose leaf lists three TIDs and whose .lxc child lists one. */
static void test_cgroup_threads_recursion(void)
{
    char top[] = "/tmp/intp-cgthr-XXXXXX";

    if (!mkdtemp(top)) {
        INTP_EXPECT(0 && "mkdtemp failed");
        return;
    }

    char leaf[64], dotlxc[64], p[128];

    snprintf(leaf, sizeof(leaf), "%s/leaf", top);
    snprintf(dotlxc, sizeof(dotlxc), "%s/.lxc", top);
    INTP_EXPECT(mkdir(leaf, 0755) == 0);
    INTP_EXPECT(mkdir(dotlxc, 0755) == 0);

    const char *dirs[] = {top, leaf, dotlxc};
    const char *bodies[] = {"", "2001\n2002\n2003\n", "2004\n"};

    for (int i = 0; i < 3; i++) {
        snprintf(p, sizeof(p), "%s/cgroup.threads", dirs[i]);

        FILE *f = fopen(p, "w");

        if (f) {
            fputs(bodies[i], f);
            fclose(f);
        }
    }

    pid_t *tids;

    INTP_EXPECT_EQ(procutil_read_all_cgroup_threads(top, &tids), 4);
    free(tids);

    for (int i = 2; i >= 0; i--) {
        snprintf(p, sizeof(p), "%s/cgroup.threads", dirs[i]);
        unlink(p);
    }
    rmdir(dotlxc);
    rmdir(leaf);
    rmdir(top);
}

/* /proc/<pid>/task lists this process (its own TID == PID for the
 * leader); a PID that does not exist yields 0. */
static void test_proc_tasks(void)
{
    pid_t tids[64];
    int n = procutil_read_proc_tasks(getpid(), tids, 64);
    int self = 0;

    INTP_EXPECT(n >= 1);
    for (int i = 0; i < n; i++)
        if (tids[i] == getpid()) self = 1;
    INTP_EXPECT(self);
    INTP_EXPECT_EQ(procutil_read_proc_tasks((pid_t)0x7ffffff0, tids, 64), 0);
}

/* The resctrl rescan writes only the TIDs of the cgroup that the group
 * does not hold yet: want[] minus have[], in the order of want[]. */
static void test_ids_missing(void)
{
    char path[] = "/tmp/intp-tasks-XXXXXX";
    int fd = mkstemp(path);

    INTP_EXPECT(fd >= 0);
    if (fd < 0) return;
    close(fd);

    FILE *f = fopen(path, "w");

    if (f) {
        fputs("3007\n3001\n3005\n", f);
        fclose(f);
    }

    pid_t *have, miss[8];

    INTP_EXPECT_EQ(procutil_read_all_ids(path, &have), 3);
    free(have);
    unlink(path);

    pid_t held[] = {3007, 3001, 3005};
    const pid_t want[] = {3001, 3002, 3005, 3009};
    size_t n = procutil_ids_missing(held, 3, want, 4, miss, 8);

    INTP_EXPECT_EQ((int)n, 2);
    INTP_EXPECT_EQ((int)miss[0], 3002);
    INTP_EXPECT_EQ((int)miss[1], 3009);
    /* An empty group needs every TID; the cap is honoured. */
    INTP_EXPECT_EQ((int)procutil_ids_missing(NULL, 0, want, 4, miss, 8), 4);
    INTP_EXPECT_EQ((int)procutil_ids_missing(held, 3, want, 4, miss, 1), 1);
    INTP_EXPECT_EQ((int)miss[0], 3002);
}

static void *wait_for_end(void *fd)
{
    char c;

    (void)!read(*(int *)fd, &c, 1);
    return NULL;
}

static int within_10_s(int (*has_ended)(pid_t), pid_t pid)
{
    for (int i = 0; i < 1000 && !has_ended(pid); i++) usleep(10000);
    return has_ended(pid);
}

/* The first thread of a process stays, as a zombie, until the others have ended
 * too, and the last one until the parent asks for it. */
static void test_has_ended(void)
{
    static int fds[2]; /* not on the stack of a thread that ends */
    pthread_t thread;

    INTP_EXPECT(pipe(fds) == 0);

    pid_t pid = fork();

    if (pid == 0) {
        close(fds[1]);
        if (pthread_create(&thread, NULL, wait_for_end, fds) != 0) _exit(1);
        pthread_exit(NULL);
    }
    INTP_EXPECT(pid > 0);
    INTP_EXPECT(!procutil_process_has_ended(getpid()));
    INTP_EXPECT(within_10_s(procutil_has_ended, pid));
    INTP_EXPECT(!procutil_process_has_ended(pid));
    close(fds[1]);
    INTP_EXPECT(within_10_s(procutil_process_has_ended, pid));
    INTP_EXPECT(waitpid(pid, NULL, 0) == pid);
    INTP_EXPECT(procutil_process_has_ended(pid));
    close(fds[0]);
}

/* What happens right before a look at a process. */
static void (*on_look)(void);

int kill(pid_t pid, int sig)
{
    if (on_look) on_look();
    return (int)syscall(SYS_kill, pid, sig);
}

static char stat_file[96];

static void write_stat(char state, int threads)
{
    FILE *f = fopen(stat_file, "w");

    INTP_EXPECT(f != NULL);
    if (!f) return;
    fprintf(f, "1 (x) %c 1 1 1 0 -1 0 0 0 0 0 0 0 0 0 20 0 %d 0 100\n", state,
            threads);
    fclose(f);
}

static void finish_exec(void)
{
    static int looks;

    if (++looks == 2) write_stat('R', 1);
}

/* Another thread that calls exec() gets the ID of the first one. For a moment
 * the file is still that of the first, without any thread (D49). */
static void test_exec_in_thread(void)
{
    char top[] = "/tmp/intp-exec-XXXXXX", proc[64], process[80];

    if (!mkdtemp(top)) {
        INTP_EXPECT(0 && "mkdtemp failed");
        return;
    }
    snprintf(proc, sizeof(proc), "%s/proc", top);
    snprintf(process, sizeof(process), "%s/%d", proc, (int)getpid());
    snprintf(stat_file, sizeof(stat_file), "%s/stat", process);
    INTP_EXPECT(mkdir(proc, 0755) == 0 && mkdir(process, 0755) == 0);
    procutil_set_root(top);
    write_stat('X', 0);
    INTP_EXPECT(procutil_process_has_ended(getpid()));
    on_look = finish_exec;
    INTP_EXPECT(!procutil_process_has_ended(getpid()));
    on_look = NULL;
    procutil_set_root("");
    INTP_EXPECT(unlink(stat_file) == 0 && rmdir(process) == 0 &&
                rmdir(proc) == 0 && rmdir(top) == 0);
}

int main(void)
{
    INTP_TEST_BEGIN("test-procutil");

    char buf[128];
    int n = procutil_read_file("/proc/uptime", buf, sizeof(buf));

    INTP_EXPECT(n > 0);

    long v = procutil_read_long("/proc/sys/kernel/pid_max");

    INTP_EXPECT(v > 0);

    diskstats_entry_t ds[32];
    int nd = procutil_read_diskstats(ds, 32);

    INTP_EXPECT(nd >= 0); /* zero entries valid on diskless runners */

    netdev_entry_t nets[16];
    int nn = procutil_read_netdev(nets, 16);

    INTP_EXPECT(nn >= 1); /* loopback at minimum */

    unsigned long net_tx = 0, net_rx = 0;

    INTP_EXPECT_EQ(procutil_read_net_softirqs(&net_tx, &net_rx), 0);

    unsigned long long idle = 0;

    INTP_EXPECT_EQ(procutil_read_stat_idle(&idle), 0);
    INTP_EXPECT(idle > 0);

    unsigned long ut = 0, st = 0;

    INTP_EXPECT_EQ(procutil_read_proc_stat(getpid(), &ut, &st), 0);
    /* utime+stime can legitimately be 0 for very fresh processes. */

    test_cgroup_procs_recursion();
    test_cgroup_threads_recursion();
    test_iface_name();
    test_proc_tasks();
    test_ids_missing();
    test_cpu_capacity();
    test_has_ended();
    test_exec_in_thread();

    return INTP_TEST_END();
}
