/*
 * test-sample.c -- the metrics from the sums of the events. Needs neither root
 * nor BPF.
 */

#include "check.h"
#include "sample.h"

static struct sample_basis basis(void)
{
    return (struct sample_basis){ .nic_bps = 1e6, .cores = 4 };
}

static struct counted two_seconds(void)
{
    return (struct counted){
        .sec = 2.0, .net_bytes = 800000, .net_stack_ns = 800000000,
        .blk_ns = 200000000, .cpu_ns = 1000000000,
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
}

/* A multipath device: with the disks below it, or only at the device. */
static void test_blk_above(void)
{
    struct sample_basis b = basis();
    struct counted c = two_seconds();
    intp_sample_t s;

    c.blk_above_ns = 100000000;
    sample_counted(&s, &c, &b);
    NEAR(s.blk, 10.0);
    c.blk_above_ns = 900000000;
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

    c.cpu_ns = 8030000000;                      /* 30 ms more than there is */
    sample_counted(&s, &c, &b);
    NEAR(s.cpu, 100.0);
    c.cpu_ns = 4000000000;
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
    sample_drop_target(&s);
    NONE(s.blk);
    NONE(s.mbw);
    NONE(s.llcmr);
    NONE(s.llcocc);
    NONE(s.cpu);
    NEAR(s.netp, 40.0);
    NEAR(s.nets, 40.0);
}

int main(void)
{
    test_all();
    test_blk_above();
    test_cpu_tick();
    test_other_cpus();
    test_without_target();
    return report("test-sample");
}
