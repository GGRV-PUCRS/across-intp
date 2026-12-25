/*
 * test-sample.c -- the metrics from what the BPF programs counted. Needs
 * neither root nor BPF.
 */

#include "check.h"
#include "sample.h"

#include <string.h>

#define COUNTERS(...) ((struct intp_counters){ __VA_ARGS__ })
#define N_COUNTERS    ((sizeof(struct intp_counters) - \
                        sizeof(((struct intp_counters *)0)->_pad)) / sizeof(__u64))

/* Every counter, whatever its name: one that a list leaves out reads 0. */
static void test_every_counter(void)
{
    struct intp_counters cpus[3], sum, before, since;
    __u64 v[N_COUNTERS];

    memset(cpus, 0, sizeof(cpus));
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
    const struct intp_counters before = COUNTERS(.blk_ops = 7, .blk_bytes = 1);
    const struct intp_counters now = COUNTERS(.blk_ops = 6, .blk_bytes = 1ull << 40);
    struct intp_counters since;

    counters_diff(&now, &before, &since);
    CHECK(since.blk_ops == 0);
    CHECK(since.blk_bytes == (1ull << 40) - 1);
}

static struct sample_basis basis(void)
{
    return (struct sample_basis){ .nic_bps = 1e6, .cores = 4 };
}

static struct counted two_seconds(void)
{
    return (struct counted){
        .sec = 2.0,
        .n = {
            .netp_tx_bytes = 400000, .netp_rx_bytes = 400000,
            .nets_tx_lat_ns_sum = 100000000, .nets_rx_lat_ns_sum = 700000000,
            .blk_svctm_ns_sum = 200000000, .cpu_on_ns_sum = 1000000000,
        },
    };
}

static void test_all(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    sample_clear(&s);
    sample_counted(&s, &c, &b);
    NEAR(s.netp, 40.0);         /* 0.4 MB/s of 1 */
    NEAR(s.nets, 40.0);
    NEAR(s.blk, 10.0);
    NEAR(s.cpu, 12.5);
    /* These are not from the BPF programs. */
    NONE(s.mbw);
    NONE(s.llcmr);
    NONE(s.llcocc);
    NONE(s.mbw_raw_mbps);
    NONE(s.schedlat);
    NONE(s.psi_mem);
    NONE(s.membw_est);
    NONE(s.psi_io);
    NONE(s.schedthr);
    NONE(s.steal);
}

/* A multipath device: with the disks below it, or only at the device. */
static void test_blk_above(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    c.n.blk_above_ns_sum = 100000000;
    sample_counted(&s, &c, &b);
    NEAR(s.blk, 10.0);
    c.n.blk_above_ns_sum = 900000000;
    sample_counted(&s, &c, &b);
    NEAR(s.blk, 45.0);
}

/* The kernel brings the CPU time up to date at its tick: what is more than there
 * is in a sample is of the next one. */
static void test_cpu_tick(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    c.n.cpu_on_ns_sum = 8030000000;             /* 30 ms more than there is */
    sample_counted(&s, &c, &b);
    NEAR(s.cpu, 100.0);
    c.n.cpu_on_ns_sum = 4000000000;
    sample_counted(&s, &c, &b);
    NEAR(s.cpu, 50.375);
    sample_counted(&s, &c, &b);
    NEAR(s.cpu, 50.0);
}

/* A CPU went offline or came online: the time that there was is not known. */
static void test_other_cpus(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    b.cpu_left = 1e7;
    b.cores = 0;
    sample_clear(&s);
    sample_counted(&s, &c, &b);
    NONE(s.cpu);
    NEAR(s.blk, 10.0);
    CHECK(b.cpu_left == 0.0);
}

/* The target has ended: what is of the whole host stays (D49). */
static void test_without_target(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    sample_clear(&s);
    sample_counted(&s, &c, &b);
    s.mbw = s.llcmr = s.llcocc = 5.0;
    s.mbw_raw_mbps = s.membw_est = s.psi_io = s.steal = 5.0;
    sample_drop_target(&s);
    NONE(s.blk);
    NONE(s.mbw);
    NONE(s.llcmr);
    NONE(s.llcocc);
    NONE(s.cpu);
    NONE(s.mbw_raw_mbps);
    NONE(s.membw_est);
    NEAR(s.netp, 40.0);
    NEAR(s.nets, 40.0);
    NEAR(s.psi_io, 5.0);
    NEAR(s.steal, 5.0);
}

int main(void)
{
    test_every_counter();
    test_lower_than_before();
    test_all();
    test_blk_above();
    test_cpu_tick();
    test_other_cpus();
    test_without_target();
    return report("test-sample");
}
