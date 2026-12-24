/*
 * test-sim.c -- the backends on simulated /proc and /sys files.
 *
 * Each case is a defect that needs a host the build machine is not: many
 * disks, an interface that goes away, a cgroup that is created again. All of
 * them were found by a load test of intp and ported from its 0.11.0 (D34).
 */

#include "backend.h"
#include "clock.h"
#include "detect.h"
#include "procutil.h"
#include "sandbox.h"

#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#define ASSERT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr,                                             \
                    "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                   \
        }                                                               \
    } while (0)

/* The backend `id` of a metric, started, as --force-backend selects it. */
static metric_t *start(metric_t *m, const char *id)
{
    if (metric_force_backend(m, id) != 0 || metric_init(m) != 0) return NULL;
    return strcmp(m->active->backend_id, id) == 0 ? m : NULL;
}

/* One sample, 1 s after the last one; NAN when it is unavailable. */
static double sample(metric_t *m)
{
    metric_sample_t s;
    clock_sec += 1;
    metric_read(m, &s);
    return s.status == METRIC_STATUS_UNAVAILABLE ? NAN : s.value;
}

static int near(double a, double b) { return fabs(a - b) < 0.01; }

/* No descriptor is left for a while, so that no file can be read. */
static void out_of_files(int on)
{
    static struct rlimit was;
    struct rlimit none;
    if (on) getrlimit(RLIMIT_NOFILE, &was);
    none = was;
    none.rlim_cur = 0;
    setrlimit(RLIMIT_NOFILE, on ? &none : &was);
}

/* 80 loop devices, as a host with many snaps has, and then two disks. */
static void put_diskstats(unsigned sda, unsigned sdb)
{
    static char text[16384];
    size_t n = 0;
    for (int i = 0; i < 80; i++)
        n += (size_t)snprintf(text + n, sizeof(text) - n,
                              "7 %d loop%d 1 0 2 3 0 0 0 0 0 4 5 0 0 0 0\n", i, i);
    snprintf(text + n, sizeof(text) - n,
             "8 0 sda 1 0 2 3 4 0 5 6 0 %u 7 0 0 0 0\n"
             "8 1 sda1 1 0 2 3 4 0 5 6 0 %u 7 0 0 0 0\n"
             "8 16 sdb 1 0 2 3 4 0 5 6 0 %u 7 0 0 0 0\n", sda, sda, sdb);
    sandbox_write("/proc/diskstats", text);
}

static int test_many_disks(void)
{
    ASSERT(sandbox_file("/proc/diskstats", "") == 0);
    put_diskstats(1000, 5000);
    metric_t *m = start(metric_blk(), "diskstats");
    ASSERT(m != NULL);
    put_diskstats(1200, 5100);
    ASSERT(near(sample(m), 30.0));

    /* One reading fails: 400 ms of the next 2 s, not all that the disks have
     * counted (D35). */
    out_of_files(1);
    ASSERT(isnan(sample(m)));
    out_of_files(0);
    put_diskstats(1500, 5200);
    ASSERT(near(sample(m), 20.0));

    intp_target_t t = { .disk = "sdb" };
    intp_target_set(&t);
    ASSERT(start(m, "diskstats") != NULL);
    put_diskstats(1900, 5300);
    ASSERT(near(sample(m), 10.0));

    /* Its line is not there for a while. */
    ASSERT(sandbox_write("/proc/diskstats",
                         "8 0 sda 1 0 2 3 4 0 5 6 0 1900 7 0 0 0 0\n") == 0);
    ASSERT(isnan(sample(m)));
    put_diskstats(1900, 5900);
    ASSERT(near(sample(m), 30.0));
    return 0;
}

/* 40 veth pairs of containers, and then the NIC. */
static void put_netdev(const char *path, unsigned packets)
{
    static char text[16384];
    size_t n = (size_t)snprintf(text, sizeof(text), "Inter-|\n face |\n");
    for (int i = 0; i < 40; i++)
        n += (size_t)snprintf(text + n, sizeof(text) - n,
                              "veth%d: 1 1 0 0 0 0 0 0 1 1 0 0 0 0 0 0\n", i);
    snprintf(text + n, sizeof(text) - n,
             "  eth0: 9 %u 0 0 0 0 0 0 9 0 0 0 0 0 0 0\n", packets);
    sandbox_write(path, text);
}

static int test_many_interfaces(void)
{
    netdev_entry_t *e;
    put_netdev("/tmp/dev", 100);
    ASSERT(procutil_read_all_netdev("/tmp/dev", &e) == 41);
    ASSERT(strcmp(e[40].iface, "eth0") == 0 && e[40].rx_packets == 100);
    free(e);
    ASSERT(procutil_read_all_netdev("/nonexistent", &e) == -1 && e == NULL);

    /* /proc/net is a link to self/net. */
    ASSERT(sandbox_dir("/proc/self/net") == 0);
    put_netdev("/proc/self/net/dev", 1000);
    metric_t *m = start(metric_nets(), "procfs_throughput");
    ASSERT(m != NULL);
    put_netdev("/proc/self/net/dev", 101000);
    ASSERT(near(sample(m), 10.0));
    return 0;
}

/* /sys/class/block of a disk sda with one partition, and of a disk whose
 * driver puts a slash in its name. */
static int put_disks(void)
{
    ASSERT(sandbox_dir("/sys/class/block") == 0);
    sandbox_mkdir("/tmp/dev/sda/queue");
    sandbox_mkdir("/tmp/dev/sda/sda1");
    sandbox_mkdir("/tmp/dev/cciss!c0d0/queue");
    ASSERT(symlink("/tmp/dev/sda", "/sys/class/block/sda") == 0);
    ASSERT(symlink("/tmp/dev/sda/sda1", "/sys/class/block/sda1") == 0);
    ASSERT(symlink("/tmp/dev/cciss!c0d0", "/sys/class/block/cciss!c0d0") == 0);
    ASSERT(sandbox_write("/tmp/dev/sda/queue/rotational", "1\n") == 0);
    ASSERT(sandbox_write("/tmp/dev/cciss!c0d0/queue/rotational", "0\n") == 0);
    ASSERT(sandbox_write("/tmp/dev/sda/sda1/stat",
                         "1 0 2 3 4 0 5 6 0 1000 7\n") == 0);
    return 0;
}

static int test_partition(void)
{
    ASSERT(put_disks() == 0);
    ASSERT(detect_disk_max_bps("sda") == 180000000L);
    ASSERT(detect_disk_max_bps("sda1") == 180000000L);
    ASSERT(detect_disk_max_bps("cciss/c0d0") == 550000000L);
    ASSERT(detect_disk_max_bps("sdz") == -1);

    intp_target_t t = { .disk = "sda1" };
    intp_target_set(&t);
    metric_t *m = start(metric_blk(), "sysfs");
    ASSERT(m != NULL);
    /* 3 requests in flight, and busy for 200 ms more. */
    ASSERT(sandbox_write("/tmp/dev/sda/sda1/stat",
                         "1 0 2 3 4 0 5 6 3 1200 7\n") == 0);
    ASSERT(near(sample(m), 20.0));
    out_of_files(1);
    ASSERT(isnan(sample(m)));
    out_of_files(0);
    ASSERT(sandbox_write("/tmp/dev/sda/sda1/stat",
                         "1 0 2 3 4 0 5 6 0 1500 7\n") == 0);
    ASSERT(near(sample(m), 15.0));
    return 0;
}

/* Two processes, in place of two that run. */
static pid_t busy, idle;

static int put_processes(unsigned long total, unsigned long busy_used,
                         unsigned long idle_used)
{
    char path[64], text[256];
    const pid_t p[2] = { busy, idle };
    const unsigned long used[2] = { busy_used, idle_used };
    snprintf(text, sizeof(text), "cpu  %lu 0 0 0 0 0 0 0 0 0\n", total);
    ASSERT(sandbox_write("/proc/stat", text) == 0);
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "/proc/%d/stat", (int)p[i]);
        snprintf(text, sizeof(text), "%d (x) S 1 1 1 0 -1 0 0 0 0 0 %lu 0 0 0\n",
                 (int)p[i], used[i]);
        if (used[i]) ASSERT(sandbox_write(path, text) == 0);
        else         umount2(path, MNT_DETACH);
    }
    return 0;
}

/* One process of a list ends: the CPU time of the others still counts. */
static int test_process_ends(void)
{
    char path[64];
    busy = sandbox_process(0);
    idle = sandbox_process(0);
    ASSERT(busy > 0 && idle > 0 && sandbox_file("/proc/stat", "") == 0);
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)busy);
    ASSERT(sandbox_file(path, "") == 0);
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)idle);
    ASSERT(sandbox_file(path, "") == 0);

    intp_target_t t = { .pids = { idle, busy }, .n_pids = 2 };
    intp_target_set(&t);
    ASSERT(put_processes(10000, 500, 4000) == 0);
    metric_t *m = start(metric_cpu(), "procfs_pid");
    ASSERT(m != NULL);
    ASSERT(put_processes(11000, 700, 4100) == 0);
    ASSERT(near(sample(m), 30.0));

    /* The total cannot be read once: the next sample has the CPU time of the
     * processes since the last one, not only the last part of it (D35). */
    ASSERT(put_processes(12000, 1000, 4100) == 0);
    ASSERT(sandbox_write("/proc/stat", "") == 0);
    ASSERT(isnan(sample(m)));
    ASSERT(put_processes(13000, 1000, 4500) == 0);
    ASSERT(near(sample(m), 35.0));

    kill(idle, SIGKILL);
    waitpid(idle, NULL, 0);
    ASSERT(put_processes(14000, 1250, 0) == 0);
    ASSERT(near(sample(m), 25.0));
    ASSERT(put_processes(15000, 1450, 0) == 0);
    ASSERT(near(sample(m), 20.0));
    return 0;
}

/* A service restarts: its cgroup is a new one, which counts from zero. */
static int test_cgroup_created_again(void)
{
    char text[64];
    double cpus = (double)sysconf(_SC_NPROCESSORS_ONLN);
    intp_target_t t = { .cgroup_path = "/tmp/cg" };
    sandbox_mkdir("/tmp/cg");
    intp_target_set(&t);
    ASSERT(sandbox_write("/tmp/cg/cpu.stat", "usage_usec 90000000\n") == 0);
    metric_t *m = start(metric_cpu(), "cgroup");
    ASSERT(m != NULL);
    snprintf(text, sizeof(text), "usage_usec %.0f\n", 0.25 * cpus * 1e6);
    ASSERT(sandbox_write("/tmp/cg/cpu.stat", text) == 0);
    ASSERT(near(sample(m), 25.0));
    snprintf(text, sizeof(text), "usage_usec %.0f\n", 0.75 * cpus * 1e6);
    ASSERT(sandbox_write("/tmp/cg/cpu.stat", text) == 0);
    ASSERT(near(sample(m), 50.0));
    return 0;
}

/* Two processes of one thread each, in place of threads of a target. */
static pid_t first, second;

/* What /proc has of one: its CPU time (us), when it started (ticks), and `count`
 * involuntary switches or as many % of a second of all CPUs waiting for one, so
 * that both metrics read the same. */
static int put_thread(pid_t tid, unsigned cpu, unsigned count, unsigned long start)
{
    static const char *const files[] = { "schedstat", "status", "stat" };
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    char path[80], text[3][128];
    snprintf(text[0], sizeof(text[0]), "%u000 %ld0000000 1\n", cpu, count * cpus);
    snprintf(text[1], sizeof(text[1]), "nonvoluntary_ctxt_switches:\t%u\n", count);
    snprintf(text[2], sizeof(text[2]),
             "%d (a) b) S 1 1 1 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 %lu 0\n",
             (int)tid, start);
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof(path), "/proc/%d/task/%d/%s", (int)tid, (int)tid,
                 files[i]);
        if (sandbox_write(path, text[i]) != 0) return -1;
    }
    return 0;
}

static int put_threads(void)
{
    char path[80];
    first  = sandbox_process(0);
    second = sandbox_process(0);
    ASSERT(first > 0 && second > 0);
    for (int i = 0; i < 6; i++) {
        pid_t tid = i < 3 ? first : second;
        snprintf(path, sizeof(path), "/proc/%d/task/%d/%s", (int)tid, (int)tid,
                 i % 3 == 0 ? "schedstat" : i % 3 == 1 ? "status" : "stat");
        ASSERT(sandbox_file(path, "") == 0);
    }
    return 0;
}

/* /proc has nothing of a thread that has ended. What such threads used is in the
 * CPU time of the target: with more than 5 % of it, there is no value (D42). */
static int threads_of_processes(metric_t *m, const char *id)
{
    ASSERT(put_threads() == 0);
    intp_target_t t = { .pids = { first, second }, .n_pids = 2 };
    intp_target_set(&t);
    clock_cpu_sec = 4;                              /* each: 8 s in all */

    /* A kernel that does not count has 0 for all of it. */
    ASSERT(put_thread(first, 0, 0, 5) == 0 && put_thread(second, 0, 0, 5) == 0);
    ASSERT(start(m, id) == NULL);
    ASSERT(put_thread(first, 1000000, 100, 5) == 0);
    ASSERT(put_thread(second, 2000000, 200, 5) == 0);
    ASSERT(start(m, id) != NULL);

    clock_cpu_sec += 0.5;                           /* 1 s, all of it seen */
    ASSERT(put_thread(first, 1400000, 110, 5) == 0);
    ASSERT(put_thread(second, 2600000, 220, 5) == 0);
    ASSERT(near(sample(m), 30.0));
    clock_cpu_sec += 0.5;                           /* 94 % of it */
    ASSERT(put_thread(first, 2340000, 150, 5) == 0);
    ASSERT(isnan(sample(m)));
    clock_cpu_sec += 0.5;                           /* 96 %, and one sample only */
    ASSERT(put_thread(first, 3300000, 170, 5) == 0);
    ASSERT(near(sample(m), 20.0));

    /* A new thread has the ID of one that ended. */
    clock_cpu_sec += 0.5;
    ASSERT(put_thread(first, 1000000, 7, (unsigned long)clock_sec * 100 + 50) == 0);
    ASSERT(near(sample(m), 7.0));

    /* A process ends, and with it what it used last. The other one has used 1 s
     * more than the two had. */
    kill(second, SIGKILL);
    waitpid(second, NULL, 0);
    clock_cpu_sec = 2 * clock_cpu_sec + 1;
    ASSERT(put_thread(first, 2000000, 17, 5) == 0);
    ASSERT(isnan(sample(m)));

    /* What the target uses while its threads are read is not missing. */
    clock_cpu_sec += 1;
    clock_cpu_step = 0.1;
    ASSERT(put_thread(first, 3000000, 29, 5) == 0);
    ASSERT(near(sample(m), 12.0));
    clock_cpu_sec += 0.9;                           /* 1 s after the last reading */
    ASSERT(put_thread(first, 4000000, 34, 5) == 0);
    ASSERT(near(sample(m), 5.0));
    return 0;
}

static int put_cgroup(unsigned cpu, pid_t a, pid_t b)
{
    char text[64];
    snprintf(text, sizeof(text), "usage_usec %u\n", cpu);
    if (sandbox_write("/tmp/cg/cpu.stat", text) != 0) return -1;
    snprintf(text, sizeof(text), b ? "%d\n%d\n" : "%d\n", (int)a, (int)b);
    return sandbox_write("/tmp/cg/cgroup.threads", text);
}

static int threads_of_a_cgroup(metric_t *m, const char *id)
{
    ASSERT(put_threads() == 0);
    sandbox_mkdir("/tmp/cg");
    intp_target_t t = { .cgroup_path = "/tmp/cg" };
    intp_target_set(&t);
    ASSERT(put_cgroup(90000000, first, 0) == 0);
    ASSERT(put_thread(first, 1000000, 100, 5) == 0);
    ASSERT(start(m, id) != NULL);

    /* A thread starts, and all that it did counts. */
    ASSERT(put_cgroup(91000000, first, second) == 0);
    ASSERT(put_thread(first, 1600000, 110, 5) == 0);
    ASSERT(put_thread(second, 400000, 9, (unsigned long)clock_sec * 100 + 50) == 0);
    ASSERT(near(sample(m), 19.0));

    /* It ends. The other one used 94 % of the time of this second, and then
     * all of it. */
    ASSERT(put_cgroup(92000000, first, 0) == 0);
    ASSERT(put_thread(first, 2540000, 130, 5) == 0);
    ASSERT(isnan(sample(m)));
    ASSERT(put_cgroup(93000000, first, 0) == 0);
    ASSERT(put_thread(first, 3540000, 141, 5) == 0);
    ASSERT(near(sample(m), 11.0));

    /* An older thread joins: what it did before does not count. */
    ASSERT(put_cgroup(94000000, first, second) == 0);
    ASSERT(put_thread(first, 4540000, 144, 5) == 0);
    ASSERT(put_thread(second, 7000000, 2529, 5) == 0);
    ASSERT(near(sample(m), 3.0));
    ASSERT(put_cgroup(95000000, first, second) == 0);
    ASSERT(put_thread(first, 5040000, 145, 5) == 0);
    ASSERT(put_thread(second, 7500000, 2530, 5) == 0);
    ASSERT(near(sample(m), 2.0));

    /* All of it sleeps, and the time of the cgroup is a rounded one. */
    ASSERT(put_cgroup(95000009, first, second) == 0);
    ASSERT(near(sample(m), 0.0));

    /* The cgroup is a new one, which counts from zero. */
    ASSERT(put_cgroup(500000, first, second) == 0);
    ASSERT(isnan(sample(m)));
    return 0;
}

static int test_schedlat_of_processes(void)
{
    return threads_of_processes(metric_schedlat(), "schedstat_pid");
}

static int test_psp_of_processes(void)
{
    return threads_of_processes(metric_psp(), "nonvol_ctxt_pid");
}

static int test_schedlat_of_a_cgroup(void)
{
    return threads_of_a_cgroup(metric_schedlat(), "schedstat_pid");
}

static int test_psp_of_a_cgroup(void)
{
    return threads_of_a_cgroup(metric_psp(), "nonvol_ctxt_pid");
}

int main(void)
{
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        { "many disks", test_many_disks },
        { "many interfaces", test_many_interfaces },
        { "partition", test_partition },
        { "process that ends", test_process_ends },
        { "cgroup created again", test_cgroup_created_again },
        { "schedlat of processes", test_schedlat_of_processes },
        { "psp of processes", test_psp_of_processes },
        { "schedlat of a cgroup", test_schedlat_of_a_cgroup },
        { "psp of a cgroup", test_psp_of_a_cgroup },
    };
    int n = (int)(sizeof(cases) / sizeof(cases[0])), skipped = 0;
    for (int i = 0; i < n; i++) {
        int rc = sandbox_run(cases[i].fn);
        if (rc == SANDBOX_SKIP) {
            skipped++;
        } else if (rc != 0) {
            fprintf(stderr, "FAIL test-sim: %s\n", cases[i].name);
            return 1;
        }
    }
    if (skipped)
        printf("test-sim: SKIP %d of %d cases (no unprivileged namespaces)\n",
               skipped, n);
    else
        printf("test-sim: OK (%d cases)\n", n);
    return 0;
}
