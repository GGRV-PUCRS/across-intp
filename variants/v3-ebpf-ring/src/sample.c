/*
 * sample.c -- see sample.h.
 */

#include "sample.h"

#include <math.h>

#include "count.h"

void sample_clear(intp_sample_t *s)
{
    *s = (intp_sample_t){ NAN, NAN, NAN, NAN, NAN, NAN, NAN };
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
    const double ns = c->sec * 1e9;

    /* Of the whole host, with a target too: see intp.bpf.c. */
    s->netp = safe_pct((double)c->net_bytes / c->sec, b->nic_bps);
    s->nets = safe_pct((double)c->net_stack_ns, ns);

    /* The I/O of blk_above_ns is in the requests of the disks below too, but not
     * always as the target's (D45). */
    s->blk = safe_pct(fmax((double)c->blk_ns, (double)c->blk_above_ns), ns);

    /* The kernel brings the time of what runs up to date at its clock tick, so
     * a short sample can get more than there is: the rest is of the next one.
     * Until D45 it was dropped. */
    if (b->cores > 0.0) {
        s->cpu = intp_share((double)c->cpu_ns, b->cores * ns,
                            b->cores * INTP_CLOCK_TICK * 1e9, &b->cpu_left);
    } else {
        b->cpu_left = 0.0;
    }
}

void sample_drop_target(intp_sample_t *s)
{
    s->blk = s->mbw = s->llcmr = s->llcocc = s->cpu = NAN;
}
