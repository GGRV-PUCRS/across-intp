/*
 * count.h -- what the counters of the kernel counted in a sample.
 */

#ifndef INTP_COUNT_H
#define INTP_COUNT_H

/* What a counter counted since *prev, which becomes now. Returns 0, or
 * METRIC_REBASED when it is lower than before: it started over, and what it had
 * counted since the last reading is lost. */
#define METRIC_REBASED 1
int intp_count(unsigned long long *prev, unsigned long long now,
               unsigned long long *count);

/* The longest clock tick of a kernel, that of CONFIG_HZ_100, in seconds. */
#define INTP_CLOCK_TICK 0.01

/* The CPU time `used` as a percentage of `all` that there is in the sample.
 * The kernel brings the time of what runs up to date only at its clock tick,
 * so a short sample can get more than all, and in what is left of all after
 * the idle time it can get less than none. *left keeps that, up to `most`,
 * for the next one. */
double intp_share(double used, double all, double most, double *left);

/* CLOCK_MONOTONIC, in seconds. */
double intp_now(void);

#endif /* INTP_COUNT_H */
