/*
 * sample.h -- one sample of the metrics, and those of them that come from what
 * the BPF programs counted.
 */

#ifndef INTP_SAMPLE_H
#define INTP_SAMPLE_H

#include "intp_agg.bpf.h"

/* A metric that has no value is NAN. */
typedef struct {
    double netp;
    double nets;
    double blk;
    double mbw;          /* % normalized */
    double llcmr;
    double llcocc;
    double cpu;
    double mbw_raw_mbps; /* raw MB/s (diagnostic) */
    /* ---- VM-portable block (--portable-metrics, C26 / DESIGN §10). ----
     * A SEPARATE flag-gated benchmark; the canonical 7 + mbw_raw_mbps above
     * are untouched. SYSTEM-WIDE (v3.2 is not cgroup-scoped), but for
     * membw_est, which is of the target like llcmr (D45). */
    double schedlat;     /* /proc/pressure/cpu 'some' % (PSI, not cored)     */
    double psi_mem;      /* /proc/pressure/memory 'some' %                   */
    double membw_est;    /* LLC misses*64B/interval, MB/s (mbw complement)   */
    double psi_io;       /* /proc/pressure/io 'some' %                       */
    double schedthr;     /* CFS throttling: no system analogue, never a value */
    double steal;        /* /proc/stat field 8 %, VM-global                  */
} intp_sample_t;

/* No metric has a value. */
void sample_clear(intp_sample_t *s);

/* The counters of all CPUs together. */
void counters_sum(struct intp_counters *out,
                  const struct intp_counters *per_cpu, int n_cpus);

/* delta = cur - prev, field by field. One that was read while a probe was
 * adding to it on another CPU can be lower than before: 0 then. */
void counters_diff(const struct intp_counters *cur,
                   const struct intp_counters *prev,
                   struct intp_counters *delta);

/* What the programs counted between two readings. */
struct counted {
    struct intp_counters n;
    double sec;
};

/* What that is compared with. */
struct sample_basis {
    double nic_bps;  /* speed of the network link, bytes/s */
    double cores;    /* online CPUs; 0 when their number has just changed, as
                      * then none is right for the whole time */
    double cpu_left; /* CPU time that the next sample gets, see intp_share() */
};

/* netp, nets, blk and cpu. */
void sample_counted(intp_sample_t *s, const struct counted *c,
                    struct sample_basis *b);

/* What is of the target has no value: it has ended (D49). */
void sample_drop_target(intp_sample_t *s);

/* num / den in percent, from 0 to 100, and 0 when den is not positive. */
double safe_pct(double num, double den);

#endif /* INTP_SAMPLE_H */
