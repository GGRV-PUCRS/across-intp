/*
 * test-perfev-set.c -- the counters of a target: which ones are opened, and
 * what the backends read from them when the PMU does not have room for all.
 *
 * Neither needs a PMU. A pipe with the three words of a reading stands for a
 * counter, and a function of the test opens the pairs.
 */

#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <linux/perf_event.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "perfev.h"
#include "procutil.h"
#include "intp-test.h"

/* ---- reading ------------------------------------------------------------ */

#define N 3

static int wr[2 * N]; /* the writing ends of the pipes */

static void count(int i, uint64_t value, uint64_t enabled, uint64_t running)
{
    struct perfev_count c = {value, enabled, running};

    INTP_EXPECT_EQ(write(wr[i], &c, sizeof(c)), (ssize_t)sizeof(c));
}

/* What the set reads, or -1. */
static double events(struct perfev_set *s)
{
    double v;

    if (perfev_set_read(s, 0, &v) != 0) return -1;
    perfev_set_advance(s);
    return v;
}

#define EXPECT_EVENTS(s, want)                                                 \
    do {                                                                       \
        double got_ = events(s);                                               \
                                                                               \
        if (!(fabs(got_ - (want)) < 1e-6))                                     \
            INTP_FAIL_("reads %g, not %g", got_, (double)(want));              \
    } while (0)

static void test_read(void)
{
    struct perfev_set s;

    INTP_EXPECT_EQ(perfev_set_alloc(&s, N + 1), 0);
    for (int i = 0; i < N; i++) {
        int p[2];

        INTP_EXPECT_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
        s.v[i].fd = p[0];
        wr[i] = p[1];
    }
    INTP_EXPECT_EQ(s.v[N].fd, -1);

    /* Without its first reading there is no baseline. */
    INTP_EXPECT_EQ(perfev_set_start(&s), -1);
    count(0, 1000, 50, 50);
    count(1, 1000, 50, 20);
    count(2, 0, 0, 0);
    INTP_EXPECT_EQ(perfev_set_start(&s), 0);

    /* The whole time on the PMU, half of it, and nothing to count. What a
     * counter missed before the baseline does not matter. */
    count(0, 1010, 60, 60);
    count(1, 1010, 60, 25);
    count(2, 0, 0, 0);
    EXPECT_EVENTS(&s, 10 + 20);

    /* The thread of the third one ran, but the kernel gave the counter no
     * turn: as many events as in the time of the others. */
    count(0, 1020, 70, 70);
    count(1, 1015, 70, 30);
    count(2, 0, 10, 0);
    EXPECT_EVENTS(&s, (10 + 10) * 1.5);

    /* No turn for any of them is not a 0, and the next value covers it. */
    count(0, 1020, 80, 70);
    count(1, 1015, 80, 30);
    count(2, 0, 10, 0);
    EXPECT_EVENTS(&s, -1);
    count(0, 1030, 90, 80);
    count(1, 1015, 90, 40);
    count(2, 0, 10, 0);
    EXPECT_EVENTS(&s, 20);

    /* Nor is one that cannot be read. */
    count(0, 1040, 100, 90);
    EXPECT_EVENTS(&s, -1);
    count(0, 1050, 110, 100);
    count(1, 1015, 110, 60);
    count(2, 0, 10, 0);
    EXPECT_EVENTS(&s, 20);

    /* Nothing ran. */
    count(0, 1050, 110, 100);
    count(1, 1015, 110, 60);
    count(2, 0, 10, 0);
    EXPECT_EVENTS(&s, 0);

    /* The counter of a cgroup can count while its times stand still. Its
     * events are taken as they are, or with the share of the time that the
     * others were on the PMU. */
    count(0, 1057, 110, 100);
    count(1, 1015, 110, 60);
    count(2, 3, 10, 0);
    EXPECT_EVENTS(&s, 7 + 3);
    count(0, 1067, 120, 110);
    count(1, 1015, 110, 60);
    count(2, 7, 10, 0);
    EXPECT_EVENTS(&s, 10 + 4);
    count(0, 1077, 140, 120);
    count(1, 1015, 110, 60);
    count(2, 12, 10, 0);
    EXPECT_EVENTS(&s, 20 + 5 * 2);

    /* And then start with the time since the boot of the machine. */
    count(0, 1087, 150, 130);
    count(1, 1015, 110, 60);
    count(2, 16, 1000010, 1000000);
    EXPECT_EVENTS(&s, 10 + 4);

    for (int i = 0; i < N; i++) close(wr[i]);
    perfev_set_free(&s);
    INTP_EXPECT(!s.v && s.n == 0);
}

/* ---- opening ------------------------------------------------------------ */

static char root[] = "/tmp/intp-perfev-XXXXXX";

static struct {
    int calls;
    pid_t pid[8];
    int cpu;
    int fail_pid, fail_errno; /* the pair of this pid does not open */
    int arch_pid;             /* the one of this pid is of that family */
    int last_loads;
    int births; /* so many of the first calls see a thread start */
} opened;

/* IDs above the limit of the kernel, so that no thread of the host has them. */
#define A "2147480010"
#define B "2147480011"
#define C "2147480012"
#define A_ID 2147480010

static void put_threads(const char *list);

static int open_pair(pid_t pid, int cpu, int *fd_loads, int *fd_misses)
{
    if (opened.calls < 8) opened.pid[opened.calls] = pid;
    if (opened.calls < opened.births) {
        char list[32];

        snprintf(list, sizeof(list), A "\n%d\n", A_ID + 10 + opened.calls);
        put_threads(list);
    }
    opened.calls++;
    opened.cpu = cpu;
    *fd_loads = *fd_misses = -1;
    if (pid == opened.fail_pid) {
        errno = opened.fail_errno;
        return -1;
    }
    *fd_loads = open("/dev/null", O_RDONLY | O_CLOEXEC);
    *fd_misses = open("/dev/null", O_RDONLY | O_CLOEXEC);
    opened.last_loads = *fd_loads;
    return pid == opened.arch_pid ? PERFEV_LLC_ARCH : PERFEV_LLC_LL;
}

static int is_open(int fd)
{
    return fcntl(fd, F_GETFD) >= 0;
}

static void put_threads(const char *list)
{
    char p[64];

    snprintf(p, sizeof(p), "%s/cgroup.threads", root);

    FILE *f = fopen(p, "w");

    INTP_EXPECT(f != NULL);
    if (f) {
        fputs(list, f);
        fclose(f);
    }
}

static void test_open_threads(void)
{
    struct perfev_set loads = {0}, misses = {0};

    put_threads(A "\n" B "\n" C "\n");

    /* One pair per thread, on any CPU. */
    memset(&opened, 0, sizeof(opened));
    INTP_EXPECT_EQ(
        perfev_open_target(NULL, 0, root, open_pair, &loads, &misses),
        PERFEV_LLC_LL);
    INTP_EXPECT_EQ(opened.calls, 3);
    INTP_EXPECT_EQ(opened.pid[2], A_ID + 2);
    INTP_EXPECT_EQ(opened.cpu, -1);
    INTP_EXPECT_EQ(loads.n, 3);
    INTP_EXPECT_EQ(misses.n, 3);
    INTP_EXPECT(is_open(loads.v[2].fd) && is_open(misses.v[2].fd));

    int fd = misses.v[0].fd;

    perfev_set_free(&loads);
    perfev_set_free(&misses);
    INTP_EXPECT(!is_open(fd));

    /* A thread that ended leaves a free place. One of the pairs is of the
     * other family, and the loads are not wanted. */
    opened.fail_pid = A_ID + 1;
    opened.fail_errno = ESRCH;
    opened.arch_pid = A_ID + 2;
    INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, NULL, &misses),
                   PERFEV_LLC_ARCH);
    INTP_EXPECT_EQ(misses.n, 3);
    INTP_EXPECT_EQ(misses.v[1].fd, -1);
    INTP_EXPECT(is_open(misses.v[2].fd));
    INTP_EXPECT(opened.last_loads != misses.v[2].fd &&
                !is_open(opened.last_loads));
    perfev_set_free(&misses);

    /* Any other failure leaves nothing open, and says why. */
    opened.fail_pid = A_ID + 2;
    opened.fail_errno = EMFILE;
    INTP_EXPECT_EQ(
        perfev_open_target(NULL, 0, root, open_pair, &loads, &misses), -1);
    INTP_EXPECT_EQ(errno, EMFILE);
    INTP_EXPECT(!is_open(opened.last_loads));
    INTP_EXPECT(!loads.v && !misses.v);

    /* No thread is left. */
    put_threads(C "\n");
    opened.fail_errno = ESRCH;
    INTP_EXPECT_EQ(
        perfev_open_target(NULL, 0, root, open_pair, &loads, &misses), -1);
    INTP_EXPECT_EQ(errno, ESRCH);
    put_threads("");
    errno = 0;
    INTP_EXPECT_EQ(
        perfev_open_target(NULL, 0, root, open_pair, &loads, &misses), -1);
    INTP_EXPECT_EQ(errno, ESRCH);
}

/* Where the descriptors are few for the number of threads, the counters do
 * without clocks. */
static void test_open_clocks(void)
{
    struct perfev_set loads = {0}, misses = {0};
    struct rlimit before, few;
    char list[512];
    size_t len = 0;

    /* The kernel may not let the test have any. */
    int clock = perfev_open(PERF_TYPE_SOFTWARE, PERF_COUNT_SW_DUMMY, getpid(),
                            -1);
    bool allowed = clock >= 0;

    perfev_close(clock);
    for (int i = 0; i < 20; i++)
        len += (size_t)snprintf(list + len, sizeof(list) - len, "%d\n",
                                i ? A_ID + i : getpid());
    put_threads(list);
    INTP_EXPECT_EQ(getrlimit(RLIMIT_NOFILE, &before), 0);
    for (int scarce = 0; scarce < 2; scarce++) {
        few = before;
        few.rlim_cur = 20 * 8 - (rlim_t)scarce;
        INTP_EXPECT_EQ(setrlimit(RLIMIT_NOFILE, &few), 0);
        memset(&opened, 0, sizeof(opened));
        INTP_EXPECT_EQ(
            perfev_open_target(NULL, 0, root, open_pair, &loads, &misses),
            PERFEV_LLC_LL);
        INTP_EXPECT_EQ(misses.n, 20);
        for (int i = 0; i < misses.n; i++) {
            bool has = misses.v[i].tid == getpid() && allowed && !scarce;

            INTP_EXPECT(is_open(misses.v[i].fd));
            INTP_EXPECT((misses.v[i].clock_fd >= 0) == has);
            INTP_EXPECT_EQ(misses.v[i].clock_fd, loads.v[i].clock_fd);
            INTP_EXPECT(!has || is_open(misses.v[i].clock_fd));
        }
        clock = loads.v[0].clock_fd;
        perfev_set_free(&misses);
        INTP_EXPECT(clock < 0 || is_open(clock));
        perfev_set_free(&loads);
        INTP_EXPECT(clock < 0 || !is_open(clock));
    }
    INTP_EXPECT_EQ(setrlimit(RLIMIT_NOFILE, &before), 0);
}

/* The lowest number that is free: a file that stays open takes it. */
static int free_fd(void)
{
    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);

    close(fd);
    return fd;
}

/* A thread that starts while the pairs open may have been started before the
 * pair of its parent was there to count it. */
static void test_open_again(void)
{
    struct perfev_set loads = {0}, misses = {0};
    int first = free_fd();

    put_threads(A "\n");
    memset(&opened, 0, sizeof(opened));
    opened.births = 1;
    INTP_EXPECT_EQ(
        perfev_open_target(NULL, 0, root, open_pair, &loads, &misses),
        PERFEV_LLC_LL);
    INTP_EXPECT_EQ(opened.calls, 1 + 2);
    INTP_EXPECT_EQ(opened.pid[2], A_ID + 10);
    INTP_EXPECT_EQ(loads.n, 2);
    INTP_EXPECT_EQ(misses.n, 2);
    INTP_EXPECT(is_open(loads.v[1].fd) && is_open(misses.v[1].fd));
    perfev_set_free(&loads);
    perfev_set_free(&misses);
    INTP_EXPECT_EQ(free_fd(), first);

    /* One that always starts another: what is open in the end is kept. */
    put_threads(A "\n");
    memset(&opened, 0, sizeof(opened));
    opened.births = 1000;
    INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, NULL, &misses),
                   PERFEV_LLC_LL);
    INTP_EXPECT_EQ(opened.calls, 1 + 7 * 2);
    INTP_EXPECT_EQ(misses.n, 2);
    INTP_EXPECT(is_open(misses.v[0].fd) && is_open(misses.v[1].fd));
    perfev_set_free(&misses);
    INTP_EXPECT_EQ(free_fd(), first);
}

/* A pipe in the place of the only counter of the set: the test says what it
 * reads. */
static void replace_counter(struct perfev_set *s)
{
    int p[2];

    INTP_EXPECT_EQ(s->n, 1);
    INTP_EXPECT_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
    perfev_close(s->v[0].fd);
    perfev_close(s->v[0].clock_fd);
    s->v[0].fd = p[0];
    s->v[0].clock_fd = -1;
    wr[0] = p[1];
}

/* The CPU time of the cgroup; without the file it is unknown. */
static void put_cpu_time(double sec)
{
    char p[64];

    snprintf(p, sizeof(p), "%s/cpu.stat", root);
    if (sec < 0) {
        (void)unlink(p);
        return;
    }

    FILE *f = fopen(p, "w");

    INTP_EXPECT(f != NULL);
    if (f) {
        fprintf(f, "usage_usec %.0f\nuser_usec 0\n", sec * 1e6);
        fclose(f);
    }
}

/* The thread `tid` of the target has a counter that has seen `seen` seconds of
 * the time that the cgroup used. */
static void open_one(struct perfev_set *s, pid_t tid, double seen, double used)
{
    char list[32];

    snprintf(list, sizeof(list), "%d\n", (int)tid);
    put_threads(list);
    put_cpu_time(used);
    memset(&opened, 0, sizeof(opened));
    INTP_EXPECT_EQ(perfev_open_target(NULL, 0, root, open_pair, NULL, s),
                   PERFEV_LLC_LL);
    replace_counter(s);
    count(0, 0, (uint64_t)(seen * 1e9), (uint64_t)(seen * 1e9));
    INTP_EXPECT_EQ(perfev_set_start(s), 0);
}

static bool outdated(struct perfev_set *s, double seen, double used)
{
    put_cpu_time(used);
    count(0, 0, (uint64_t)(seen * 1e9), (uint64_t)(seen * 1e9));
    (void)events(s);
    return perfev_set_outdated(s);
}

static void close_one(struct perfev_set *s)
{
    close(wr[0]);
    perfev_set_free(s);
}

/* The threads of the target have ended, and others have come. */
static void test_threads_ended(void)
{
    struct perfev_set s = {0};
    pid_t gone = fork();
    char list[32];

    /* Nobody collects its exit status before the end. */
    if (gone == 0) _exit(0);
    INTP_EXPECT(gone > 0);
    INTP_EXPECT_EQ(
        waitid(P_PID, (id_t)gone, &(siginfo_t){0}, WEXITED | WNOWAIT), 0);

    /* No other has come, whatever used the CPU. */
    open_one(&s, gone, 1, 100);
    put_threads("");
    INTP_EXPECT(!outdated(&s, 1, 101));
    /* One has, and the counter does not see it. */
    snprintf(list, sizeof(list), "%d\n", (int)getpid());
    put_threads(list);
    INTP_EXPECT(outdated(&s, 1, 102));
    close_one(&s);

    /* The first one started it, so that the counter does. */
    open_one(&s, gone, 1, 100);
    put_threads(list);
    INTP_EXPECT(!outdated(&s, 2, 101));
    INTP_EXPECT(!outdated(&s, 2.95, 102));
    /* Another one comes after half the time. */
    INTP_EXPECT(outdated(&s, 3.45, 103));
    close_one(&s);

    /* The interval is so short that the kernel has not brought the time
     * up to date in each of them. */
    open_one(&s, gone, 1, 100);
    put_threads(list);
    INTP_EXPECT(!outdated(&s, 1.002, 100));
    INTP_EXPECT(!outdated(&s, 1.004, 100.004));
    INTP_EXPECT(!outdated(&s, 1.004, 100.014));
    INTP_EXPECT(outdated(&s, 1.004, 100.034));
    close_one(&s);

    /* The time is unknown. */
    open_one(&s, gone, 1, -1);
    put_threads(list);
    INTP_EXPECT(outdated(&s, 2, -1));
    close_one(&s);

    INTP_EXPECT(waitpid(gone, NULL, 0) == gone);
    open_one(&s, gone, 1, 100);
    put_threads(list);
    INTP_EXPECT(outdated(&s, 1, 101));
    close_one(&s);

    /* The first one is still there. */
    open_one(&s, getpid(), 1, 100);
    INTP_EXPECT(!outdated(&s, 1, 101));
    close_one(&s);
    put_cpu_time(-1);
}

/* The loads and the misses of each CPU are read one right after the other. */
static void test_pair(void)
{
    struct perfev_set loads, misses;
    double l = 0, m = 0;

    INTP_EXPECT_EQ(perfev_set_alloc(&loads, 2), 0);
    INTP_EXPECT_EQ(perfev_set_alloc(&misses, 2), 0);
    for (int i = 0; i < 4; i++) {
        int p[2];

        INTP_EXPECT_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
        (i % 2 ? &misses : &loads)->v[i / 2].fd = p[0];
        wr[i] = p[1];
        count(i, 0, 0, 0);
    }
    INTP_EXPECT_EQ(perfev_pair_start(&loads, &misses), 0);
    count(0, 100, 10, 10);
    count(1, 40, 10, 10);
    count(2, 100, 10, 5);
    count(3, 10, 10, 10);
    INTP_EXPECT_EQ(perfev_pair_read(&loads, &misses, &l, &m), 0);
    INTP_EXPECT(fabs(l - 300) < 1e-6);
    INTP_EXPECT(fabs(m - 50) < 1e-6);
    INTP_EXPECT(loads.v[0].now_at.raw <= misses.v[0].now_from.raw);
    INTP_EXPECT(misses.v[0].now_at.raw <= loads.v[1].now_from.raw);
    INTP_EXPECT(loads.v[1].now_at.raw <= misses.v[1].now_from.raw);
    count(0, 200, 20, 20);
    count(1, 80, 20, 20);
    count(2, 200, 20, 10); /* and nothing from the last one */
    INTP_EXPECT_EQ(perfev_pair_read(&loads, &misses, &l, &m), -1);
    for (int i = 0; i < 4; i++) close(wr[i]);
    perfev_set_free(&loads);
    perfev_set_free(&misses);
}

/* The counters of a cgroup, each with a clock of the time that the cgroup was
 * on its CPU. The clocks have the pipes from N on. */
static void clocked(double want, struct perfev_set *clocks,
                    struct perfev_set *s)
{
    double v = -1;

    if (perfev_clocked_read(clocks, s, 0, &v) != 0)
        v = -1;
    else {
        perfev_set_advance(clocks);
        perfev_set_advance(s);
    }
    if (!(fabs(v - want) < 1e-6))
        INTP_FAIL_("reads %g, not %g", v, want);
}

static void test_clocked(void)
{
    const uint64_t boot = 1000000000000;
    struct perfev_set clocks, s;

    INTP_EXPECT_EQ(perfev_set_alloc(&clocks, N), 0);
    INTP_EXPECT_EQ(perfev_set_alloc(&s, N), 0);
    for (int i = 0; i < 2 * N; i++) {
        int p[2];

        INTP_EXPECT_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
        (i < N ? &s : &clocks)->v[i % N].fd = p[0];
        wr[i] = p[1];
        count(i, 0, 0, 0);
    }
    INTP_EXPECT_EQ(perfev_pair_start(&clocks, &s), 0);

    /* The whole time on the PMU, half of it, and a CPU that the cgroup has
     * left, where the kernel goes on with the time of the counter. */
    count(0, 10, 100, 100);
    count(1, 10, 100, 50);
    count(2, 0, 100, 0);
    count(N, 100, 0, 0);
    count(N + 1, 100, 0, 0);
    count(N + 2, 0, 0, 0);
    clocked(10 + 20, &clocks, &s);

    /* It ran there, and the counter had no turn: as many events as in the
     * time of the others. */
    count(0, 20, 200, 200);
    count(1, 15, 200, 100);
    count(2, 0, 200, 0);
    count(N, 200, 0, 0);
    count(N + 1, 200, 0, 0);
    count(N + 2, 100, 0, 0);
    clocked((10 + 10) * 1.5, &clocks, &s);

    /* The time of the second one began long before the sample. */
    count(0, 30, 300, 300);
    count(1, 25, 200 + boot, 150);
    count(2, 0, 200, 0);
    count(N, 300, 0, 0);
    count(N + 1, 300, 0, 0);
    count(N + 2, 100, 0, 0);
    clocked(10 + 20, &clocks, &s);

    /* The third one counts while its times stand still, and then they start
     * with the time since the boot of the machine. */
    count(0, 35, 400, 350);
    count(1, 25, 200 + boot, 150);
    count(2, 3, 200, 0);
    count(N, 400, 0, 0);
    count(N + 1, 300, 0, 0);
    count(N + 2, 200, 0, 0);
    clocked((5 + 3) * 2, &clocks, &s);
    count(0, 45, 500, 450);
    count(1, 25, 200 + boot, 150);
    count(2, 7, 300 + boot, 100 + boot);
    count(N, 500, 0, 0);
    count(N + 1, 300, 0, 0);
    count(N + 2, 300, 0, 0);
    clocked(10 + 4, &clocks, &s);

    /* No turn for any of them is not a 0. Nothing ran is one. */
    count(0, 45, 600, 450);
    count(1, 25, 200 + boot, 150);
    count(2, 7, 300 + boot, 100 + boot);
    count(N, 600, 0, 0);
    count(N + 1, 300, 0, 0);
    count(N + 2, 300, 0, 0);
    clocked(-1, &clocks, &s);
    count(0, 55, 700, 550);
    count(1, 25, 200 + boot, 150);
    count(2, 7, 300 + boot, 100 + boot);
    count(N, 700, 0, 0);
    count(N + 1, 300, 0, 0);
    count(N + 2, 300, 0, 0);
    clocked(20, &clocks, &s);
    count(0, 55, 900, 550);
    count(1, 25, 400 + boot, 150);
    count(2, 7, 500 + boot, 100 + boot);
    count(N, 700, 0, 0);
    count(N + 1, 300, 0, 0);
    count(N + 2, 300, 0, 0);
    clocked(0, &clocks, &s);

    /* There is no value without one of the clocks. */
    count(0, 65, 1000, 650);
    count(1, 25, 400 + boot, 150);
    count(2, 7, 500 + boot, 100 + boot);
    count(N, 800, 0, 0);
    count(N + 1, 300, 0, 0);
    clocked(-1, &clocks, &s);
    for (int i = 0; i < 2 * N; i++)
        close(wr[i]);
    perfev_set_free(&clocks);
    perfev_set_free(&s);
}

/* intp lost its CPU for a second before it read the second counter for the
 * baseline: its events are those of a shorter time. */
static void test_interval(void)
{
    struct perfev_set s;
    double v = 0;

    INTP_EXPECT_EQ(perfev_set_alloc(&s, 2), 0);
    for (int i = 0; i < 2; i++) {
        int p[2];

        INTP_EXPECT_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
        s.v[i].fd = p[0];
        wr[i] = p[1];
        count(i, 0, 0, 0);
    }
    INTP_EXPECT_EQ(perfev_set_start(&s), 0);
    s.v[0].base_from.raw -= 3000;
    s.v[1].base_from.raw -= 2000;
    count(0, 600, 10, 10);
    count(1, 400, 10, 10);
    INTP_EXPECT_EQ(perfev_set_read(&s, 3000, &v), 0);
    INTP_EXPECT(fabs(v - 1200) < 12);
    count(0, 600, 10, 10);
    count(1, 400, 10, 10);
    INTP_EXPECT_EQ(perfev_set_read(&s, 0, &v), 0);
    INTP_EXPECT(fabs(v - 1000) < 1e-6);
    /* The first one had no turn: as many events as the second one. */
    count(0, 0, 3000, 0);
    count(1, 400, 2000, 2000);
    INTP_EXPECT_EQ(perfev_set_read(&s, 3000, &v), 0);
    INTP_EXPECT(fabs(v - 1200) < 12);
    close(wr[0]);
    close(wr[1]);
    perfev_set_free(&s);
}

/* For how long the time of a counter stood still, at least. */
static void test_stood(void)
{
    const uint64_t hour = 3600000000000;
    struct perfev_set s;

    INTP_EXPECT_EQ(perfev_set_alloc(&s, 1), 0);
    replace_counter(&s);
    count(0, 0, 0, 0);
    INTP_EXPECT_EQ(perfev_set_start(&s), 0);
    INTP_EXPECT(s.v[0].stood == 0);
    count(0, 0, hour, hour);
    (void)events(&s);
    nanosleep(&(struct timespec){.tv_nsec = 30000000}, NULL);
    count(0, 0, hour, hour);
    INTP_EXPECT_EQ(perfev_set_read(&s, 0, &(double){0}), 0);
    /* Less by the raw clock while the other one is made faster. */
    INTP_EXPECT(s.v[0].stood >= 0.025 && s.v[0].stood < 3600);
    perfev_set_advance(&s);
    count(0, 0, 2 * hour, 2 * hour);
    INTP_EXPECT_EQ(perfev_set_read(&s, 0, &(double){0}), 0);
    INTP_EXPECT(s.v[0].stood <= 0);
    perfev_set_advance(&s);

    /* One of the clocks was an hour faster, and the counter goes by the
     * other. */
    for (int i = 0; i < 2; i++) {
        struct perfev_time *at = &s.v[0].base_at;
        double *faster = i ? &at->raw : &at->mono;

        *faster -= 3600;
        count(0, 0, 2 * hour, 2 * hour);
        INTP_EXPECT_EQ(perfev_set_read(&s, 0, &(double){0}), 0);
        INTP_EXPECT(s.v[0].stood < 3600);
        *faster += 3600;
    }
    close(wr[0]);
    perfev_set_free(&s);
}

/* A child ended while its counter waited for a turn on the PMU. The time that
 * it had been waiting is not in that of the counter. */
static void test_clock(void)
{
    struct perfev_set s;
    int p[2];

    INTP_EXPECT_EQ(perfev_set_alloc(&s, 1), 0);
    replace_counter(&s);
    INTP_EXPECT_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
    s.v[0].clock_fd = p[0];
    wr[1] = p[1];
    count(0, 0, 0, 0);
    count(1, 0, 10, 10);
    INTP_EXPECT_EQ(perfev_set_start(&s), 0);
    count(0, 100, 50, 50);
    count(1, 0, 110, 110);
    EXPECT_EVENTS(&s, 200);
    /* It does not wait. */
    count(0, 200, 150, 150);
    count(1, 0, 210, 210);
    EXPECT_EVENTS(&s, 100);
    /* There is no reading without the clock. */
    count(0, 300, 250, 250);
    EXPECT_EVENTS(&s, -1);
    close(wr[0]);
    close(wr[1]);
    perfev_set_free(&s);
}

static void put_online(const char *list)
{
    char p[96];

    snprintf(p, sizeof(p), "%s/sys/devices/system/cpu/online", root);

    FILE *f = fopen(p, "w");

    INTP_EXPECT(f != NULL);
    if (f) {
        fputs(list, f);
        fclose(f);
    }
}

/* A counter whose readings are what the test writes to wr[0]. */
static void read_from_test(struct perfev_counter *c)
{
    int p[2];

    INTP_EXPECT_EQ(pipe2(p, O_NONBLOCK | O_CLOEXEC), 0);
    perfev_close(c->fd);
    c->fd = p[0];
    wr[0] = p[1];
}

/* A counter for each CPU: the kernel removes that of a CPU that goes offline,
 * and does not put it back. */
static void test_cpus_changed(void)
{
    static const char *const dirs[] = {
        "/sys",
        "/sys/devices",
        "/sys/devices/system",
        "/sys/devices/system/cpu",
    };
    struct perfev_set s = {0};
    char p[96];

    for (int i = 0; i < 4; i++) {
        snprintf(p, sizeof(p), "%s%s", root, dirs[i]);
        INTP_EXPECT_EQ(mkdir(p, 0755), 0);
    }
    procutil_set_root(root);
    put_online("1,3\n");

    for (int whole = 0; whole < 2; whole++) {
        memset(&opened, 0, sizeof(opened));
        INTP_EXPECT_EQ(perfev_open_cpus(whole ? -1 : 7, open_pair, NULL, &s),
                       PERFEV_LLC_LL);
        INTP_EXPECT_EQ(s.n, 2);
        INTP_EXPECT_EQ(opened.cpu, 3);
        INTP_EXPECT(!perfev_set_outdated(&s));
        put_online("1\n");
        INTP_EXPECT(perfev_set_outdated(&s));
        put_online("1,3-4\n");
        INTP_EXPECT(perfev_set_outdated(&s));
        put_online("1,3\n");
        INTP_EXPECT(!perfev_set_outdated(&s));

        /* The machine was suspended. */
        s.slept -= 2;
        INTP_EXPECT(perfev_set_outdated(&s));
        s.slept += 2;

        /* It was offline for a part of an interval of 10 s. The time
         * of a cgroup also stands still where the cgroup does not
         * run. */
        s.v[1].now_at = (struct perfev_time){10, 10};
        s.v[1].stood = 0.01;
        INTP_EXPECT(!perfev_set_outdated(&s));
        s.v[1].stood = 0.05;
        INTP_EXPECT(perfev_set_outdated(&s) == (whole != 0));
        /* It is there, and its time only fell behind: the kernel stops it for
         * a moment at each change between cgroups that a program counts. */
        read_from_test(&s.v[1]);
        s.v[1].now.enabled = 5;
        count(0, 0, 6, 6);
        INTP_EXPECT(!perfev_set_outdated(&s));
        count(0, 0, 5, 5);
        if (whole) INTP_EXPECT(perfev_set_outdated(&s));
        /* It goes on, but did not count, as on some kernels. */
        count(0, 0, 6, 6);
        s.stops_count = true;
        INTP_EXPECT(perfev_set_outdated(&s) == (whole != 0));
        s.stops_count = false;
        close(wr[0]);
        s.v[1].stood = 0;

        /* The memory counters of AMD can start over. */
        s.v[1].base.value = 7;
        INTP_EXPECT(perfev_set_outdated(&s) == (whole != 0));
        perfev_set_free(&s);
    }

    /* Nobody knows which CPUs there are. */
    snprintf(p, sizeof(p), "%s/sys/devices/system/cpu/online", root);
    INTP_EXPECT_EQ(unlink(p), 0);
    INTP_EXPECT_EQ(perfev_set_alloc(&s, 1), 0);
    perfev_set_watch_cpus(&s, true);
    INTP_EXPECT(!perfev_set_outdated(&s));
    perfev_set_free(&s);

    procutil_set_root("");
    for (int i = 3; i >= 0; i--) {
        snprintf(p, sizeof(p), "%s%s", root, dirs[i]);
        INTP_EXPECT_EQ(rmdir(p), 0);
    }
}

static void test_open_system(void)
{
    struct perfev_set loads = {0}, misses = {0};
    int *cpus, n = perfev_online_cpus(&cpus);

    memset(&opened, 0, sizeof(opened));
    INTP_EXPECT_EQ(
        perfev_open_target(NULL, 0, NULL, open_pair, &loads, &misses),
        PERFEV_LLC_LL);
    INTP_EXPECT_EQ(opened.calls, n);
    INTP_EXPECT_EQ(opened.pid[0], -1);
    INTP_EXPECT_EQ(opened.cpu, cpus[n - 1]);
    INTP_EXPECT_EQ(misses.n, n);
    perfev_set_free(&loads);
    perfev_set_free(&misses);
    free(cpus);

    /* No CPU may be counted. */
    opened.fail_pid = -1;
    opened.fail_errno = EACCES;
    INTP_EXPECT_EQ(
        perfev_open_target(NULL, 0, NULL, open_pair, &loads, &misses), -1);
    INTP_EXPECT_EQ(errno, EACCES);
}

int main(void)
{
    INTP_TEST_BEGIN("test-perfev-set");

    if (!mkdtemp(root)) {
        INTP_EXPECT(0 && "mkdtemp failed");
        return INTP_TEST_END();
    }
    test_read();
    test_pair();
    test_clocked();
    test_interval();
    test_open_threads();
    test_open_clocks();
    test_open_again();
    test_threads_ended();
    test_clock();
    test_stood();
    test_cpus_changed();
    test_open_system();

    char p[64];

    snprintf(p, sizeof(p), "%s/cgroup.threads", root);
    (void)unlink(p);
    (void)rmdir(root);
    return INTP_TEST_END();
}
