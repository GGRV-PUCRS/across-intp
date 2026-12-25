/*
 * test-events.c -- the sums of the records that the BPF programs send. Needs
 * neither root nor BPF.
 */

#include "check.h"
#include "events.h"
#include "intp.bpf.h"

#include <stdio.h>
#include <string.h>

#define ADD(sums, record) events_add(sums, &(record), sizeof(record))

/* Each type goes to the sum of its metric, and to no other. */
static void test_each_type(void)
{
    struct intp_net_event net = { .hdr.type = INTP_EVENT_NET_XMIT, .bytes = 1500 };
    struct intp_netstack_event stack = {
        .hdr.type = INTP_EVENT_NAPI_TX_LAT, .latency_ns = 200,
    };
    struct intp_block_event blk = {
        .hdr.type = INTP_EVENT_BLOCK_COMPLETE, .bytes = 4096, .svctm_ns = 30,
    };
    struct intp_sched_event cpu = {
        .hdr.type = INTP_EVENT_SCHED_SWITCH, .on_cpu_ns = 4,
    };
    struct counted c = { 0 };

    ADD(&c, net);
    net.hdr.type = INTP_EVENT_NET_RECV;
    ADD(&c, net);
    CHECK(c.net_bytes == 3000);
    ADD(&c, stack);
    stack.hdr.type = INTP_EVENT_NAPI_RX_LAT;
    ADD(&c, stack);
    CHECK(c.net_stack_ns == 400);
    ADD(&c, blk);
    ADD(&c, blk);
    CHECK(c.blk_ns == 60);
    ADD(&c, cpu);
    ADD(&c, cpu);
    CHECK(c.cpu_ns == 8);
    CHECK(c.net_bytes == 3000 && c.net_stack_ns == 400 && c.blk_ns == 60);
    CHECK(c.blk_above_ns == 0 && c.sec == 0.0);
}

/* The requests of a loop device are the only ones of the target; those of a
 * multipath device can be in the ones of the disks below. */
static void test_devices_above_others(void)
{
    struct intp_block_event blk = {
        .hdr.type = INTP_EVENT_BLOCK_COMPLETE, .svctm_ns = 30,
    };
    struct counted c = { 0 };

    blk.above = INTP_ABOVE_LOOP;
    ADD(&c, blk);
    CHECK(c.blk_ns == 30 && c.blk_above_ns == 0);
    blk.above = INTP_ABOVE_DM;
    ADD(&c, blk);
    CHECK(c.blk_ns == 30 && c.blk_above_ns == 30);
}

/* What cannot be read as its type says does not count. */
static void test_bad_records(void)
{
    struct intp_sched_event cpu = {
        .hdr.type = INTP_EVENT_SCHED_SWITCH, .on_cpu_ns = 4,
    };
    const struct counted none = { 0 };
    struct counted c = { 0 };

    for (size_t size = 0; size < sizeof(cpu); size++) events_add(&c, &cpu, size);
    cpu.hdr.type = 99;
    ADD(&c, cpu);
    CHECK(memcmp(&c, &none, sizeof(c)) == 0);
}

static void test_trace(void)
{
    const struct intp_net_event net = {
        .hdr = { .type = INTP_EVENT_NET_RECV, .cpu = 3, .ts_ns = 7, .pid = 1, .tid = 2 },
    };
    char text[128] = "";
    FILE *f = fmemopen(text, sizeof(text), "w");

    CHECK(f != NULL);
    if (!f) return;
    events_print(f, &net, sizeof(net));
    events_print(f, &net, 3);
    fclose(f);
    CHECK(strcmp(text, "[trace] net_recv pid=1 tid=2 cpu=3 ts=7\n") == 0);
}

int main(void)
{
    test_each_type();
    test_devices_above_others();
    test_bad_records();
    test_trace();
    return report("test-events");
}
