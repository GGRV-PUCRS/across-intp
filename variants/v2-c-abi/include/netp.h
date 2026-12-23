/*
 * netp.h -- the interfaces that a netp backend covers, and the traffic
 * between two readings of them.
 */

#ifndef INTP_NETP_H
#define INTP_NETP_H

#include <sys/types.h>

/* The byte count (rx + tx) of each interface. */
struct netp_iface {
    char         name[32];
    ino_t        netns;         /* its network namespace; 0 is our own */
    unsigned int index;         /* 0 where the kernel does not give it */
    unsigned long long bytes;
};

struct netp_ifaces {
    struct netp_iface *v;
    int    n, cap;
    double at;                  /* when they were read: CLOCK_MONOTONIC, s */
};

int  netp_ifaces_add(struct netp_ifaces *l, ino_t netns, unsigned int index,
                     const char *name, unsigned long long bytes);
void netp_ifaces_free(struct netp_ifaces *l);

/* Bytes counted since prev was read; cur then takes the place of prev. An
 * interface that prev lacks adds from the next reading on: it can come from
 * another network namespace, as that of a container that stops, and its count
 * is then no traffic of this interval. Returns -1 when that leaves no
 * interface to count. */
long long netp_ifaces_advance(struct netp_ifaces *prev, struct netp_ifaces *cur);

/* The same as a share of the link in percent, at most 99, or -1. A reading
 * that fails leaves its bytes to the next one, so the time is the one between
 * the two readings and not the sampling interval. */
double netp_link_share(struct netp_ifaces *prev, struct netp_ifaces *cur,
                       long speed_bps);

#endif /* INTP_NETP_H */
