/*
 * events.c -- see events.h.
 */

#include "events.h"

#include "intp.bpf.h"

/* The record as the struct of its type. */
union record {
    struct intp_event_header   hdr;
    struct intp_net_event      net;
    struct intp_netstack_event stack;
    struct intp_block_event    blk;
    struct intp_sched_event    cpu;
};

void events_add(struct counted *c, const void *record, size_t size)
{
    const union record *r = record;

    if (size < sizeof(r->hdr)) return;
    switch (r->hdr.type) {
    case INTP_EVENT_NET_XMIT:
    case INTP_EVENT_NET_RECV:
        if (size >= sizeof(r->net)) c->net_bytes += r->net.bytes;
        break;
    case INTP_EVENT_NAPI_TX_LAT:
    case INTP_EVENT_NAPI_RX_LAT:
        if (size >= sizeof(r->stack)) c->net_stack_ns += r->stack.latency_ns;
        break;
    case INTP_EVENT_BLOCK_COMPLETE:
        if (size < sizeof(r->blk)) break;
        if (r->blk.above == INTP_ABOVE_DM) c->blk_above_ns += r->blk.svctm_ns;
        else                               c->blk_ns += r->blk.svctm_ns;
        break;
    case INTP_EVENT_SCHED_SWITCH:
        if (size >= sizeof(r->cpu)) c->cpu_ns += r->cpu.on_cpu_ns;
        break;
    }
}

static const char *name(unsigned int type)
{
    switch (type) {
    case INTP_EVENT_NET_XMIT:       return "net_xmit";
    case INTP_EVENT_NET_RECV:       return "net_recv";
    case INTP_EVENT_NAPI_TX_LAT:    return "tx_lat";
    case INTP_EVENT_NAPI_RX_LAT:    return "rx_lat";
    case INTP_EVENT_BLOCK_COMPLETE: return "blk_done";
    case INTP_EVENT_SCHED_SWITCH:   return "sched";
    default:                        return "?";
    }
}

void events_print(FILE *out, const void *record, size_t size)
{
    const struct intp_event_header *hdr = record;

    if (size < sizeof(*hdr)) return;
    fprintf(out, "[trace] %s pid=%u tid=%u cpu=%u ts=%llu\n", name(hdr->type),
            hdr->pid, hdr->tid, hdr->cpu, (unsigned long long)hdr->ts_ns);
}
