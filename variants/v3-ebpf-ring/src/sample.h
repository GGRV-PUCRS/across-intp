/*
 * sample.h -- one sample of the metrics, and those of them that come from the
 * events of the BPF programs.
 */

#ifndef INTP_SAMPLE_H
#define INTP_SAMPLE_H

/* A metric that has no value is NAN. */
typedef struct {
    double netp;
    double nets;
    double blk;
    double mbw;
    double llcmr;
    double llcocc;
    double cpu;
} intp_sample_t;

/* No metric has a value. */
void sample_clear(intp_sample_t *s);

/* What the events between two readings add up to. */
struct counted {
    unsigned long long net_bytes;       /* sent and received */
    unsigned long long net_stack_ns;
    unsigned long long blk_ns;          /* issue to completion */
    unsigned long long blk_above_ns;    /* ... of a multipath device */
    unsigned long long cpu_ns;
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
