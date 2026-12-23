/*
 * clock.h -- a clock that moves as the test says, in place of the one of the C
 * library, so that every sample covers an exact time.
 */

#ifndef INTP_TEST_CLOCK_H
#define INTP_TEST_CLOCK_H

#include <time.h>

static double clock_sec = 1000;

/* Each reading takes 1 us, so that a loop that waits for a time ends. Weak:
 * gcc -O3 warns about what it inlines. */
__attribute__((weak)) int clock_gettime(clockid_t id, struct timespec *ts)
{
    (void)id;
    clock_sec += 1e-6;
    ts->tv_sec  = (time_t)clock_sec;
    ts->tv_nsec = (long)((clock_sec - (double)ts->tv_sec) * 1e9);
    return 0;
}

#endif /* INTP_TEST_CLOCK_H */
