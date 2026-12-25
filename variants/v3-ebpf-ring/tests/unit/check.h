/*
 * check.h -- what the unit tests here have in common.
 */

#ifndef INTP_TEST_CHECK_H
#define INTP_TEST_CHECK_H

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int fails;

static inline void check(int ok, const char *file, int line, const char *what)
{
    if (ok) return;
    fprintf(stderr, "FAIL %s:%d: %s\n", file, line, what);
    fails++;
}

#define CHECK(cond)    check(cond, __FILE__, __LINE__, #cond)
#define NEAR(got, exp) CHECK(fabs((double)(got) - (exp)) <= 1e-6 * (1.0 + fabs(exp)))
#define NONE(got)      CHECK(isnan(got))

static inline int report(const char *name)
{
    if (fails) return 1;
    printf("%s: OK\n", name);
    return 0;
}

#endif /* INTP_TEST_CHECK_H */
