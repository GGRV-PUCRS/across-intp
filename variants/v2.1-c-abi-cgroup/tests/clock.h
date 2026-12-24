/*
 * clock.h -- a clock that moves as the test says, in place of the one of the C
 * library, so that every sample covers an exact time.
 */

#ifndef INTP_TEST_CLOCK_H
#define INTP_TEST_CLOCK_H

#include <time.h>

static double clock_sec = 1000;
static double clock_cpu_sec;        /* the CPU time of every process, ... */
static double clock_cpu_step;       /* ... and what each reading adds to it */

/* Each reading takes 1 us, so that a loop that waits for a time ends. The clock
 * of the CPU time of a process has a negative ID. Weak: gcc -O3 warns about
 * what it inlines. */
__attribute__((weak)) int clock_gettime(clockid_t id, struct timespec *ts)
{
    double now = id < 0 ? clock_cpu_sec : (clock_sec += 1e-6);
    if (id < 0) clock_cpu_sec += clock_cpu_step;
    ts->tv_sec  = (time_t)now;
    ts->tv_nsec = (long)((now - (double)ts->tv_sec) * 1e9);
    return 0;
}

#endif /* INTP_TEST_CLOCK_H */
