/*
 * test-stall.c -- the parts of the time that work had to wait, from files of
 * the test (D45).
 */

#include "check.h"
#include "files.h"
#include "stall.h"

#define CG "/sys/fs/cgroup/target"

static void put_psi(unsigned long long some, unsigned long long full)
{
    put_file(CG "/io.pressure",
             "some avg10=0.00 avg60=0.00 avg300=0.00 total=%llu\n"
             "full avg10=0.00 avg60=0.00 avg300=0.00 total=%llu\n", some, full);
}

/* A reading that fails has no value. The next one is over all of the time
 * since the last one that did not: it was divided by one interval. */
static void test_psi(void)
{
    struct stall s;

    put_psi(5000000, 1000000);
    stall_open(&s, CG, "io.pressure", "some");
    g_now += 2.0;
    put_psi(5500000, 1900000);
    NEAR(stall_read(&s), 25.0);
    g_now += 2.0;
    drop_file(CG "/io.pressure");
    NONE(stall_read(&s));
    g_now += 2.0;
    put_psi(6500000, 1900000);
    NEAR(stall_read(&s), 25.0);
    g_now += 1.0;
    put_psi(9000000, 1900000);
    NEAR(stall_read(&s), 100.0);

    /* It started over, as in a cgroup that was made again. */
    g_now += 1.0;
    put_psi(100000, 0);
    NONE(stall_read(&s));
    g_now += 1.0;
    put_psi(200000, 0);
    NEAR(stall_read(&s), 10.0);
}

/* A file that comes later than the profiler has a value from then on. */
static void test_late(void)
{
    struct stall s;

    stall_open(&s, CG, "cpu.stat", "throttled_usec");
    g_now += 1.0;
    NONE(stall_read(&s));
    put_file(CG "/cpu.stat", "usage_usec 9000000\nnr_throttled 3\n"
                               "throttled_usec 1000000\n");
    NONE(stall_read(&s));
    g_now += 1.0;
    put_file(CG "/cpu.stat", "usage_usec 9500000\nnr_throttled 3\n"
                               "throttled_usec 1400000\n");
    NEAR(stall_read(&s), 40.0);
    /* Without the cpu controller the line is not there. */
    put_file(CG "/cpu.stat", "usage_usec 9500000\n");
    g_now += 1.0;
    NONE(stall_read(&s));
}

static void put_stat(unsigned long long steal, const char *online)
{
    put_file("/proc/stat", "cpu  10 0 10 1000 0 0 0 %llu 0 0\n"
                           "cpu0 10 0 10 1000 0 0 0 77 0 0\n", steal);
    put_file("/sys/devices/system/cpu/online", "%s\n", online);
}

/* Of the time of the CPUs that are online, which the fields of /proc/stat do
 * not add up to. */
static void test_steal(void)
{
    const double hz = (double)sysconf(_SC_CLK_TCK);
    struct stall s;

    put_stat(0, "0-3");
    stall_open(&s, "/proc", "stat", "cpu ");
    g_now += 2.0;
    put_stat((unsigned long long)hz, "0-3");
    NEAR(stall_read(&s), 12.5);
    g_now += 2.0;
    put_stat((unsigned long long)(2 * hz), "0-1");
    NONE(stall_read(&s));
    g_now += 2.0;
    put_stat((unsigned long long)(3 * hz), "0-1");
    NEAR(stall_read(&s), 25.0);
}

int main(void)
{
    files_start();
    test_psi();
    test_late();
    test_steal();
    files_end();
    return report("test-stall");
}
