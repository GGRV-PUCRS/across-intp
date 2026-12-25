/*
 * sample.h -- one sample of the metrics, and those of them that come from what
 * the BPF programs counted.
 */

#ifndef INTP_SAMPLE_H
#define INTP_SAMPLE_H

#include <stdbool.h>

#include "intp_agg.bpf.h"

/* A metric that has no value is NAN. */
typedef struct {
    /* 7 canonical (C5 order). */
    double netp;
    double nets;
    double blk;
    double mbw;          /* % normalized */
    double llcmr;
    double llcocc;
    double cpu;
    /* trailing diagnostics (C1/C2/C5). */
    double netp_dev;     /* device-level host-wide netp % (v3.2 cross-check) */
    double nets_sys;     /* system-wide softirq nets % (v2.1/v3.2 parity)    */
    double mbw_raw_mbps; /* raw MB/s (v3.2 diagnostic)                       */
    double blk_MBps;     /* per-cgroup block I/O throughput MB/s, request    */
                         /* owner or submitter, from blk_bytes (FIX 1, D25) */
    /* ---- VM-portable block (--portable-metrics, C26 / DESIGN §10). ----
     * A SEPARATE flag-gated benchmark; the canonical 7 above and the diag
     * columns stay untouched. */
    double schedlat;     /* run-queue (scheduling) latency %, eBPF           */
                         /* sched_wakeup->sched_switch (run-queue wait, as   */
                         /* Volpert's PSL; normalized by interval x CPUs     */
                         /* instead of per process)                          */
    double psi_mem;      /* PSI memory.pressure 'some', %-of-interval        */
    double membw_est;    /* DRAM-bandwidth estimate, MB/s: LLC misses * 64B  */
                         /* /interval (mbw complement; in-guest portable)    */
    double psi_io;       /* PSI io.pressure 'some', %-of-interval            */
    double schedthr;     /* CFS throttling: cpu.stat throttled_usec %        */
                         /* (confound guard, not a contention signal)        */
    double steal;        /* hypervisor-stolen vCPU %, /proc/stat field 8     */
                         /* (VM-global; 0 on bare/container)                 */
    double psp;          /* involuntary preemption rate of the target's      */
                         /* tasks, events/s -- scheduling-regime sub-family; */
                         /* not Volpert's PSP (throttling guard: schedthr)   */
    double idle_preempt; /* idle-CPU takeover rate, events/s                 */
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
    struct intp_counters host;   /* on the whole host */
    struct intp_counters mine;   /* for the target cgroup */
    double sec;
    bool sockets;                /* host.netp_tx, _rx and _cg_lo are the bytes
                                  * of the target's sockets */
};

/* What that is compared with. */
struct sample_basis {
    double nic_bps;  /* speed of the network link, bytes/s */
    double cores;    /* online CPUs; 0 when their number has just changed, as
                      * then none is right for the whole time */
    double cpus;     /* those that cpu is a share of (--cpu-norm), or 0 */
    double cpu_left; /* CPU time that the next sample gets, see intp_share() */
};

/* The part of a cgroup in the network traffic of the host: the bytes of the
 * target's sockets (from cgroup_skb) over those of all network devices, from
 * the host-wide counters. 'lo' is one of the devices: both ends of a loopback
 * connection are in netp_cg_lo_bytes when both are the target's, and its two
 * directions are in netp_lo_bytes. Until D42 it was left out, and a target
 * that only uses loopback had no share, or all of it when some other packet
 * passed a device. A packet that passes several devices, as that of a container
 * behind a bridge, counts at each of them, so the share is too low there. */
double nets_share(const struct intp_counters *host);

/* netp_dev and nets_sys, which are of the whole host. */
void sample_host(intp_sample_t *s, const struct counted *c,
                 const struct sample_basis *b);

/* The metrics of the target that the programs count, of the 7 and of the
 * others: of the target cgroup, or without one of the whole host. */
void sample_target(intp_sample_t *s, const struct counted *c, bool cgroup,
                   struct sample_basis *b);

/* num / den in percent, from 0 to 100, and 0 when den is not positive. */
double safe_pct(double num, double den);

#endif /* INTP_SAMPLE_H */
