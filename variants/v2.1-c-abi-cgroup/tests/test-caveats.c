/*
 * test-caveats.c -- what the profiler says when it starts of the values that
 * go by a guess, and of those that are not what the metric or the target asks
 * for (D45). test-counters.c has the notes about the cache events.
 */

#include <sys/utsname.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend.h"
#include "detect.h"
#include "fake-files.h"
#include "intp-test.h"

static const char *kernel;

int uname(struct utsname *u)
{
    memset(u, 0, sizeof(*u));
    snprintf(u->release, sizeof(u->release), "%s", kernel);
    return 0;
}

/* Select a backend of a metric, or none. */
static void use(const char *name, const char *id)
{
    metric(name)->active = id ? backend(name, id) : NULL;
}

static void use_nothing(void)
{
    int n, k;
    metric_t **all = intp_all_metrics(&n), **port = intp_portable_metrics(&k);

    for (int i = 0; i < n; i++) all[i]->active = NULL;
    for (int i = 0; i < k; i++) port[i]->active = NULL;
}

/* What it says for the backends in use and the target as it is now. */
static const char *said(void)
{
    static char text[2048];
    int n, k;
    metric_t **all = intp_all_metrics(&n), **port = intp_portable_metrics(&k);
    FILE *f = fmemopen(text, sizeof(text), "w");

    text[0] = '\0';
    intp_target_set(&target);
    if (f) {
        intp_print_caveats(f, all, n, port, k);
        fclose(f);
    }
    return text;
}

#define BY_TICK                                                                \
    "by the clock tick of the kernel: short work in step with it can read 0 "  \
    "or far too much (v3.3 measures it)\n"
#define SEVERAL "when several requests start at the same moment after a pause\n"
#define SEVERAL_PARTITIONS                                                     \
    "note: blk: too low while several partitions of a disk are in use at a "   \
    "time, and too high or too low " SEVERAL
#define LONG_AND_SHORT                                                         \
    "note: blk: can be too high for short requests that come several at a "    \
    "time, too low for long ones, and too high when these end\n"
#define NO_UPDATES                                                             \
    "note: blk: can be far too high or far too low on Linux 5.18 to 6.9 "      \
    "without the stable updates of mid-2024\n"
#define OF_THE_HOST "of the whole host, not only of the target\n"

/* The busy time of a disk is right or wrong by the kernel (D43). */
static void test_disk_time(void)
{
    use("blk", "diskstats");
    kernel = "6.12.0";
    INTP_EXPECT_STREQ(said(), "note: blk: " BY_TICK SEVERAL_PARTITIONS);
    kernel = "6.8.0-45-generic";
    INTP_EXPECT_STREQ(said(),
                      "note: blk: " BY_TICK NO_UPDATES SEVERAL_PARTITIONS);
    kernel = "5.17.0";
    INTP_EXPECT_STREQ(said(), LONG_AND_SHORT);
    kernel = "5.15.0-173-generic";
    INTP_EXPECT_STREQ(said(), LONG_AND_SHORT);
    kernel = "4.19.0-27-amd64";
    INTP_EXPECT_STREQ(said(), "note: blk: " BY_TICK
                              "note: blk: can be far too high or far too low "
                              "on Linux before 5.0\n");

    /* A volume has no queue of its own, and a partition that of its disk. */
    put("/sys/devices/sda/mq/0/cpu_list", "0\n");
    put("/sys/devices/sda/sda1/partition", "1\n");
    put("/sys/class/block/dm-0/dm/name", "vg-root\n");
    INTP_EXPECT(symlink("../../devices/sda",
                        in_root("/sys/class/block/sda")) == 0);
    INTP_EXPECT(symlink("../../devices/sda/sda1",
                        in_root("/sys/class/block/sda1")) == 0);
    kernel = "5.15.0";
    target.disk = "sda1";
    INTP_EXPECT_STREQ(said(), LONG_AND_SHORT);
    target.disk = "dm-0";
    INTP_EXPECT_STREQ(said(), "note: blk: " BY_TICK LONG_AND_SHORT);
    kernel = "6.12.0";
    target.disk = "sda1";
    INTP_EXPECT_STREQ(said(),
                      "note: blk: " BY_TICK "note: blk: too high " SEVERAL);
    target.disk = NULL;

    /* This backend reads one disk also when none is given. */
    put("/proc/diskstats", " 8 0 sda 1 0 8 1 0 0 0 0 0 1 1 0 0 0 0 0 0\n");
    use("blk", "sysfs");
    INTP_EXPECT_STREQ(said(), "note: blk: " BY_TICK
                              "note: blk: only of sda (--disk picks another "
                              "one)\n" SEVERAL_PARTITIONS);
    use_nothing();
}

/* The CPU time that the kernel knows late, or only by its clock tick. */
static void test_cpu_time(void)
{
    static const char late[] = "note: cpu: brought up to date only about once "
                               "a second on the CPUs with nohz_full\n";

    use("nets", "procfs_softirq");
    INTP_EXPECT_STREQ(said(), "note: nets: " BY_TICK);
    use("nets", NULL);
    use("cpu", "cgroup");
    INTP_EXPECT_STREQ(said(), "");
    put("/sys/devices/system/cpu/nohz_full", "1-3\n");
    INTP_EXPECT_STREQ(said(), late);
    use("cpu", "procfs_system");
    INTP_EXPECT_STREQ(said(), "");
    put("/sys/devices/system/cpu/nohz_full", "\n");
    put("/proc/cmdline", "quiet nohz=off\n");
    INTP_EXPECT_STREQ(said(), "note: cpu: " BY_TICK);
    put("/proc/cmdline", "nohz=off nohz=on\n");
    INTP_EXPECT_STREQ(said(), "");
    use_nothing();
}

/* What covers more than the target, or less than the metric. */
static void test_scope(void)
{
    target.nic_speed_bps_override = 1000;
    use("cpu", "cgroup");
    use("nets", "procfs_throughput");
    INTP_EXPECT_STREQ(said(), "note: nets: a guess by the number of packets, "
                              "1 us for each\n");
    use("nets", NULL);
    use("netp", "procfs");
    use("llcocc", "resctrl");
    INTP_EXPECT_STREQ(said(), "");
    target.n_pids = 1;
    target.pids[0] = getpid();
    INTP_EXPECT_STREQ(said(), "note: netp: " OF_THE_HOST);
    INTP_EXPECT(metric_of_host(metric("netp")));
    INTP_EXPECT(!metric_of_host(metric("llcocc")));
    target.n_pids = 0;

    /* A virtual machine whose cgroup is not given. */
    target.kind = INTP_TARGET_VM;
    use("netp", "tap");
    INTP_EXPECT_STREQ(said(), "note: llcocc: " OF_THE_HOST);
    target.kind = INTP_TARGET_DEFAULT;
    use("netp", "procfs");

    /* All processes are in the root cgroup. */
    put("/sys/fs/cgroup/cgroup.controllers", "cpu io\n");
    put("/sys/fs/cgroup/x/cgroup.type", "domain\n");
    target.cgroup_path = "/sys/fs/cgroup";
    INTP_EXPECT_STREQ(said(), "");
    target.cgroup_path = "/sys/fs/cgroup/x";
    INTP_EXPECT_STREQ(said(), "note: netp: " OF_THE_HOST);

    use("cpu", NULL);
    use("netp", "cgroup");
    INTP_EXPECT_STREQ(said(), "note: netp: of all processes in the network "
                              "namespace of the target\n");
    target.iface = "lo";
    INTP_EXPECT_STREQ(said(), "note: netp: of all interfaces, --iface does not "
                              "pick one\n"
                              "note: netp: of all processes in the network "
                              "namespace of the target\n");
    target.iface = NULL;
    use("netp", NULL);
    use("llcocc", "proxy_from_miss_ratio");
    INTP_EXPECT_STREQ(said(), "note: llcocc: repeats llcmr, it is not the "
                              "occupancy of the cache\n");
    use("llcocc", NULL);

    /* The counters of a cgroup or of a process change some loads (D40). */
    use("llcmr", "cgroup");
    INTP_EXPECT_STREQ(said(), "note: llcmr: the counters can change a network "
                              "load, and then read too low\n");
    target.cgroup_path = NULL;
    INTP_EXPECT_STREQ(said(), "");
    target.nic_speed_bps_override = 0;
    use_nothing();
}

/* What 100 % is, when nothing says it. */
static void test_guesses(void)
{
    struct detect_mbw_found found = {.edac = 8, .speed_mt = 4400};

    use("netp", "procfs");
    target.iface = "lo";
    INTP_EXPECT_STREQ(said(), "note: netp: 100 % is a guess, 1 Gbit/s: the "
                              "speed of lo is not known (--nic-speed-bps sets "
                              "it)\n");
    target.iface = NULL;
    use("netp", NULL);

    use("blk", "cgroup");
    target.disk = "nvme0n1";
    INTP_EXPECT_STREQ(said(), "note: blk: 100 % is a guess, 3500 MB/s for this "
                              "kind of disk (--disk-bw-max-bps sets it)\n"
                              "note: blk: of all disks, --disk does not pick "
                              "one\n");
    target.disk = NULL;
    target.disk_bw_max_bps_override = 1000;
    INTP_EXPECT_STREQ(said(), "");
    target.disk_bw_max_bps_override = 0;
    use("blk", NULL);

    use("mbw", "resctrl_mbm");
    (void)detect_mbw_ceiling(&found, "");
    INTP_EXPECT_STREQ(said(), "");
    found.speed_mt = 0;
    (void)detect_mbw_ceiling(&found, "");
    INTP_EXPECT(strstr(said(), "note: mbw: 100 % is a guess, 8 memory channels "
                               "(EDAC) x 2400 MT/s (DDR4") == said());
    target.mem_bw_max_bps_override = 1000;
    INTP_EXPECT_STREQ(said(), "");
    target.mem_bw_max_bps_override = 0;
    use_nothing();
}

static void test_portable(void)
{
    static const char share[] = "note: schedlat: the share of the time in "
                                "which a task waited, not comparable with the "
                                "other backends\n";

    use("schedlat", "psi_cpu_system");
    INTP_EXPECT_STREQ(said(), share);
    target.n_pids = 1;
    INTP_EXPECT(strstr(said(), "note: schedlat: " OF_THE_HOST) == said());
    use("schedlat", "schedstat_pid");
    kernel = "6.11.0";
    INTP_EXPECT_STREQ(said(), "");
    kernel = "6.12.0";
    INTP_EXPECT(strstr(said(), "note: schedlat: can be far too high for "
                               "threads that sleep") == said());
    target.n_pids = 0;
    use_nothing();
}

int main(void)
{
    INTP_TEST_BEGIN("test-caveats");
    INTP_EXPECT(mkdtemp(root) != NULL);
    procutil_set_root(root);
    kernel = "6.12.0";

    INTP_EXPECT_STREQ(said(), "");
    test_disk_time();
    test_cpu_time();
    test_scope();
    test_guesses();
    test_portable();

    procutil_set_root("");
    remove_tree(root);
    return INTP_TEST_END();
}
