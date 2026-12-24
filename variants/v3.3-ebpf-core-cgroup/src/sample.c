/*
 * sample.c -- see sample.h.
 */

#include "sample.h"

#include <math.h>
#include <string.h>

#include "count.h"

#define EACH_COUNTER(DO)      \
    DO(netp_tx_bytes)         \
    DO(netp_rx_bytes)         \
    DO(netp_dev_tx_bytes)     \
    DO(netp_dev_rx_bytes)     \
    DO(nets_tx_lat_ns_sum)    \
    DO(netp_cg_lo_bytes)      \
    DO(nets_rx_lat_ns_sum)    \
    DO(netp_lo_bytes)         \
    DO(blk_svctm_ns_sum)      \
    DO(blk_ops)               \
    DO(blk_bytes)             \
    DO(cpu_on_ns_sum)         \
    DO(schedlat_wait_ns_sum)  \
    DO(psp_count)             \
    DO(idle_preempt_count)    \
    DO(blk_above_ns_sum)

#define ONE(field) +1
_Static_assert(sizeof(struct intp_counters) == (0 EACH_COUNTER(ONE)) * sizeof(__u64),
               "a counter is missing in the list above");

void counters_sum(struct intp_counters *out,
                  const struct intp_counters *per_cpu, int n_cpus)
{
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < n_cpus; i++) {
#define ADD(field) out->field += per_cpu[i].field;
        EACH_COUNTER(ADD)
    }
}

void counters_diff(const struct intp_counters *cur,
                   const struct intp_counters *prev,
                   struct intp_counters *delta)
{
#define SUB(field) \
    delta->field = cur->field >= prev->field ? cur->field - prev->field : 0;
    EACH_COUNTER(SUB)
}

void sample_clear(intp_sample_t *s)
{
    *s = (intp_sample_t){
        NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN,
        NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN,
    };
}

double safe_pct(double num, double den)
{
    if (den <= 0.0) return 0.0;
    double p = num / den * 100.0;
    if (p < 0.0)   p = 0.0;
    if (p > 100.0) p = 100.0;
    return p;
}

double nets_share(const struct intp_counters *host)
{
    double cgroup  = (double)(host->netp_tx_bytes + host->netp_rx_bytes +
                              host->netp_cg_lo_bytes);
    double devices = (double)(host->netp_dev_tx_bytes + host->netp_dev_rx_bytes +
                              host->netp_lo_bytes);
    return cgroup < devices ? cgroup / devices : cgroup > 0.0 ? 1.0 : 0.0;
}

static double softirq_ns(const struct intp_counters *host)
{
    return (double)(host->nets_tx_lat_ns_sum + host->nets_rx_lat_ns_sum);
}

static double device_pct(const struct counted *c, const struct sample_basis *b)
{
    return safe_pct((double)(c->host.netp_dev_tx_bytes +
                             c->host.netp_dev_rx_bytes) / c->sec, b->nic_bps);
}

void sample_host(intp_sample_t *s, const struct counted *c,
                 const struct sample_basis *b)
{
    s->netp_dev = device_pct(c, b);
    s->nets_sys = safe_pct(softirq_ns(&c->host), c->sec * 1e9);
}

void sample_target(intp_sample_t *s, const struct counted *c, bool cgroup,
                   struct sample_basis *b)
{
    const struct intp_counters *host = &c->host;
    const struct intp_counters *d = cgroup ? &c->mine : host;
    double ns = c->sec * 1e9;

    /* --- canonical netp: per-cgroup cgroup_skb bytes (C1), without those over
     * 'lo', which no link carries; of the whole host, those of the devices. ---
     * Read from agg_global (host): cgroup_skb is attached ONLY to the target
     * cgroup, so agg_global.netp_* == the target's bytes (see intp_agg.bpf.c,
     * cg_skb_egress; d->netp_* is not set). */
    if (!cgroup)
        s->netp = device_pct(c, b);
    else if (c->sockets)
        s->netp = safe_pct((double)(host->netp_tx_bytes + host->netp_rx_bytes) /
                           c->sec, b->nic_bps);

    /* --- canonical nets: PROXY = nets_sys * bytes(cg) / bytes_total (C2). ---
     * nets_sys is the system-wide softirq fraction; we scale it by the
     * cgroup's share of host-wide bytes. This is an explicit PROXY that MIXES
     * byte LEVELS (nets_share). It is the share of all that time, also where
     * the CPUs together spend more than 100 % on it (D45). */
    if (!cgroup)
        s->nets = safe_pct(softirq_ns(host), ns);
    else if (c->sockets)
        s->nets = safe_pct(softirq_ns(host) * nets_share(host), ns);

    /* --- canonical blk: %-of-interval svctm (C7), per-cgroup. ---
     * The I/O on the devices of blk_above_ns_sum is in the requests of the
     * disks below them too, but not always as the target's: the kernel may
     * write the file of a loop device on behalf of nobody (D45). */
    s->blk = safe_pct(fmax((double)d->blk_svctm_ns_sum,
                           (double)d->blk_above_ns_sum), ns);

    /* --- diagnostic blk_MBps: block I/O THROUGHPUT (FIX 1, D25). ---
     * Distinct from the canonical blk (svctm %, C7): this is volume, MB/s. */
    s->blk_MBps = (double)d->blk_bytes / c->sec / 1e6;

    /* --- canonical cpu: on-CPU ns / (interval * CPUs). ---
     * The kernel brings the time of what runs up to date at its clock tick, so
     * a short sample can get more than there is: the rest is of the next one.
     * Until D45 it was dropped. */
    if (b->cpus > 0.0) {
        s->cpu = intp_share((double)d->cpu_on_ns_sum, b->cpus * ns,
                            b->cpus * INTP_CLOCK_TICK * 1e9, &b->cpu_left);
    } else {
        b->cpu_left = 0.0;
    }

    /* --- schedlat: run-queue wait, %-of-capacity (C26). The BPF tp_schedlat
     * program sums the incoming task's wakeup->dispatch wait; normalized by the
     * time of the online CPUs, so it shares IntP's 0-100 scale. --- */
    if (b->cores > 0.0)
        s->schedlat = safe_pct((double)d->schedlat_wait_ns_sum, b->cores * ns);

    /* scheduling-regime rates (psp is not Volpert's PSP, which counts switches
     * to PID 0). */
    s->psp          = (double)d->psp_count / c->sec;
    s->idle_preempt = (double)d->idle_preempt_count / c->sec;
}
