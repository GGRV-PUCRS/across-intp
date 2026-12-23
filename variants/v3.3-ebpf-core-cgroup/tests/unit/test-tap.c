/*
 * test-tap.c -- the traffic of a VM when its tap goes away and comes back.
 *
 * The interfaces are files from sandbox.h, and the clock is this file's.
 * Ported from the fixes of intp 0.11.0 (D34).
 */

#include "sandbox.h"
#include "tap.h"

#include <math.h>
#include <time.h>

#define ASSERT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr,                                             \
                    "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                   \
        }                                                               \
    } while (0)

static struct timespec now = { .tv_sec = 1000 };

int clock_gettime(clockid_t id, struct timespec *ts)
{
    if (id != CLOCK_MONOTONIC) abort();
    *ts = now;
    return 0;
}

static void put(const char *file, unsigned long long v)
{
    char p[64], text[32];
    snprintf(p, sizeof(p), "/sys/class/net/tap0/%s", file);
    snprintf(text, sizeof(text), "%llu\n", v);
    if (sandbox_write(p, text) != 0) abort();
}

static void put_tap(unsigned index, unsigned long long rx, unsigned long long tx)
{
    sandbox_mkdir("/sys/class/net/tap0/statistics");
    put("ifindex", index);
    put("statistics/rx_bytes", rx);
    put("statistics/tx_bytes", tx);
}

static void drop_tap(void)
{
    if (sandbox_dir("/sys/class/net") != 0) abort();
}

static tap_t t = { .name = "tap0" };

/* The rate two seconds after the last reading. */
static double rate(void)
{
    now.tv_sec += 2;
    return tap_rate(&t);
}

static int test_steady(void)
{
    ASSERT(sandbox_dir("/sys/class/net") == 0);
    put_tap(5, 500000000, 700000000);
    ASSERT(isnan(rate()) && t.index == 5);      /* the base */
    put_tap(5, 500000600, 700000400);
    ASSERT(rate() == 500.0);
    ASSERT(rate() == 0.0);

    /* Over the time between the readings, whatever the interval is. */
    now.tv_nsec = 500000000;
    put_tap(5, 500000600, 700001400);
    ASSERT(rate() == 400.0);
    return 0;
}

static int test_away_and_back(void)
{
    ASSERT(sandbox_dir("/sys/class/net") == 0);
    put_tap(5, 1000, 1000);
    ASSERT(isnan(rate()));
    drop_tap();
    ASSERT(isnan(rate()) && t.index == 0);      /* it used to read 0 */
    ASSERT(isnan(rate()));
    put_tap(6, 40000000, 0);
    ASSERT(isnan(rate()));                      /* and then the 40 MB */
    put_tap(6, 40000000, 300);
    ASSERT(rate() == 150.0);

    /* The VM restarted between two readings: a new interface with the same
     * name, whatever it carried so far. */
    put_tap(7, 90000000, 0);
    ASSERT(isnan(rate()));
    put_tap(7, 90000100, 0);
    ASSERT(rate() == 50.0);
    put_tap(7, 10, 0);
    ASSERT(isnan(rate()));
    put_tap(7, 30, 0);
    ASSERT(rate() == 10.0);

    /* One of the files cannot be read. */
    if (unlink("/sys/class/net/tap0/statistics/rx_bytes") != 0) abort();
    ASSERT(isnan(rate()));
    return 0;
}

/* The tap may come after the profiler. netp stayed at 0 for the whole run. */
static int test_late(void)
{
    ASSERT(sandbox_dir("/sys/class/net") == 0);
    ASSERT(isnan(rate()) && t.index == 0);
    put_tap(5, 1000, 0);
    ASSERT(isnan(rate()));
    put_tap(5, 1400, 0);
    ASSERT(rate() == 200.0);
    return 0;
}

int main(void)
{
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        { "steady traffic", test_steady },
        { "away and back", test_away_and_back },
        { "after the start", test_late },
    };
    int n = (int)(sizeof(cases) / sizeof(cases[0])), skipped = 0;
    for (int i = 0; i < n; i++) {
        int rc = sandbox_run(cases[i].fn);
        if (rc == SANDBOX_SKIP) {
            skipped++;
        } else if (rc != 0) {
            fprintf(stderr, "FAIL test-tap: %s\n", cases[i].name);
            return 1;
        }
    }
    if (skipped)
        printf("test-tap: SKIP %d of %d cases (no unprivileged namespaces)\n",
               skipped, n);
    else
        printf("test-tap: OK (%d cases)\n", n);
    return 0;
}
