/*
 * test-tap.c -- the traffic of a VM when its tap goes away and comes back.
 *
 * /proc/net/dev is a file of the test, and so are the clock and the index of
 * the interface. Ported from the fixes of intp 0.11.0 (D34) and 0.12.0 (D45).
 */

#include "check.h"
#include "files.h"
#include "tap.h"

static unsigned g_index;

unsigned int if_nametoindex(const char *name)
{
    return strcmp(name, "tap0") == 0 ? g_index : 1;
}

/* index 0: there is no tap0. */
static void put_tap(unsigned index, unsigned long long rx, unsigned long long tx)
{
    char tap[256] = "";

    g_index = index;
    if (index)
        snprintf(tap, sizeof(tap), "  tap0: %llu 1 0 0 0 0 0 0 %llu 1 0 0 0 0 0 0\n",
                 rx, tx);
    put_file("/proc/net/dev",
             "Inter-|   Receive                |  Transmit\n"
             " face |bytes    packets errs drop fifo frame compressed multicast|"
             "bytes    packets errs drop fifo colls carrier compressed\n"
             "  tap01: 999 1 0 0 0 0 0 0 999 1 0 0 0 0 0 0\n%s", tap);
}

static tap_t t = { .name = "tap0" };

/* The rate two seconds after the last reading. */
static double rate(void)
{
    g_now += 2.0;
    return tap_rate(&t);
}

static void test_steady(void)
{
    put_tap(5, 500000000, 700000000);
    NONE(rate());                               /* the base */
    CHECK(t.index == 5);
    put_tap(5, 500000600, 700000400);
    NEAR(rate(), 500.0);
    NEAR(rate(), 0.0);

    /* Over the time between the readings, whatever the interval is. */
    g_now += 0.5;
    put_tap(5, 500000600, 700001400);
    NEAR(rate(), 400.0);
}

static void test_away_and_back(void)
{
    put_tap(5, 1000, 1000);
    NONE(rate());
    put_tap(0, 0, 0);
    NONE(rate());                               /* it used to read 0 */
    CHECK(t.index == 0);
    NONE(rate());
    put_tap(6, 40000000, 0);
    NONE(rate());                               /* and then the 40 MB */
    put_tap(6, 40000000, 300);
    NEAR(rate(), 150.0);

    /* The VM restarted between two readings: a new interface with the same
     * name, whatever it carried so far. */
    put_tap(7, 90000000, 0);
    NONE(rate());
    put_tap(7, 90000100, 0);
    NEAR(rate(), 50.0);
    put_tap(7, 10, 0);
    NONE(rate());
    put_tap(7, 30, 0);
    NEAR(rate(), 10.0);
}

/* The tap may come after the profiler. netp stayed at 0 for the whole run. */
static void test_late(void)
{
    t = (tap_t){ .name = "tap0" };
    put_tap(0, 0, 0);
    NONE(rate());
    CHECK(t.index == 0);
    put_tap(5, 1000, 0);
    NONE(rate());
    put_tap(5, 1400, 0);
    NEAR(rate(), 200.0);
}

int main(void)
{
    files_start();
    test_steady();
    test_away_and_back();
    test_late();
    files_end();
    return report("test-tap");
}
