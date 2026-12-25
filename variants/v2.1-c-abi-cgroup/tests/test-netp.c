/*
 * test-netp.c -- traffic between two readings of the network interfaces.
 *
 * The difference of the sum over all interfaces wraps when one of them goes
 * away, and netp then read 99 for one sample. A name alone is not enough
 * either: a renamed interface would add all that it ever carried. Ported from
 * intp 0.11.0 (D34).
 */

#include "backend.h"
#include "netp.h"
#include "sandbox.h"

#include <math.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define ASSERT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr,                                             \
                    "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                   \
        }                                                               \
    } while (0)

static struct netp_ifaces prev, cur;

static void add(struct netp_ifaces *l, unsigned index, const char *name,
                unsigned long long bytes)
{
    if (netp_ifaces_add(l, 0, index, name, bytes) != 0) abort();
}

/* An interface of another network namespace, whose index is not known. */
static void add_ns(struct netp_ifaces *l, ino_t netns, const char *name,
                   unsigned long long bytes)
{
    if (netp_ifaces_add(l, netns, 0, name, bytes) != 0) abort();
}

static long advance(void) { return (long)netp_ifaces_advance(&prev, &cur); }

static int test_host_interfaces(void)
{
    add(&prev, 2, "eth0", 1000);
    add(&prev, 7, "veth1", 5000000);

    /* Both moved. */
    add(&cur, 2, "eth0", 1100);
    add(&cur, 7, "veth1", 5000050);
    ASSERT(advance() == 150);
    ASSERT(cur.n == 0 && prev.n == 2);

    /* The kernel detaches the peer of a veth before it removes it, and the
     * count of what came from there is gone. */
    add(&cur, 2, "eth0", 1110);
    add(&cur, 7, "veth1", 90);
    ASSERT(advance() == 10);

    /* veth1 went away: only eth0 counts. */
    add(&cur, 2, "eth0", 1130);
    ASSERT(advance() == 20);

    /* A new interface counts from its second reading on, wherever it is in the
     * list: a container that stops can give back one that already carried a
     * lot, with the highest index of all. */
    add(&cur, 8, "eth1", 7000000);
    add(&cur, 2, "eth0", 1135);
    ASSERT(advance() == 5);
    add(&cur, 8, "eth1", 7000005);
    add(&cur, 2, "eth0", 1135);
    ASSERT(advance() == 5);

    /* It was removed, and another one got its name. */
    add(&cur, 2, "eth0", 1135);
    add(&cur, 9, "eth1", 7000090);
    ASSERT(advance() == 0);

    /* eth0 has a new name. */
    add(&cur, 2, "wan0", 1138);
    add(&cur, 9, "eth1", 7000090);
    ASSERT(advance() == 3);

    /* Nothing left. */
    ASSERT(advance() == 0 && prev.n == 0);

    /* More than one allocation step. */
    for (unsigned i = 0; i < 100; i++) {
        char name[16];
        snprintf(name, sizeof(name), "veth%u", i);
        add(&prev, i + 1, name, 100);
        add(&cur, i + 1, name, 103);
    }
    ASSERT(advance() == 300);
    netp_ifaces_free(&prev);
    ASSERT(prev.cap == 0);
    return 0;
}

static int test_namespaces(void)
{
    /* The same name in two network namespaces is two interfaces. */
    add_ns(&prev, 11, "eth0", 1000);
    add_ns(&prev, 12, "eth0", 10);
    add_ns(&cur, 12, "eth0", 25);
    add_ns(&cur, 11, "eth0", 1001);
    ASSERT(advance() == 16);

    /* One namespace leaves the target, and another one joins it with what it
     * counted before. */
    add_ns(&cur, 12, "eth0", 30);
    add_ns(&cur, 13, "eth0", 9000000);
    ASSERT(advance() == 5);
    add_ns(&cur, 12, "eth0", 30);
    add_ns(&cur, 13, "eth0", 9000007);
    ASSERT(advance() == 7);

    /* A container restarts: nothing to compare with, not 0 bytes. The kernel
     * can give the new namespace the number of the old one. */
    add_ns(&cur, 14, "eth0", 40);
    ASSERT(advance() == -1);
    add_ns(&cur, 14, "eth0", 15);
    ASSERT(advance() == -1);
    add_ns(&cur, 14, "eth0", 18);
    ASSERT(advance() == 3);

    /* The same with a network that only has lo. */
    ASSERT(advance() == 0);
    return 0;
}

/* The share of a link of 1000 bytes/s. */
static double share(double at, unsigned long long bytes)
{
    add(&cur, 2, "eth0", bytes);
    cur.at = at;
    return netp_link_share(&prev, &cur, 1000);
}

static int near(double a, double b) { return fabs(a - b) < 0.01; }

static int test_link_share(void)
{
    add(&prev, 2, "eth0", 0);
    prev.at = 10;
    ASSERT(near(share(11, 200), 20.0));
    ASSERT(near(share(15, 1000), 20.0));    /* three readings failed */
    ASSERT(near(share(15.5, 1100), 20.0));
    ASSERT(near(share(16.5, 9100), 99.0));
    ASSERT(near(share(16.5, 9100), -1.0));  /* read again at the same moment */
    ASSERT(near(share(17.5, 5), -1.0));     /* created again */
    ASSERT(near(share(18.5, 205), 20.0));
    return 0;
}

/* ---- the backends, on simulated files ----------------------------------- */

#define GAP_MS 200                          /* between two readings */
#define LINK   1000000                      /* bytes/s */
#define SHARE(pct) (LINK / 100 * (pct) * GAP_MS / 1000)

static metric_t *start(const char *id)
{
    metric_t *m = metric_netp();
    if (metric_force_backend(m, id) != 0 || metric_init(m) != 0) return NULL;
    return strcmp(m->active->backend_id, id) == 0 ? m : NULL;
}

static void wait_gap(void)
{
    struct timespec ts = { 0, GAP_MS * 1000000L };
    nanosleep(&ts, NULL);
}

/* One sample; NAN when it is unavailable. */
static double sample(metric_t *m)
{
    metric_sample_t s;
    metric_read(m, &s);
    return s.status == METRIC_STATUS_UNAVAILABLE ? NAN : s.value;
}

/* The gap may get longer on a busy machine, not shorter. */
static int about(double v, double want) { return v > want / 2 && v < want * 1.02; }

/* The index of an interface in the network namespace of the profiler: that of
 * its file, unless /sys is that of another one (nsenter -n). */
static int other_sysfs;

unsigned if_nametoindex(const char *name)
{
    char p[128];
    unsigned index = 0;
    snprintf(p, sizeof(p), "/sys/class/net/%s/ifindex", name);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    if (fscanf(f, "%u", &index) != 1) index = 0;
    fclose(f);
    return index + (unsigned)other_sysfs;
}

static void put_iface(const char *name, unsigned index, unsigned long bytes)
{
    char p[128], v[32];
    snprintf(p, sizeof(p), "/sys/class/net/%s/statistics", name);
    sandbox_mkdir(p);
    snprintf(p, sizeof(p), "/sys/class/net/%s/ifindex", name);
    snprintf(v, sizeof(v), "%u\n", index);
    sandbox_write(p, v);
    snprintf(p, sizeof(p), "/sys/class/net/%s/statistics/rx_bytes", name);
    snprintf(v, sizeof(v), "%lu\n", bytes);
    sandbox_write(p, v);
    snprintf(p, sizeof(p), "/sys/class/net/%s/statistics/tx_bytes", name);
    sandbox_write(p, "0\n");
}

static void drop_iface(const char *name)
{
    static const char *const file[] = { "/statistics/rx_bytes",
        "/statistics/tx_bytes", "/statistics", "/ifindex", "" };
    char p[128];
    for (int i = 0; i < 5; i++) {
        snprintf(p, sizeof(p), "/sys/class/net/%s%s", name, file[i]);
        remove(p);
    }
}

static int test_sysfs(void)
{
    intp_target_t t = { .nic_speed_bps_override = LINK };
    intp_target_set(&t);
    ASSERT(sandbox_dir("/sys/class/net") == 0);
    ASSERT(start("sysfs") == NULL);                 /* no interface */
    sandbox_write("/sys/class/net/bonding_masters", "\n");
    put_iface("eth0", 2, 1000);
    put_iface("veth1", 7, 900000000);
    metric_t *m = start("sysfs");
    ASSERT(m != NULL);

    /* The container stopped, and its veth is gone. */
    drop_iface("veth1");
    put_iface("eth0", 2, 1000 + SHARE(40));
    wait_gap();
    ASSERT(about(sample(m), 40.0));

    /* It starts again. */
    put_iface("veth1", 9, 700000000);
    put_iface("eth0", 2, 1000 + SHARE(60));
    wait_gap();
    ASSERT(about(sample(m), 20.0));

    /* The interface of --iface is away for a while. */
    t.iface = "eth0";
    intp_target_set(&t);
    ASSERT(start("sysfs") != NULL);
    drop_iface("eth0");
    wait_gap();
    ASSERT(isnan(sample(m)));
    put_iface("eth0", 2, 800000000);
    ASSERT(isnan(sample(m)));
    put_iface("eth0", 2, 800000000 + SHARE(30));
    wait_gap();
    ASSERT(about(sample(m), 30.0));

    other_sysfs = 1;
    ASSERT(start("sysfs") == NULL);
    return 0;
}

static void put_netdev(unsigned long eth0, unsigned long veth1)
{
    char text[512];
    size_t n = (size_t)snprintf(text, sizeof(text), "Inter-|\n face |\n"
                    "    lo: 5 1 0 0 0 0 0 0 5 1 0 0 0 0 0 0\n"
                    "  eth0: %lu 1 0 0 0 0 0 0 0 1 0 0 0 0 0 0\n", eth0);
    if (veth1)
        snprintf(text + n, sizeof(text) - n,
                 " veth1: %lu 1 0 0 0 0 0 0 0 1 0 0 0 0 0 0\n", veth1);
    sandbox_write("/proc/self/net/dev", text);
}

static int test_procfs(void)
{
    intp_target_t t = { .nic_speed_bps_override = LINK };
    intp_target_set(&t);
    ASSERT(sandbox_dir("/proc/self/net") == 0);
    put_netdev(1000, 900000000);
    metric_t *m = start("procfs");
    ASSERT(m != NULL);
    put_netdev(1000 + SHARE(40), 0);
    wait_gap();
    ASSERT(about(sample(m), 40.0));
    put_netdev(1000 + SHARE(60), 700000000);
    wait_gap();
    ASSERT(about(sample(m), 20.0));

    /* A reading that fails leaves its bytes to the next one. */
    unlink("/proc/self/net/dev");
    wait_gap();
    ASSERT(isnan(sample(m)));
    put_netdev(1000 + SHARE(120), 700000000);
    wait_gap();
    ASSERT(about(sample(m), 30.0));
    return 0;
}

/* A process with a network of its own, /tmp/<name>/dev. */
static pid_t put_container(const char *name)
{
    char dir[64], net[64];
    pid_t pid = sandbox_process(CLONE_NEWNET);
    snprintf(dir, sizeof(dir), "/tmp/%s", name);
    snprintf(net, sizeof(net), "/proc/%d/net", (int)pid);
    sandbox_mkdir(dir);
    snprintf(dir + strlen(dir), sizeof(dir) - strlen(dir), "/dev");
    sandbox_write(dir, "");
    *strrchr(dir, '/') = '\0';
    return mount(dir, net, NULL, MS_BIND, NULL) == 0 ? pid : -1;
}

/* The bytes that the interface eth0 of a container counts; 0: it has none. */
static void put_traffic(const char *name, unsigned long bytes)
{
    char p[64], text[256];
    size_t n = (size_t)snprintf(text, sizeof(text), "Inter-|\n face |\n"
                    "    lo: 7000000 1 0 0 0 0 0 0 7000000 1 0 0 0 0 0 0\n");
    if (bytes)
        snprintf(text + n, sizeof(text) - n,
                 "  eth0: %lu 1 0 0 0 0 0 0 0 1 0 0 0 0 0 0\n", bytes);
    snprintf(p, sizeof(p), "/tmp/%s/dev", name);
    sandbox_write(p, text);
}

static void put_members(const char *cgroup, pid_t a, pid_t b)
{
    char p[64], text[64];
    int n = snprintf(text, sizeof(text), "%d\n", (int)a);
    if (b) snprintf(text + n, sizeof(text) - (size_t)n, "%d\n", (int)b);
    snprintf(p, sizeof(p), "%s/cgroup.procs", cgroup);
    sandbox_write(p, text);
}

/* A pod: the target holds two containers, each with a network of its own. */
static int test_containers(void)
{
    pid_t web = put_container("web"), db = put_container("db");
    ASSERT(web > 0 && db > 0);
    intp_target_t t = { .nic_speed_bps_override = LINK, .cgroup_path = "/tmp/pod",
                        .pids = { web, db }, .n_pids = 2 };
    intp_target_set(&t);
    sandbox_mkdir("/tmp/pod/web");
    sandbox_mkdir("/tmp/pod/db");
    sandbox_write("/tmp/pod/cgroup.procs", "");
    put_members("/tmp/pod/web", web, 0);
    put_members("/tmp/pod/db", db, 0);
    put_traffic("web", 100);
    put_traffic("db", 900000000);
    metric_t *m = start("cgroup");
    ASSERT(m != NULL);
    put_traffic("web", 100 + SHARE(10));
    put_traffic("db", 900000000 + SHARE(30));
    wait_gap();
    ASSERT(about(sample(m), 40.0));

    /* web restarts, with a new network. */
    pid_t web2 = put_container("web2");
    ASSERT(web2 > 0);
    put_members("/tmp/pod/web", web2, 0);
    put_traffic("web2", 800000000);
    put_traffic("db", 900000000 + SHARE(50));
    wait_gap();
    ASSERT(about(sample(m), 20.0));
    put_traffic("web2", 800000000 + SHARE(30));
    wait_gap();
    ASSERT(about(sample(m), 30.0));

    /* Only lo is left: no traffic, which is not the same as no value. */
    put_traffic("web2", 0);
    put_traffic("db", 0);
    wait_gap();
    ASSERT(sample(m) == 0.0);

    /* A process of the host's network joins: its share cannot be told. */
    put_members("/tmp/pod/db", db, sandbox_process(0));
    ASSERT(isnan(sample(m)));

    /* And with a list of processes instead of a cgroup. */
    intp_target_t l = { .nic_speed_bps_override = LINK,
                        .pids = { web, db }, .n_pids = 2 };
    intp_target_set(&l);
    put_traffic("web", 100);
    put_traffic("db", 100);
    ASSERT(start("cgroup") != NULL);
    put_traffic("web", 100 + SHARE(10));
    put_traffic("db", 100 + SHARE(10));
    wait_gap();
    ASSERT(about(sample(m), 20.0));

    /* /proc does not show the second one (hidepid). */
    char p[64];
    snprintf(p, sizeof(p), "/proc/%d", (int)db);
    ASSERT(sandbox_dir(p) == 0);
    ASSERT(isnan(sample(m)));
    metric_cleanup(m);
    ASSERT(start("cgroup") == NULL);
    return 0;
}

/* The tap of a VM next to the NIC; 0: it is not there. */
static void put_tap(unsigned long bytes)
{
    char text[256];
    size_t n = (size_t)snprintf(text, sizeof(text), "Inter-|\n face |\n"
                    "  eth0: 1000 1 0 0 0 0 0 0 0 1 0 0 0 0 0 0\n");
    if (bytes)
        snprintf(text + n, sizeof(text) - n,
                 "  tap0: %lu 1 0 0 0 0 0 0 0 1 0 0 0 0 0 0\n", bytes);
    sandbox_write("/proc/self/net/dev", text);
}

/* --iface gives the link also for a target with its own network and a tap,
 * instead of eth0, which the detection takes. */
static int test_link_of_iface(void)
{
    metric_t *m;
    pid_t web = put_container("web");
    ASSERT(web > 0 && sandbox_dir("/sys/class/net") == 0);
    put_iface("eth0", 2, 0);
    put_iface("eth1", 3, 0);
    put_iface("tap0", 5, 0);
    sandbox_write("/sys/class/net/eth0/speed", "800\n");
    sandbox_write("/sys/class/net/eth1/speed", "8\n");    /* LINK, in Mbit/s */
    intp_target_t t = { .iface = "eth1", .pids = { web }, .n_pids = 1 };
    intp_target_set(&t);
    put_traffic("web", 100);
    ASSERT((m = start("cgroup")) != NULL);
    put_traffic("web", 100 + SHARE(40));
    wait_gap();
    ASSERT(about(sample(m), 40.0));

    t.tap_iface = "tap0";
    intp_target_set(&t);
    ASSERT(sandbox_dir("/proc/self/net") == 0);
    put_tap(5);
    ASSERT((m = start("tap")) != NULL);
    put_tap(5 + SHARE(40));
    wait_gap();
    ASSERT(about(sample(m), 40.0));
    return 0;
}

/* The tap of a VM restarts with the VM. */
static int test_tap(void)
{
    intp_target_t t = { .nic_speed_bps_override = LINK, .tap_iface = "tap0" };
    intp_target_set(&t);
    pid_t web = put_container("web");
    ASSERT(web > 0 && sandbox_dir("/proc/self/net") == 0);
    put_tap(500000000);
    metric_t *m = start("tap");
    ASSERT(m != NULL);
    put_tap(500000000 + SHARE(25));
    wait_gap();
    ASSERT(about(sample(m), 25.0));

    put_tap(0);
    wait_gap();
    ASSERT(isnan(sample(m)));               /* it used to read 0 */
    put_tap(400000);
    wait_gap();
    ASSERT(isnan(sample(m)));               /* and then 99 */
    put_tap(400000 + SHARE(25));
    wait_gap();
    ASSERT(about(sample(m), 25.0));

    /* While the tap is not there, the traffic of the host is not the VM's,
     * and neither is that of a container. */
    t.pids[0] = web;
    t.n_pids  = 1;
    intp_target_set(&t);
    put_traffic("web", 100);
    metric_cleanup(m);
    put_tap(0);
    ASSERT(metric_select_backend(m) != 0 && m->active == NULL);
    ASSERT(start("cgroup") == NULL);
    ASSERT(start("sysfs") == NULL);
    ASSERT(start("procfs") == NULL);
    return 0;
}

int main(void)
{
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        { "interfaces of the host", test_host_interfaces },
        { "network namespaces", test_namespaces },
        { "share of the link", test_link_share },
        { "sysfs", test_sysfs },
        { "procfs", test_procfs },
        { "containers", test_containers },
        { "link of --iface", test_link_of_iface },
        { "tap", test_tap },
    };
    int n = (int)(sizeof(cases) / sizeof(cases[0])), skipped = 0;
    for (int i = 0; i < n; i++) {
        int rc = sandbox_run(cases[i].fn);
        if (rc == SANDBOX_SKIP) {
            skipped++;
        } else if (rc != 0) {
            fprintf(stderr, "FAIL test-netp: %s\n", cases[i].name);
            return 1;
        }
    }
    if (skipped)
        printf("test-netp: SKIP %d of %d cases (no unprivileged namespaces)\n",
               skipped, n);
    else
        printf("test-netp: OK (%d cases)\n", n);
    return 0;
}
