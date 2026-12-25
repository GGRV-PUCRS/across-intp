/*
 * test-sim.c -- the backends on simulated /proc and /sys files.
 *
 * Each case is a defect that needs a host the build machine is not: many
 * disks, many interfaces, the statistics of a partition. All of them were
 * found by a load test of intp and ported from its 0.11.0 (D34).
 * test-proc-counters.c has the rest of what is read from these files.
 */

#include "backend.h"
#include "clock.h"
#include "detect.h"
#include "procutil.h"
#include "sandbox.h"

#include <math.h>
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
    /* The host can have an sda of its own, with other counters. */
    ASSERT(sandbox_dir("/sys/class/block") == 0);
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

    /* Its line is not there for a while. What it counted meanwhile cannot be
     * told from what it had counted before. */
    ASSERT(sandbox_write("/proc/diskstats",
                         "8 0 sda 1 0 2 3 4 0 5 6 0 1900 7 0 0 0 0\n") == 0);
    ASSERT(isnan(sample(m)));
    put_diskstats(1900, 5900);
    ASSERT(isnan(sample(m)));
    put_diskstats(1900, 6200);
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
    /* The 3 have ended, after 700 ms in all. */
    ASSERT(sandbox_write("/tmp/dev/sda/sda1/stat",
                         "4 0 2 703 4 0 5 6 0 1500 707\n") == 0);
    ASSERT(near(sample(m), 15.0));
    return 0;
}

int main(void)
{
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        { "many disks", test_many_disks },
        { "many interfaces", test_many_interfaces },
        { "partition", test_partition },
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
