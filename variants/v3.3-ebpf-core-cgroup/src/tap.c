/*
 * tap.c -- see tap.h.
 *
 * netp used to read 0 while the counters could not be read, for good when that
 * was at the start, and the next sample had all that the interface carried in
 * between, or since it was made (D34). They came from /sys/class/net until D45,
 * which can be that of another network namespace than the one of the profiler,
 * as after nsenter -n.
 */

#include "tap.h"

#include <math.h>
#include <net/if.h>
#include <stdlib.h>
#include <string.h>

#include "count.h"
#include "procutil.h"

/* Returns 0, or -1 and leaves *t as it is. */
static int read_counters(tap_t *t)
{
    netdev_entry_t *e = NULL;
    double at = intp_now();
    int n = procutil_read_all_netdev("/proc/net/dev", &e);
    int rc = -1;
    for (int i = 0; i < n && rc != 0; i++) {
        unsigned int index = strcmp(e[i].iface, t->name) == 0
                                 ? if_nametoindex(t->name) : 0;
        if (!index) continue;
        t->index = index;
        t->bytes = e[i].rx_bytes + e[i].tx_bytes;
        t->at    = at;
        rc = 0;
    }
    free(e);
    return rc;
}

double tap_rate(tap_t *t)
{
    tap_t prev = *t;
    if (read_counters(t) != 0) {
        t->index = 0;
        return NAN;
    }
    /* A VM that restarts gets a new interface, often with the same name. */
    if (prev.index == 0 || prev.index != t->index || t->bytes < prev.bytes ||
        t->at <= prev.at)
        return NAN;
    return (double)(t->bytes - prev.bytes) / (t->at - prev.at);
}
