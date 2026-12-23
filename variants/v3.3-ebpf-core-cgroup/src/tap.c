/*
 * tap.c -- see tap.h.
 *
 * netp used to read 0 while the counters could not be read, for good when that
 * was at the start, and the next sample had all that the interface carried in
 * between, or since it was made (ported from intp 0.11.0, D34).
 */

#include "tap.h"

#include <math.h>
#include <stdio.h>
#include <time.h>

/* Returns 0, or -1 and leaves *t as it is. */
static int read_counters(tap_t *t)
{
    static const char *const file[] = { "ifindex", "statistics/tx_bytes",
                                        "statistics/rx_bytes" };
    unsigned long long v[3] = { 0 };
    for (int i = 0; i < 3; i++) {
        char p[128];
        snprintf(p, sizeof(p), "/sys/class/net/%.63s/%s", t->name, file[i]);
        FILE *f = fopen(p, "r");
        if (!f) return -1;
        int ok = fscanf(f, "%llu", &v[i]) == 1;
        fclose(f);
        if (!ok) return -1;
    }
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    t->index = (unsigned int)v[0];
    t->bytes = v[1] + v[2];
    t->at    = (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
    return 0;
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
