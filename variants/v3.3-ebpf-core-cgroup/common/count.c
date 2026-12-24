/*
 * count.c -- see count.h.
 */

#include "count.h"

#include <time.h>

double intp_now(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int intp_count(unsigned long long *prev, unsigned long long now,
               unsigned long long *count)
{
    unsigned long long before = *prev;

    *prev = now;
    if (now < before) return METRIC_REBASED;
    *count = now - before;
    return 0;
}

double intp_share(double used, double all, double most, double *left)
{
    double sum = used + *left;
    double fits = sum < 0.0 ? 0.0 : sum < all ? sum : all;
    double rest = sum - fits;

    *left = rest > most ? most : rest < -most ? -most : rest;
    return all > 0.0 ? fits / all * 100.0 : 0.0;
}
