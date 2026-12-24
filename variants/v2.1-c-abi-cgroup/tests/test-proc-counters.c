/*
 * test-proc-counters.c -- the backends that take the difference of a counter
 * of /proc or /sys: what they do when it cannot be read, when it did not
 * move, and when it started over. A sample without a value is right then,
 * and a 0 is not.
 */

#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/vfs.h>

#include <linux/magic.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "backend.h"
#include "detect.h"
#include "fake-files.h"
#include "intp-test.h"

/* The clocks of the processes of the test. All of them stand at 0 but one,
 * which has the second of these two. */
#define FAKE_CLOCK 1000000
static struct {
    pid_t pid;
    long ns;   /* what its clock shows, ... */
    long step; /* ... and how far it goes on whenever it is read */
    pid_t ended;
    int reads; /* of the clock of that one before it has ended */

    /* Before its clock is read for the n-th time, the threads do this. */
    void (*meanwhile)(int n);
    int n;
} process;

/* When this is not 0, it is the time of CLOCK_MONOTONIC, in seconds. */
static int fake_now;

/* This is called whenever intp opens the counters of a thread. */
static void (*at_thread)(int tid);

/* Before intp reads those of the disks, or of sda, for the n-th time. */
static struct {
    void (*meanwhile)(int n);
    int n;
} disks;

FILE *fopen(const char *path, const char *mode)
{
    const char *task = strstr(path, "/task/");
    int tid, flags = O_RDONLY;

    if (*mode != 'r')
        flags = O_WRONLY | O_CREAT | (*mode == 'a' ? O_APPEND : O_TRUNC);
    else if (at_thread && task && sscanf(task, "/task/%d/schedstat", &tid) == 1)
        at_thread(tid);
    else if (disks.meanwhile &&
             (strstr(path, "/proc/diskstats") || strstr(path, "/sda/stat")))
        disks.meanwhile(++disks.n);

    int fd = open(path, flags, 0644);

    return fd < 0 ? NULL : fdopen(fd, mode);
}

/* Whether the files of the test are on the proc file system. */
static bool in_proc = true;

int fstatfs(int fd, struct statfs *fs)
{
    (void)fd;
    fs->f_type = in_proc ? PROC_SUPER_MAGIC : TMPFS_MAGIC;
    return 0;
}

/* Its version decides how the kernel counts. */
static const char *kernel = "6.12.0";

int uname(struct utsname *u)
{
    memset(u, 0, sizeof(*u));
    snprintf(u->release, sizeof(u->release), "%s", kernel);
    return 0;
}

int clock_getcpuclockid(pid_t pid, clockid_t *clock)
{
    *clock = FAKE_CLOCK + (pid == process.pid);
    return pid == process.ended && process.reads-- <= 0 ? ESRCH : 0;
}

int clock_gettime(clockid_t clock, struct timespec *now)
{
    now->tv_sec = 0;
    now->tv_nsec = 0;
    if (clock == CLOCK_MONOTONIC && fake_now)
        now->tv_sec = fake_now;
    else if (clock < FAKE_CLOCK)
        return (int)syscall(SYS_clock_gettime, clock, now);
    if (clock > FAKE_CLOCK) {
        if (process.meanwhile) process.meanwhile(++process.n);
        now->tv_nsec = process.ns;
        process.ns += process.step;
    }
    return 0;
}

static void put_cpus(const char *online)
{
    put("/sys/devices/system/cpu/online", "%s\n", online);
}

/* ---- cpu ---------------------------------------------------------------- */

/* user nice system idle iowait irq softirq steal guest guest_nice */
static void put_stat(int idle, int iowait)
{
    put("/proc/stat", "cpu  7 7 7 %d %d 7 7 7 0 0\ncpu0 0 0 0 0\n", idle,
        iowait);
}

static void put_pid(int pid, int utime, int stime)
{
    char p[64];

    snprintf(p, sizeof(p), "/proc/%d/stat", pid);
    put(p, "%d (a b) S 1 1 1 0 -1 0 1 2 3 4 %d %d 0 0\n", pid, utime, stime);
}

/* What was not idle of the time that has passed: the kernel measures the idle
 * time, and the other fields do not add up to the rest. */
static void test_cpu_system(void)
{
    const backend_t *b = backend("cpu", "procfs_system");

    put_cpus("0-3"); /* they have 400 ticks in a second */
    put_stat(5000, 0);
    INTP_EXPECT_EQ(b->init(), 0);
    put_stat(5300, 0);
    EXPECT_SAMPLE(b, 1, 25);
    put_stat(5400, 100);
    EXPECT_SAMPLE(b, 1, 50);
    EXPECT_SAMPLE(b, 1, 100);

    /* The file cannot be read: the next value covers that time too. */
    take("/proc/stat");
    EXPECT_SAMPLE(b, 1, UNREAD);
    put_stat(5800, 300);
    EXPECT_SAMPLE(b, 2, 25);

    /* It started over. */
    put_stat(10, 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    put_stat(110, 0);
    EXPECT_SAMPLE(b, 1, 75);

    /* Two CPUs went away, at an unknown time. */
    put_cpus("0-1");
    put_stat(210, 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    put_stat(310, 0);
    EXPECT_SAMPLE(b, 1, 50);

    /* A steady load shows in every sample, also a small one: 1 of 20
     * ticks. */
    for (int i = 1; i <= 4; i++) {
        put_stat(310 + 19 * i, 0);
        EXPECT_SAMPLE(b, 0.1, 5);
    }

    /* Both fields are cut to whole ticks, of which there are two in 10 ms.
     * What an idle host lacks shows once, and not again when it comes and
     * goes. */
    put_stat(387, 0);
    EXPECT_SAMPLE(b, 0.01, 50);
    put_stat(390, 0);
    EXPECT_SAMPLE(b, 0.01, 0);
    put_stat(391, 0);
    EXPECT_SAMPLE(b, 0.01, 0);
    put_stat(391, 3);
    EXPECT_SAMPLE(b, 0.01, 0);
    put_stat(391, 4);
    EXPECT_SAMPLE(b, 0.01, 0);
    put_stat(391, 6);
    EXPECT_SAMPLE(b, 0.01, 0);

    /* One tick back, when time goes over from idle to iowait. */
    put_stat(389, 7);
    EXPECT_SAMPLE(b, 0.01, 100);
    put_stat(389, 9);
    EXPECT_SAMPLE(b, 0.01, 50);

    /* What was idle for longer than the time that has passed does not make
     * the next samples 0 too: two ticks and one of each CPU at most, of
     * 200. */
    put_stat(1313, 9);
    EXPECT_SAMPLE(b, 0.01, 0);
    EXPECT_SAMPLE(b, 1, 98);

    /* The clock tick can bring the time of both up to date at once. */
    put_stat(1315, 9);
    EXPECT_SAMPLE(b, 0.01, 0);
    put_stat(1319, 9);
    EXPECT_SAMPLE(b, 0.01, 0);
    EXPECT_SAMPLE(b, 0.01, 0);
    put_stat(1323, 9);
    EXPECT_SAMPLE(b, 0.01, 0);
    EXPECT_SAMPLE(b, 0.01, 0);

    /* Nor does the idle time add up to a load when it goes back. */
    put_stat(1423, 9);
    EXPECT_SAMPLE(b, 0.5, 0);
    for (int idle = 1421; idle > 1411; idle -= 2) {
        put_stat(idle, 9);
        EXPECT_SAMPLE(b, 0.01, 100);
    }
    put_stat(1613, 9);
    EXPECT_SAMPLE(b, 1, 2);
    put_stat(1323, 9);
    EXPECT_SAMPLE(b, 1, REBASED);

    /* One of them went away and is back. The kernel makes this directory
     * of it anew, and it was not idle meanwhile. */
    char old[256];

    put("/sys/devices/system/cpu/cpu1/topology/core_id", "1\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_stat(1423, 9);
    EXPECT_SAMPLE(b, 1, 50);
    snprintf(old, sizeof(old), "%s",
             in_root("/sys/devices/system/cpu/cpu1/topology"));
    INTP_EXPECT_EQ(rename(old, in_root("/sys/devices/system/cpu/old")), 0);
    put("/sys/devices/system/cpu/cpu1/topology/core_id", "1\n");
    put_stat(1523, 9);
    EXPECT_SAMPLE(b, 1, REBASED);
    put_stat(1623, 9);
    EXPECT_SAMPLE(b, 1, 50);
    b->cleanup();
    remove_tree(in_root("/sys/devices/system/cpu/cpu1"));
    remove_tree(in_root("/sys/devices/system/cpu/old"));
    take("/sys/devices/system/cpu/online");
}

/* The kernel makes the cpu.stat of the root cgroup from the fields of
 * /proc/stat that do not add up to the time. */
static void test_cpu_root(void)
{
    const backend_t *cgroup = backend("cpu", "cgroup");
    const backend_t *b = backend("cpu", "procfs_system");

    put_stat(5000, 0);
    put("/sys/fs/cgroup/cgroup.controllers", "cpu io\n");
    put("/sys/fs/cgroup/cpu.stat", "usage_usec 0\n");
    target.cgroup_path = "/sys/fs/cgroup";
    intp_target_set(&target);
    INTP_EXPECT(cgroup->probe() != 0);
    INTP_EXPECT_EQ(b->probe(), 0);

    /* That of a namespace, and any other. */
    put("/sys/fs/cgroup/cgroup.type", "domain\n");
    INTP_EXPECT_EQ(cgroup->probe(), 0);
    INTP_EXPECT(b->probe() != 0);

    /* That of cgroup v1. */
    take("/sys/fs/cgroup/cgroup.type");
    take("/sys/fs/cgroup/cgroup.controllers");
    take("/sys/fs/cgroup/cpu.stat");
    put("/sys/fs/cgroup/cpuacct.usage", "0\n");
    INTP_EXPECT_EQ(cgroup->probe(), 0);
    INTP_EXPECT(b->probe() != 0);
    take("/sys/fs/cgroup/cpuacct.usage");
    target.cgroup_path = NULL;
    intp_target_set(&target);
}

/* The CPU time of a cgroup is in microseconds. */
static void test_cpu_cgroup(void)
{
    static const char stat[] = "/sys/fs/cgroup/x/cpu.stat";
    const backend_t *b = backend("cpu", "cgroup");

    put_cpus("0-1");
    put(stat, "usage_usec 0\n");
    target.cgroup_path = "/sys/fs/cgroup/x";
    intp_target_set(&target);
    INTP_EXPECT_EQ(b->init(), 0);
    put(stat, "usage_usec 500000\n");
    EXPECT_SAMPLE(b, 1, 25);

    /* More than there is in a short sample is of the next one, ... */
    put(stat, "usage_usec 526000\n");
    EXPECT_SAMPLE(b, 0.01, 100);
    put(stat, "usage_usec 530000\n");
    EXPECT_SAMPLE(b, 0.01, 50);

    /* ... up to a clock tick of each CPU, ... */
    put(stat, "usage_usec 1530000\n");
    EXPECT_SAMPLE(b, 0.01, 100);
    EXPECT_SAMPLE(b, 0.1, 10);
    EXPECT_SAMPLE(b, 0.1, 0);

    /* ... but not after a change of the CPUs, ... */
    put(stat, "usage_usec 2530000\n");
    EXPECT_SAMPLE(b, 0.01, 100);
    put_cpus("0");
    EXPECT_SAMPLE(b, 0.1, REBASED);
    EXPECT_SAMPLE(b, 0.1, 0);

    /* ... or when it is opened again. */
    put(stat, "usage_usec 3530000\n");
    EXPECT_SAMPLE(b, 0.01, 100);
    b->cleanup();
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 0.1, 0);
    put(stat, "usage_usec 0\n");
    EXPECT_SAMPLE(b, 0.1, REBASED);
    EXPECT_SAMPLE(b, 0, 0);
    b->cleanup();
    take(stat);
    EXPECT_SAMPLE(b, 1, UNREAD);
    target.cgroup_path = NULL;
    intp_target_set(&target);
    take("/sys/devices/system/cpu/online");
}

static const char *proc_dir(int pid)
{
    static char p[32];

    snprintf(p, sizeof(p), "/proc/%d", pid);
    return p;
}

/* Above the limit of the kernel, so that no process of the host has them. */
#define PID_A 2147480100
#define PID_B 2147480200

static void test_cpu_pid(void)
{
    const backend_t *b = backend("cpu", "procfs_pid");

    put_cpus("3"); /* it has 100 ticks in a second */
    target.n_pids = 2;
    target.pids[0] = PID_A;
    target.pids[1] = PID_B;
    intp_target_set(&target);
    put_pid(PID_A, 50, 50);
    put_pid(PID_B, 500, 500);
    INTP_EXPECT_EQ(b->init(), 0);
    put_pid(PID_A, 55, 55);
    put_pid(PID_B, 510, 510);
    EXPECT_SAMPLE(b, 1, 30);
    put_pid(PID_A, 60, 60);
    EXPECT_SAMPLE(b, 1, 10);

    /* One of them cannot be read. The one before it is not forgotten. */
    put_pid(PID_A, 65, 65);
    block("/proc/2147480200/stat");
    EXPECT_SAMPLE(b, 1, UNREAD);
    put_pid(PID_B, 520, 520);
    EXPECT_SAMPLE(b, 2, 15);

    /* The kernel brings its times up to date at a tick: more than the time
     * that has passed is of the next samples. */
    put_pid(PID_B, 520, 523);
    EXPECT_SAMPLE(b, 0.01, 100);
    EXPECT_SAMPLE(b, 0.01, 100);
    put_pid(PID_B, 520, 524);
    EXPECT_SAMPLE(b, 0.02, 100);
    EXPECT_SAMPLE(b, 0.01, 0);

    /* But no more than two of its ticks, and one for each CPU. */
    put_pid(PID_B, 520, 624);
    EXPECT_SAMPLE(b, 0.01, 100);
    EXPECT_SAMPLE(b, 1, 3);

    /* There is another CPU, since an unknown time. */
    put_cpus("2-3");
    put_pid(PID_A, 75, 75);
    EXPECT_SAMPLE(b, 1, REBASED);
    put_pid(PID_A, 85, 85);
    EXPECT_SAMPLE(b, 1, 10);
    put_cpus("3");
    EXPECT_SAMPLE(b, 1, REBASED);

    /* One of them ended, and what it did last is not known. */
    put_pid(PID_A, 90, 90);
    take("/proc/2147480200/stat");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_pid(PID_A, 95, 95);
    EXPECT_SAMPLE(b, 1, 10);
    take("/proc/2147480100/stat");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();

    /* Or before intp started. */
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();

    /* Without the count of one of them there is no baseline. */
    put_pid(PID_A, 0, 0);
    put_pid(PID_B, 0, 0);
    block("/proc/2147480200/stat");
    INTP_EXPECT(b->init() != 0);

    /* /proc hides one that is there, such as this one, from now on. */
    target.pids[1] = getpid();
    intp_target_set(&target);
    put_pid(getpid(), 10, 10);
    INTP_EXPECT_EQ(b->init(), 0);
    remove_tree(in_root(proc_dir(getpid())));
    put_pid(PID_A, 5, 5);
    EXPECT_SAMPLE(b, 1, UNREAD);
    b->cleanup();
    target.n_pids = 0;
    intp_target_set(&target);
    take("/sys/devices/system/cpu/online");
}

/* What a cgroup may use is not in its directory when the limits are those of
 * cgroup v1 next to it. */
static void test_cpu_capacity(void)
{
    static const char dir[] = "/sys/fs/cgroup/x";
    static const struct {
        const char *of_intp;
        bool in_v2;
    } v[] = {
        {"0::/cpu\n", true},
        {"1:name=systemd:/a:cpu:/b\n5:devices:/\n0::/\n", true},
        {"4:cpu,cpuacct:/a\n0::/a\n", false},
        {"2:cpuset:/\n0::/a\n", false},
    };

    put("/sys/fs/cgroup/x/cpu.max", "50000 100000\n");
    put("/sys/devices/system/cpu/online", "0-3\n");
    INTP_EXPECT(procutil_cgroup_cpu_capacity(in_root(dir)) == 0.5);
    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        put("/proc/self/cgroup", "%s", v[i].of_intp);

        double cpus = procutil_cgroup_cpu_capacity(in_root(dir));

        INTP_EXPECT(v[i].in_v2 ? cpus == 0.5 : cpus < 0);
    }
    take("/proc/self/cgroup");
    put("/sys/fs/cgroup/x/cpu.max", "max 100000\n");
    INTP_EXPECT(procutil_cgroup_cpu_capacity(in_root(dir)) == 4);
    take("/sys/fs/cgroup/x/cpu.max");
    take("/sys/devices/system/cpu/online");
}

/* ---- nets --------------------------------------------------------------- */

static void put_softirqs(unsigned int net_tx, unsigned int net_rx, int timer)
{
    put("/proc/softirqs",
        "                    CPU0       CPU1\n"
        "          HI:          0          0\n"
        "       TIMER:          0 %10d\n"
        "      NET_TX: %10u          0\n"
        "      NET_RX: %10u          0\n",
        timer, net_tx, net_rx);
}

static void put_softirq_time(int softirq)
{
    put("/proc/stat", "cpu  1 2 3 4 5 6 %d 8 0 0\n", softirq);
}

static void test_nets_softirq(void)
{
    const backend_t *b = backend("nets", "procfs_softirq");

    put_softirqs(100, 100, 1000);
    put_softirq_time(100);
    INTP_EXPECT_EQ(b->init(), 0);

    /* Half of the softirqs, and a tenth of the time of one CPU. */
    put_softirqs(110, 140, 1050);
    put_softirq_time(110);
    EXPECT_SAMPLE(b, 1, 5);

    /* No file: the next value covers that time too. */
    put_softirqs(200, 200, 1050);
    put_softirq_time(120);
    take("/proc/softirqs");
    EXPECT_SAMPLE(b, 1, UNREAD);
    put_softirqs(120, 230, 1150);
    EXPECT_SAMPLE(b, 2, 2.5);
    take("/proc/stat");
    EXPECT_SAMPLE(b, 1, UNREAD);

    /* A count that passes 32 bits. */
    put_softirqs(4294967290u, 230, 1150);
    put_softirq_time(120);
    EXPECT_SAMPLE(b, 1, 0);
    put_softirqs(4, 230, 1160);
    put_softirq_time(130);
    EXPECT_SAMPLE(b, 1, REBASED);
    put_softirqs(14, 230, 1160);
    put_softirq_time(140);
    EXPECT_SAMPLE(b, 1, 10);

    /* All CPUs together can be at it for longer than the time. */
    put_softirqs(24, 230, 1160);
    put_softirq_time(340);
    EXPECT_SAMPLE(b, 1, 99);
    b->cleanup();
}

/* Packets of three interfaces: a negative count leaves one out. */
static void put_netdev(int lo, int docker0, int intp0, int intp1)
{
    const int packets[] = {lo, docker0, intp0, intp1};
    const char *const name[] = {"lo", "docker0", "intp0", "intp1"};
    char line[4][96];

    for (int i = 0; i < 4; i++) {
        line[i][0] = '\0';
        if (packets[i] >= 0)
            snprintf(line[i], sizeof(line[i]),
                     "%s: 9 %d 0 0 0 0 0 0 9 1000 0 0 0 0 0 0\n", name[i],
                     packets[i]);
    }
    put("/proc/net/dev", "Inter-|\n face |\n%s%s%s%s", line[0], line[1],
        line[2], line[3]);
}

static void test_nets_packets(void)
{
    const backend_t *b = backend("nets", "procfs_throughput");

    /* 10000 packets in a second are 1 %. */
    put_netdev(0, 0, 500000, 1000000);
    INTP_EXPECT_EQ(b->init(), 0);
    put_netdev(10000, 77, 510000, 1010000);
    EXPECT_SAMPLE(b, 1, 3);

    take("/proc/net/dev");
    EXPECT_SAMPLE(b, 1, UNREAD);
    put_netdev(10000, 77, 530000, 1010000);
    EXPECT_SAMPLE(b, 2, 1);

    /* One goes away, and comes with what it counted elsewhere. */
    put_netdev(10000, 77, 540000, -1);
    EXPECT_SAMPLE(b, 1, 1);
    put_netdev(10000, 77, 550000, 7000000);
    EXPECT_SAMPLE(b, 1, 1);
    put_netdev(10000, 77, 550000, 7020000);
    EXPECT_SAMPLE(b, 1, 2);

    /* All that is left started over. */
    put_netdev(-1, 77, 5, -1);
    EXPECT_SAMPLE(b, 1, REBASED);
    put_netdev(-1, 77, 20005, -1);
    EXPECT_SAMPLE(b, 1, 2);
    b->cleanup();
}

/* ---- netp --------------------------------------------------------------- */

static void put_lo(unsigned int index)
{
    put("/sys/class/net/lo/ifindex", "%u\n", index);
    put("/sys/class/net/lo/statistics/rx_bytes", "5\n");
    put("/sys/class/net/lo/statistics/tx_bytes", "5\n");
}

/* After nsenter -n, /sys is that of another network namespace: procfs comes
 * first, and sysfs leaves out what is not in our own. */
static void test_netp_host(void)
{
    const backend_t *b = backend("netp", "sysfs");
    metric_t *netp = metric("netp");
    int first = 0;

    while (strcmp(netp->backends[first]->backend_id, "procfs") != 0 &&
           netp->backends[first] != b)
        first++;
    INTP_EXPECT_STREQ(netp->backends[first]->backend_id, "procfs");

    target.iface = "lo";
    intp_target_set(&target);
    put_lo(if_nametoindex("lo"));
    INTP_EXPECT_EQ(b->init(), 0);
    put_lo(if_nametoindex("lo") + 1);
    EXPECT_SAMPLE(b, 1, UNREAD);
    b->cleanup();
    INTP_EXPECT_EQ(b->init(), -1);
    b->cleanup();
    target.iface = NULL;
    intp_target_set(&target);
}

/* The interface intp-tap has one count in our network namespace, and another
 * one in the /sys of the namespace that intp was started from. */
static void put_tap(int here, int there)
{
    put("/proc/net/dev",
        "h1\nh2\n  eth0: 99999 1 0 0 0 0 0 0 0 1 0 0 0 0 0 0\n"
        "intp-tap: %d 1 0 0 0 0 0 0 0 1 0 0 0 0 0 0\n",
        here);
    put("/sys/class/net/intp-tap/ifindex", "7\n");
    put("/sys/class/net/intp-tap/statistics/rx_bytes", "%d\n", there);
    put("/sys/class/net/intp-tap/statistics/tx_bytes", "0\n");
}

static void test_netp_tap(void)
{
    const backend_t *b = backend("netp", "tap");
    double t[4], v;

    target.tap_iface = "intp-tap";
    target.nic_speed_bps_override = 1000000000;
    intp_target_set(&target);
    INTP_EXPECT_EQ(backend("netp", "sysfs")->probe(), -1);
    INTP_EXPECT_EQ(backend("netp", "procfs")->probe(), -1);

    put_tap(1000, 5000);
    INTP_EXPECT_EQ(b->probe(), 0);
    t[0] = intp_now();
    INTP_EXPECT_EQ(b->init(), 0);
    t[1] = intp_now();
    put_tap(1100, 900000);
    t[2] = intp_now();
    v = sample(b, 1);
    t[3] = intp_now();

    /* 100 bytes in this time, as a percentage of 1e9 a second. */
    INTP_EXPECT(v >= 100 / 1e7 / (t[3] - t[0]) * 0.999 &&
                v <= 100 / 1e7 / (t[2] - t[1]) * 1.001);

    /* It goes away, and only the other one is left. */
    put("/proc/net/dev", "h1\nh2\n");
    EXPECT_SAMPLE(b, 1, UNREAD);
    INTP_EXPECT_EQ(b->probe(), -1);
    b->cleanup();
    INTP_EXPECT_EQ(b->init(), -1);
    target.tap_iface = NULL;
    target.nic_speed_bps_override = 0;
    intp_target_set(&target);
}

/* ---- blk ---------------------------------------------------------------- */

/* Of each disk "<name> <ms busy> [<requests done> [<waiting> [<ms of these
 * requests> [<discards done>]]]]", as many reads as writes; "" ends the list.
 * Without the time of the requests it is as long as the disk was busy. The sum
 * of these times that the kernel has as well, after the ms busy, is 0 on Linux
 * 5.4 when they are short. */
static void put_disks(const char *const *d)
{
    char text[2048];
    size_t n = 0;

    for (int i = 0; d[i][0]; i++) {
        char p[96], name[32], stat[128];
        unsigned int ms = 0, done = 0, waiting = 0, took;
        unsigned int discards = 1;

        if (sscanf(d[i], "%31s %u %u %u %u %u", name, &ms, &done, &waiting,
                   &took, &discards) < 5)
            took = ms;
        snprintf(stat, sizeof(stat),
                 "%u 0 40 %u %u 0 48 %u %u %u 0 %u 0 8 %u 1 9\n",
                 (done + 1) / 2, took - took / 3 * 2, done / 2, took / 3,
                 waiting, ms, discards, took / 3);
        n += (size_t)snprintf(text + n, sizeof(text) - n, "%4d %7d %s %s", 8, i,
                              name, stat);
        snprintf(p, sizeof(p), "/sys/class/block/%s/stat", name);
        put(p, "%s", stat);
        /* A volume has no queue, and a partition that of its disk. */
        snprintf(p, sizeof(p), "/sys/class/block/%s/partition", name);
        if (strncmp(name, "dm-", 3) == 0 || access(in_root(p), F_OK) == 0)
            continue;
        snprintf(p, sizeof(p), "/sys/class/block/%s/mq/0/cpu_list", name);
        put(p, "0\n");
    }
    put("/proc/diskstats", "%s", text);
}

#define DISKS(...) put_disks((const char *const[]){__VA_ARGS__, ""})

static void put_iostats(const char *disk, int v)
{
    char p[96];

    snprintf(p, sizeof(p), "/sys/class/block/%s/queue/iostats", disk);
    put(p, "%d\n", v);
}

static void set_disk(const char *name)
{
    target.disk = name;
    intp_target_set(&target);
}

/* Every whole disk, whatever its name, and only those. */
static void test_blk_disks(void)
{
    const backend_t *b = backend("blk", "diskstats");

    put("/sys/class/block/sda1/partition", "1\n");
    put("/sys/class/block/bcache0/slaves/sda", "a link\n");
    DISKS("sda 1000", "sda1 9000", "nvme0n1 500", "nvme0n1p1 9000", "rbd0 100",
          "md0 9000", "loop0 9000", "dm-0 9000", "zram0 9000", "zd0 9000",
          "md_data 9000", "sr0 9000", "fd0 9000", "bcache0 9000", "xvda1 9000");
    /* Nothing tells what this one is. */
    remove_tree(in_root("/sys/class/block/xvda1"));
    set_disk(NULL);
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 1100", "sda1 9100", "nvme0n1 550", "nvme0n1p1 9050", "rbd0 120",
          "md0 9999", "loop0 9999", "dm-0 9999", "zram0 9999", "zd0 9999",
          "md_data 9999", "sr0 9999", "fd0 9999", "bcache0 9999", "xvda1 9999");
    remove_tree(in_root("/sys/class/block/xvda1"));
    EXPECT_SAMPLE(b, 1, 17);

    /* The file cannot be read: the next value covers that time too. */
    take("/proc/diskstats");
    EXPECT_SAMPLE(b, 1, UNREAD);
    DISKS("sda 1300", "nvme0n1 550", "rbd0 120");
    EXPECT_SAMPLE(b, 2, 10);

    /* A disk comes, starts over, and goes. */
    DISKS("sda 1300", "nvme0n1 600", "rbd0 120", "sdb 50");
    EXPECT_SAMPLE(b, 1, 10);
    DISKS("sda 1400", "nvme0n1 600", "rbd0 120", "sdb 3");
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sda 1400", "rbd0 120", "sdb 13");
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sda 1400", "rbd0 130", "sdb 23");
    EXPECT_SAMPLE(b, 1, 2);

    /* What it did before nobody knows, and it is not of one second. */
    DISKS("sda 1450", "rbd0 130", "sdb 23", "sdc 1001");
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sda 1500", "rbd0 130", "sdb 23", "sdc 1011");
    EXPECT_SAMPLE(b, 1, 6);

    /* No disk at all is not an idle one. */
    DISKS("loop0 9000");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, REBASED);
    b->cleanup();
}

/* The disk of --disk goes away and comes back. */
static void test_blk_one(const char *id)
{
    const backend_t *b = backend("blk", id);

    set_disk("sdc");
    DISKS("sda 1000", "sdc 1000");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 1500", "sdc 1100");
    EXPECT_SAMPLE(b, 1, 10);
    remove_tree(in_root("/sys/class/block/sdc"));
    DISKS("sda 2000");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sda 2500", "sdc 200");
    EXPECT_SAMPLE(b, 1, 20);

    /* The kernel counts nothing: that is not an idle disk. */
    put_iostats("sdc", 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, REBASED);
    put_iostats("sdc", 1);
    DISKS("sda 2500", "sdc 210");
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sda 2500", "sdc 260");
    EXPECT_SAMPLE(b, 1, 5);
    EXPECT_SAMPLE(b, 1, 0);

    /* Some drivers count even so, and of a disk with a request intp cannot
     * ask for the flag. */
    put_iostats("sdc", 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sda 2500", "sdc 300");
    EXPECT_SAMPLE(b, 1, 4);
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sda 2500", "sdc 310 0 1");
    EXPECT_SAMPLE(b, 1, REBASED);
    b->cleanup();

    /* A partition has the flag of its disk. */
    put("/sys/devices/sdd/queue/iostats", "0\n");
    put("/sys/devices/sdd/sdd1/partition", "1\n");
    INTP_EXPECT(symlink("../../devices/sdd/sdd1",
                        in_root("/sys/class/block/sdd1")) == 0);
    DISKS("sdd1 100");
    set_disk("sdd1");
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    b->cleanup();
    take("/sys/class/block/sdd1");

    /* These count whatever it is, so this one is idle. */
    DISKS("drbd0 100");
    put_iostats("drbd0", 0);
    set_disk("drbd0");
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();
    set_disk(NULL);
    remove_tree(in_root("/sys/class/block/sdc"));
}

/* A disk that nobody measures does not hide the others. */
static void test_blk_some(void)
{
    const backend_t *b = backend("blk", "diskstats");

    put_iostats("sdc", 1);
    DISKS("sda 1000", "sdc 1000");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 1100", "sdc 1050");
    EXPECT_SAMPLE(b, 1, 15);
    put_iostats("sdc", 0);
    DISKS("sda 1200", "sdc 1050");
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sda 1300", "sdc 1050");
    EXPECT_SAMPLE(b, 1, 10);
    b->cleanup();
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 1400", "sdc 1050");
    EXPECT_SAMPLE(b, 1, 10);
    b->cleanup();
    remove_tree(in_root("/sys/class/block/sdc"));
}

/* What a sample says. */
static const char *said(const backend_t *b)
{
    static char text[512];
    int fds[2], err = dup(STDERR_FILENO);
    ssize_t n;

    INTP_EXPECT(pipe(fds) == 0 && dup2(fds[1], STDERR_FILENO) >= 0);
    (void)sample(b, 1);
    INTP_EXPECT(dup2(err, STDERR_FILENO) >= 0);
    close(err);
    close(fds[1]);
    n = read(fds[0], text, sizeof(text) - 1);
    close(fds[0]);
    text[n > 0 ? n : 0] = '\0';
    return text;
}

/* Why there is no value for a disk is said once. */
static void test_blk_messages(void)
{
    const backend_t *b = backend("blk", "diskstats");
    char disk[] = "sda";

    for (; disk[2] <= 'f'; disk[2]++) put_iostats(disk, 0);
    put("/sys/class/block/sdb/size", "0\n"); /* no medium */
    DISKS("sda 0", "sdb 0", "sdc 0", "sdd 0", "sde 0", "sdf 0");
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT_STREQ(said(b), "warning: blk cannot measure sda, sdc, sdd, sde "
                               "and 1 more: the kernel does not count the "
                               "I/O of a disk while its queue/iostats is "
                               "0\n");
    INTP_EXPECT_STREQ(said(b), "");
    b->cleanup();

    /* A request may take a second. */
    set_disk("sda");
    DISKS("sda 0 0 1");
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT_STREQ(said(b), "");
    INTP_EXPECT_STREQ(said(b), "warning: blk cannot measure sda: it has "
                               "requests, but the kernel shows no busy "
                               "time (queue/iostats is 0, or the disk does "
                               "not answer)\n");
    INTP_EXPECT_STREQ(said(b), "");
    b->cleanup();

    /* That of a RAM disk never counts, whatever the flag is. */
    set_disk("ram0");
    put_iostats("ram0", 1);
    DISKS("ram0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT_STREQ(said(b), "warning: blk cannot measure ram0: the kernel "
                               "does not count the I/O of a RAM disk\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    b->cleanup();
    remove_tree(in_root("/sys/class/block/ram0"));
    set_disk("zram0"); /* and that of this one always does */
    put_iostats("zram0", 0);
    DISKS("zram0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    INTP_EXPECT_STREQ(said(b), "");
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();
    remove_tree(in_root("/sys/class/block/zram0"));
    set_disk(NULL);
    for (disk[2] = 'a'; disk[2] <= 'f'; disk[2]++) {
        char p[64];

        snprintf(p, sizeof(p), "/sys/class/block/%s", disk);
        remove_tree(in_root(p));
    }
}

/* Requests that do not end. */
static void test_blk_waiting(const char *id)
{
    const backend_t *b = backend("blk", id);

    kernel = "5.15.0-1-generic";
    set_disk("sdc");
    put_iostats("sdc", 1);
    DISKS("sdc 100 5 0");
    INTP_EXPECT_EQ(b->init(), 0);

    /* Many are so fast that the clock does not move. */
    put_iostats("sdc", 0);
    DISKS("sdc 100 6 0");
    EXPECT_SAMPLE(b, 1, 0);
    DISKS("sdc 100 7 0");
    EXPECT_SAMPLE(b, 1, 0);
    DISKS("sdc 101 9 1");
    EXPECT_SAMPLE(b, 0.1, 1);

    /* Linux 5.15 counts the time of a long one at its end. The flag is not
     * read until then: one that takes half a minute is perhaps not one, but
     * many that are not counted. */
    for (int k = 0; k < 30; k++) EXPECT_SAMPLE(b, 1, 99);
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sdc 32101 10 1");
    EXPECT_SAMPLE(b, 0.5, 99);
    DISKS("sdc 32111 11 0");
    EXPECT_SAMPLE(b, 0.5, 2);
    DISKS("sdc 3411 11 0");
    EXPECT_SAMPLE(b, 0.5, REBASED);

    /* It shows also those that it does not count. The flag is not read
     * again before they end, and is then on, for an idle disk too. */
    EXPECT_SAMPLE(b, 1, REBASED);
    put_iostats("sdc", 1);
    DISKS("sdc 3411 11 2");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sdc 3411 11 0");
    EXPECT_SAMPLE(b, 1, REBASED);
    EXPECT_SAMPLE(b, 1, 0);
    DISKS("sdc 3421 12 0");
    EXPECT_SAMPLE(b, 1, 1);
    DISKS("sdc 3441 12 0");
    EXPECT_SAMPLE(b, 1, 2);
    EXPECT_SAMPLE(b, 1, 0);
    DISKS("sdc 3441 12 1");
    EXPECT_SAMPLE(b, 1, REBASED);

    /* Another disk by the same name. */
    DISKS("sdc 3451 2 0");
    EXPECT_SAMPLE(b, 1, REBASED);
    b->cleanup();

    /* Later kernels bring the time up to date when it is read: a request
     * without any has just come. Not so when nothing was counted before,
     * nor when the flag was off. */
    kernel = "6.1.0-1-amd64";
    DISKS("sdc 100 5 1");
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sdc 200 6 1");
    EXPECT_SAMPLE(b, 1, 10);
    EXPECT_SAMPLE(b, 1, 0);
    EXPECT_SAMPLE(b, 1, 0);
    put_iostats("sdc", 0);
    DISKS("sdc 200 6 0");
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sdc 200 6 1");
    EXPECT_SAMPLE(b, 1, REBASED);
    put_iostats("sdc", 1);
    b->cleanup();
    kernel = "6.12.0";
    set_disk(NULL);
    if (strcmp(id, "sysfs") == 0) return;

    /* One disk that takes long is one disk, and does not hide another. */
    kernel = "5.15.0-1-generic";
    DISKS("sda 1000 5 0", "sdc 0 5 1");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 1100 6 0", "sdc 0 5 1");
    EXPECT_SAMPLE(b, 1, 10);
    DISKS("sda 1100 6 0", "sdc 9000 6 0");
    EXPECT_SAMPLE(b, 10, 90);
    b->cleanup();
    kernel = "6.12.0";
    remove_tree(in_root("/sys/class/block/sdc"));
}

/* Linux 5.15 counts a whole timer tick when a request starts. */
static void test_blk_short(const char *id)
{
    const backend_t *b = backend("blk", id);

    kernel = "5.15.0-1-generic";
    set_disk("sdc");
    put_iostats("sdc", 1);
    DISKS("sdc 1000 100 0 4294967290");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sdc 1900 350 0 44");
    EXPECT_SAMPLE(b, 1, 5);

    /* Eight at a time, and a tick of 10 ms at most from before. */
    DISKS("sdc 2400 450 0 4044");
    EXPECT_SAMPLE(b, 1, 51);
    DISKS("sdc 2900 550 0 8044");
    EXPECT_SAMPLE(b, 1, 50);

    /* The tick of one that has not ended is of the next sample. */
    DISKS("sdc 3304 650 1 8094");
    EXPECT_SAMPLE(b, 1, 5);
    DISKS("sdc 3310 651 0 8110");
    EXPECT_SAMPLE(b, 1, 1.6);
    DISKS("sdc 3314 651 1 8110");
    EXPECT_SAMPLE(b, 1, 0);
    DISKS("sdc 3714 652 0 8514");
    EXPECT_SAMPLE(b, 1, 40.4);

    /* So fast that their time is less than a millisecond, and one that is
     * left has nothing to do with what comes much later. */
    DISKS("sdc 3718 653 0 8514");
    EXPECT_SAMPLE(b, 1, 0);
    EXPECT_SAMPLE(b, 1, 0);
    DISKS("sdc 3818 663 0 9514");
    EXPECT_SAMPLE(b, 1, 10);

    b->cleanup();

    /* A new disk, busier than it can have been. */
    if (strcmp(id, "diskstats") == 0) {
        set_disk(NULL);
        DISKS("sda 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("sda 0", "sdc 1100 7 0 3");
        EXPECT_SAMPLE(b, 1, REBASED);
        b->cleanup();
        set_disk("sdc");
    }

    /* Later kernels count the ticks in which one waits. That is right in
     * the mean, but no more than they took is when none is left. */
    kernel = "6.10.0";
    DISKS("sdc 1000 100 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sdc 1200 200 1 50");
    EXPECT_SAMPLE(b, 1, 20);
    DISKS("sdc 2200 200 1 50");
    EXPECT_SAMPLE(b, 1, 99);
    DISKS("sdc 2400 300 0 100");
    EXPECT_SAMPLE(b, 1, 5.2);
    b->cleanup();

    /* A tick is longer than these samples, and the disk does not answer.
     * What is left of its ticks does not hide that it is not counted any
     * more. */
    DISKS("sdc 1000 100 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sdc 1004 100 1");
    for (int k = 0; k < 3; k++) EXPECT_SAMPLE(b, 0.001, 99);
    DISKS("sdc 1008 100 1");
    EXPECT_SAMPLE(b, 0.002, 99);
    EXPECT_SAMPLE(b, 0.002, 99);
    EXPECT_SAMPLE(b, 0.002, 50);
    EXPECT_SAMPLE(b, 0.002, 0);
    DISKS("sdc 1012 101 0");
    EXPECT_SAMPLE(b, 0.001, 99);
    put_iostats("sdc", 0);
    EXPECT_SAMPLE(b, 0.001, REBASED);
    put_iostats("sdc", 1);
    b->cleanup();

    /* Before that they go by the time of the requests too. While none of
     * them ends the disk is busy, and none is left when all have. */
    kernel = "5.15.0-1-generic";
    DISKS("sdc 1000 100 8 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sdc 1004 110 8 8");
    EXPECT_SAMPLE(b, 0.001, 99);
    DISKS("sdc 1004 120 8 16");
    EXPECT_SAMPLE(b, 0.001, 99);
    EXPECT_SAMPLE(b, 0.001, 99);
    DISKS("sdc 1004 128 0 24");
    EXPECT_SAMPLE(b, 0.001, 99);
    EXPECT_SAMPLE(b, 0.001, 0);
    DISKS("sdc 1008 128 1 24");
    EXPECT_SAMPLE(b, 0.004, 0);
    DISKS("sdc 1008 129 0 27");
    EXPECT_SAMPLE(b, 0.004, 75);
    DISKS("sdc 1012 130 0 28");
    EXPECT_SAMPLE(b, 0.004, 25);
    EXPECT_SAMPLE(b, 0.004, 0);
    DISKS("sdc 1012 131 0 32");
    EXPECT_SAMPLE(b, 0.004, 0);

    /* It does not answer, and gets more of them. */
    DISKS("sdc 1016 131 1 32");
    EXPECT_SAMPLE(b, 1, 0);
    DISKS("sdc 1020 131 2 32");
    EXPECT_SAMPLE(b, 1, 99);
    DISKS("sdc 1024 131 3 32");
    EXPECT_SAMPLE(b, 1, 99);
    DISKS("sdc 1070 134 0 92");
    EXPECT_SAMPLE(b, 1, 4.6);

    /* One of 250 ms, the count of which comes at its end. The time of the
     * samples before is not of the next one, with eight at a time. */
    DISKS("sdc 1074 134 1 92");
    EXPECT_SAMPLE(b, 0.1, 0);
    EXPECT_SAMPLE(b, 0.1, 99);
    DISKS("sdc 1320 135 0 342");
    EXPECT_SAMPLE(b, 0.1, 99);
    DISKS("sdc 1336 143 0 422");
    EXPECT_SAMPLE(b, 0.1, 16);

    /* As many as before wait, but perhaps not one that was there: then the
     * count tells. */
    DISKS("sdc 1340 143 4 422");
    EXPECT_SAMPLE(b, 0.1, 0);
    DISKS("sdc 1360 146 4 722");
    EXPECT_SAMPLE(b, 0.1, 99);
    DISKS("sdc 1380 150 4 1122");
    EXPECT_SAMPLE(b, 0.1, 20);
    DISKS("sdc 1400 152 2 1522");
    EXPECT_SAMPLE(b, 0.1, 99);
    DISKS("sdc 1420 152 0 1922");
    EXPECT_SAMPLE(b, 0.1, 20);
    b->cleanup();
    DISKS("sdc 1420 152 4 1922");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sdc 1424 156 5 1926");
    EXPECT_SAMPLE(b, 0.1, 4);

    /* One of two that were there still is, and nothing new has come. The
     * other one is not one that the kernel counts. */
    DISKS("sdc 1428 160 1 1930");
    EXPECT_SAMPLE(b, 0.1, 99);
    DISKS("sdc 1432 160 0 1930");
    EXPECT_SAMPLE(b, 0.1, 0);

    /* No request has ended: the disk was busy in each of these ticks. That
     * of a single one tells nothing yet. */
    DISKS("sdc 1452 160 3 1930");
    EXPECT_SAMPLE(b, 0.1, 24);
    DISKS("sdc 1462 163 0 1960");
    EXPECT_SAMPLE(b, 0.1, 10);
    DISKS("sdc 1472 163 1 1960");
    EXPECT_SAMPLE(b, 0.1, 0);
    DISKS("sdc 1472 164 0 1968");
    EXPECT_SAMPLE(b, 0.1, 8);
    b->cleanup();

    /* That it counts one now does not mean that it counts another one that
     * comes later. */
    DISKS("sdc 1420 153 0 1922");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sdc 1424 154 0 1923");
    EXPECT_SAMPLE(b, 0.1, 1);
    DISKS("sdc 1424 154 1 1923");
    EXPECT_SAMPLE(b, 0.1, REBASED);
    DISKS("sdc 1424 155 0 1923");
    EXPECT_SAMPLE(b, 0.1, 0);
    b->cleanup();
    DISKS("sdc 1420 152 0 1922");
    INTP_EXPECT_EQ(b->init(), 0);

    /* The kernel counts nothing for one that starts in the same tick as
     * the last one: only later it means that the flag is off. */
    DISKS("sdc 1424 153 0 1923");
    EXPECT_SAMPLE(b, 0.002, 50);
    DISKS("sdc 1424 153 1 1923");
    EXPECT_SAMPLE(b, 0.002, 0);
    EXPECT_SAMPLE(b, 0.002, 99);
    DISKS("sdc 1424 154 0 1927");
    EXPECT_SAMPLE(b, 0.002, 50);
    EXPECT_SAMPLE(b, 0.011, 0);
    DISKS("sdc 1424 154 1 1927");
    EXPECT_SAMPLE(b, 0.002, REBASED);
    EXPECT_SAMPLE(b, 0.002, REBASED);
    DISKS("sdc 1424 155 0 1927");
    EXPECT_SAMPLE(b, 0.002, 0);
    put_iostats("sdc", 0);
    EXPECT_SAMPLE(b, 0.002, REBASED);
    DISKS("sdc 1424 155 1 1927");
    EXPECT_SAMPLE(b, 0.002, REBASED);
    EXPECT_SAMPLE(b, 0.002, REBASED);
    EXPECT_SAMPLE(b, 0.002, REBASED);
    put_iostats("sdc", 1);
    DISKS("sdc 1424 155 0 1927");
    EXPECT_SAMPLE(b, 0.002, REBASED);

    /* Discards have a number of their own. */
    DISKS("sdc 1428 155 0 1927 2");
    EXPECT_SAMPLE(b, 0.002, 0);
    DISKS("sdc 1428 155 0 1928 3");
    EXPECT_SAMPLE(b, 0.002, 50);
    DISKS("sdc 1428 155 0 1928 4");
    EXPECT_SAMPLE(b, 0.002, 0);
    DISKS("sdc 1428 155 1 1929 5");
    EXPECT_SAMPLE(b, 0.002, 50);
    DISKS("sdc 1432 155 1 1934 6");
    EXPECT_SAMPLE(b, 1, 0.5);
    b->cleanup();

    /* With a tick of 10 ms a sample lasts for a little less than two of
     * them, and the next one has none. */
    DISKS("sdc 1000 100 1 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sdc 1020 103 1 9");
    EXPECT_SAMPLE(b, 0.0099, 9 / 0.099);
    DISKS("sdc 1020 106 1 18");
    EXPECT_SAMPLE(b, 0.0099, 9 / 0.099);

    /* What one had counted before is not of the next sample. */
    DISKS("sdc 1042 107 1 118");
    EXPECT_SAMPLE(b, 0.0099, 99);
    DISKS("sdc 1042 108 1 127");
    EXPECT_SAMPLE(b, 0.0099, 0);
    b->cleanup();

    /* Another disk does nothing. */
    if (strcmp(id, "diskstats") == 0) {
        set_disk(NULL);
        DISKS("sda 0", "sdc 1000 100 0 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("sda 0", "sdc 1004 100 1 0");
        EXPECT_SAMPLE(b, 1, 0);
        EXPECT_SAMPLE(b, 1, 99);
        DISKS("sda 0", "sdc 1008 100 2 0");
        EXPECT_SAMPLE(b, 1, 99);
        b->cleanup();
        set_disk("sdc");
    }

    /* Some kernels before 5.18 bring the time up to date as well when it is
     * read, and one request can be all that there is. */
    kernel = "4.18.0-477.27.1.el8_8.x86_64";
    DISKS("sdc 1000 100 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sdc 1600 100 1 0");
    EXPECT_SAMPLE(b, 1, 60);
    DISKS("sdc 2600 100 1 0");
    EXPECT_SAMPLE(b, 1, 99);
    DISKS("sdc 2900 101 0 1900");
    EXPECT_SAMPLE(b, 1, 30);

    /* One that is left has no time yet, but only the ticks in which each
     * started and ended are uncertain. When more are gone than have ended,
     * all is, and when none is left, their time is right. */
    DISKS("sdc 3500 102 1 2100");
    EXPECT_SAMPLE(b, 1, 57);
    DISKS("sdc 4500 103 1 2772");
    EXPECT_SAMPLE(b, 1, 98);
    DISKS("sdc 4900 104 3 2777");
    EXPECT_SAMPLE(b, 1, 36);
    DISKS("sdc 5300 105 1 2782");
    EXPECT_SAMPLE(b, 1, 0.5);
    DISKS("sdc 5310 106 0 2783");
    EXPECT_SAMPLE(b, 1, 0.1);

    /* Ten of 0.2 ms, each around the end of a tick of 10 ms. */
    DISKS("sdc 5510 116 1 2785");
    EXPECT_SAMPLE(b, 1, 0.2);

    /* No number is too high. */
    DISKS("sdc 5610 9223372036854775807 1 2885");
    EXPECT_SAMPLE(b, 1, 10);
    b->cleanup();

    /* Which kernels need the time of the requests: none before 5.0, later
     * ones for all, and those of today when none is left. From 5.18 to 6.9
     * one can be there that they do not show, as while the disk writes its
     * cache: their count is taken as it is. */
    enum { OLD, LATE, HIDES, NOW };
    static const double reads[3][4] = {
        {60, 5, 60, 5.2}, {0, REBASED, 0, 1}, {99, 99, 99, REBASED}};
    static const struct {
        const char *kernel;
        int kind;
    } v[] = {
        {"6.12.0", NOW},
        {"6.10.0", NOW},
        {"6.9.12-amd64", HIDES},
        {"6.8.0-163-generic", HIDES},
        {"6.4.0-150600.23.25-default", HIDES},
        {"6.1.0-59-amd64", HIDES},
        {"5.18.0-1-amd64", HIDES},
        {"5.17.15-76051715-generic", LATE},
        {"5.14.0-70.13.1.el9_0.x86_64", LATE},
        {"5.14.0-427.42.1.el9_4.x86_64", LATE},
        {"5.14.0-503.11.1.el9_5.x86_64", NOW},
        {"5.14.0-1054-oem", LATE},
        {"5.14.21-150500.55.19-default", LATE},
        {"5.15.0-605.1.el9uek.x86_64", LATE},
        {"5.4.17-2136.330.7.1.el8uek.x86_64", LATE},
        {"5.0.0-65-generic", LATE},
        {"4.20.17-042017-generic", OLD},
        {"4.19.0-27-amd64", OLD},
        {"4.18.0-25-generic", OLD},
        {"4.12.14-122.37-default", OLD},
        {"4.18.0-372.9.1.el8.x86_64", LATE},
        {"4.18.0-553.el8_10.x86_64", LATE},
        {"4.18.0-553.16.1.el8_10.x86_64", LATE},
        {"4.18.0-553.22.1.el8_10.x86_64", NOW},
    };

    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        kernel = v[i].kernel;
        DISKS("sdc 1000 100 0 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("sdc 1600 200 0 50");
        EXPECT_SAMPLE(b, 1, reads[0][v[i].kind]);
        DISKS("sdc 1600 200 1 50");
        EXPECT_SAMPLE(b, 1, reads[1][v[i].kind]);
        b->cleanup();

        /* The one that ends began before the last reading. */
        DISKS("sdc 1000 100 0 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("sdc 2300 101 0 1400");
        EXPECT_SAMPLE(b, 1, reads[2][v[i].kind]);
        b->cleanup();
    }
    kernel = "6.12.0";
    set_disk(NULL);
    remove_tree(in_root("/sys/class/block/sdc"));
}

/* A volume counts a request when it starts. Its disk does not answer, and more
 * and more of them come. For a disk the same numbers are of requests that have
 * ended. */
static void test_blk_volume(const char *id)
{
    static const char *const v[] = {
        "996 100 0 0",      "1000 100 1 0",     "1400 200 101 0",
        "1800 300 201 0",   "2200 400 1 9000",  "2204 402 1 9002",
        "2208 403 2 9002",  "2708 503 2 29002", "2712 504 3 29002",
        "2716 509 3 29007", "2720 509 0 29013", "2760 512 3 29013",
    };
    static const double busy[2][12] = {
        {0, 0, 99, 40, 0.2, 0, 50.6, 99, 0.4, 0.4, 0, 99},
        {0, 99, 99, 40, 0.2, 99, 50, 99, 0.4, 0.4, 4, 99},
    };
    static const char *const names[] = {"sdc", "sde1", "dm-0", "sdc"};
    const backend_t *b = backend("blk", id);

    kernel = "5.15.0-1-generic";
    put("/sys/devices/sde/mq/0/cpu_list", "0\n");
    put("/sys/devices/sde/sde1/partition", "1\n");
    INTP_EXPECT(symlink("../../devices/sde/sde1",
                        in_root("/sys/class/block/sde1")) == 0);
    for (int k = 0; k < 4; k++) {
        /* The last one is a disk that /sys does not show. */
        if (k == 3 && strcmp(id, "sysfs") == 0) break;
        set_disk(names[k]);
        for (int i = 0; i < 13; i++) {
            char line[48];

            snprintf(line, sizeof(line), "%s %s", names[k], v[i < 12 ? i : 11]);
            DISKS(line);
            if (k == 3) remove_tree(in_root("/sys/class/block/sdc"));
            if (i == 0)
                INTP_EXPECT_EQ(b->init(), 0);
            else
                EXPECT_SAMPLE(b, 1, busy[k == 2][i - 1]);
        }
        b->cleanup();
    }
    kernel = "6.12.0";
    set_disk(NULL);
    take("/sys/class/block/sde1");
    remove_tree(in_root("/sys/class/block/sdc"));
    remove_tree(in_root("/sys/class/block/dm-0"));
}

/* Linux 5.4 shows those that wait for a partition only there. */
static void test_blk_partitions(void)
{
    const backend_t *b = backend("blk", "diskstats");

    kernel = "5.4.0-200-generic";
    put("/sys/class/block/sda1/partition", "1\n");
    put("/sys/class/block/sda12/partition", "12\n");
    put("/sys/class/block/nvme0n1p1/partition", "1\n");
    for (int named = 0; named < 2; named++) {
        set_disk(named ? "sda" : NULL);
        DISKS("sda 1000 100 0 0", "sda1 900 90 1 0", "sda12 0 0 1 0",
              "sdaa 0 0 0 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("sda 1004 101 0 9", "sda1 904 91 0 9", "sda12 0 0 1 0",
              "sdaa 0 0 0 0");
        EXPECT_SAMPLE(b, 1, 99);
        DISKS("sda 1008 102 0 2009", "sda1 904 91 0 9", "sda12 4 1 0 2000",
              "sdaa 0 0 0 0");
        EXPECT_SAMPLE(b, 1, 0.4);
        b->cleanup();

        /* What waits for another disk does not count here. */
        DISKS("sda 1000 100 0 0", "sdaa 0 0 5 0", "sda1 0 0 5 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("sda 1004 100 0 0", "sdaa 0 0 5 0", "sda1 0 0 5 0");
        EXPECT_SAMPLE(b, 1, 0);
        DISKS("sda 1008 100 0 0", "dm-0 0 0 5 0", "sdaa 0 0 5 0");
        EXPECT_SAMPLE(b, 1, 0);
        DISKS("sda 1012 100 0 0", "dm-0 0 0 5 0", "sdaa 0 0 5 0");
        EXPECT_SAMPLE(b, 1, 0);
        b->cleanup();
    }
    DISKS("nvme0n1 1000 100 0 0", "nvme0n1p1 0 0 1 0");
    set_disk("nvme0n1");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("nvme0n1 1004 100 0 0", "nvme0n1p1 0 0 1 0");
    EXPECT_SAMPLE(b, 1, 99);
    DISKS("nvme0n1 1008 101 0 9", "nvme0n12 0 0 1 0");
    EXPECT_SAMPLE(b, 1, 0.4);
    DISKS("nvme0n1 1008 101 0 9", "nvme0n12 0 0 1 0");
    EXPECT_SAMPLE(b, 1, 0);
    b->cleanup();

    /* Later ones show them at the disk as well. */
    kernel = "5.15.0-1-generic";
    set_disk("sda");
    DISKS("sda 1000 100 1 0", "sda1 0 0 1 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 1004 101 1 4", "sda1 0 0 1 0");
    EXPECT_SAMPLE(b, 1, 0.4);
    b->cleanup();
    kernel = "6.12.0";
    set_disk(NULL);
    remove_tree(in_root("/sys/class/block/sda1"));
    remove_tree(in_root("/sys/class/block/sda12"));
    remove_tree(in_root("/sys/class/block/nvme0n1p1"));
}

/* What the disks have when intp reads them for the second time. */
static const char *const *second_look;

static void look_again(int n)
{
    if (n == 2) put_disks(second_look);
}

#define LATER(...)                                                             \
    do {                                                                       \
        static const char *const later_[] = {__VA_ARGS__, ""};                 \
                                                                               \
        second_look = later_;                                                  \
        disks.meanwhile = look_again;                                          \
        disks.n = 0;                                                           \
    } while (0)

static void put_part_of_sda(int part)
{
    char p[64];

    snprintf(p, sizeof(p), "/sys/class/block/sda%d/partition", part);
    put(p, "%d\n", part);
    snprintf(p, sizeof(p), "/sys/class/block/sda/sda%d/partition", part);
    put(p, "%d\n", part);
}

/* A disk is busy for at least as long as each of its partitions, and later
 * kernels can have counted more of that for them than for the disk. */
static void test_blk_busy_partitions(const char *id)
{
    const backend_t *b = backend("blk", id);
    bool sysfs = strcmp(id, "sysfs") == 0;

    put_part_of_sda(1);
    put_part_of_sda(2);
    put("/sys/class/block/sda/size", "1000000\n");
    set_disk("sda");
    DISKS("sda 1000 100 0", "sda1 1000 50 1", "sda2 1000 50 1", "sdb 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 1100 102 0", "sda1 1600 51 1", "sda2 1300 51 1", "sdb 900 9 0");
    EXPECT_SAMPLE(b, 1, 60);
    DISKS("sda 1800 104 0", "sda1 1900 52 1", "sda2 1700 52 1", "sdb 900 9 0");
    EXPECT_SAMPLE(b, 1, 70);
    DISKS("sda 1800 104 0", "sda1 2000 52 1", "sda2 2000 52 1", "sdb 900 9 0");
    EXPECT_SAMPLE(b, 1, 30);

    /* The time of a request that has not ended is added to that of the disk
     * after its counters have been read. */
    LATER("sda 2200 104 0", "sda1 2400 52 1", "sda2 2000 52 0");
    DISKS("sda 1800 104 0", "sda1 2400 52 1", "sda2 2000 52 0");
    EXPECT_SAMPLE(b, 1, 40);
    INTP_EXPECT_EQ(disks.n, 2);
    DISKS("sda 2400 105 1", "sda1 2600 53 1", "sda2 2000 52 0");
    EXPECT_SAMPLE(b, 1, 20);
    INTP_EXPECT_EQ(disks.n, 3);
    disks.meanwhile = NULL;

    /* A partition can come, start over, and go. */
    put_part_of_sda(3);
    DISKS("sda 2500 106 0", "sda1 10 1 0", "sda2 2000 52 0", "sda3 5000 9 0");
    EXPECT_SAMPLE(b, 1, 10);
    DISKS("sda 2500 106 0", "sda1 5 1 0", "sda2 2000 52 0", "sda3 5000 9 0");
    EXPECT_SAMPLE(b, 1, 0);
    DISKS("sda 2500 106 0", "sda1 10 1 0", "sda2 2000 52 0", "sda3 5000 9 0");
    EXPECT_SAMPLE(b, 1, 0.5);
    remove_tree(in_root("/sys/class/block/sda/sda2"));
    remove_tree(in_root("/sys/class/block/sda/sda3"));
    DISKS("sda 2600 107 0", "sda1 210 2 0");
    EXPECT_SAMPLE(b, 1, 20);
    b->cleanup();

    /* The disk itself may show nothing for a while. */
    DISKS("sda 0 0 0", "sda1 0 0 2");
    INTP_EXPECT_EQ(b->init(), 0);
    for (int k = 1; k < 8; k++) {
        char part[32];

        snprintf(part, sizeof(part), "sda1 %d 0 2", k * 500);
        DISKS("sda 0 0 0", part);
        if (k % 2)
            INTP_EXPECT_STREQ(said(b), "");
        else
            EXPECT_SAMPLE(b, 1, 50);
    }
    b->cleanup();

    /* Kernels before do not add anything when they are read. */
    kernel = "5.4.0-200-generic";
    DISKS("sda 0 0 0", "sda1 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    LATER("sda 0 0 0", "sda1 0 0 0");
    DISKS("sda 200 9 0 990", "sda1 900 1 1 900");
    EXPECT_SAMPLE(b, 1, 90);
    INTP_EXPECT_EQ(disks.n, 1);
    disks.meanwhile = NULL;
    b->cleanup();

    /* From 5.11 to 6.9 the disk shows those of the partitions, too. One of
     * these two was there all the time. */
    kernel = "5.15.0-1-generic";
    DISKS("sda 0 0 2", "sda1 0 0 1");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 4 1 1 4", "sda1 4 1 0 4");
    EXPECT_SAMPLE(b, 1, 99);
    b->cleanup();
    kernel = "6.12.0";

    DISKS("sda 0 0 0", "sda1 0 0 0", "sdb 0 0 0");
    if (sysfs) {
        INTP_EXPECT_EQ(b->init(), 0);
        block("/sys/class/block/sda1/stat");
        EXPECT_SAMPLE(b, 1, UNREAD);
        put("/sys/class/block/sda/stat", "\n"); /* it goes away */
        EXPECT_SAMPLE(b, 1, REBASED);
    } else {
        set_disk(NULL);
        INTP_EXPECT_EQ(b->init(), 0);
        LATER("sda 400 1 0", "sda1 400 1 1", "sdb 200 1 0");
        DISKS("sda 0 1 0", "sda1 300 1 1", "sdb 200 1 0");
        EXPECT_SAMPLE(b, 1, 60);
        disks.meanwhile = NULL;
        b->cleanup();

        /* It need not be the first disk. */
        put("/sys/class/block/sdb1/partition", "1\n");
        DISKS("sda 0 0 0", "sdb 0 0 0", "sdb1 0 0 0");
        INTP_EXPECT_EQ(b->init(), 0);
        LATER("sda 0 1 0", "sdb 400 1 0", "sdb1 400 1 1");
        DISKS("sda 0 1 0", "sdb 0 1 0", "sdb1 300 1 1");
        EXPECT_SAMPLE(b, 1, 40);
        disks.meanwhile = NULL;
        remove_tree(in_root("/sys/class/block/sdb1"));
    }
    b->cleanup();
    set_disk(NULL);
    remove_tree(in_root("/sys/class/block/sda1"));
    remove_tree(in_root("/sys/class/block/sda2"));
    remove_tree(in_root("/sys/class/block/sda3"));
    remove_tree(in_root("/sys/class/block/sda"));
    remove_tree(in_root("/sys/class/block/sdb"));
}

/* When several requests start at the same moment, later kernels can take the
 * time before them for busy. */
static void test_blk_together(const char *id)
{
    const backend_t *b = backend("blk", id);

    /* When none is left, the disk was busy for no longer than they took.
     * Else nothing tells. */
    put("/sys/devices/sde/mq/0/cpu_list", "0\n");
    put("/sys/devices/sde/sde1/partition", "1\n");
    INTP_EXPECT(symlink("../../devices/sde/sde1",
                        in_root("/sys/class/block/sde1")) == 0);
    for (int part = 0; part < 2; part++) {
        set_disk(part ? "sde1" : "sdc");
        DISKS(part ? "sde1 0 0 0 0" : "sdc 0 0 0 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS(part ? "sde1 800 4 0 30" : "sdc 800 4 0 30");
        EXPECT_SAMPLE(b, 1, 3.2);
        EXPECT_SAMPLE(b, 1, 0);
        DISKS(part ? "sde1 1600 8 4 60" : "sdc 1600 8 4 60");
        EXPECT_SAMPLE(b, 1, 80);
        DISKS(part ? "sde1 1700 12 0 460" : "sdc 1700 12 0 460");
        EXPECT_SAMPLE(b, 1, 10);
        b->cleanup();
    }

    /* So with what was left of the sample before. */
    set_disk("sdc");
    DISKS("sdc 0 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sdc 20 0 1 0");
    EXPECT_SAMPLE(b, 0.01, 99);
    DISKS("sdc 20 1 0 1");
    EXPECT_SAMPLE(b, 0.01, 30);
    b->cleanup();

    /* A sample can be shorter than a tick of 10 ms. The next ones get the
     * rest, which is never more than a tick, and need no request for it.
     * But one that is as long as a tick does. */
    DISKS("sdc 0 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sdc 10 1 0 0");
    EXPECT_SAMPLE(b, 0.001, 99);
    DISKS("sdc 20 2 0 0");
    for (int i = 0; i <= 10; i++) EXPECT_SAMPLE(b, 0.001, 99);
    EXPECT_SAMPLE(b, 0.001, 0);
    DISKS("sdc 30 3 0 0");
    EXPECT_SAMPLE(b, 0.001, 99);
    EXPECT_SAMPLE(b, 0.01, 0);
    EXPECT_SAMPLE(b, 0.001, 0);
    b->cleanup();

    /* The time before them can be from before the sample, but not when it
     * had requests then. A sample can have a tick too much. */
    DISKS("sdc 1000 100 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sdc 2012 100 4 0");
    EXPECT_SAMPLE(b, 1, REBASED);
    DISKS("sdc 3212 104 4 4000");
    EXPECT_SAMPLE(b, 1, 99);
    DISKS("sdc 3312 108 0 4400");
    EXPECT_SAMPLE(b, 1, 10);
    DISKS("sdc 4322 108 4 4400");
    EXPECT_SAMPLE(b, 1, 99);
    b->cleanup();

    /* A volume has the time of its requests in whole ticks. */
    set_disk("dm-0");
    DISKS("dm-0 0 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("dm-0 800 900 0 30");
    EXPECT_SAMPLE(b, 1, 80);
    b->cleanup();

    /* For a disk the kernel counts next to nothing of a long request with
     * short ones beside it, but all of it for their partition, however few
     * they are. That of a partition can be from before the sample as well,
     * and is not used then. */
    put_part_of_sda(1);
    put_part_of_sda(2);
    put("/sys/class/block/sda/size", "1000000\n");
    set_disk("sda");
    DISKS("sda 0 0 0 0", "sda1 0 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 100 4 0 910", "sda1 900 4 0 910");
    EXPECT_SAMPLE(b, 1, 90);
    DISKS("sda 200 8 1 1020", "sda1 1500 8 1 1020");
    EXPECT_SAMPLE(b, 1, 60);
    DISKS("sda 300 12 0 1930", "sda1 2300 12 0 1930");
    EXPECT_SAMPLE(b, 1, 80);
    DISKS("sda 500 16 3 1940", "sda1 3312 16 3 1940");
    EXPECT_SAMPLE(b, 1, 20);
    b->cleanup();

    /* Before Linux 6.10 the kernel does not show a request that waits in
     * the I/O scheduler, and has the time before the last reading at its
     * end. Those of Red Hat that count like 6.10 show it. */
    static const struct {
        const char *kernel;
        double reads;
    } v[] = {
        {"5.15.0-1-generic", 22},
        {"5.18.0-1-amd64", 22},
        {"6.8.0-163-generic", 22},
        {"6.9.12-amd64", 22},
        {"6.10.0", 90},
        {"5.14.0-427.13.1.el9_4.x86_64", 22},
        {"5.14.0-503.11.1.el9_5.x86_64", 90},
        {"4.18.0-553.16.1.el8_10.x86_64", 22},
        {"4.18.0-553.22.1.el8_10.x86_64", 90},
    };

    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        kernel = v[i].kernel;
        DISKS("sda 0 0 0 0", "sda1 0 0 0 0", "sda2 0 0 0 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("sda 980 190 32 30000", "sda1 980 190 32 30000", "sda2 0 0 0 0");
        EXPECT_SAMPLE(b, 1, 98);
        DISKS("sda 1200 235 0 45000", "sda1 1190 234 0 44100",
              "sda2 900 1 0 900");
        EXPECT_SAMPLE(b, 1, v[i].reads);
        b->cleanup();
    }

    /* One that is there is enough for others to wait. */
    kernel = "6.8.0-163-generic";
    DISKS("sda 0 0 1 0", "sda1 0 0 1 0", "sda2 0 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 200 2 0 1000", "sda1 200 1 0 200", "sda2 900 1 0 900");
    EXPECT_SAMPLE(b, 1, 20);
    b->cleanup();

    /* While no other partition has one, none waits, and one that is shown
     * does not. That of the disk can have ended before intp reads the line
     * of the partition. */
    for (int k = 0; k < 3; k++) {
        DISKS(k ? "sda 0 0 1 0" : "sda 0 0 0 0",
              k == 1 ? "sda1 0 0 1 0" : "sda1 0 0 0 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("sda 200 4 0 2000", "sda1 300 4 0 2000");
        EXPECT_SAMPLE(b, 1, 30);
        b->cleanup();
    }

    /* The rest of the tick of a partition is of its disk, too. */
    kernel = "6.12.0";
    DISKS("sda 0 0 0 0", "sda1 0 0 0 0", "sda2 0 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 0 1 0 1", "sda1 4 1 0 1");
    for (int i = 0; i < 4; i++) EXPECT_SAMPLE(b, 0.001, 99);
    EXPECT_SAMPLE(b, 0.001, 0);
    b->cleanup();
    set_disk(NULL);
    take("/sys/class/block/sde1");
    remove_tree(in_root("/sys/class/block/sda1"));
    remove_tree(in_root("/sys/class/block/sda2"));
    remove_tree(in_root("/sys/class/block/sda"));
    remove_tree(in_root("/sys/class/block/sdc"));
    remove_tree(in_root("/sys/class/block/dm-0"));
}

/* Linux 4.17 to 4.20 can count for the disk the time before each request of a
 * partition. */
static void test_blk_old_partitions(void)
{
    const backend_t *b = backend("blk", "diskstats");

    kernel = "4.19.0-27-amd64";
    put_part_of_sda(1);
    put_part_of_sda(2);
    set_disk("sda");
    DISKS("sda 0 0 0 0", "sda1 0 0 0 0", "sda2 0 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 990 10 0 2", "sda1 8 10 0 2", "sda2 0 0 0 0");
    EXPECT_SAMPLE(b, 1, 0.8);

    /* It is as busy as its partitions: at least as each of them, and at
     * most as all together. */
    DISKS("sda 1980 20 0 502", "sda1 308 15 0 322", "sda2 200 5 0 200");
    EXPECT_SAMPLE(b, 1, 50);
    DISKS("sda 2380 30 0 1002", "sda1 608 20 0 602", "sda2 400 10 0 400");
    EXPECT_SAMPLE(b, 1, 40);
    DISKS("sda 2480 40 0 1502", "sda1 908 25 0 902", "sda2 600 15 0 600");
    EXPECT_SAMPLE(b, 1, 30);

    /* One more request can have ended between the two lines, or have been
     * of the disk itself. */
    DISKS("sda 3380 51 0 1504", "sda1 916 35 0 904", "sda2 600 15 0 600");
    EXPECT_SAMPLE(b, 1, 0.8);
    DISKS("sda 4280 62 0 1656", "sda1 924 45 0 906", "sda2 600 15 0 600");
    EXPECT_SAMPLE(b, 1, 15.8);
    DISKS("sda 3380 51 0 1504", "sda1 916 35 0 904", "sda2 600 15 0 600");
    EXPECT_SAMPLE(b, 1, REBASED);

    /* Nobody knows when it has one, nor when a partition is new or starts
     * over. */
    DISKS("sda 4280 61 1 1506", "sda1 924 45 0 906", "sda2 600 15 0 600");
    EXPECT_SAMPLE(b, 1, 90);
    put_part_of_sda(3);
    DISKS("sda 5180 71 0 1508", "sda1 932 55 0 908", "sda2 600 15 0 600",
          "sda3 1 1 0 1");
    EXPECT_SAMPLE(b, 1, 90);
    DISKS("sda 6080 81 0 1510", "sda1 940 65 0 910", "sda2 0 0 0 0",
          "sda3 1 1 0 1");
    EXPECT_SAMPLE(b, 1, 90);

    /* They count right while the disk has requests of its own. */
    DISKS("sda 6080 81 1 1510", "sda1 940 65 0 910", "sda2 0 0 0 0",
          "sda3 1 1 0 1");
    EXPECT_SAMPLE(b, 1, 0);
    DISKS("sda 6180 91 1 2010", "sda1 1440 75 0 1410", "sda2 0 0 0 0",
          "sda3 1 1 0 1");
    EXPECT_SAMPLE(b, 1, 50);
    b->cleanup();

    /* A request that waits for a partition is not of the disk itself. */
    DISKS("sda 0 0 0 0", "sda1 0 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 900 10 0 102", "sda1 100 10 1 102");
    EXPECT_SAMPLE(b, 1, 10);
    b->cleanup();

    /* The rest of the ticks of the partitions is of the disk, too. */
    DISKS("sda 0 0 0 0", "sda1 0 0 0 0", "sda2 0 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 8 2 0 2", "sda1 4 1 0 1", "sda2 4 1 0 1");
    EXPECT_SAMPLE(b, 0.001, 99);
    EXPECT_SAMPLE(b, 0.005, 99);
    b->cleanup();

    /* A disk that is new. */
    set_disk(NULL);
    DISKS("sdb 0 0 0 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("sda 400 4 0 400", "sda1 300 4 0 300", "sdb 0 0 0 0");
    EXPECT_SAMPLE(b, 1, 40);
    b->cleanup();
    set_disk("sda");

    /* Linux 4.14 to 4.16 can count too little for the partitions, and 4.17
     * and 4.18 have the time of a request in whole ticks. */
    static const struct {
        const char *kernel;
        double reads;
    } v[] = {
        {"4.16.0-2-amd64", 90},
        {"4.17.0-1-amd64", 42},
        {"4.18.0-25-generic", 42},
        {"4.19.0-27-amd64", 40},
    };

    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
        kernel = v[i].kernel;
        DISKS("sda 0 0 0 0", "sda1 0 0 0 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("sda 900 14 0 902", "sda1 400 10 0 922");
        EXPECT_SAMPLE(b, 1, v[i].reads);
        b->cleanup();
    }
    kernel = "6.12.0";
    set_disk(NULL);
    remove_tree(in_root("/sys/class/block/sda1"));
    remove_tree(in_root("/sys/class/block/sda2"));
    remove_tree(in_root("/sys/class/block/sda3"));
    remove_tree(in_root("/sys/class/block/sda"));
    remove_tree(in_root("/sys/class/block/sdb"));
}

/* Names for which that of a partition is not enough, or another one. */
static void test_blk_names(void)
{
    const backend_t *b = backend("blk", "diskstats");

    set_disk("md_data");
    for (int part = 0; part < 2; part++) {
        if (part) put("/sys/class/block/md_data1/partition", "1\n");
        DISKS("md_data 0 0 1 0", "md_data1 0 0 1 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("md_data 0 0 1 0", "md_data1 700 0 1 0");
        if (part)
            EXPECT_SAMPLE(b, 1, 70);
        else
            EXPECT_SAMPLE(b, 1, REBASED);
        b->cleanup();
    }
    remove_tree(in_root("/sys/class/block/md_data"));
    remove_tree(in_root("/sys/class/block/md_data1"));

    /* A slash in the name is another character in /sys. */
    b = backend("blk", "sysfs");
    set_disk("etherd/e1.0");
    put("/sys/class/block/etherd!e1.0/etherd!e1.0p1/partition", "1\n");
    for (int k = 0; k < 2; k++) {
        put("/sys/class/block/etherd!e1.0/stat", "1 0 0 0 0 0 0 0 0 0 0\n");
        put("/sys/class/block/etherd!e1.0p1/stat", "1 0 0 0 0 0 0 0 1 %d 0\n",
            k * 700);
        if (k == 0)
            INTP_EXPECT_EQ(b->init(), 0);
        else
            EXPECT_SAMPLE(b, 1, 70);
    }
    b->cleanup();
    set_disk(NULL);
    remove_tree(in_root("/sys/class/block/etherd!e1.0"));
    remove_tree(in_root("/sys/class/block/etherd!e1.0p1"));
}

/* An NVMe disk with two paths has a line for each of the three. */
static void test_blk_paths(void)
{
    const backend_t *b = backend("blk", "diskstats");

    for (int named = 0; named < 2; named++) {
        set_disk(named ? "nvme0n1" : NULL);
        put_iostats("nvme0n1", 1);
        DISKS("nvme0c0n1 100", "nvme0n1 100", "nvme0c1n1 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("nvme0c0n1 200", "nvme0n1 250", "nvme0c1n1 50");
        EXPECT_SAMPLE(b, 1, 15);
        b->cleanup();

        /* Before Linux 6.2 the disk counts nothing, whatever its
         * flag says. */
        put_iostats("nvme0n1", named);
        DISKS("nvme0c0n1 100", "nvme0n1 0", "nvme0c1n1 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("nvme0c0n1 200", "nvme0n1 0", "nvme0c1n1 50");
        EXPECT_SAMPLE(b, 1, 15);

        /* No path counts either. */
        put_iostats("nvme0n1", 0);
        EXPECT_SAMPLE(b, 1, 0);
        put_iostats("nvme0c0n1", 0);
        EXPECT_SAMPLE(b, 1, 0);
        put_iostats("nvme0c1n1", 0);
        EXPECT_SAMPLE(b, 1, REBASED);
        EXPECT_SAMPLE(b, 1, REBASED);
        remove_tree(in_root("/sys/class/block/nvme0c0n1"));
        remove_tree(in_root("/sys/class/block/nvme0c1n1"));
        b->cleanup();

        /* A path that does not answer. */
        put_iostats("nvme0n1", 1);
        DISKS("nvme0c0n1 100 5 1", "nvme0n1 0");
        INTP_EXPECT_EQ(b->init(), 0);
        EXPECT_SAMPLE(b, 1, REBASED);
        b->cleanup();

        /* What is left of a tick is of those that counted it. */
        DISKS("nvme0c0n1 100", "nvme0n1 0");
        INTP_EXPECT_EQ(b->init(), 0);
        DISKS("nvme0c0n1 104 0 1", "nvme0n1 0");
        EXPECT_SAMPLE(b, 0.002, 99);
        EXPECT_SAMPLE(b, 0.004, 50);
        DISKS("nvme0c0n1 104 0 1", "nvme0n1 104 0 1");
        EXPECT_SAMPLE(b, 1, 10.4);
        DISKS("nvme0c0n1 104 0 1", "nvme0n1 108 0 1");
        EXPECT_SAMPLE(b, 0.002, 99);
        DISKS("nvme0c0n1 108 0 1", "nvme0n1 108 0 1");
        EXPECT_SAMPLE(b, 0.004, 50);
        b->cleanup();
    }

    /* Each path belongs to one disk. */
    set_disk(NULL);
    DISKS("nvme0c0n1 100", "nvme0n1 0", "nvme1c0n1 100", "nvme1n1 0");
    INTP_EXPECT_EQ(b->init(), 0);
    DISKS("nvme0c0n1 200", "nvme0n1 0", "nvme1c0n1 150", "nvme1n1 0");
    EXPECT_SAMPLE(b, 1, 15);
    b->cleanup();

    /* Its partitions are never counted, but those of another disk are. */
    set_disk("nvme0n1p1");
    put_iostats("nvme0n1", 1);
    for (int i = 0; i < 2; i++) {
        b = backend("blk", i ? "sysfs" : "diskstats");
        DISKS("nvme0c0n1 100", "nvme0n1 100", "nvme0n1p1 0");
        INTP_EXPECT_EQ(b->init(), 0);
        EXPECT_SAMPLE(b, 1, REBASED);
        b->cleanup();
        remove_tree(in_root("/sys/class/block/nvme0c0n1"));
        DISKS("nvme0c0n2 100", "nvme0n1 100", "nvme0n1p1 0");
        INTP_EXPECT_EQ(b->init(), 0);
        EXPECT_SAMPLE(b, 1, 0);
        b->cleanup();
    }
    set_disk(NULL);
}

static void test_blk_cgroup(void)
{
    const backend_t *b = backend("blk", "cgroup");
    static const char io_stat[] = "/sys/fs/cgroup/x/io.stat";

    target.cgroup_path = "/sys/fs/cgroup/x";
    target.disk_bw_max_bps_override = 1000;
    intp_target_set(&target);

    /* The root has no type, and in its io.stat the counters of the disks. */
    put(io_stat, "%s", "");
    put("/sys/fs/cgroup/x/cgroup.controllers", "cpu io\n");
    INTP_EXPECT(b->probe() != 0);
    put("/sys/fs/cgroup/x/cgroup.type", "domain\n");
    INTP_EXPECT_EQ(b->probe(), 0);

    /* No I/O so far. The first bytes for a disk come in a new line. */
    INTP_EXPECT_EQ(b->init(), 0);
    EXPECT_SAMPLE(b, 1, 0);
    put(io_stat, "8:0 rbytes=60 wbytes=40 rios=2 wios=1 dbytes=0 dios=0\n");
    EXPECT_SAMPLE(b, 1, 10);
    put(io_stat, "(unknown) rbytes=0 wbytes=0 rios=9 wios=0\n"
                 "259:1 rbytes=20 wbytes=0 rios=9 wios=0\n"
                 "8:0 rbytes=70 wbytes=40 rios=2 wios=1 dbytes=0 dios=0\n");
    EXPECT_SAMPLE(b, 1, 3);

    /* Linux 5.15 does not end the line of a disk without I/O. */
    put(io_stat, "7:1 7:0 259:1 rbytes=20 wbytes=0 rios=9 wios=0\n"
                 "11:0 8:0 rbytes=70 wbytes=50 rios=2 wios=1\n");
    EXPECT_SAMPLE(b, 1, 1);

    /* A disk goes away, and what it carried hides nothing. */
    put(io_stat, "8:0 rbytes=170 wbytes=40 rios=2 wios=1\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    put(io_stat, "8:0 rbytes=170 wbytes=60 rios=2 wios=1\n");
    EXPECT_SAMPLE(b, 1, 2);
    take(io_stat);
    EXPECT_SAMPLE(b, 1, UNREAD);
    put(io_stat, "8:0 rbytes=170 wbytes=100 rios=2 wios=1\n");
    EXPECT_SAMPLE(b, 2, 2);
    put(io_stat, "8:0 rbytes=170 wbytes=0 rios=2 wios=1\n");
    EXPECT_SAMPLE(b, 1, REBASED);
    b->cleanup();

    /* A volume on an encrypted one on a partition of a disk, and an array
     * of two disks: the kernel adds the bytes to every line. */
    put("/sys/dev/block/253:1/slaves/dm-0/dev", "253:0\n");
    put("/sys/dev/block/253:0/slaves/sda3/partition", "3\n");
    put("/sys/dev/block/253:0/slaves/dev", "8:0\n");
    put("/sys/dev/block/9:0/slaves/sdb/dev", "8:16\n");
    put("/sys/dev/block/9:0/slaves/sdc/dev", "8:32\n");
    put(io_stat, "8:0 rbytes=1000 wbytes=0\n9:0 rbytes=0 wbytes=70\n");
    INTP_EXPECT_EQ(b->init(), 0);
    put(io_stat, "8:0 rbytes=1100 wbytes=20\n9:0 rbytes=0 wbytes=70\n"
                 "253:0 rbytes=100 wbytes=0\n253:1 rbytes=100 wbytes=0\n");
    EXPECT_SAMPLE(b, 1, 12);
    put(io_stat, "8:0 rbytes=1100 wbytes=20\n9:0 rbytes=0 wbytes=120\n"
                 "253:0 rbytes=100 wbytes=0\n253:1 rbytes=100 wbytes=0\n"
                 "8:16 rbytes=0 wbytes=50\n8:32 rbytes=0 wbytes=50\n");
    EXPECT_SAMPLE(b, 1, 5);
    b->cleanup();

    /* The disk that holds the file of a loop device shows all or a part of
     * its bytes. Memory is not a disk. */
    put("/sys/dev/block/251:0/mm_stat", "0\n");
    put(io_stat, "8:0 rbytes=0 wbytes=0\n");
    INTP_EXPECT_EQ(b->init(), 0);
    put(io_stat, "7:0 rbytes=60 wbytes=0\n8:0 rbytes=70 wbytes=0\n");
    EXPECT_SAMPLE(b, 1, 7);
    put(io_stat, "7:0 rbytes=60 wbytes=50\n8:0 rbytes=70 wbytes=10\n"
                 "251:0 rbytes=0 wbytes=900\n1:0 rbytes=900 wbytes=0\n");
    EXPECT_SAMPLE(b, 1, 5);
    put("/sys/dev/block/253:2/slaves/loop0/dev", "7:0\n");
    put("/sys/dev/block/253:3/slaves/dm-2/dev", "253:2\n");
    put(io_stat, "7:0 rbytes=160 wbytes=50\n8:0 rbytes=170 wbytes=10\n"
                 "253:2 rbytes=100 wbytes=0\n253:3 rbytes=100 wbytes=0\n"
                 "251:0 rbytes=0 wbytes=900\n1:0 rbytes=900 wbytes=0\n");
    EXPECT_SAMPLE(b, 1, 10);
    b->cleanup();
    target.cgroup_path = NULL;
    target.disk_bw_max_bps_override = 0;
    intp_target_set(&target);
}

/* Partition 1 of a disk is below a volume. */
static void put_part(const char *volume, const char *disk, const char *dev)
{
    char p[64], to[64];

    snprintf(p, sizeof(p), "/sys/devices/%s/dev", disk);
    put(p, "%s\n", dev);
    snprintf(p, sizeof(p), "/sys/devices/%s/%s1/partition", disk, disk);
    put(p, "1\n");
    snprintf(p, sizeof(p), "/sys/dev/block/%s/slaves/.x", volume);
    put(p, "%s", "");
    snprintf(p, sizeof(p), "/sys/dev/block/%s/slaves/%s1", volume, disk);
    snprintf(to, sizeof(to), "../../../../devices/%s/%s1", disk, disk);
    INTP_EXPECT(symlink(to, in_root(p)) == 0);
}

/* The disks that an array has in use, and one that is not. */
static void put_members(int n)
{
    char p[64];

    for (int i = 0; i < 4; i++) {
        snprintf(p, sizeof(p), "/sys/dev/block/9:1/md/dev-sd%c1/slot", 'w' + i);
        if (i < n)
            put(p, "%d\n", i);
        else if (i == n)
            put(p, "none\n");
    }
}

/* A cgroup reads and writes 120 bytes on a volume that has partitions of two
 * disks, and 30 on another partition of the first one. */
static void test_blk_cgroup_parts(void)
{
    const backend_t *b = backend("blk", "cgroup");
    static const char io_stat[] = "/sys/fs/cgroup/x/io.stat";
    static const char both[] = "[writethrough] writeback none";
    static const char one[] = "writethrough [writeback] none";
    static const struct {
        const char *level, *cache; /* of an array, or of bcache */
        int members, raid_disks;
        const char *degraded, *reshape;
        int r[2], w[2]; /* what is in the lines of the disks */
    } kinds[] = {
        {"raid0", NULL, 2, 2, "0", "none", {60, 60}, {60, 60}},
        {"linear", NULL, 2, 2, "0", "none", {120, 0}, {0, 120}},
        {"raid1", NULL, 2, 2, "0", "none", {60, 60}, {120, 120}},
        {"raid1", NULL, 1, 2, "1", "none", {120, 0}, {120, 0}},
        {"raid5", NULL, 3, 3, "0", "none", {50, 70}, {0, 0}},
        {"raid5", NULL, 2, 3, "1", "none", {0, 0}, {0, 0}},
        {"raid6", NULL, 4, 4, "0", "512", {0, 0}, {0, 0}},
        {"raid10", NULL, 3, 3, "0", "none", {60, 60}, {80, 160}},
        {"raid10", NULL, 2, 3, "1", "none", {60, 60}, {80, 80}},
        {NULL, NULL, 0, 0, NULL, NULL, {60, 60}, {10, 110}}, /* LVM */
        {NULL, both, 0, 0, NULL, NULL, {20, 100}, {120, 120}},
        {NULL, one, 0, 0, NULL, NULL, {20, 100}, {120, 0}},
    };

    target.cgroup_path = "/sys/fs/cgroup/x";
    target.disk_bw_max_bps_override = 1000;
    intp_target_set(&target);
    put_part("9:1", "sdx", "8:16");
    put_part("9:1", "sdy", "8:32");
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        if (kinds[i].level) {
            put("/sys/dev/block/9:1/md/level", "%s\n", kinds[i].level);
            put("/sys/dev/block/9:1/md/layout", "258\n"); /* two */
            put("/sys/dev/block/9:1/md/raid_disks", "%d\n",
                kinds[i].raid_disks);
            put("/sys/dev/block/9:1/md/degraded", "%s\n", kinds[i].degraded);
            put("/sys/dev/block/9:1/md/reshape_position", "%s\n",
                kinds[i].reshape);
            put_members(kinds[i].members);
        } else if (kinds[i].cache) {
            put("/sys/dev/block/9:1/bcache/cache_mode", "%s\n", kinds[i].cache);
        }
        put(io_stat, "%s", "");
        INTP_EXPECT_EQ(b->init(), 0);
        put(io_stat,
            "8:16 rbytes=%d wbytes=%d\n8:32 rbytes=%d wbytes=%d\n"
            "9:1 rbytes=120 wbytes=120\n",
            kinds[i].r[0] + 30, kinds[i].w[0] + 30, kinds[i].r[1],
            kinds[i].w[1]);
        EXPECT_SAMPLE(b, 1, 30);
        b->cleanup();
        remove_tree(in_root("/sys/dev/block/9:1/md"));
        remove_tree(in_root("/sys/dev/block/9:1/bcache"));
    }

    /* A second volume has a part of the first disk only. */
    put("/sys/dev/block/9:1/md/level", "raid1\n");
    put_members(2);
    put_part("253:9", "sdx", "8:16");
    put(io_stat, "%s", "");
    INTP_EXPECT_EQ(b->init(), 0);
    put(io_stat, "253:9 rbytes=0 wbytes=50\n8:16 rbytes=0 wbytes=180\n"
                 "8:32 rbytes=0 wbytes=100\n9:1 rbytes=0 wbytes=100\n");
    EXPECT_SAMPLE(b, 1, 18);
    b->cleanup();
    target.cgroup_path = NULL;
    target.disk_bw_max_bps_override = 0;
    intp_target_set(&target);
}

/* ---- the portable metrics ----------------------------------------------- */

static size_t portable(const char *metric, const char *id)
{
    size_t i = 0;

    while (i < INTP_N_PORTABLE &&
           strcmp(portable_name(i), metric) !=
               0)
        i++;
    INTP_EXPECT_STREQ(portable_backend(i), id);
    return i;
}

static double read_portable(size_t i)
{
    metric_sample_t s;

    read_portable_into(i, &s);
    if (s.status == METRIC_STATUS_UNAVAILABLE) return NAN;
    INTP_EXPECT(!isnan(s.value));
    return s.value;
}

static void put_steal(int steal)
{
    put("/proc/stat", "cpu  1 2 3 4 5 6 7 %d 0 0\n", steal);
}

static double after(int seconds, size_t i)
{
    fake_now += seconds;
    return read_portable(i);
}

static void test_steal(void)
{
    size_t i;

    fake_now = 1000;
    put_cpus("0-3"); /* they have 400 ticks in a second */
    put_steal(100);
    INTP_EXPECT_EQ(start_portable(), 0);
    i = portable("steal", "proc_stat");
    put_steal(140);
    INTP_EXPECT(after(1, i) == 10);

    /* No file: the next value covers that time too. */
    take("/proc/stat");
    INTP_EXPECT(isnan(after(1, i)));
    put_steal(300);
    INTP_EXPECT(after(1, i) == 20);

    /* It went back, as after the move of a guest to another host. */
    put_steal(50);
    INTP_EXPECT(isnan(after(1, i)));
    put_steal(170);
    INTP_EXPECT(after(2, i) == 15);

    /* A guest got more CPUs, at an unknown time. */
    put_cpus("0-7");
    put_steal(210);
    INTP_EXPECT(isnan(after(1, i)));
    put_steal(250);
    INTP_EXPECT(after(1, i) == 5);
    stop_portable();
    take("/sys/devices/system/cpu/online");
    fake_now = 0;
}

static void put_run(int tid, long long cpu_ns, long long wait_ns)
{
    char p[64];

    snprintf(p, sizeof(p), "/proc/%d/task/%d/schedstat", tid, tid);
    put(p, "%lld %lld 1\n", cpu_ns, wait_ns);
}

static void put_wait(int tid, long long wait_ns)
{
    put_run(tid, 5, wait_ns);
}

/* The thread 4200400, and others that have ended, n in all. */
static void put_threads(int n)
{
    put("/sys/fs/cgroup/x/cgroup.threads", "4200400\n");

    FILE *f = fopen(in_root("/sys/fs/cgroup/x/cgroup.threads"), "a");

    for (int i = 1; f && i < n; i++) fprintf(f, "%d\n", PID_A - i);
    if (f) fclose(f);
}

/* When it began, in ticks since boot. */
static void put_start(int tid, const char *ticks)
{
    char p[64];

    snprintf(p, sizeof(p), "/proc/%d/task/%d/stat", tid, tid);
    put(p, "%d (a) b) S 1 1 1 0 -1 0 1 2 3 4 5 6 0 0 20 0 1 0 %s 0\n", tid,
        ticks);
}

/* Above the limit of the kernel, so that no process of the host has it. */
#define ENDS 2147480100

static void put_switches(int tid, int preempted)
{
    char p[64];

    snprintf(p, sizeof(p), "/proc/%d/task/%d/status", tid, tid);
    put(p, "nonvoluntary_ctxt_switches:\t%d\n", preempted);
}

/* A thread of the target: its CPU time and its wait, in microseconds. */
static void put_thread(int tid, long long cpu, long long wait)
{
    put_run(tid, cpu * 1000, wait * 1000);
    put_switches(tid, 0);
}

static void put_last_pid(int pid)
{
    put("/proc/loadavg", "0.10 0.20 0.30 1/99 %d\n", pid);
}

/* A scan leaves out what threads did that ended, joined or left. The CPU time
 * of the target tells, but not how long they waited, so schedlat and psp have
 * no value then, however small it is. The CPU that there is has a second. */
static void test_missing_threads(void)
{
    size_t i, k;

    fake_now = 1000;
    put_cpus("0");
    target.n_pids = 2;
    target.pids[0] = 4200300;
    target.pids[1] = ENDS;
    intp_target_set(&target);
    process.pid = 4200300;
    process.ns = 0;
    put_thread(4200300, 0, 0);
    put_thread(ENDS, 0, 0);
    INTP_EXPECT_EQ(start_portable(), 0);
    i = portable("schedlat", "schedstat_pid");
    k = portable("psp", "nonvol_ctxt_pid");

    /* All of its CPU time is that of its threads, but for a rounding. */
    process.ns = 100000000;
    put_thread(4200300, 99991, 200000);
    INTP_EXPECT(after(1, i) == 20);
    INTP_EXPECT(after(0, k) == 0);
    process.ns = 200000000;
    put_thread(4200300, 199980, 400000);
    INTP_EXPECT(isnan(after(1, i)));
    INTP_EXPECT(isnan(after(0, k)));
    process.ns = 300000000;
    put_thread(4200300, 299980, 600000);
    INTP_EXPECT(after(1, i) == 20);

    /* A thread that ended between two scans, or was in the last one. */
    put("/proc/4200300/task/4200301/comm", "a thread\n");
    put_thread(4200301, 0, 0);
    put_start(4200301, "99999999999");
    INTP_EXPECT(after(1, i) == 0);
    INTP_EXPECT(after(0, k) == 0);
    remove_tree(in_root("/proc/4200300/task/4200301"));
    remove_tree(in_root("/proc/4200301"));
    INTP_EXPECT(isnan(after(1, i)));
    INTP_EXPECT(isnan(after(0, k)));
    put_thread(4200300, 299980, 700000);
    INTP_EXPECT(after(1, i) == 10);

    /* Another one has its ID by now. */
    process.ns = 300001000;
    put_thread(4200300, 1, 0);
    put_start(4200300, "99999999999");
    INTP_EXPECT(isnan(after(1, i)));
    put_thread(4200300, 1, 100000);
    INTP_EXPECT(after(1, i) == 10);

    /* Or it has counted elsewhere, as after an exec by another thread:
     * more than the target has used. */
    process.ns = 400000000;
    put_thread(4200300, 100011, 200000);
    INTP_EXPECT(isnan(after(1, i)));
    process.ns = 500000000;
    put_thread(4200300, 200015, 300000);
    INTP_EXPECT(after(1, i) == 10);

    /* The target goes on while intp reads the threads: 1 ms from one of
     * the twelve readings of its clock to the next. What it used between
     * the last two of them can hide what is missing, ... */
    process.step = 1000000;
    process.ns = 600000000;
    put_thread(4200300, 310015, 400000);
    INTP_EXPECT(after(1, i) == 10);
    process.ns = 700000000;
    put_thread(4200300, 409010, 500000);
    INTP_EXPECT(after(1, i) == 10);
    process.ns = 800000000;
    put_thread(4200300, 507900, 600000);
    INTP_EXPECT(isnan(after(1, i)));

    /* ... or what it used during the whole scan when no thread has started
     * on the host. */
    put_last_pid(4200400);
    process.ns = 900000000;
    put_thread(4200300, 607900, 700000);
    INTP_EXPECT(after(1, i) == 10);
    process.ns = 1000000000;
    put_thread(4200300, 696900, 800000);
    INTP_EXPECT(after(1, i) == 10);
    process.ns = 1100000000;
    put_thread(4200300, 785800, 900000);
    INTP_EXPECT(isnan(after(1, i)));
    process.ns = 1200000000;
    put_thread(4200300, 885800, 1000000);
    INTP_EXPECT(after(1, i) == 10);
    put_last_pid(4200401);
    process.ns = 1300000000;
    put_thread(4200300, 974800, 1100000);
    INTP_EXPECT(isnan(after(1, i)));
    process.ns = 1400000000;
    put_thread(4200300, 1074800, 1200000);
    INTP_EXPECT(after(1, i) == 10);
    in_proc = false;
    process.ns = 1500000000;
    put_thread(4200300, 1163800, 1300000);
    INTP_EXPECT(isnan(after(1, i)));
    in_proc = true;
    take("/proc/loadavg");

    /* But no more than a twentieth. */
    process.step = 10000000;
    process.ns = 2000000000;
    put_thread(4200300, 1743800, 1400000);
    INTP_EXPECT(after(1, i) == 10);
    process.ns = 2150000000;
    put_thread(4200300, 1886300, 1500000);
    INTP_EXPECT(after(1, i) == 10);
    process.ns = 2300000000;
    put_thread(4200300, 2028700, 1600000);
    INTP_EXPECT(isnan(after(1, i)));

    /* None has started on the host, but one of the threads is new here. */
    process.step = 1000000;
    put_last_pid(4200400);
    process.ns = 2900000000;
    (void)after(1, i);
    process.ns = 3000000000;
    put_thread(4200300, 2117700, 1700000);
    INTP_EXPECT(after(1, i) == 10);
    put("/proc/4200300/task/4200301/comm", "a thread\n");
    put_thread(4200301, 0, 0);
    put_start(4200301, "1");
    process.ns = 3100000000;
    put_thread(4200300, 2206700, 1800000);
    INTP_EXPECT(isnan(after(1, i)));
    remove_tree(in_root("/proc/4200300/task/4200301"));
    remove_tree(in_root("/proc/4200301"));
    take("/proc/loadavg");
    process.step = 0;
    (void)after(1, i);
    (void)after(1, i);

    /* One of the processes ends, and what it did last is not known, also
     * when it was there until intp had read its threads. */
    process.ended = ENDS;
    process.reads = 1;
    INTP_EXPECT(isnan(after(1, i)));
    remove_tree(in_root("/proc/2147480100"));
    INTP_EXPECT(isnan(after(1, i)));
    INTP_EXPECT(after(1, i) == 0);
    process.ended = 0;
    stop_portable();
    remove_tree(in_root("/proc/4200300"));
    fake_now = 0;
}

/* What happens during a scan: the thread `tid` runs before the n-th reading of
 * the clock, for `us`, and waits 100 ms before that. */
static struct {
    int n;
    int tid;
    long long cpu, wait; /* that it has by then, in microseconds */
    long us;
} runs[3];

static void run_threads(int n)
{
    for (int i = 0; i < 3; i++) {
        if (runs[i].n != n) continue;
        put_thread(runs[i].tid, runs[i].cpu + runs[i].us,
                   runs[i].wait + 100000);
        process.ns += runs[i].us * 1000;
    }
}

static double during(size_t i)
{
    process.n = 0;
    return after(1, i);
}

/* Threads that run while intp reads them, and those that it reads again. */
static void test_threads_in_scan(void)
{
    size_t i;

    fake_now = 1000;
    put_cpus("0");
    target.n_pids = 1;
    target.pids[0] = 4200300;
    intp_target_set(&target);
    process.pid = 4200300;
    process.ns = 0;
    process.meanwhile = run_threads;
    put_thread(4200300, 1000, 0);
    for (int k = 4200301; k < 4200304; k++) {
        char p[64];

        snprintf(p, sizeof(p), "/proc/4200300/task/%d/comm", k);
        put(p, "a thread\n");
        put_thread(k, 1000, 0);
    }
    INTP_EXPECT_EQ(start_portable(), 0);
    i = portable("schedlat", "schedstat_pid");

    /* One that had been idle runs after it was read: intp finds it. */
    put_thread(4200300, 101000, 100000);
    process.ns = 100000000;
    runs[0].n = 3;
    runs[0].tid = 4200301;
    runs[0].cpu = 1000;
    runs[0].us = 500;
    INTP_EXPECT(during(i) == 20);
    INTP_EXPECT_EQ(process.n, 7);

    /* Another one runs while intp looks for it, about as long: it counts in
     * the next sample. */
    put_thread(4200300, 201000, 200000);
    process.ns += 100000000;
    runs[0].cpu = 1500;
    runs[0].wait = 100000;
    runs[1].n = 6;
    runs[1].tid = 4200302;
    runs[1].cpu = 1000;
    runs[1].us = 1500;
    INTP_EXPECT(during(i) == 20);
    runs[0].n = runs[1].n = 0;
    INTP_EXPECT(during(i) == 10);

    /* But what the late one does goes into this one. */
    put_thread(4200300, 301000, 300000);
    process.ns += 100000000;
    runs[0].n = 3;
    runs[0].cpu = 2000;
    runs[0].wait = 200000;
    runs[1].n = 6;
    runs[1].tid = 4200301;
    runs[1].cpu = 2500;
    runs[1].wait = 300000;
    INTP_EXPECT(during(i) == 30);

    /* More than that is not what a late one did. */
    put_thread(4200300, 401000, 400000);
    process.ns += 100000000;
    runs[0].cpu = 4000;
    runs[0].wait = 400000;
    runs[1].tid = 4200302;
    runs[1].cpu = 2500;
    runs[1].wait = 100000;
    runs[1].us = 1520;
    INTP_EXPECT(isnan(during(i)));
    runs[0].n = runs[1].n = 0;
    INTP_EXPECT(during(i) == 10);

    /* Nor is more than a twentieth, however long the late one ran. */
    runs[0].n = 3;
    runs[0].us = 2500;
    runs[0].cpu = 4500;
    runs[0].wait = 500000;
    for (int k = 0; k < 2; k++) {
        put_thread(4200300, 501000 + k * 100000, 500000);
        process.ns += 105000000 + k * 1000000;

        double v = during(i);

        INTP_EXPECT(k ? isnan(v) : v == 20);
        runs[0].cpu += 2500;
        runs[0].wait += 100000;
    }
    put_thread(4200300, 401000, 400000);
    runs[0].n = 0;
    (void)during(i);
    (void)during(i);

    /* The clock tick brings the time of a busy one up to date just when it
     * is read again. That does not hide a tenth of a millisecond. */
    put_thread(4200300, 501000, 500000);
    process.ns += 100000000;
    runs[2].n = 4;
    runs[2].tid = 4200300;
    runs[2].cpu = 501000;
    runs[2].wait = 400000;
    runs[2].us = 4000;
    INTP_EXPECT(during(i) == 10);
    INTP_EXPECT_EQ(process.n, 6);
    put_thread(4200300, 601000, 600000);
    process.ns += 96100000;
    runs[2].cpu = 601000;
    runs[2].wait = 500000;
    INTP_EXPECT(isnan(during(i)));
    runs[2].n = 0;

    /* One ends after its first reading, and is missing in the next scan. */
    put_thread(4200300, 705000, 700000);
    put_thread(4200303, 2000, 100000);
    process.ns += 101000000;
    INTP_EXPECT(during(i) == 20);
    remove_tree(in_root("/proc/4200300/task/4200303"));
    remove_tree(in_root("/proc/4200303"));
    INTP_EXPECT(isnan(during(i)));

    /* The more of them have run, the fewer times they are read again: the
     * clock goes on all the time. */
    static const int reads[][2] = {{25, 12}, {26, 6}, {64, 6}, {65, 2}};
    int has[100] = {0};

    for (int k = 4200300; k < 4200400; k++) {
        char p[64];

        snprintf(p, sizeof(p), "/proc/4200300/task/%d/comm", k);
        put(p, "a thread\n");
        put_thread(k, 0, 0);
        put_start(k, "99999999999");
    }
    (void)during(i);
    process.step = 1000000;
    (void)during(i);
    for (int k = 0; k < 4; k++) {
        int ran = reads[k][0], n = reads[k][1];

        for (int j = 0; j < ran; j++) {
            has[j] += 10000;
            put_thread(4200300 + j, has[j], has[j]);
        }
        process.ns += ran * 10000000L - (n - 1) * process.step;

        double v = during(i);

        INTP_EXPECT(fabs(v - ran) < 0.001);
        INTP_EXPECT_EQ(process.n, n);
    }
    process.step = 0;
    (void)during(i);

    /* With a late one they are too many for that. It counts too. */
    for (int j = 0; j < 64; j++) {
        has[j] += 10000;
        put_thread(4200300 + j, has[j], has[j]);
    }
    process.ns += 640000000;
    runs[0].n = 3;
    runs[0].tid = 4200399;
    runs[0].cpu = 0;
    runs[0].wait = 0;
    runs[0].us = 5000;
    INTP_EXPECT(fabs(during(i) - 74) < 0.001);
    INTP_EXPECT_EQ(process.n, 5);
    runs[0].n = 0;
    process.meanwhile = NULL;
    stop_portable();
    remove_tree(in_root("/proc/4200300"));
    for (int k = 4200301; k < 4200400; k++) {
        char p[64];

        snprintf(p, sizeof(p), "/proc/%d", k);
        remove_tree(in_root(p));
    }
    target.n_pids = 0;
    intp_target_set(&target);
    fake_now = 0;
}

/* A second goes by before the `jump`-th reading of the clock: the thread
 * 4200300 runs and waits for a tenth of it, and is preempted ten times. */
static const int jump = 2;

static void run_on(int n)
{
    static int seconds;

    if (n != jump) return;
    seconds++;
    fake_now++;
    process.ns += 100000000;
    put_run(4200300, seconds * 100000000LL, seconds * 100000000LL);
    put_switches(4200300, seconds * 10);
}

/* When all threads have been read, one can no longer be. */
static void block_status(int n)
{
    if (n == jump) block("/proc/4200301/task/4200301/status");
}

static void test_steady_load(void)
{
    size_t both[2], psp;

    fake_now = 1000;
    put_cpus("0");
    target.n_pids = 1;
    target.pids[0] = 4200300;
    intp_target_set(&target);
    process.pid = 4200300;
    process.ns = 0;
    process.meanwhile = run_on;
    put("/proc/4200300/task/4200301/comm", "a thread\n");
    put_thread(4200301, 1000, 0);
    run_on(jump);
    INTP_EXPECT_EQ(start_portable(), 0);
    both[0] = portable("schedlat", "schedstat_pid");
    both[1] = psp = portable("psp", "nonvol_ctxt_pid");

    /* All samples have the same value, also when the thread was read a
     * second later in one of them. */
    for (int k = 0; k < 6; k++) {
        run_on(jump);
        process.n = k % 3 == 1 ? 0 : jump;
        INTP_EXPECT(read_portable(both[k / 3]) == 10);
    }

    /* One that has not run was not preempted: intp does not read that, nor
     * when it looks for what is missing. */
    block("/proc/4200301/task/4200301/status");
    run_on(jump);
    INTP_EXPECT(read_portable(psp) == 10);
    run_on(jump);
    process.ns += 20000;
    INTP_EXPECT(isnan(read_portable(psp)));
    run_on(jump);
    INTP_EXPECT(read_portable(psp) == 10);
    put_run(4200301, 1001000, 0);
    process.ns += 1000;
    INTP_EXPECT(isnan(read_portable(psp)));
    put_switches(4200301, 5);
    run_on(jump);
    INTP_EXPECT(read_portable(psp) == 15);

    /* Nor again when it has not run since the first reading. */
    process.meanwhile = block_status;
    process.n = 0;
    process.ns += 1000000;
    put_run(4200301, 2001000, 0);
    put_switches(4200301, 25);
    fake_now++;
    INTP_EXPECT(read_portable(psp) == 20);
    INTP_EXPECT_EQ(process.n, 4);

    /* From 6.12 on the kernel counts some sleep as waiting. */
    INTP_EXPECT(portable_note(both[0]) != NULL);
    INTP_EXPECT(!portable_note(psp));
    kernel = "6.11.0-29-generic";
    INTP_EXPECT(!portable_note(both[0]));
    kernel = "6.12.0";
    process.meanwhile = NULL;
    stop_portable();
    remove_tree(in_root("/proc/4200300"));
    remove_tree(in_root("/proc/4200301"));
    target.n_pids = 0;
    intp_target_set(&target);
    fake_now = 0;
}

/* It takes intp a second to read the counters of a thread. Forty of them, which
 * have the same file, wait for a hundredth of the time each and hardly run. */
#define THREADS 70
#define WAITERS 40

static void go_on(int tid)
{
    static long long seconds;

    (void)tid;
    seconds++;
    fake_now++;
    process.ns += WAITERS;
    put("/proc/waiter", "%lld %lld 1\n", seconds, seconds * 10000000);
}

/* The threads 4200300 to 4200369 of a process, for schedlat; none has run so
 * far. */
static size_t begin_threads(void)
{
    fake_now = 1000;
    put_cpus("0");
    target.n_pids = 1;
    target.pids[0] = 4200300;
    intp_target_set(&target);
    process.pid = 4200300;
    process.ns = 0;
    for (int k = 4200300; k < 4200300 + THREADS; k++) {
        char p[64];

        snprintf(p, sizeof(p), "/proc/4200300/task/%d/comm", k);
        put(p, "a thread\n");
        put_thread(k, 0, 0);
    }
    left_out = "psp";
    INTP_EXPECT_EQ(start_portable(), 0);
    fake_now++;
    return portable("schedlat", "schedstat_pid");
}

static void end_threads(void)
{
    at_thread = NULL;
    stop_portable();
    for (int k = 4200300; k < 4200300 + THREADS; k++) {
        char p[64];

        snprintf(p, sizeof(p), "/proc/%d", k);
        remove_tree(in_root(p));
    }
    target.n_pids = 0;
    intp_target_set(&target);
    fake_now = 0;
}

/* Each thread is read at a time of its own, and how often depends on how many
 * have run. */
static void test_thread_times(void)
{
    size_t i = begin_threads();
    char file[256];

    go_on(0);
    snprintf(file, sizeof(file), "%s", in_root("/proc/waiter"));
    for (int k = 4200300 + THREADS - WAITERS; k < 4200300 + THREADS; k++) {
        char p[64];

        snprintf(p, sizeof(p), "/proc/%d/task/%d/schedstat", k, k);
        take(p);
        INTP_EXPECT(symlink(file, in_root(p)) == 0);
    }
    at_thread = go_on;
    (void)read_portable(i);
    for (int n = 1; n < 5; n++) {
        /* The others run too: these are too many to read them again. */
        for (int k = 4200300; n % 2 && k < 4200300 + THREADS - WAITERS; k++)
            put_run(k, n, 0);
        INTP_EXPECT(fabs(read_portable(i) - WAITERS) < 0.001);
    }
    end_threads();
}

static void one_second(int tid)
{
    (void)tid;
    fake_now++;
}

/* In each sample another one of them runs, after it has waited for a second. To
 * read it once more takes time as well, which is not of this sample. */
static void test_rare_threads(void)
{
    size_t i = begin_threads();

    at_thread = one_second;
    (void)read_portable(i);
    for (int n = 0; n < 10; n++) {
        put_run(4200300 + n * 7, 1000, 1000000000);
        process.ns += 1000;

        double waited = read_portable(i) / 100 * (THREADS + 1);

        INTP_EXPECT(n == 0 || fabs(waited - 1) < 1e-6);
    }
    end_threads();
}

/* In the order in which intp reads them. The one at `late` runs, after it has
 * waited for a second, when intp has read it and looks at the next one. Then it
 * has to look at all of them again. */
static int order[THREADS], reads, late;

/* One that runs for the n-th time. */
static void run(int tid, int n)
{
    put_run(tid, n * 1000000LL, n * 1000000000LL);
    process.ns += 1000000;
}

static int late_runs;

static void run_late(int tid)
{
    fake_now++;
    if (reads < THREADS) order[reads] = tid;
    if (reads++ == late + 1) run(order[late], late_runs);
}

static double read_late(size_t i, int which, int n)
{
    reads = 0;
    late = which;
    late_runs = n;
    return read_portable(i);
}

static void test_late_threads(void)
{
    size_t i = begin_threads();

    /* The same one each time. */
    at_thread = run_late;
    for (int n = 0; n < 5; n++) {
        double waited = read_late(i, 0, n + 1) / 100;

        INTP_EXPECT(n == 0 || fabs(waited * (2 * THREADS + 1) - 1) < 1e-6);
    }
    end_threads();

    /* Every other time, and each time one that has run before. In between
     * intp looks at them once: from the second look at a thread to that one
     * is half of the time from there to the next second look. */
    i = begin_threads();
    at_thread = run_late;
    (void)read_late(i, -2, 0);
    for (int n = 0; n < 8; n++) {
        int looks = n % 2 + 1;

        run(order[n * 7], 1);

        double waited = read_late(i, looks == 2 ? n * 7 + 3 : -2, 1) / 100;

        INTP_EXPECT(n < 2 || fabs(waited * looks * THREADS - looks) < 0.05);
    }
    end_threads();
}

/* The same with a cgroup, which has its CPU time in microseconds, and whose
 * threads can move. */
static void test_missing_in_cgroup(void)
{
    static const char list[] = "/sys/fs/cgroup/x/cgroup.threads";
    static const char stat[] = "/sys/fs/cgroup/x/cpu.stat";
    size_t i;

    fake_now = 1000;
    target.n_pids = 0;
    target.cgroup_path = "/sys/fs/cgroup/x";
    intp_target_set(&target);

    /* It is empty at first, and nothing in it waits. */
    remove_tree(in_root("/sys/fs/cgroup/x"));
    put(list, "%s", "");
    put(stat, "usage_usec 7000\n");
    INTP_EXPECT_EQ(start_portable(), 0);
    i = portable("schedlat", "schedstat_pid");
    (void)portable("psp", "nonvol_ctxt_pid");
    INTP_EXPECT(after(1, i) == 0);

    /* What one waited elsewhere is not of the cgroup. */
    put_thread(4200300, 500, 600000);
    put_start(4200300, "1");
    put(list, "4200300\n");
    put(stat, "usage_usec 7100\n");
    INTP_EXPECT(isnan(after(1, i)));
    put_thread(4200300, 1500, 800000);
    put(stat, "usage_usec 8100\n");
    INTP_EXPECT(after(1, i) == 20);

    /* The kernel can list one twice. */
    put(list, "4200300\n4200300\n");
    put_thread(4200300, 2500, 900000);
    put(stat, "usage_usec 9100\n");
    INTP_EXPECT(after(1, i) == 10);

    /* One percent is missing. */
    put(list, "4200300\n");
    put_thread(4200300, 12400, 1000000);
    put(stat, "usage_usec 19100\n");
    INTP_EXPECT(isnan(after(1, i)));

    /* So it is when no thread has started on the host since then: one can
     * have joined and left. */
    put_last_pid(4200400);
    (void)after(1, i);
    put_thread(4200300, 22300, 1100000);
    put(stat, "usage_usec 29100\n");
    INTP_EXPECT(isnan(after(1, i)));
    put_thread(4200300, 32290, 1200000);
    put(stat, "usage_usec 39100\n");
    INTP_EXPECT(after(1, i) == 10);

    /* One that /proc hides is there, and has not ended. */
    put(list, "4200300\n%d\n", (int)getpid());
    INTP_EXPECT(isnan(after(1, i)));
    put(list, "4200300\n");
    INTP_EXPECT(after(1, i) == 0);

    /* Or it was away, and has counted there. */
    put_thread(4200300, 42320, 1300000);
    put(stat, "usage_usec 49100\n");
    INTP_EXPECT(isnan(after(1, i)));

    /* The cgroup is created again, and gets the same thread. */
    put_thread(4200300, 43100, 1400000);
    put(stat, "usage_usec 900\n");
    INTP_EXPECT(isnan(after(1, i)));

    /* One that is older joins, and one leaves. */
    put_thread(4200301, 700, 900000);
    put_start(4200301, "1");
    put(list, "4200300\n4200301\n");
    put(stat, "usage_usec 1000\n");
    INTP_EXPECT(isnan(after(1, i)));
    put(list, "4200301\n");
    INTP_EXPECT(isnan(after(1, i)));
    put(list, "%s", "");
    INTP_EXPECT(isnan(after(1, i)));
    INTP_EXPECT(after(1, i) == 0);

    /* One ran in the empty cgroup, or is there and not in the list: cgroup
     * v1 leaves out those of another PID namespace. */
    put(stat, "usage_usec 1100\n");
    INTP_EXPECT(isnan(after(1, i)));
    put(stat, "usage_usec 1200\n");
    INTP_EXPECT(isnan(after(1, i)));
    stop_portable();
    take("/proc/loadavg");

    /* A cgroup without a list of its threads is not an empty one. */
    take(list);
    INTP_EXPECT_EQ(start_portable(), 0);
    INTP_EXPECT(!portable_backend(i) ||
                strcmp(portable_backend(i), "schedstat_pid") != 0);
    stop_portable();

    /* The CPU time of the root is not that of its threads. */
    put(list, "4200300\n");
    put("/sys/fs/cgroup/x/cgroup.controllers", "cpu io\n");
    INTP_EXPECT_EQ(start_portable(), 0);
    for (i = 0; i < INTP_N_PORTABLE; i++)
        INTP_EXPECT(!portable_backend(i) ||
                    (strcmp(portable_backend(i), "schedstat_pid") != 0 &&
                     strcmp(portable_backend(i), "nonvol_ctxt_pid") != 0));
    stop_portable();
    take("/sys/fs/cgroup/x/cgroup.controllers");

    /* Without CONFIG_SCHED_INFO the kernel has 0 for all threads. */
    put("/proc/self/schedstat", "0 0 0\n");
    INTP_EXPECT_EQ(start_portable(), 0);
    for (i = 0; i < INTP_N_PORTABLE; i++)
        if (strstr(portable_name(i), "schedlat"))
            INTP_EXPECT(!portable_backend(i) ||
                        strcmp(portable_backend(i), "schedstat_pid") != 0);
    stop_portable();
    put("/proc/self/schedstat", "7 7 7\n");
    target.cgroup_path = NULL;
    intp_target_set(&target);
    remove_tree(in_root("/proc/4200300"));
    remove_tree(in_root("/proc/4200301"));
    remove_tree(in_root("/sys/fs/cgroup/x"));
    take("/sys/devices/system/cpu/online");
    fake_now = 0;
}

/* schedlat follows each thread. One that a scan leaves out must not count
 * as new in the next one, with all that it waited in its life. */
static void test_threads(void)
{
    double all = 6000.0 / 1e7 / 5; /* percent, in a second */
    double t[4], v;
    size_t i;

    put("/sys/devices/system/cpu/online", "1-5\n");
    target.n_pids = 2;
    target.pids[0] = 4200300;
    target.pids[1] = 4200400;
    intp_target_set(&target);
    put_wait(4200400, 5000);
    put_wait(4200300, 5000);
    put("/proc/4200300/task/4200301/comm", "a thread\n");
    put_wait(4200301, 9000000000000);
    t[0] = intp_now();
    INTP_EXPECT_EQ(start_portable(), 0);
    t[1] = intp_now();
    i = portable("schedlat", "schedstat_pid");

    put_wait(4200300, 6000);
    block("/proc/4200301/task/4200301/schedstat");
    INTP_EXPECT(isnan(read_portable(i)));

    /* 1000 and 5000 ns since the start. */
    put_wait(4200301, 9000000005000);
    t[2] = intp_now();
    v = read_portable(i);
    t[3] = intp_now();
    INTP_EXPECT(v >= all / (t[3] - t[0]) * 0.999 &&
                v <= all / (t[2] - t[1]) * 1.001);

    /* Two that were not in the list: one is new, with 6000 ns, and the
     * other one was there before. */
    put("/proc/4200300/task/4200302/comm", "a thread\n");
    put_wait(4200302, 6000);
    put_start(4200302, "99999999999");
    put("/proc/4200300/task/4200303/comm", "a thread\n");
    put_wait(4200303, 9000000000000);
    put_start(4200303, "1");
    t[0] = intp_now();
    v = read_portable(i);
    t[1] = intp_now();
    INTP_EXPECT(v >= all / (t[1] - t[2]) * 0.999 &&
                v <= all / (t[0] - t[3]) * 1.001);
    put_wait(4200303, 9000000006000);
    t[2] = intp_now();
    v = read_portable(i);
    t[3] = intp_now();
    INTP_EXPECT(v >= all / (t[3] - t[0]) * 0.999 &&
                v <= all / (t[2] - t[1]) * 1.001);

    /* A value is the share of 10 CPUs from now on. */
    put("/sys/devices/system/cpu/online", "1-10\n");
    put_wait(4200303, 9000000012000);
    t[0] = intp_now();
    INTP_EXPECT(isnan(read_portable(i)));
    t[1] = intp_now();
    put_wait(4200303, 9000000018000);
    t[2] = intp_now();
    v = read_portable(i);
    t[3] = intp_now();
    INTP_EXPECT(v >= all / 2 / (t[3] - t[0]) * 0.999 &&
                v <= all / 2 / (t[2] - t[1]) * 1.001);

    /* The list of the threads of one of the processes. */
    remove_tree(in_root("/proc/4200300/task"));
    put("/proc/4200300/task", "not a directory\n");
    INTP_EXPECT(isnan(read_portable(i)));
    stop_portable();

    /* /proc hides one that is there, such as this one, from now on. */
    target.pids[0] = getpid();
    intp_target_set(&target);
    put_wait(getpid(), 5000);
    INTP_EXPECT_EQ(start_portable(), 0);
    i = portable("schedlat", "schedstat_pid");
    remove_tree(in_root(proc_dir(getpid())));
    put_wait(4200400, 6000);
    INTP_EXPECT(isnan(read_portable(i)));
    stop_portable();
    target.n_pids = 0;

    /* One of another PID namespace is listed as 0, and nothing can be read
     * of it. */
    target.cgroup_path = "/sys/fs/cgroup/x";
    intp_target_set(&target);
    put("/sys/fs/cgroup/x/cgroup.threads", "4200400\n");
    put("/sys/fs/cgroup/x/cpu.stat", "usage_usec 0\n");
    INTP_EXPECT_EQ(start_portable(), 0);
    i = portable("schedlat", "schedstat_pid");
    INTP_EXPECT(read_portable(i) == 0);
    put("/sys/fs/cgroup/x/cgroup.threads", "4200400\n0\n");
    put_wait(4200400, 9000000000000);
    INTP_EXPECT(isnan(read_portable(i)));
    put("/sys/fs/cgroup/x/cgroup.threads", "4200400\n");
    INTP_EXPECT(read_portable(i) == 100);

    /* More threads than one scan takes: the wait of a part of them is too
     * low, and later that of those that have ended. */
    put_wait(4200400, 18000000000000);
    put_threads(16384);
    INTP_EXPECT(isnan(read_portable(i)));
    put_threads(1);
    INTP_EXPECT(isnan(read_portable(i)));
    put_wait(4200400, 27000000000000);
    INTP_EXPECT(read_portable(i) == 100);
    stop_portable();
    put_wait(4200400, 18000000000000);

    /* So many when it starts: the first scan that has all of them is what
     * the next one is compared with. */
    put_threads(16384);
    INTP_EXPECT_EQ(start_portable(), 0);
    i = portable("schedlat", "schedstat_pid");
    INTP_EXPECT(isnan(read_portable(i)));
    put_threads(1);
    INTP_EXPECT(isnan(read_portable(i)));
    INTP_EXPECT(read_portable(i) == 0);
    put_wait(4200400, 27000000000000);
    INTP_EXPECT(read_portable(i) == 100);
    stop_portable();
    target.cgroup_path = NULL;
    intp_target_set(&target);
}

int main(void)
{
    INTP_TEST_BEGIN("test-proc-counters");

    if (begin_fake_files() != 0) return INTP_TEST_END();

    put("/proc/self/schedstat", "7 7 7\n");
    test_cpu_system();
    test_cpu_root();
    test_cpu_cgroup();
    test_cpu_pid();
    test_cpu_capacity();
    test_nets_softirq();
    test_nets_packets();
    test_netp_host();
    test_netp_tap();
    test_blk_disks();
    test_blk_one("diskstats");
    test_blk_one("sysfs");
    test_blk_some();
    test_blk_messages();
    test_blk_waiting("diskstats");
    test_blk_waiting("sysfs");
    test_blk_short("diskstats");
    test_blk_short("sysfs");
    test_blk_volume("diskstats");
    test_blk_volume("sysfs");
    test_blk_partitions();
    test_blk_busy_partitions("diskstats");
    test_blk_busy_partitions("sysfs");
    test_blk_together("diskstats");
    test_blk_together("sysfs");
    test_blk_old_partitions();
    test_blk_names();
    test_blk_paths();
    test_blk_cgroup();
    test_blk_cgroup_parts();
    test_steal();
    test_missing_threads();
    test_threads_in_scan();
    test_steady_load();
    test_thread_times();
    test_rare_threads();
    test_late_threads();
    test_missing_in_cgroup();
    test_threads();

    end_fake_files();
    return INTP_TEST_END();
}
