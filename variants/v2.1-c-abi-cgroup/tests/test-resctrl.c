/*
 * test-resctrl.c -- mbw and llcocc from the monitoring groups that intp makes
 * for its target, in a resctrl filesystem of the test.
 *
 * mkdir(), rmdir() and fopen() are those of the test, and do what the kernel
 * does there: a monitoring group comes with its files, and goes with them, and
 * a thread that is written to the tasks of a group leaves the one that it was
 * in. Nothing takes it out of the list of its control group. What a file
 * "x.next" has is in "x" once that has been read. The CPU is one of AMD.
 */

#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "backend.h"
#include "detect.h"
#include "fake-files.h"
#include "intp-test.h"
#include "resctrl.h"

#define CGROUP_THREADS "/sys/fs/cgroup/x/cgroup.threads"
#define NEXT_THREADS "/sys/fs/cgroup/x/y/cgroup.threads"
#define MBM "mbm_total_bytes"
#define OCCUPANCY "llc_occupancy"

/* ---- the kernel --------------------------------------------------------- */

#define MAX_CACHES 40
#define FIRST_SHORT_LIVED 1000000

static struct {
    int caches;
    const char *count[MAX_CACHES]; /* of a new group, in each cache */
    const char *tasks;   /* what the tasks of a new group are a link to */
    int lock;            /* a descriptor that is closed once someone waits */
    int short_lived;     /* so many times the cgroup has a new thread, which
                          * ends before it can join a group */
    const char *threads; /* of the cgroup after that */
    const char *born_in; /* the tasks that such a thread is in, until the
                          * next cgroup is listed */
    const char *ended;   /* another thread that can join none */
    const char *moved;   /* one that has just got a control group */
    const char *busy;    /* a control group that gets no other group yet */
    const char *reads;   /* when this file is opened, ... */
    const char *removed; /* ... another program has removed this group */
    const char *ends;    /* once this file is read, its process has ended,
                          * ... */
    const char *thread;  /* ... or only this thread of it */
    double now;
    double look;      /* how long the next look at the cgroup takes */
    const char *slow; /* to read this file takes a second */
    int daemon; /* at each look at the group there is a new process without
                 * a parent, and this is the last one */
} fake;

static void put_thread(int pid, int tid, unsigned long long start);

static bool is_group(const char *path)
{
    const char *name = strstr(path, "/mon_groups/");

    if (!name || strncmp(path, root, strlen(root)) != 0) return false;
    name += strlen("/mon_groups/");
    name += strcspn(name, "/");
    return strcmp(name, "") == 0 || strcmp(name, "/") == 0;
}

int mkdir(const char *path, mode_t mode)
{
    static const char *const events[] = {MBM, OCCUPANCY};
    char group[256], p[512], link[512];

    if (fake.busy && is_group(path) && strstr(path, fake.busy)) {
        errno = EBUSY;
        return -1;
    }

    int rc = mkdirat(AT_FDCWD, path, mode);

    if (rc != 0 || !is_group(path)) return rc;
    snprintf(group, sizeof(group), "%s", path + strlen(root));
    for (int i = 0; i < 2 * fake.caches; i++) {
        snprintf(p, sizeof(p), "%.128s/mon_data/mon_L3_%02d/%s", group, i / 2,
                 events[i % 2]);
        put(p, "%s\n", fake.count[i / 2]);
    }
    snprintf(p, sizeof(p), "%.128s/tasks", group);
    put(p, "%s", "");
    if (fake.tasks) {
        snprintf(link, sizeof(link), "%s", in_root(p));
        INTP_EXPECT(unlink(link) == 0 &&
                    symlink(in_root(fake.tasks), link) == 0);
    }
    return 0;
}

int rmdir(const char *path)
{
    if (is_group(path)) empty_dir(path);
    return unlinkat(AT_FDCWD, path, AT_REMOVEDIR);
}

static FILE *open_file(const char *path, const char *mode)
{
    int flags = *mode == 'r'   ? O_RDONLY
                : *mode == 'w' ? O_WRONLY | O_CREAT | O_TRUNC
                               : O_WRONLY | O_CREAT | O_APPEND;
    int fd = open(path, flags | O_CLOEXEC, 0644);

    return fd < 0 ? NULL : fdopen(fd, mode);
}

/* Take a thread out of the tasks of a group, unless the test has something
 * else in their place. */
static void remove_id(const char *tasks, const char *id)
{
    char ids[64][16];
    struct stat sb;
    int n = 0;

    if (lstat(tasks, &sb) != 0 || !S_ISREG(sb.st_mode)) return;

    FILE *f = open_file(tasks, "r");

    while (f && n < 64 && fgets(ids[n], sizeof(ids[n]), f)) n++;
    fclose(f);
    f = open_file(tasks, "w");
    for (int i = 0; i < n; i++)
        if (strcmp(ids[i], id) != 0) fputs(ids[i], f);
    fclose(f);
}

#ifdef __GLIBC__
#define WRITE_FAILS 0
#else
#define WRITE_FAILS -1 /* musl takes 0 for a short write, and no error */
#endif

static ssize_t write_tasks(void *path, const char *buf, size_t size)
{
    static const char *const tasks[] = {
        "/sys/fs/resctrl/mon_groups/*/tasks",
        "/sys/fs/resctrl/*/mon_groups/*/tasks",
    };
    glob_t g = {0};
    char id[16];

    snprintf(id, sizeof(id), "%.*s", (int)size, buf);
    if (atoi(id) / FIRST_SHORT_LIVED == 1 ||
        (fake.ended && strcmp(id, fake.ended) == 0)) {
        errno = ESRCH;
        return WRITE_FAILS;
    }
    if (fake.moved && strcmp(id, fake.moved) == 0) {
        fake.moved = NULL;
        put("/sys/fs/resctrl/web/tasks", "%s", id);
        errno = EINVAL;
        return WRITE_FAILS;
    }
    for (int i = 0; i < 2; i++)
        glob(in_root(tasks[i]), i ? GLOB_APPEND : 0, NULL, &g);
    for (size_t i = 0; i < g.gl_pathc; i++) remove_id(g.gl_pathv[i], id);
    globfree(&g);

    FILE *f = open_file(path, "a");

    fputs(id, f);
    fclose(f);
    return (ssize_t)size;
}

static int close_tasks(void *path)
{
    free(path);
    return 0;
}

static void put_next(const char *path, FILE *now)
{
    char next[600], line[64];

    snprintf(next, sizeof(next), "%s.next", path);

    FILE *from = open_file(next, "r");

    if (!from) return;
    (void)ungetc(getc(now), now); /* it has read all of it by now */

    FILE *to = open_file(path, "w");

    while (fgets(line, sizeof(line), from)) fputs(line, to);
    fclose(to);
    fclose(from);
    INTP_EXPECT(unlink(next) == 0);
}

static void put_threads(void)
{
    if (fake.short_lived > 0) {
        int tid = FIRST_SHORT_LIVED + fake.short_lived--;

        put(CGROUP_THREADS, "100\n102\n%d\n", tid);
        if (fake.born_in) put(fake.born_in, "100\n102\n103\n%d\n", tid);
    } else {
        put(CGROUP_THREADS, "%s", fake.threads);
        fake.threads = NULL;
    }
}

FILE *fopen(const char *path, const char *mode)
{
    const cookie_io_functions_t tasks = {.write = write_tasks,
                                         .close = close_tasks};

    if (fake.threads && *mode == 'r' && strstr(path, CGROUP_THREADS))
        put_threads();
    if (fake.born_in && *mode == 'r' && strstr(path, NEXT_THREADS))
        put(fake.born_in, "100\n102\n103\n");
    if (strstr(path, CGROUP_THREADS)) {
        fake.now += fake.look;
        fake.look = 0;
    }
    if (fake.slow && *mode == 'r' && strstr(path, fake.slow)) fake.now += 1;
    if (fake.daemon && *mode == 'r' && strstr(path, "_ns") &&
        strstr(path, "/tasks")) {
        FILE *in = open_file(path, "a");

        fake.daemon++;
        put_thread(fake.daemon, fake.daemon, 5);
        fprintf(in, "%d\n", fake.daemon);
        fclose(in);
    }
    if (fake.reads && *mode == 'r' && strstr(path, fake.reads)) {
        fake.reads = NULL;
        INTP_EXPECT(rmdir(in_root(fake.removed)) == 0);
    }
    if (strcmp(path, "/proc/cpuinfo") == 0)
        path = in_root(path); /* detect.c does not know of the root */

    FILE *f = open_file(path, mode);

    if (fake.ends && *mode == 'r' && strstr(path, fake.ends)) {
        char process[256];

        snprintf(process, sizeof(process), "%.*s",
                 (int)(strstr(path, "/task/") - path), path);
        fake.ends = NULL;
        remove_tree(fake.thread ? in_root(fake.thread) : process);
        fake.thread = NULL;
    }
    if (f && *mode == 'r') put_next(path, f);
    if (!f || *mode != 'a') return f;
    fclose(f);
    return fopencookie(strdup(path), mode, tasks);
}

int clock_gettime(clockid_t clock, struct timespec *now)
{
    if (clock != CLOCK_MONOTONIC)
        return (int)syscall(SYS_clock_gettime, clock, now);
    now->tv_sec = (time_t)fake.now;
    now->tv_nsec = (long)((fake.now - (double)now->tv_sec) * 1e9);
    return 0;
}

int nanosleep(const struct timespec *time, struct timespec *left)
{
    (void)time;
    (void)left;
    if (fake.lock > 0) close(fake.lock);
    fake.lock = 0;
    return 0;
}

/* ---- the files ---------------------------------------------------------- */

/* A file of the group that intp has in a control group. */
static const char *in_group(const char *ctrl, const char *file)
{
    static char p[128];
    struct stat ns;

    INTP_EXPECT(stat(in_root("/proc/self/ns/pid"), &ns) == 0);
    snprintf(p, sizeof(p),
             "/sys/fs/resctrl/%s/mon_groups/intp_v2_rdt_%d_ns%lu/%s", ctrl,
             (int)getpid(), (unsigned long)ns.st_ino, file);
    return p;
}

static void put_l3(const char *ctrl, int cache, const char *event,
                   const char *count)
{
    char p[64];

    snprintf(p, sizeof(p), "mon_data/mon_L3_%02d/%s", cache, event);
    put(in_group(ctrl, p), "%s\n", count);
}

static void put_host_l3(const char *ctrl, int cache, const char *event,
                        const char *count)
{
    char p[128];

    snprintf(p, sizeof(p), "/sys/fs/resctrl/%s/mon_data/mon_L3_%02d/%s", ctrl,
             cache, event);
    put(p, "%s\n", count);
}

static bool is_there(const char *path)
{
    return access(in_root(path), F_OK) == 0;
}

static const char *content(const char *path)
{
    static char text[256];
    FILE *f = fopen(in_root(path), "r");
    size_t n;

    if (!f) return "(no file)";
    n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n] = '\0';
    return text;
}

/* An L3 cache of 1000 bytes, and memory that gives 1000 bytes/s. */
static void put_resctrl(int caches)
{
    memset(&fake, 0, sizeof(fake));
    fake.caches = caches;
    for (int i = 0; i < caches; i++) fake.count[i] = "0";
    target.mem_bw_max_bps_override = 1000;
    target.llc_size_bytes_override = 1000;
    target.cgroup_path = "/sys/fs/cgroup/x";
    intp_target_set(&target);
    put(CGROUP_THREADS, "100\n");
    put("/sys/fs/resctrl/info/L3_MON/num_rmids", "64\n");
    put("/proc/self/ns/pid", "%s", "");
    put("/sys/fs/resctrl/tasks", "%s", "");
    put("/sys/fs/resctrl/mon_groups/other/tasks", "7\n");
}

static void put_control_group(const char *name, const char *tasks)
{
    char p[128];

    snprintf(p, sizeof(p), "/sys/fs/resctrl/%s/tasks", name);
    put(p, "%s", tasks);
    snprintf(p, sizeof(p), "/sys/fs/resctrl/%s/mon_groups", name);
    INTP_EXPECT(mkdir(in_root(p), 0755) == 0);
}

/* What is on standard error since listen_to_intp(). It goes on from there. */
static int standard_error;
static FILE *said;

static void listen_to_intp(void)
{
    standard_error = dup(STDERR_FILENO);
    said = tmpfile();
    INTP_EXPECT(said && dup2(fileno(said), STDERR_FILENO) >= 0);
}

static const char *heard(void)
{
    static char text[1024];
    size_t n = 0;

    if (said) {
        rewind(said);
        n = fread(text, 1, sizeof(text) - 1, said);
        fclose(said);
    }
    text[n] = '\0';
    (void)dup2(standard_error, STDERR_FILENO);
    close(standard_error);
    fputs(text, stderr);
    return text;
}

/* As another program does it: until the descriptor is closed. */
static int lock_dir(const char *path)
{
    int fd = open(in_root(path), O_RDONLY | O_DIRECTORY);

    INTP_EXPECT(fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0);
    return fd;
}

static void take_resctrl(void)
{
    remove_tree(in_root("/sys/fs/resctrl"));
    memset(&target, 0, sizeof(target));
    intp_target_set(&target);
}

static void expect_init_fails(int err)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    errno = 0;
    INTP_EXPECT(b->init() < 0);
    INTP_EXPECT_EQ(errno, err);
}

/* ---- one group ---------------------------------------------------------- */

static void test_mbw_group(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    /* As many L3 caches as two sockets of an EPYC may have. */
    put_resctrl(40);
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n");
    for (int i = 0; i < 40; i++) put_l3(".", i, MBM, "2");
    EXPECT_SAMPLE(b, 1, 8);

    /* A reading of one of them fails. */
    put_l3(".", 39, MBM, "Error");
    EXPECT_SAMPLE(b, 1, UNREAD);
    put_l3(".", 39, MBM, "22");
    EXPECT_SAMPLE(b, 2, 1);

    /* A thread that is not in the group for a while. */
    put(CGROUP_THREADS, "100\n101\n");
    block(in_group(".", "tasks"));
    put_l3(".", 0, MBM, "102");
    EXPECT_SAMPLE(b, 1, REBASED);
    put(in_group(".", "tasks"), "100\n");
    put_l3(".", 0, MBM, "112");
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n101\n");
    block(in_group(".", "tasks"));
    put_l3(".", 0, MBM, "Error");
    EXPECT_SAMPLE(b, 1, UNREAD);
    put(in_group(".", "tasks"), "100\n101\n");
    put_l3(".", 0, MBM, "202");
    EXPECT_SAMPLE(b, 2, REBASED);
    put_l3(".", 0, MBM, "232");
    EXPECT_SAMPLE(b, 1, 3);

    /* The CPUs of a socket went offline, and its cache with them. The
     * others counted more than that one had. */
    remove_tree(in_root(in_group(".", "mon_data/mon_L3_01")));
    put_l3(".", 0, MBM, "8232");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_l3(".", 0, MBM, "8242");
    EXPECT_SAMPLE(b, 1, 1);

    /* They are back, and it counts from 0 again. */
    put_l3(".", 1, MBM, "20");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_l3(".", 1, MBM, "40");
    EXPECT_SAMPLE(b, 1, 2);
    b->cleanup();
    INTP_EXPECT(!is_there(in_group(".", "")));
    INTP_EXPECT(is_there("/sys/fs/resctrl/mon_groups/other"));
    take_resctrl();
}

/* Some CPUs (AMD) have no count for a cache where the target does not run. */
static void test_mbw_unused_cache(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    /* It sleeps until after the start. */
    put_resctrl(2);
    fake.count[0] = "Unavailable";
    fake.count[1] = "Unavailable";
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    put_l3(".", 0, MBM, "1000");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_l3(".", 0, MBM, "1050");
    EXPECT_SAMPLE(b, 1, 5);

    /* It moves to the other cache. The CPU has no count there the first
     * time that it is asked, though it counts already. */
    put_l3(".", 0, MBM, "1060");
    put_l3(".", 1, MBM ".next", "30");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_l3(".", 1, MBM, "130");
    EXPECT_SAMPLE(b, 1, 10);

    /* The first one has none any more: what it had counted since the last
     * sample is lost, but not what the target does now. */
    put_l3(".", 0, MBM, "Unavailable");
    put_l3(".", 1, MBM, "150");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_l3(".", 1, MBM, "180");
    EXPECT_SAMPLE(b, 1, 3);

    /* It comes back. The kernel takes that for an overflow, or it had
     * missed a part of the time. */
    put_l3(".", 0, MBM, "17592178699059");
    put_l3(".", 1, MBM, "190");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_l3(".", 0, MBM, "17592178699069");
    EXPECT_SAMPLE(b, 1, 1);

    /* It went and came back between two samples. */
    put_l3(".", 0, MBM, "Unavailable");
    put_l3(".", 0, MBM ".next", "17592178699089");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, 0);

    /* More groups than counters: nobody counts what it does. */
    put_l3(".", 0, MBM, "Unassigned");
    EXPECT_SAMPLE(b, 1, UNREAD);
    EXPECT_SAMPLE(b, 1, UNREAD);
    put_l3(".", 0, MBM, "17592178699099");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();

    fake.count[1] = "Error";
    expect_init_fails(ENODATA);
    fake.count[1] = "Unassigned";
    expect_init_fails(ENOSPC);
    INTP_EXPECT(!is_there(in_group(".", "")));
    take_resctrl();
}

/* The counters are read after a look at the threads, which takes longer at one
 * sample than at another. The time of a sample is from start to start. */
static void test_mbw_slow_look(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    put_resctrl(1);
    INTP_EXPECT_EQ(b->init(), 0);
    put_l3(".", 0, MBM, "100");
    EXPECT_SAMPLE(b, 1, 10);
    fake.look = 1;
    put_l3(".", 0, MBM, "300");
    EXPECT_SAMPLE(b, 1, 10);
    put_l3(".", 0, MBM, "400");
    EXPECT_SAMPLE(b, 2, 10);

    /* The same after a sample without a value. */
    put(CGROUP_THREADS, "100\n101\n");
    fake.look = 3;
    put_l3(".", 0, MBM, "800");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_l3(".", 0, MBM, "900");
    EXPECT_SAMPLE(b, 4, 10);

    /* And after one that read nothing, which counts on from before. */
    fake.look = 1;
    put_l3(".", 0, MBM, "Error");
    EXPECT_SAMPLE(b, 1, UNREAD);
    put_l3(".", 0, MBM, "1200");
    EXPECT_SAMPLE(b, 3, 10);
    b->cleanup();
    take_resctrl();
}

static void test_llcocc_group(void)
{
    const backend_t *b = backend("llcocc", "resctrl");
    const backend_t *mbw = backend("mbw", "resctrl_mbm");

    put_resctrl(3);
    fake.count[2] = "Unavailable"; /* it holds nothing of the target */
    INTP_EXPECT_EQ(b->init(), 0);
    put_l3(".", 0, OCCUPANCY, "100");
    put_l3(".", 1, OCCUPANCY, "200");
    EXPECT_SAMPLE(b, 1, 30);
    put_l3(".", 1, OCCUPANCY, "150");
    EXPECT_SAMPLE(b, 1, 25);

    /* mbw reads the same group, which goes with the last of the two. */
    INTP_EXPECT_EQ(mbw->init(), 0);
    put_l3(".", 0, MBM, "50");
    EXPECT_SAMPLE(mbw, 1, 5);
    mbw->cleanup();
    EXPECT_SAMPLE(b, 1, 25);

    /* It has left that cache, and then each of them. */
    put_l3(".", 1, OCCUPANCY, "Unavailable");
    EXPECT_SAMPLE(b, 1, 10);
    put_l3(".", 0, OCCUPANCY, "Unavailable");
    EXPECT_SAMPLE(b, 1, UNREAD);
    put_l3(".", 1, OCCUPANCY, "200");
    EXPECT_SAMPLE(b, 1, 20);
    b->cleanup();
    fake.count[0] = "Unavailable";
    fake.count[1] = "Unavailable";
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, UNREAD);
    b->cleanup();
    INTP_EXPECT(!is_there(in_group(".", "")));
    take_resctrl();
}

/* The state and the flags of a thread, in its own stat: for /proc/<tid>/stat
 * the kernel adds up all the threads of the process. */
static void put_state(int tid, char state, unsigned int flags)
{
    char p[64];

    snprintf(p, sizeof(p), "/proc/%d/task/%d/stat", tid, tid);
    put(p, "%d (x) y) %c 1 1 1 0 -1 %u 0 0 0 0 0 0 0 0 20 0 1 0 5 0 0 0\n", tid,
        state, flags);
}

/* A thread that starts between the two lists that intp compares, that of the
 * cgroup and then that of the group, has not left the cgroup, and neither has
 * one that ended. The tasks are a pipe: who writes it waits until intp has
 * read the first list. */
static void test_newborn(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    char group[128], tasks[256];

    put_resctrl(1);
    put_state(105, 'S', 0x400040);
    put_state(106, 'Z', 0x40004c);
    put_state(107, 'R', 0x400044); /* it ends, and is no zombie yet */
    INTP_EXPECT_EQ(b->init(), 0);
    snprintf(group, sizeof(group), "%s", in_group(".", "tasks"));
    snprintf(tasks, sizeof(tasks), "%s", in_root(group));
    INTP_EXPECT(unlink(tasks) == 0 && mkfifo(tasks, 0644) == 0);

    pid_t kernel = fork();

    if (kernel == 0) {
        FILE *f = fopen(tasks, "w");

        put(CGROUP_THREADS, "100\n102\n102\n");
        /* 105 was about to enter the cgroup. intp sees that when it
         * looks again. */
        put(CGROUP_THREADS ".next", "100\n102\n105\n");
        (void)unlink(tasks);
        put(group, "100\n102\n106\n105\n");
        if (f) {
            fputs("100\n102\n106\n107\n105\n", f);
            fclose(f);
        }
        _exit(0);
    }
    INTP_EXPECT(kernel > 0);
    if (kernel > 0) {
        EXPECT_SAMPLE(b, 1, REBASED);
        waitpid(kernel, NULL, 0);
        INTP_EXPECT_STREQ(content("/sys/fs/resctrl/tasks"), "105\n");
        INTP_EXPECT_STREQ(content(group), "100\n102\n106\n105\n");
    }
    put_l3(".", 0, MBM, "30");
    EXPECT_SAMPLE(b, 1, 3);
    b->cleanup();
    remove_tree(in_root("/proc"));
    take_resctrl();
}

/* One that has left the cgroup, and has got a control group of its own when
 * intp is about to give it back, stays there. One that has ended by then was
 * never anywhere else. */
static void test_left_by_itself(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    put_resctrl(1);
    put_control_group("web", "101\n");
    put_state(101, 'S', 0x400040);
    INTP_EXPECT_EQ(b->init(), 0);
    put(in_group(".", "tasks"), "100\n101\n");
    put(in_group(".", "tasks.next"), "100\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content("/sys/fs/resctrl/tasks"), "");
    INTP_EXPECT_STREQ(content("/sys/fs/resctrl/web/tasks"), "101\n");
    put(in_group(".", "tasks"), "100\n102\n");
    put(in_group(".", "tasks.next"), "100\n");
    fake.ended = "102\n";
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();
    remove_tree(in_root("/proc"));
    take_resctrl();
}

/* A new thread of the cgroup that ends before it can join a group may have
 * been in none, and may have started others that are in none either. intp
 * looks until it has seen where all of them are, ten times at most. */
static void test_short_lived(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    put_resctrl(1);
    put(CGROUP_THREADS, "100\n102\n");
    INTP_EXPECT_EQ(b->init(), 0);
    put_l3(".", 0, MBM, "10");
    fake.short_lived = 9;
    fake.threads = "100\n102\n";
    listen_to_intp();
    EXPECT_SAMPLE(b, 1, 1);
    INTP_EXPECT_STREQ(heard(), "");

    for (int i = 0; i < 2; i++) {
        put_l3(".", 0, MBM, i ? "40" : "20");
        fake.short_lived = 10;
        fake.threads = "100\n102\n";
        listen_to_intp();
        EXPECT_SAMPLE(b, 1, REBASED);
        INTP_EXPECT_EQ(strstr(heard(), "start and end faster") != NULL, i == 0);
        EXPECT_SAMPLE(b, 1, REBASED);
        put_l3(".", 0, MBM, i ? "60" : "30");
        EXPECT_SAMPLE(b, 1, i ? 2 : 1);
    }

    /* It has left one. */
    fake.short_lived = 1;
    fake.threads = "100\n102\n103\n";
    listen_to_intp();
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(heard(), "");
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n102\n103\n");

    /* One that was in the group, as had to be what it started. */
    put(in_group(".", "tasks"), "100\n102\n");
    fake.ended = "103\n";
    put_l3(".", 0, MBM, "80");
    EXPECT_SAMPLE(b, 1, 2);

    /* One that left the cgroup. */
    fake.ended = NULL;
    put(CGROUP_THREADS, "100\n102\n");
    put(in_group(".", "tasks"), "100\n102\n104\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content("/sys/fs/resctrl/tasks"), "104\n");
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n102\n");
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();
    take_resctrl();
}

/* One that was in the group, as its parent is, and has ended before all of the
 * cgroups are listed, is no reason to have no value. */
static void test_short_lived_in_group(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    char tasks[128];

    put_resctrl(1);
    put(CGROUP_THREADS, "100\n102\n");
    put(NEXT_THREADS, "103\n");
    INTP_EXPECT_EQ(b->init(), 0);
    snprintf(tasks, sizeof(tasks), "%s", in_group(".", "tasks"));
    put_l3(".", 0, MBM, "10");
    fake.short_lived = 10;
    fake.threads = "100\n102\n";
    fake.born_in = tasks;
    listen_to_intp();
    EXPECT_SAMPLE(b, 1, 1);
    INTP_EXPECT_STREQ(heard(), "");
    INTP_EXPECT(fake.short_lived > 0);
    b->cleanup();
    remove_tree(in_root("/sys/fs/cgroup/x/y"));
    take_resctrl();
}

/* The whole host: the groups were there before intp, and so may be what a
 * cache says that they counted. */
static void test_host(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    const backend_t *occ = backend("llcocc", "resctrl");

    put_resctrl(1);
    target.cgroup_path = NULL;
    intp_target_set(&target);
    put_host_l3("mon_groups/other", 0, MBM, "Unavailable");
    put_host_l3(".", 0, MBM, "Unavailable");
    put_host_l3(".", 1, MBM, "Unavailable");
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT(!is_there(in_group(".", "")));
    put_host_l3(".", 0, MBM, "1000");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3(".", 0, MBM, "1050");
    EXPECT_SAMPLE(b, 1, 5);
    put_host_l3(".", 1, MBM, "5000");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3(".", 1, MBM, "5030");
    EXPECT_SAMPLE(b, 1, 3);

    /* What the default control group counts leaves the others out. */
    put_control_group("web", "101\n");
    put_host_l3("web", 0, MBM, "2000");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3("web", 0, MBM, "2020");
    put_host_l3(".", 0, MBM, "1060");
    EXPECT_SAMPLE(b, 1, 3);
    put_host_l3(".", 0, OCCUPANCY, "150");
    put_host_l3(".", 1, OCCUPANCY, "50");
    put_host_l3("web", 0, OCCUPANCY, "300");
    INTP_EXPECT_EQ(occ->init(), 0);
    EXPECT_SAMPLE(occ, 1, 50);

    /* The kernel gives the counter of a pseudo-locked one to another. */
    put_control_group("locked", "");
    put_host_l3("locked", 0, MBM, "2020");
    INTP_EXPECT(chmod(in_root("/sys/fs/resctrl/locked/mon_groups"), 0) == 0);
    put_host_l3("web", 0, MBM, "2050");
    EXPECT_SAMPLE(b, 1, 3);
    put_host_l3("web", 0, MBM, "2070");
    put_host_l3("locked", 0, MBM, "2070");
    EXPECT_SAMPLE(b, 1, 2);
    INTP_EXPECT(chmod(in_root("/sys/fs/resctrl/locked/mon_groups"), 0700) == 0);
    remove_tree(in_root("/sys/fs/resctrl/locked"));

    /* One that goes away takes along what it had counted, and the others
     * counted more than that. The same for a monitoring group, which is
     * in the count of its control group. */
    remove_tree(in_root("/sys/fs/resctrl/web"));
    put_host_l3(".", 0, MBM, "9060");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(occ, 1, 20);
    put("/sys/fs/resctrl/mon_groups/new/tasks", "%s", "");
    put_host_l3("mon_groups/other", 0, MBM, "600");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3(".", 0, MBM, "9070");
    EXPECT_SAMPLE(b, 1, 1);
    INTP_EXPECT(rmdir(in_root("/sys/fs/resctrl/mon_groups/other")) == 0);
    put_host_l3(".", 0, MBM, "9080");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3(".", 0, MBM, "9090");
    EXPECT_SAMPLE(b, 1, 1);
    b->cleanup();

    /* The occupancy needs the control groups only. */
    block("/sys/fs/resctrl/mon_groups/new/mon_data/mon_L3_00/" OCCUPANCY);
    EXPECT_SAMPLE(occ, 1, 20);
    occ->cleanup();
    INTP_EXPECT(is_there("/sys/fs/resctrl/mon_groups/new"));
    take_resctrl();
}

/* The whole host, while another program removes monitoring groups: what one had
 * counted can be in its own file, and no longer in that of its control group. */
static void test_host_group_removed(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    put_resctrl(1);
    remove_tree(in_root("/sys/fs/resctrl/mon_data/mon_L3_01"));
    target.cgroup_path = NULL;
    intp_target_set(&target);
    put_host_l3("mon_groups/a", 0, MBM, "100");
    put_host_l3("mon_groups/.b", 0, MBM, "0");
    put_host_l3(".", 0, MBM, "1000");
    fake.reads = "/mon_groups/a/mon_data/mon_L3_00/" MBM;
    fake.removed = "/sys/fs/resctrl/mon_groups/a";
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3("mon_groups/.b", 0, MBM, "30");
    put_host_l3(".", 0, MBM, "1050");
    EXPECT_SAMPLE(b, 1, 5);
    fake.reads = "/./mon_data/mon_L3_00/" MBM;
    fake.removed = "/sys/fs/resctrl/mon_groups/.b";
    put_host_l3(".", 0, MBM, "1070"); /* 50 more, less the 30 of b */
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3(".", 0, MBM, "1120");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3(".", 0, MBM, "1170");
    EXPECT_SAMPLE(b, 1, 5);
    b->cleanup();
    take_resctrl();
}

/* The count of a control group is read after those of its monitoring groups, so
 * later when these take longer. Each goes by the time between its readings. */
static void test_host_late(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    static const struct {
        const char *slow, *web, *all;
        double sec;
    } samples[] = {
        {NULL, "510", "720", 1},
        {"/other/mon_data/", "520", "760", 1}, /* 2 s */
        {"/other/mon_data/", "530", "780", 1},
        {NULL, "550", "800", 2}, /* 1 s */
    };

    put_resctrl(1);
    target.cgroup_path = NULL;
    intp_target_set(&target);
    put_control_group("web", "101\n");
    put_host_l3("web", 0, MBM, "500");
    put_host_l3("mon_groups/other", 0, MBM, "5");
    put_host_l3(".", 0, MBM, "700");
    INTP_EXPECT_EQ(b->init(), 0);
    for (int i = 0; i < 4; i++) {
        fake.slow = samples[i].slow;
        put_host_l3("web", 0, MBM, samples[i].web);
        put_host_l3(".", 0, MBM, samples[i].all);
        EXPECT_SAMPLE(b, samples[i].sec, 3);
    }
    b->cleanup();
    take_resctrl();
}

/* The count of a control group has those of its monitoring groups in it. The
 * kernel leaves out one that has none, without a sign. */
static void test_host_parts(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    put_resctrl(1);
    target.cgroup_path = NULL;
    intp_target_set(&target);
    put_host_l3("mon_groups/other", 0, MBM, "500");
    put_host_l3(".", 0, MBM, "700");
    INTP_EXPECT_EQ(b->init(), 0);
    put_host_l3("mon_groups/other", 0, MBM, "510");
    put_host_l3(".", 0, MBM, "730");
    EXPECT_SAMPLE(b, 1, 3);

    /* It runs no more, and the rest has moved more than it had counted. */
    put_host_l3("mon_groups/other", 0, MBM, "Unavailable");
    put_host_l3(".", 0, MBM, "740");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3(".", 0, MBM, "750");
    EXPECT_SAMPLE(b, 1, 1);

    /* It gets another counter, and the next, which count from 0. */
    put_host_l3("mon_groups/other", 0, MBM, "20");
    put_host_l3(".", 0, MBM, "770");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3("mon_groups/other", 0, MBM, "10");
    put_host_l3(".", 0, MBM, "790");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3("mon_groups/other", 0, MBM, "20");
    put_host_l3(".", 0, MBM, "750");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, 0);

    /* It runs, and nobody counts what it does. */
    put_host_l3("mon_groups/other", 0, MBM, "Unassigned");
    EXPECT_SAMPLE(b, 1, UNREAD);
    EXPECT_SAMPLE(b, 1, UNREAD);
    INTP_EXPECT(rmdir(in_root("/sys/fs/resctrl/mon_groups/other")) == 0);
    put_host_l3(".", 0, MBM, "790");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3(".", 0, MBM, "810");
    EXPECT_SAMPLE(b, 1, 2);

    b->cleanup();
    put_host_l3("mon_groups/other", 0, MBM, "Unassigned");
    expect_init_fails(ENOSPC);

    /* One that goes after its file was opened is told from another error by
     * what the kernel says to the reading. */
    take("/sys/fs/resctrl/mon_groups/other/mon_data/mon_L3_00/" MBM);
    INTP_EXPECT(mkdir(in_root("/sys/fs/resctrl/mon_groups/other/mon_data/"
                              "mon_L3_00/" MBM),
                      0755) == 0);
    expect_init_fails(EISDIR);

    /* A CPU that counts something, but in no L3 cache. */
    INTP_EXPECT(rmdir(in_root("/sys/fs/resctrl/mon_groups/other")) == 0);
    remove_tree(in_root("/sys/fs/resctrl/mon_data/mon_L3_00"));
    put("/sys/fs/resctrl/mon_data/mon_PERF_00/core_energy", "0\n");
    expect_init_fails(ENODATA);
    take_resctrl();
}

/* The threads of a control group that are in none of its monitoring groups:
 * the file has the count of the others when nothing counts these. */
static void test_host_part_without_counter(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    const backend_t *occ = backend("llcocc", "resctrl");

    put_resctrl(1);
    target.cgroup_path = NULL;
    intp_target_set(&target);
    static const char *const plain[] = {"a", "db", "x1", "zz"};

    for (int i = 0; i < 4; i++) {
        put_control_group(plain[i], "");
        put_host_l3(plain[i], 0, MBM, "0");
        put_host_l3(plain[i], 0, OCCUPANCY, "0");
    }
    put_control_group("web", "101\n102\n");
    put_host_l3("mon_groups/other", 0, MBM, "500");
    put_host_l3(".", 0, MBM, "700");
    put_host_l3("web", 0, MBM, "2000");
    put_host_l3("web", 0, OCCUPANCY, "70");
    INTP_EXPECT_EQ(b->init(), 0);
    put_host_l3("web", 0, MBM, "2030");
    EXPECT_SAMPLE(b, 1, 3);

    /* An AMD CPU: what it does not say may be so at any time, except for
     * the default control group. */
    put_host_l3("web/mon_groups/other", 0, MBM, "1500");
    put_host_l3("web/mon_groups/other", 0, OCCUPANCY, "30");
    put_host_l3("mon_groups/other", 0, OCCUPANCY, "0");
    put_host_l3(".", 0, OCCUPANCY, "0");
    INTP_EXPECT_EQ(occ->init(), 0);
    EXPECT_SAMPLE(b, 1, UNREAD);
    EXPECT_SAMPLE(b, 1, UNREAD);
    EXPECT_SAMPLE(occ, 1, 7);

    /* The kernel says which has a counter. */
    put("/sys/fs/resctrl/web/mbm_L3_assignments",
        "mbm_total_bytes:0=e;1=e\nmbm_local_bytes:0=_;1=_\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_host_l3("web", 0, MBM, "2050");
    EXPECT_SAMPLE(b, 1, 2);
    put("/sys/fs/resctrl/mbm_L3_assignments",
        "mbm_total_bytes:0=e;1=_\nmbm_local_bytes:0=e;1=e\n");
    EXPECT_SAMPLE(b, 1, UNREAD);
    EXPECT_SAMPLE(occ, 1, 7);
    put("/sys/fs/resctrl/mbm_L3_assignments",
        "mbm_total_bytes:0=e;1=e\nmbm_local_bytes:0=e;1=e\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();
    occ->cleanup();
    take_resctrl();
}

/* One that joins late, or while another one ends, was not taken out of the
 * group. intp says that only once, and has not yet when this runs. */
static void test_not_taken_out(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    put_resctrl(1);
    put(CGROUP_THREADS, "100\n102\n");
    INTP_EXPECT_EQ(b->init(), 0);
    put(CGROUP_THREADS, "100\n102\n103\n");

    int lock = lock_dir("/sys/fs/resctrl");

    listen_to_intp();
    EXPECT_SAMPLE(b, 1, REBASED);
    close(lock);
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT(strstr(heard(), "taken out") == NULL);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n102\n103\n");
    EXPECT_SAMPLE(b, 1, 0);

    put(CGROUP_THREADS, "100\n102\n103\n104\n");
    put(in_group(".", "tasks"), "100\n102\n");
    fake.ended = "103\n";
    listen_to_intp();
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(heard(), "");
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n102\n104\n");
    b->cleanup();
    take_resctrl();
}

/* ---- control groups ----------------------------------------------------- */

static void test_control_groups(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    const backend_t *occ = backend("llcocc", "resctrl");

    /* Each thread joins the group in its own control group. */
    put_resctrl(1);
    put_control_group("web", "101\n102\n");
    put_control_group("db", "8\n");
    put(CGROUP_THREADS, "101\n100\n");
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT_EQ(occ->init(), 0);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n");
    INTP_EXPECT_STREQ(content(in_group("web", "tasks")), "101\n");
    INTP_EXPECT(!is_there(in_group("db", "")));
    put_l3(".", 0, MBM, "30");
    put_l3("web", 0, MBM, "20");
    put_l3(".", 0, OCCUPANCY, "300");
    put_l3("web", 0, OCCUPANCY, "200");
    EXPECT_SAMPLE(b, 1, 5);
    EXPECT_SAMPLE(occ, 1, 50);

    /* One that leaves the cgroup keeps its control group. What it did
     * since then is in the counts. */
    put(CGROUP_THREADS, "100\n102\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group("web", "tasks")), "102\n");
    INTP_EXPECT_STREQ(content("/sys/fs/resctrl/web/tasks"), "101\n102\n101\n");
    INTP_EXPECT_STREQ(content("/sys/fs/resctrl/tasks"), "");
    EXPECT_SAMPLE(occ, 1, UNREAD);
    put_l3("web", 0, MBM, "60");
    EXPECT_SAMPLE(b, 1, 4);
    EXPECT_SAMPLE(occ, 1, 50);

    /* What one that enters it did before is missing. */
    put(CGROUP_THREADS, "100\n102\n101\n");
    put_l3("web", 0, MBM, "70");
    listen_to_intp();
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(heard(), "");
    EXPECT_SAMPLE(occ, 1, UNREAD);
    INTP_EXPECT_STREQ(content(in_group("web", "tasks")), "102\n101\n");
    put_l3("web", 0, MBM, "90");
    EXPECT_SAMPLE(b, 1, 2);
    EXPECT_SAMPLE(occ, 1, 50);

    /* The first thread of a control group during the run. */
    put(CGROUP_THREADS, "100\n102\n101\n8\n");
    fake.count[0] = "10";
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group("db", "tasks")), "8\n");
    put_l3("db", 0, MBM, "20");
    EXPECT_SAMPLE(b, 1, 1);

    /* A control group goes away, with what it had counted. Its threads
     * are in the default one then. */
    remove_tree(in_root("/sys/fs/resctrl/web"));
    put_l3(".", 0, MBM, "530");
    listen_to_intp();
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT(strstr(heard(), "was taken out of its") != NULL);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n101\n102\n");
    put_l3(".", 0, MBM, "570");
    EXPECT_SAMPLE(b, 1, 4);

    /* One goes away, and its thread has ended, before the CPU had a count
     * for the group in it. */
    fake.count[0] = "Unavailable";
    put_control_group("new", "9\n");
    put(CGROUP_THREADS, "100\n102\n101\n8\n9\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, 0);
    put(CGROUP_THREADS, "100\n102\n101\n8\n");
    remove_tree(in_root("/sys/fs/resctrl/new"));
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, 0);
    fake.count[0] = "0";

    b->cleanup();
    occ->cleanup();
    INTP_EXPECT(!is_there(in_group(".", "")));
    INTP_EXPECT(!is_there(in_group("db", "")));

    /* A target that is all in one: no group anywhere else. */
    put(CGROUP_THREADS, "8\n");
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT_STREQ(content(in_group("db", "tasks")), "8\n");
    INTP_EXPECT(!is_there(in_group(".", "")));
    b->cleanup();

    /* An empty cgroup, where the load starts later. */
    put(CGROUP_THREADS, "%s", "");
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, 0);
    put(CGROUP_THREADS, "100\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n");
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();
    take_resctrl();
}

/* Another program gives one a control group while it is about to join the
 * group of intp in the control group where it was. */
static void test_moved_while_it_joins(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    put_resctrl(1);
    put_control_group("web", "");
    put(CGROUP_THREADS, "100\n101\n");
    fake.moved = "101\n";
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n");
    INTP_EXPECT_STREQ(content(in_group("web", "tasks")), "101\n");
    put_l3("web", 0, MBM, "20");
    EXPECT_SAMPLE(b, 1, 2);
    b->cleanup();
    take_resctrl();
}

/* ---- the start ---------------------------------------------------------- */

/* A thread of a process, and when it started, in clock ticks since boot. */
static void put_thread(int pid, int tid, unsigned long long start)
{
    char p[64];

    snprintf(p, sizeof(p), "/proc/%d/task/%d/children", pid, tid);
    put(p, "%s", "");
    snprintf(p, sizeof(p), "/proc/%d/status", tid);
    put(p, "Name:\tx) y\nTgid:\t%d\n", pid);
    snprintf(p, sizeof(p), "/proc/%d/task/%d/stat", tid, tid);
    put(p, "%d (x) y) S 1 1 1 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 %llu 0 0 0\n",
        tid, start);
}

/* Above the limit of the kernel, so that no process of the host has it. */
#define PID 2147480100

/* Threads that start others before they are in the group. The tasks of the
 * group are the children of the first thread as well: whatever joins is a
 * process that it has started, and shows a second thread from then on. */
static void test_births(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    put_resctrl(1);
    target.cgroup_path = NULL;
    target.pids[0] = PID;
    target.n_pids = 1;
    intp_target_set(&target);
    fake.tasks = "/proc/2147480100/task/2147480100/children";
    put_thread(PID, PID, 5);
    put_thread(PID, PID + 1, 5);
    put_thread(PID + 1, PID + 1, 5);
    put_thread(PID + 1, PID + 2, 5);
    INTP_EXPECT_EQ(b->init(), 0);

    /* In the order of the directory, but each once. */
    const char *tasks = content(fake.tasks);

    INTP_EXPECT_EQ(strlen(tasks), 3 * strlen("2147480100\n"));
    INTP_EXPECT(strstr(tasks, "100\n") && strstr(tasks, "101\n") &&
                strstr(tasks, "102\n"));
    b->cleanup();

    /* It takes long to end. No sample has a value before that. */
    put(fake.tasks, "%s", "");
    for (int i = 1; i < 50; i++) {
        put_thread(PID + i, PID + i, 5);
        put_thread(PID + i, PID + i + 1, 5);
    }
    INTP_EXPECT_EQ(b->init(), 0);
    for (int i = 0; i < 5; i++) {
        INTP_EXPECT(is_there(in_group(".", "")));
        EXPECT_SAMPLE(b, 1, REBASED);
    }
    EXPECT_SAMPLE(b, 1, 0);
    INTP_EXPECT_EQ(strlen(content(fake.tasks)), 255);
    b->cleanup();
    remove_tree(in_root("/proc"));
    take_resctrl();
}

static void test_no_group(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    /* Two RMIDs of the control groups and one of the other tool: with one
     * more, three quarters of six are not exceeded. */
    put_resctrl(1);
    put_control_group("web", "101\n");
    put("/sys/fs/resctrl/info/L3_MON/num_rmids", "6\n");
    INTP_EXPECT_EQ(b->init(), 0);
    b->cleanup();
    put(CGROUP_THREADS, "100\n101\n");
    expect_init_fails(ENOSPC);
    INTP_EXPECT(!is_there(in_group(".", "")));
    INTP_EXPECT(!is_there(in_group("web", "")));
    put("/sys/fs/resctrl/info/L3_MON/num_rmids", "64\n");

    /* The kernel still counts what former groups have in the cache, and
     * has no RMID for the second of the two. */
    fake.busy = "/web/";
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n");
    fake.busy = NULL;
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group("web", "tasks")), "101\n");
    put_l3(".", 0, MBM, "10");
    put_l3("web", 0, MBM, "20");
    EXPECT_SAMPLE(b, 1, 3);
    b->cleanup();
    INTP_EXPECT(!is_there(in_group(".", "")));

    /* A thread of another PID namespace has no ID to write, and 0 would
     * be intp itself. */
    put(CGROUP_THREADS, "100\n0\n");
    expect_init_fails(ESRCH);
    put(CGROUP_THREADS, "100\n");

    /* Another program looks at the groups, or makes one. */
    int lock = lock_dir("/sys/fs/resctrl");

    listen_to_intp();
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(heard(), ""); /* it said once that it cannot */
    INTP_EXPECT(!is_there(in_group(".", "")));
    close(lock);
    EXPECT_SAMPLE(b, 1, REBASED);
    put_l3(".", 0, MBM, "20");
    EXPECT_SAMPLE(b, 1, 2);
    close(lock_dir("/sys/fs/resctrl"));
    b->cleanup();

    /* That one is done in time. */
    fake.lock = lock_dir("/sys/fs/resctrl");
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();
    take_resctrl();
}

/* What an intp that crashed left, in any control group. */
static void test_stale(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    char same_pid[64];
    const char *const left[] = {
        "/sys/fs/resctrl/web/mon_groups/intp_v2_rdt_999999999",
        "/sys/fs/resctrl/web/mon_groups/intp_v2_rdt_1_ns4026531836",
        same_pid,
    };
    static const char *const others[] = {
        "/sys/fs/resctrl/web/mon_groups/intp_v2_rdt_1",
        "/sys/fs/resctrl/mon_groups/intp_v2_rdt_2_ns4026531836",
        "/sys/fs/resctrl/mon_groups/intp_v2_rdt_",
        "/sys/fs/resctrl/mon_groups/intp_v2_rdt_3_ns",
        "/sys/fs/resctrl/mon_groups/intp_v2_rdt_3_ns4x",
        "/sys/fs/resctrl/mon_groups/intp_v2_rdt_3_ns4_ns5",
        "/sys/fs/resctrl/mon_groups/intp_v2_rdt_3_4",
        "/sys/fs/resctrl/mon_groups/intp_v2_rdt_3_in4",
        "/sys/fs/resctrl/mon_groups/intp_v2_rdt_99999999999",
    };
    const int n_left = (int)(sizeof(left) / sizeof(left[0]));
    const int n_others = (int)(sizeof(others) / sizeof(others[0]));

    put_resctrl(1);
    put_control_group("web", "101\n");
    put(CGROUP_THREADS, "100\n101\n");
    snprintf(same_pid, sizeof(same_pid),
             "/sys/fs/resctrl/mon_groups/intp_v2_rdt_%d", (int)getpid());
    for (int i = 0; i < n_left; i++)
        INTP_EXPECT(mkdir(in_root(left[i]), 0755) == 0);
    for (int i = 0; i < n_others; i++)
        INTP_EXPECT(mkdir(in_root(others[i]), 0755) == 0);
    put("/sys/fs/resctrl/web/mon_groups/intp_v2_rdt_999999999/tasks", "101\n");

    /* Of the same PID in the same namespace, as that of a container that
     * starts again. */
    INTP_EXPECT(mkdir(in_root(in_group(".", "")), 0755) == 0);
    put(in_group(".", "tasks"), "9\n");

    int lock = lock_dir(others[1]);

    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n");
    INTP_EXPECT_STREQ(content(in_group("web", "tasks")), "101\n");
    for (int i = 0; i < n_left; i++) INTP_EXPECT(!is_there(left[i]));

    /* What intp has is locked, until it gives it back. */
    int own = open(in_root(in_group("web", "")), O_RDONLY);

    INTP_EXPECT(own >= 0 && flock(own, LOCK_SH | LOCK_NB) != 0);
    b->cleanup();
    INTP_EXPECT(flock(own, LOCK_SH | LOCK_NB) == 0);
    close(own);
    INTP_EXPECT(!is_there(in_group("web", "")));
    for (int i = 0; i < n_others; i++) INTP_EXPECT(is_there(others[i]));

    close(lock);
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT(!is_there(others[1]));
    INTP_EXPECT(is_there(others[0]));
    b->cleanup();

    /* The whole host needs no group, but what is left in another control
     * group than the default one keeps mbw away on this CPU. */
    target.cgroup_path = NULL;
    intp_target_set(&target);
    INTP_EXPECT(rmdir(in_root(others[0])) == 0);
    INTP_EXPECT(mkdir(in_root(left[0]), 0755) == 0);
    INTP_EXPECT(mkdir(in_root(left[1]), 0755) == 0);
    INTP_EXPECT(mkdir(in_root(others[1]), 0755) == 0);
    lock = lock_dir(others[1]);
    put_host_l3(".", 0, MBM, "0");
    put_host_l3("web", 0, MBM, "0");
    expect_init_fails(ENOSPC);
    INTP_EXPECT(is_there(left[0])); /* of 0.11.0, perhaps in a container */
    INTP_EXPECT(!is_there(left[1]));
    INTP_EXPECT(rmdir(in_root(left[0])) == 0);
    INTP_EXPECT(mkdir(in_root(left[1]), 0755) == 0);

    /* Another intp may have just made it, and be about to lock it. */
    int all = lock_dir("/sys/fs/resctrl");

    expect_init_fails(ENOSPC);
    INTP_EXPECT(is_there(left[1]));
    close(all);
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT(!is_there(left[1]));
    for (int i = 1; i < n_others; i++) INTP_EXPECT(is_there(others[i]));
    b->cleanup();
    close(lock);
    take_resctrl();
}

/* ---- a thread that someone else moves ------------------------------------ */

static void test_thread_moved(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    const backend_t *occ = backend("llcocc", "resctrl");

    put_resctrl(1);
    put(CGROUP_THREADS, "101\n100\n");
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT_EQ(occ->init(), 0);
    put_l3(".", 0, MBM, "50");
    put_l3(".", 0, OCCUPANCY, "300");
    EXPECT_SAMPLE(b, 1, 5);
    EXPECT_SAMPLE(occ, 1, 30);

    /* What it did outside is in no sample. llcocc is read first. */
    put(in_group(".", "tasks"), "100\n");
    listen_to_intp();
    EXPECT_SAMPLE(occ, 1, UNREAD);
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(heard(), ""); /* once is enough */
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n101\n");
    put_l3(".", 0, MBM, "90");
    EXPECT_SAMPLE(occ, 1, 30);
    EXPECT_SAMPLE(b, 1, 4);

    /* The same, but the count could not be read then. */
    put(in_group(".", "tasks"), "101\n");
    put_l3(".", 0, MBM, "Error");
    EXPECT_SAMPLE(b, 1, UNREAD);
    put_l3(".", 0, MBM, "110");
    EXPECT_SAMPLE(b, 2, REBASED);
    put_l3(".", 0, MBM, "130");
    EXPECT_SAMPLE(b, 1, 2);
    b->cleanup();
    occ->cleanup();
    take_resctrl();
}

static void end_thread(int pid, int tid)
{
    char p[64];

    snprintf(p, sizeof(p), "/proc/%d/task/%d", pid, tid);
    remove_tree(in_root(p));
    snprintf(p, sizeof(p), "/proc/%d/task/%d", tid, tid);
    remove_tree(in_root(p));
    snprintf(p, sizeof(p), "/proc/%d/status", tid);
    take(p);
}

/* What a process starts is in the group by inheritance, except for what it was
 * about to start when it joined, and for what somebody has moved before intp
 * has seen it. */
static void test_process_children(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");

    put_resctrl(1);
    target.cgroup_path = NULL;
    target.pids[0] = PID;
    target.n_pids = 1;
    intp_target_set(&target);
    put_thread(PID, PID, 5);
    put_thread(PID, PID + 1, 5);
    INTP_EXPECT_EQ(b->init(), 0);

    put("/proc/2147480100/task/2147480101/children", "2147480102 ");
    put_thread(PID + 2, PID + 2, 5);
    put_l3(".", 0, MBM, "10");
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT(strstr(content(in_group(".", "tasks")), "102\n") != NULL);
    put_l3(".", 0, MBM, "30");
    EXPECT_SAMPLE(b, 1, 2);

    put("/proc/2147480102/task/2147480102/children", "2147480103 ");
    put_thread(PID + 3, PID + 3, 5);
    put_control_group("web", "2147480103\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group("web", "tasks")), "2147480103\n");
    put_l3("web", 0, MBM, "40");
    EXPECT_SAMPLE(b, 1, 4);

    /* One that starts daemons all the time has a value nevertheless. */
    char before[256];

    snprintf(before, sizeof(before), "%s", content(in_group(".", "tasks")));
    fake.daemon = PID + 100;
    put_l3("web", 0, MBM, "50");
    EXPECT_SAMPLE(b, 1, 1);
    for (; fake.daemon > PID + 100; fake.daemon--) {
        char p[64];

        snprintf(p, sizeof(p), "/proc/%d", fake.daemon);
        remove_tree(in_root(p));
    }
    fake.daemon = 0;
    put(in_group(".", "tasks"), "%s", before);
    put(in_group("web", "tasks"), "2147480103\n");

    /* A new one has lost its parent by now, and what it started was moved. */
    put(in_group(".", "tasks"), "%d\n%d\n%d\n%d\n", PID, PID + 1, PID + 2,
        PID + 4);
    put_thread(PID + 4, PID + 4, 5);
    put("/proc/2147480104/task/2147480104/children", "2147480105 ");
    put_thread(PID + 5, PID + 5, 5);
    put("/sys/fs/resctrl/web/tasks", "2147480103\n2147480105\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group("web", "tasks")),
                      "2147480103\n2147480105\n");
    put_l3("web", 0, MBM, "100");
    EXPECT_SAMPLE(b, 1, 5);

    /* Only the group led to that one, and nothing does once somebody has
     * moved it. */
    put(in_group(".", "tasks"), "%s", before);
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT(strstr(content(in_group(".", "tasks")), "104\n") != NULL);

    /* All of it ends while intp looks for it: a thread is still there, and
     * its process is not. */
    fake.ends = "/proc/2147480100/task/2147480100/stat";
    for (int i = 1; i < 6; i++) {
        char p[64];

        snprintf(p, sizeof(p), "/proc/%d", PID + i);
        remove_tree(in_root(p));
    }
    EXPECT_SAMPLE(b, 1, 0);
    INTP_EXPECT(!fake.ends);
    b->cleanup();
    remove_tree(in_root("/proc"));
    take_resctrl();
}

/* The processes of a cgroup, listed at the tick 50: what they had started by
 * then is one of them, or is in another cgroup. No backend of this variant has
 * such a target (D45). */
static void test_listed_processes(void)
{
    const pid_t listed[] = {PID, PID + 1};
    const struct resctrl_event none = {0};

    put_resctrl(1);
    put_thread(PID, PID, 5);
    put_thread(PID + 1, PID + 1, 40);
    put_thread(PID + 2, PID + 2, 49);
    put_thread(PID + 3, PID + 3, 50);
    put("/proc/2147480100/task/2147480100/children",
        "2147480101 2147480102 2147480103 ");
    INTP_EXPECT_EQ(resctrl_target_group_acquire(listed, 2, 50, NULL), 0);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")),
                      "2147480100\n2147480101\n2147480103\n");

    /* And what these start from then on. */
    put("/proc/2147480101/task/2147480101/children", "2147480104 ");
    put_thread(PID + 4, PID + 4, 60);
    INTP_EXPECT_EQ(resctrl_target_group_rescan(&none), -1);
    INTP_EXPECT(strstr(content(in_group(".", "tasks")), "104\n") != NULL);
    INTP_EXPECT(strstr(content(in_group(".", "tasks")), "102\n") == NULL);
    resctrl_target_group_release();
    remove_tree(in_root("/proc"));
    take_resctrl();
}

/* A process has two threads, and one of them ends while intp looks for what
 * they have started, once it has read the other one, which gets the process
 * that it has started. */
static void test_thread_ends(bool first_ends)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    static const char task[] = "/proc/2147480100/task";
    char list[64], next[80], ends[64], children[80];

    put_resctrl(1);
    put_control_group("web", "");
    target.cgroup_path = NULL;
    target.pids[0] = PID;
    target.n_pids = 1;
    intp_target_set(&target);
    put_thread(PID, PID, 5);
    put_thread(PID, PID + 1, 5);
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, 0);

    /* The kernel lists the first one first, a file system any of them. */
    DIR *d = opendir(in_root(task));
    const struct dirent *e;

    do e = readdir(d);
    while (e && *e->d_name == '.');

    int first = atoi(e ? e->d_name : "0");

    closedir(d);
    INTP_EXPECT(first == PID || first == PID + 1);

    int second = first == PID ? PID + 1 : PID;

    snprintf(list, sizeof(list), "%s/%d/children", task,
             first_ends ? second : first);
    snprintf(next, sizeof(next), "%s.next", list);
    snprintf(ends, sizeof(ends), "%s/%d", task, first_ends ? first : second);
    snprintf(children, sizeof(children), "%s/children", ends);
    put(children, "%d ", PID + 2);
    put(next, "%d ", PID + 2);
    put_thread(PID + 2, PID + 2, 5);
    put("/sys/fs/resctrl/web/tasks", "%d\n", PID + 2);
    fake.ends = list;
    fake.thread = ends;
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT(!fake.ends);
    INTP_EXPECT_STREQ(content(in_group("web", "tasks")), "2147480102\n");
    b->cleanup();
    remove_tree(in_root("/proc"));
    take_resctrl();
}

/* What is in the group by inheritance stays there, and what was in it comes
 * back, also when it is no child of the target any more. */
static void test_process_moved(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    static const unsigned long long later = 1ull << 60;

    put_resctrl(1);
    target.cgroup_path = NULL;
    target.pids[0] = 100;
    target.n_pids = 1;
    intp_target_set(&target);
    put_thread(100, 100, 5);
    put_thread(100, 101, 6);
    put_thread(200, 200, 7);
    put("/proc/100/task/100/children", "200 ");
    INTP_EXPECT_EQ(b->init(), 0);
    put(in_group(".", "tasks"), "100\n101\n200\n201\n");
    put_l3(".", 0, MBM, "20");
    EXPECT_SAMPLE(b, 1, 2);

    /* One ended, and another process has its ID by now. */
    end_thread(100, 101);
    put_thread(900, 101, later);
    put(in_group(".", "tasks"), "100\n200\n");
    put_l3(".", 0, MBM, "50");
    EXPECT_SAMPLE(b, 1, 3);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n200\n");

    /* The child was moved to another control group, where it started one
     * more. Nobody there has the target for a parent. */
    put("/proc/100/task/100/children", "%s", "");
    put("/proc/200/task/200/children", "300 ");
    put_thread(300, 300, later);
    put_control_group("web", "200\n300\n");
    put(in_group(".", "tasks"), "100\n");
    put_l3(".", 0, MBM, "60");
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group("web", "tasks")), "200\n300\n");
    put_l3(".", 0, MBM, "70");
    put_l3("web", 0, MBM, "30");
    EXPECT_SAMPLE(b, 1, 4);

    /* All of it ends. */
    end_thread(100, 100);
    end_thread(200, 200);
    end_thread(300, 300);
    put(in_group(".", "tasks"), "%s", "");
    put(in_group("web", "tasks"), "%s", "");
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();
    INTP_EXPECT(!is_there(in_group(".", "")));
    INTP_EXPECT(!is_there(in_group("web", "")));
    remove_tree(in_root("/proc"));
    take_resctrl();
}

/* ---- another intp -------------------------------------------------------- */

#define OTHER "/sys/fs/resctrl/mon_groups/intp_v2_rdt_7_ns4026531836"
#define OTHER_WEB "/sys/fs/resctrl/web/mon_groups/intp_v2_rdt_7_ns4026531836"
#define OLD "/sys/fs/resctrl/mon_groups/intp_v2_rdt_1" /* of 0.11.0 */

/* The group of another intp, which runs until the descriptor is closed. */
static int put_other(const char *group, const char *tasks)
{
    char p[256];

    INTP_EXPECT(mkdir(in_root(group), 0755) == 0);
    snprintf(p, sizeof(p), "%s/tasks", group);
    put(p, "%s", tasks);
    return lock_dir(group);
}

static void test_other_intp(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    const backend_t *occ = backend("llcocc", "resctrl");

    /* It was there first, and has one of the threads. */
    put_resctrl(1);
    put(CGROUP_THREADS, "101\n100\n");

    int lock = put_other(OTHER, "100\n");

    listen_to_intp();
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT(strstr(heard(), "group intp_v2_rdt_7_ns4026531836)") != NULL);
    listen_to_intp();
    INTP_EXPECT_EQ(occ->init(), 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(occ, 1, UNREAD);
    INTP_EXPECT_STREQ(heard(), "");
    INTP_EXPECT(!is_there(in_group(".", "")));
    INTP_EXPECT_STREQ(content(OTHER "/tasks"), "100\n");

    /* It is killed, and its group stays. */
    close(lock);
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(occ, 1, UNREAD);
    INTP_EXPECT(!is_there(OTHER));
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "101\n100\n");
    put_l3(".", 0, MBM, "50");
    put_l3(".", 0, OCCUPANCY, "300");
    EXPECT_SAMPLE(b, 1, 5);
    EXPECT_SAMPLE(occ, 1, 30);

    /* One of 0.11.0 takes a thread, and keeps it until it ends. */
    put(OLD "/tasks", "101\n");
    put(in_group(".", "tasks"), "100\n");
    put_l3(".", 0, MBM, "60");
    for (int i = 0; i < 2; i++) {
        EXPECT_SAMPLE(b, 1, REBASED);
        EXPECT_SAMPLE(occ, 1, UNREAD);
    }
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n");
    INTP_EXPECT(rmdir(in_root(OLD)) == 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(occ, 1, UNREAD);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n101\n");
    put_l3(".", 0, MBM, "90");
    EXPECT_SAMPLE(b, 1, 3);
    EXPECT_SAMPLE(occ, 1, 30);

    /* A thread of another one enters the cgroup, with one that is free.
     * Neither counts until that intp has seen it. */
    put_control_group("web", "7\n");
    lock = put_other(OTHER_WEB, "7\n");
    put(CGROUP_THREADS, "101\n100\n102\n7\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(occ, 1, UNREAD);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n101\n");
    put(OTHER_WEB "/tasks", "%s", "");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(occ, 1, UNREAD);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n101\n102\n");
    INTP_EXPECT_STREQ(content(in_group("web", "tasks")), "7\n");
    put_l3("web", 0, MBM, "20");
    EXPECT_SAMPLE(b, 1, 2);

    /* One that ends there leaves nothing to do, but it was not counted. */
    put(OTHER_WEB "/tasks", "9\n");
    put(CGROUP_THREADS, "101\n100\n102\n7\n9\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(occ, 1, UNREAD);
    put(CGROUP_THREADS, "101\n100\n102\n7\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(occ, 1, UNREAD);
    EXPECT_SAMPLE(b, 1, 0);
    EXPECT_SAMPLE(occ, 1, 30);
    b->cleanup();
    occ->cleanup();
    INTP_EXPECT(is_there(OTHER_WEB));
    close(lock);
    remove_tree(in_root("/sys/fs/resctrl/web"));

    /* It gets a thread before this one has all of them. This one gives
     * back what it has, since the other one can want that, too. */
    put_control_group("web", "7\n");
    put(CGROUP_THREADS, "100\n7\n");
    fake.busy = "/web/";
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n");
    fake.busy = NULL;
    lock = put_other(OTHER_WEB, "7\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT(!is_there(in_group(".", "")));
    b->cleanup();
    close(lock);
    remove_tree(in_root("/sys/fs/resctrl/web"));

    /* It runs, but measures something else. */
    put(CGROUP_THREADS, "100\n");
    put(OLD "/tasks", "8\n");
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();
    INTP_EXPECT(is_there(OLD));

    /* It was killed, and has its ID until its parent looks. */
    put(OLD "/tasks", "100\n");
    put("/proc/1/stat", "1 (intp) x) Z 0 1 1 0 -1 4 0 0 0 0 0 0 0 0\n");
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, 0);
    INTP_EXPECT(!is_there(OLD));
    b->cleanup();

    /* A group that goes away in the meantime has none of the threads, but
     * one that cannot be read may have. */
    lock = put_other(OTHER, "8\n");
    take(OTHER "/tasks");
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();
    put(OTHER "/tasks", "8\n");
    block(OTHER "/tasks");
    expect_init_fails(ELOOP);
    close(lock);
    remove_tree(in_root("/proc"));
    take_resctrl();
}

/* What a process has started counts too when that has lost its parent while
 * the other intp ran, but not another process that has its ID by now. */
static void test_other_intp_process(void)
{
    const backend_t *b = backend("mbw", "resctrl_mbm");
    static const unsigned long long later = 1ull << 60;

    put_resctrl(1);
    target.cgroup_path = NULL;
    target.pids[0] = 100;
    target.n_pids = 1;
    intp_target_set(&target);
    put_thread(100, 100, 5);
    put_thread(200, 200, 7);
    put("/proc/100/task/100/children", "200 ");

    int lock = put_other(OTHER, "100\n200\n");

    INTP_EXPECT_EQ(b->init(), 0);
    put("/proc/100/task/100/children", "%s", "");
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT(!is_there(in_group(".", "")));
    close(lock);
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "100\n200\n");
    put_l3(".", 0, MBM, "20");
    EXPECT_SAMPLE(b, 1, 2);
    b->cleanup();

    lock = put_other(OTHER, "100\n200\n");
    put("/proc/100/task/100/children", "200 ");
    INTP_EXPECT_EQ(b->init(), 0);
    end_thread(100, 100);
    put_thread(100, 100, later);
    close(lock);
    EXPECT_SAMPLE(b, 1, REBASED);
    INTP_EXPECT_STREQ(content(in_group(".", "tasks")), "200\n");
    b->cleanup();
    remove_tree(in_root("/proc"));
    take_resctrl();
}

int main(void)
{
    /* Here PID 1 is another intp, so the test cannot be that process. */
    pid_t child = getpid() == 1 ? fork() : 0;
    int status;

    if (child > 0) return waitpid(child, &status, 0) != child || status != 0;
    INTP_TEST_BEGIN("test-resctrl");
    if (begin_fake_files() != 0) return INTP_TEST_END();
    put("/proc/cpuinfo", "vendor_id\t: AuthenticAMD\n");
    INTP_EXPECT(detect_cpu_vendor() == VENDOR_AMD); /* reads it once */

    test_mbw_group();
    test_mbw_unused_cache();
    test_mbw_slow_look();
    test_llcocc_group();
    test_newborn();
    test_left_by_itself();
    test_host();
    test_host_late();
    test_host_group_removed();
    test_host_parts();
    test_host_part_without_counter();
    test_not_taken_out();
    test_control_groups();
    test_moved_while_it_joins();
    test_no_group();
    test_short_lived();
    test_short_lived_in_group();
    test_births();
    test_stale();
    test_thread_moved();
    test_process_children();
    test_listed_processes();
    test_thread_ends(false);
    test_thread_ends(true);
    test_process_moved();
    test_other_intp();
    test_other_intp_process();

    end_fake_files();
    return INTP_TEST_END();
}
