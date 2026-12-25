/*
 * sample.c -- see sample.h.
 */

#include "sample.h"

#include <math.h>
#include <string.h>

#include "count.h"

#define EACH_COUNTER(DO)   \
    DO(netp_tx_bytes)      \
    DO(netp_rx_bytes)      \
    DO(nets_tx_lat_ns_sum) \
    DO(nets_tx_lat_n)      \
    DO(nets_rx_lat_ns_sum) \
    DO(nets_rx_lat_n)      \
    DO(blk_svctm_ns_sum)   \
    DO(blk_ops)            \
    DO(blk_bytes)          \
    DO(cpu_on_ns_sum)      \
    DO(blk_above_ns_sum)

#define ONE(field) +1
_Static_assert(sizeof(struct intp_counters) ==
                   (0 EACH_COUNTER(ONE)) * sizeof(__u64) +
                       sizeof(((struct intp_counters *)0)->_pad),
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
        NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN,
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

void sample_counted(intp_sample_t *s, const struct counted *c,
                    struct sample_basis *b)
{
    const struct intp_counters *d = &c->n;
    const double ns = c->sec * 1e9;

    /* Of the whole host, with a target too: see intp_agg.bpf.c. */
    s->netp = safe_pct((double)(d->netp_tx_bytes + d->netp_rx_bytes) / c->sec,
                       b->nic_bps);
    s->nets = safe_pct((double)(d->nets_tx_lat_ns_sum + d->nets_rx_lat_ns_sum), ns);

    /* The I/O of blk_above_ns_sum is in the requests of the disks below too, but
     * not always as the target's (D45). */
    s->blk = safe_pct(fmax((double)d->blk_svctm_ns_sum,
                           (double)d->blk_above_ns_sum), ns);

    /* The kernel brings the time of what runs up to date at its clock tick, so
     * a short sample can get more than there is: the rest is of the next one.
     * Until D45 it was dropped. */
    if (b->cores > 0.0) {
        s->cpu = intp_share((double)d->cpu_on_ns_sum, b->cores * ns,
                            b->cores * INTP_CLOCK_TICK * 1e9, &b->cpu_left);
    } else {
        b->cpu_left = 0.0;
    }
}

void sample_drop_target(intp_sample_t *s)
{
    s->blk = s->mbw = s->llcmr = s->llcocc = s->cpu = NAN;
    s->mbw_raw_mbps = s->membw_est = NAN;
}
