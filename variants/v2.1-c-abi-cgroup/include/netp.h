/*
 * netp.h -- what netp and nets have in common, and helpers for the unit tests.
 */

#ifndef INTP_NETP_H
#define INTP_NETP_H

#include <sys/types.h>

/* Public helper shared with the unit tests -- safe to call at startup. */
long netp_resolve_speed(const char *iface, int *assumed_out);

/* What each interface that a backend covers has counted, rx + tx: bytes for
 * netp, packets for nets. */
struct netp_iface {
    char name[32];
    ino_t netns;        /* its network namespace; 0 is that of IntP */
    unsigned int index; /* 0 where the kernel does not give it */
    unsigned long long count;
};

struct netp_ifaces {
    struct netp_iface *v;
    int n, cap;
    double at; /* when they were read: CLOCK_MONOTONIC, in seconds */
};

int netp_ifaces_add(struct netp_ifaces *l, ino_t netns, unsigned int index,
                    const char *name, unsigned long long count);
void netp_ifaces_free(struct netp_ifaces *l);

/* What they counted since prev was read; cur then takes its place. An
 * interface that prev lacks adds from the next reading on: it can come from
 * another network namespace, as that of a container that stops, and its
 * count is then no traffic of this interval. Returns -1 when that leaves no
 * interface to count. */
long long netp_ifaces_advance(struct netp_ifaces *prev,
                              struct netp_ifaces *cur);

/* Bytes as a share of the link in percent, at most 99, or -1. A reading
 * that fails leaves its bytes to the next one, so the time is the one
 * between the two readings and not the sampling interval. */
double netp_link_share(struct netp_ifaces *prev, struct netp_ifaces *cur,
                       long speed_bps);

/* Read the interface of a VM and return the same share. It comes from
 * /proc/net/dev, which is that of the network namespace of IntP: nsenter -n
 * leaves the old one in /sys, where another interface may have the same
 * name. When there is none it is -1 and prev is empty. */
double netp_tap_share(const char *tap, struct netp_ifaces *prev,
                      long speed_bps);

#endif /* INTP_NETP_H */
