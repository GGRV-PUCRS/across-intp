/*
 * tap.h -- the traffic of a VM. It crosses a tap or vnet interface of the
 * host and no socket of a cgroup, so cgroup_skb cannot see it.
 */

#ifndef INTP_TAP_H
#define INTP_TAP_H

typedef struct {
    const char        *name;
    unsigned int       index;   /* 0 when the last reading failed */
    unsigned long long bytes;   /* rx + tx */
    double             at;      /* when they were read: CLOCK_MONOTONIC, s */
} tap_t;

/* Bytes per second since the last call. NAN when there is nothing to compare
 * with: in the first call, while the interface cannot be read, and in the
 * first reading of one that came back or that got its name. */
double tap_rate(tap_t *t);

#endif /* INTP_TAP_H */
