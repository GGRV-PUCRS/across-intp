/*
 * test-sample.c -- the metrics from what the BPF programs counted. Needs
 * neither root nor BPF.
 */

#include "check.h"
#include "sample.h"

#include <string.h>

#define COUNTERS(...) ((struct intp_counters){ __VA_ARGS__ })
#define N_COUNTERS    (sizeof(struct intp_counters) / sizeof(__u64))

/* Every counter, whatever its name: one that a list leaves out reads 0. */
static void test_every_counter(void)
{
    struct intp_counters cpus[3], sum, before, since;
    __u64 v[N_COUNTERS];

    for (size_t c = 0; c < 3; c++) {
        for (size_t i = 0; i < N_COUNTERS; i++) v[i] = (i + 1) * (c + 1);
        memcpy(&cpus[c], v, sizeof(v));
    }
    counters_sum(&sum, cpus, 3);
    memcpy(v, &sum, sizeof(v));
    for (size_t i = 0; i < N_COUNTERS; i++) CHECK(v[i] == 6 * (i + 1));

    before = cpus[0];
    counters_diff(&sum, &before, &since);
    memcpy(v, &since, sizeof(v));
    for (size_t i = 0; i < N_COUNTERS; i++) CHECK(v[i] == 5 * (i + 1));
}

/* A counter can be read while a probe adds to it on another CPU. */
static void test_lower_than_before(void)
{
    const struct intp_counters before = COUNTERS(.blk_ops = 7, .psp_count = 1);
    const struct intp_counters now = COUNTERS(.blk_ops = 6, .psp_count = 1ull << 40);
    struct intp_counters since;

    counters_diff(&now, &before, &since);
    CHECK(since.blk_ops == 0);
    CHECK(since.psp_count == (1ull << 40) - 1);
}

/* The share of a cgroup in the network traffic of the host (D42). */
static void test_share(void)
{
#define SHARE(exp, ...) NEAR(nets_share(&COUNTERS(__VA_ARGS__)), exp)
    SHARE(0.0, .netp_tx_bytes = 0);
    SHARE(0.0, .netp_dev_tx_bytes = 500, .netp_dev_rx_bytes = 500);
    SHARE(0.25, .netp_tx_bytes = 100, .netp_rx_bytes = 150,
          .netp_dev_tx_bytes = 400, .netp_dev_rx_bytes = 600);

    /* A loopback connection: both ends, one, and one next to other traffic. */
    SHARE(1.0, .netp_cg_lo_bytes = 2000, .netp_lo_bytes = 2000);
    SHARE(0.5, .netp_cg_lo_bytes = 1000, .netp_lo_bytes = 2000);
    SHARE(0.25, .netp_cg_lo_bytes = 1000, .netp_lo_bytes = 2000,
          .netp_dev_rx_bytes = 2000);

    /* The sockets have sent what a device sends in the next sample. */
    SHARE(1.0, .netp_tx_bytes = 1500, .netp_dev_tx_bytes = 1000);
    SHARE(1.0, .netp_tx_bytes = 1500);
}

static struct sample_basis basis(void)
{
    return (struct sample_basis){ .nic_bps = 1e6, .cores = 4, .cpus = 4 };
}

/* Two seconds in which the host did four times as much as the target. */
static struct counted two_seconds(void)
{
    return (struct counted){
        .sec = 2.0, .sockets = true,
        .host = {
            .netp_tx_bytes = 100000, .netp_rx_bytes = 100000,
            .netp_dev_tx_bytes = 400000, .netp_dev_rx_bytes = 400000,
            .nets_tx_lat_ns_sum = 100000000, .nets_rx_lat_ns_sum = 700000000,
            .blk_svctm_ns_sum = 800000000, .blk_bytes = 80000000, .blk_ops = 9,
            .cpu_on_ns_sum = 4000000000, .schedlat_wait_ns_sum = 800000000,
            .psp_count = 40, .idle_preempt_count = 80,
        },
        .mine = {
            .blk_svctm_ns_sum = 200000000, .blk_bytes = 20000000, .blk_ops = 3,
            .cpu_on_ns_sum = 1000000000, .schedlat_wait_ns_sum = 200000000,
            .psp_count = 10, .idle_preempt_count = 20,
        },
    };
}

static void test_cgroup(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    sample_clear(&s);
    sample_host(&s, &c, &b);
    sample_target(&s, &c, true, &b);
    NEAR(s.netp, 10.0);         /* 0.1 MB/s of 1 */
    NEAR(s.nets, 10.0);         /* a quarter of the 40 % */
    NEAR(s.blk, 10.0);
    NEAR(s.cpu, 12.5);
    NEAR(s.netp_dev, 40.0);
    NEAR(s.nets_sys, 40.0);
    NEAR(s.blk_MBps, 10.0);
    NEAR(s.schedlat, 2.5);
    NEAR(s.psp, 5.0);
    NEAR(s.idle_preempt, 10.0);
    /* These are not from the BPF programs. */
    NONE(s.mbw);
    NONE(s.llcmr);
    NONE(s.llcocc);
    NONE(s.mbw_raw_mbps);
    NONE(s.psi_mem);
    NONE(s.membw_est);
    NONE(s.psi_io);
    NONE(s.schedthr);
    NONE(s.steal);
}

/* Without a target these were 0 until D45, but for schedlat and the last two. */
static void test_whole_host(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    c.sockets = false;
    sample_clear(&s);
    sample_target(&s, &c, false, &b);
    NEAR(s.netp, 40.0);
    NEAR(s.nets, 40.0);
    NEAR(s.blk, 40.0);
    NEAR(s.cpu, 50.0);
    NEAR(s.blk_MBps, 40.0);
    NEAR(s.schedlat, 10.0);
    NEAR(s.psp, 20.0);
    NEAR(s.idle_preempt, 40.0);
}

/* cgroup_skb could not be attached, or the traffic is that of a VM. */
static void test_no_sockets(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    c.sockets = false;
    sample_clear(&s);
    sample_target(&s, &c, true, &b);
    NONE(s.netp);
    NONE(s.nets);
    NEAR(s.cpu, 12.5);
}

/* The bytes that went over 'lo' are of no link. */
static void test_loopback(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    c.host.netp_cg_lo_bytes = c.host.netp_lo_bytes = 800000;
    sample_clear(&s);
    sample_host(&s, &c, &b);
    sample_target(&s, &c, true, &b);
    NEAR(s.netp, 10.0);
    NEAR(s.netp_dev, 40.0);
    NEAR(s.nets, 25.0);         /* 1.0 of 1.6 MB, of the 40 % */
}

/* The CPUs together can spend more than the interval in the softirqs. The share
 * was one of 100 % then. */
static void test_nets_above_100(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    c.host.nets_rx_lat_ns_sum = 5900000000;     /* 300 % with those of TX */
    sample_clear(&s);
    sample_host(&s, &c, &b);
    sample_target(&s, &c, true, &b);
    NEAR(s.nets_sys, 100.0);
    NEAR(s.nets, 75.0);
}

/* I/O through a loop device: with the disk below it, or only at the device. */
static void test_blk_above(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    c.mine.blk_above_ns_sum = 100000000;
    sample_target(&s, &c, true, &b);
    NEAR(s.blk, 10.0);
    c.mine.blk_above_ns_sum = 900000000;
    sample_target(&s, &c, true, &b);
    NEAR(s.blk, 45.0);
}

/* The kernel brings the CPU time up to date at its tick: what is more than there
 * is in a sample is of the next one. */
static void test_cpu_tick(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    c.mine.cpu_on_ns_sum = 8030000000;          /* 30 ms more than there is */
    sample_target(&s, &c, true, &b);
    NEAR(s.cpu, 100.0);
    c.mine.cpu_on_ns_sum = 4000000000;
    sample_target(&s, &c, true, &b);
    NEAR(s.cpu, 50.375);
    sample_target(&s, &c, true, &b);
    NEAR(s.cpu, 50.0);
}

/* A CPU went offline or came online: the time that there was is not known. */
static void test_other_cpus(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    b.cpu_left = 1e7;
    b.cores = b.cpus = 0;
    sample_clear(&s);
    sample_target(&s, &c, true, &b);
    NONE(s.cpu);
    NONE(s.schedlat);
    NEAR(s.blk, 10.0);
    CHECK(b.cpu_left == 0.0);
}

int main(void)
{
    test_every_counter();
    test_lower_than_before();
    test_share();
    test_cgroup();
    test_whole_host();
    test_no_sockets();
    test_loopback();
    test_nets_above_100();
    test_blk_above();
    test_cpu_tick();
    test_other_cpus();
    return report("test-sample");
}
