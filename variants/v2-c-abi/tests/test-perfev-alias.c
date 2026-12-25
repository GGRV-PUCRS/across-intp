/*
 * test-perfev-alias.c -- the events of the memory controllers: sysfs
 * event-alias resolution for the uncore IMC backend, and the
 * events of AMD and ARM, on the fake trees in tests/fixtures/sysfs/. A
 * syscall() and an ioctl() of the test stand for the kernel that opens them,
 * and see that a counter of a CPU is on from the start.
 */

#include <sys/ioctl.h>
#include <sys/syscall.h>

#include <linux/perf_event.h>

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "perfev.h"
#include "fake-files.h"
#include "intp-test.h"

static char g_dir[1024];
static int opened[256]; /* events on each CPU */
static int off;         /* events that are not on from the start */

long syscall(long number, ...)
{
    va_list ap;

    va_start(ap, number);

    const struct perf_event_attr *attr =
        va_arg(ap, const struct perf_event_attr *);

    (void)va_arg(ap, pid_t);

    int cpu = va_arg(ap, int);

    va_end(ap);
    if (number != __NR_perf_event_open) {
        errno = ENOSYS;
        return -1;
    }
    opened[cpu]++;
    off += attr->disabled;
    return open("/dev/null", O_RDONLY | O_CLOEXEC);
}

#ifdef __GLIBC__
int ioctl(int fd, unsigned long request, ...)
#else
int ioctl(int fd, int request, ...)
#endif
{
    (void)fd;
    (void)request;
    return 0;
}

static const char *pmu_of(const char *kind, const char *variant)
{
    const char *fixtures = getenv("INTP_TEST_FIXTURE_DIR");

    if (!fixtures) fixtures = "tests/fixtures";
    snprintf(g_dir, sizeof(g_dir), "%s/sysfs/%s/%s/%s_0", fixtures, kind,
             variant, kind);
    return g_dir;
}

static const char *pmu(const char *variant)
{
    return pmu_of("uncore_imc", variant);
}

static int resolve(const char *variant, const char *name,
                   struct perfev_alias *a)
{
    return perfev_resolve_alias(pmu(variant), name, a);
}

static void test_imc_events(void)
{
    struct perfev_imc_events ev;

    /* SNB-EP .. SKX: the kernel alias equals the fixed encoding. */
    INTP_EXPECT_EQ(perfev_imc_events(pmu("skx"), &ev), 0);
    INTP_EXPECT_EQ(ev.source, PERFEV_IMC_SYSFS_ALIAS);
    INTP_EXPECT_EQ(ev.n_events, 2);
    INTP_EXPECT_EQ(ev.ev[0].config[0], 0x0304);
    INTP_EXPECT_EQ(ev.ev[1].config[0], 0x0c04);
    INTP_EXPECT_EQ(ev.ev[0].config[1] | ev.ev[0].config[2], 0);
    INTP_EXPECT(ev.bytes_per_count == 64.0);

    /* ICX/SNR: umask 0x0f/0x30, not the fixed 0x03/0x0c. */
    INTP_EXPECT_EQ(perfev_imc_events(pmu("icx"), &ev), 0);
    INTP_EXPECT_EQ(ev.source, PERFEV_IMC_SYSFS_ALIAS);
    INTP_EXPECT_EQ(ev.n_events, 2);
    INTP_EXPECT_EQ(ev.ev[0].config[0], 0x0f04);
    INTP_EXPECT_EQ(ev.ev[1].config[0], 0x3004);
    INTP_EXPECT(ev.bytes_per_count == 64.0);

    /* SPR: event 0x05 with both DDR5 sub-channels in the umask,
     * through the kernel's multi-range umask "config:8-15,32-55". */
    INTP_EXPECT_EQ(perfev_imc_events(pmu("spr"), &ev), 0);
    INTP_EXPECT_EQ(ev.source, PERFEV_IMC_SYSFS_ALIAS);
    INTP_EXPECT_EQ(ev.n_events, 2);
    INTP_EXPECT_EQ(ev.ev[0].config[0], 0xcf05);
    INTP_EXPECT_EQ(ev.ev[1].config[0], 0xf005);
    INTP_EXPECT(ev.bytes_per_count == 64.0);

    /* GNR/SRF: no cas_count_read/write, one alias per sub-channel
     * (event 0x05 for sch0, 0x06 for sch1): four events. */
    INTP_EXPECT_EQ(perfev_imc_events(pmu("gnr"), &ev), 0);
    INTP_EXPECT_EQ(ev.source, PERFEV_IMC_SYSFS_ALIAS);
    INTP_EXPECT_EQ(ev.n_events, 4);
    INTP_EXPECT_EQ(ev.ev[0].config[0], 0xcf05);
    INTP_EXPECT_EQ(ev.ev[1].config[0], 0xcf06);
    INTP_EXPECT_EQ(ev.ev[2].config[0], 0xf005);
    INTP_EXPECT_EQ(ev.ev[3].config[0], 0xf006);
    INTP_EXPECT(ev.bytes_per_count == 64.0);

    /* No cas_count alias at all: the fixed Skylake-SP encoding. */
    INTP_EXPECT_EQ(perfev_imc_events(pmu("missing"), &ev), 0);
    INTP_EXPECT_EQ(ev.source, PERFEV_IMC_FIXED_SKX);
    INTP_EXPECT_EQ(ev.n_events, 2);
    INTP_EXPECT_EQ(ev.ev[0].config[0], 0x0304);
    INTP_EXPECT_EQ(ev.ev[1].config[0], 0x0c04);
    INTP_EXPECT(ev.bytes_per_count == 64.0);
    INTP_EXPECT_EQ(perfev_imc_events("/nonexistent/uncore_imc_0", &ev), 0);
    INTP_EXPECT_EQ(ev.source, PERFEV_IMC_FIXED_SKX);

    /* Present but unusable or unknown aliases never fall back to a
     * guess. */
    INTP_EXPECT_EQ(perfev_imc_events(pmu("malformed"), &ev), -1);
    INTP_EXPECT_EQ(perfev_imc_events(pmu("half"), &ev), -1);
    INTP_EXPECT_EQ(perfev_imc_events(pmu("scale-mismatch"), &ev), -1);
    INTP_EXPECT_EQ(perfev_imc_events(pmu("sch-half"), &ev), -1);
    INTP_EXPECT_EQ(perfev_imc_events(pmu("unknown-scheme"), &ev), -1);
}

static void test_alias_parser(void)
{
    struct perfev_alias a;

    INTP_EXPECT_EQ(resolve("spr", "cas_count_read", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT_EQ(a.config[0], 0xcf05);
    INTP_EXPECT(a.bytes_per_count == 64.0);
    INTP_EXPECT_EQ(resolve("spr", "clockticks", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT_EQ(a.config[0], 0x01);
    INTP_EXPECT(a.bytes_per_count == 0.0);
    INTP_EXPECT_EQ(resolve("spr", "no_such_event", &a), PERFEV_ALIAS_ABSENT);
    INTP_EXPECT_EQ(resolve("missing", "cas_count_read", &a),
                   PERFEV_ALIAS_ABSENT);

    /* Malformed aliases and format entries. */
    static const char *const bad[] = {
        "cas_count_read", "bad_field",  "placeholder", "too_wide",
        "empty_term",     "bad_format", "bad_word",    "double_prefix",
        "overflow",       "negative",
    };

    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        int rc = resolve("malformed", bad[i], &a);

        if (rc != PERFEV_ALIAS_BAD)
            fprintf(stderr, "malformed/%s -> %d\n", bad[i], rc);
        INTP_EXPECT_EQ(rc, PERFEV_ALIAS_BAD);
    }
    INTP_EXPECT_EQ(resolve("malformed", "cas_count_write", &a),
                   PERFEV_ALIAS_OK);

    /* umask "config:8-15,32-35": bits 0-7 of the value go to 8-15,
     * bit 8 to 32. */
    INTP_EXPECT_EQ(resolve("edge", "split_umask", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT_EQ(a.config[0], 0x10000cf05ULL);
    INTP_EXPECT_EQ(resolve("edge", "bare_flag", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT_EQ(a.config[0], 0x40105ULL);
    INTP_EXPECT_EQ(resolve("edge", "decimal", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT_EQ(a.config[0], 0xcf05);
    INTP_EXPECT_EQ(resolve("edge", "config1", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT_EQ(a.config[0], 0x05);
    INTP_EXPECT_EQ(a.config[1], 0x03);
    INTP_EXPECT_EQ(resolve("edge", "raw", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT_EQ(a.config[0], 0xcf05);
    INTP_EXPECT_EQ(resolve("edge", "raw_word2", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT_EQ(a.config[0], 0x05);
    INTP_EXPECT_EQ(a.config[2], 0x07);

    /* Scale and unit: bytes only when both exist and the unit is a
     * byte unit. */
    INTP_EXPECT_EQ(resolve("edge", "no_scale", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT(a.bytes_per_count == 0.0);
    INTP_EXPECT_EQ(resolve("edge", "unit_only", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT(a.bytes_per_count == 0.0);
    INTP_EXPECT_EQ(resolve("edge", "bytes", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT(a.bytes_per_count == 32.0);
    INTP_EXPECT_EQ(resolve("edge", "odd_unit", &a), PERFEV_ALIAS_OK);
    INTP_EXPECT(a.bytes_per_count == 0.0);
}

/* Up to 0.11.0 the first memory channel alone was counted on AMD, and on ARM
 * a node type without that event, which is always 0. */
static void test_other_vendors(void)
{
    /* EventCode 0x07, 0x47, ... 0x1c7 and UMask 0x38 in perf's
     * amdzen{1,2,3}/data-fabric.json, with event = config:0-7,32-35,59-60
     * and umask = config:8-15. */
    static const uint64_t df[] = {
        0x3807,      0x3847,      0x3887,      0x38c7,
        0x100003807, 0x100003847, 0x100003887, 0x1000038c7,
    };
    struct perfev_alias ev[PERFEV_AMD_DF_EVENTS];

    perfev_amd_df_events(ev);
    for (int i = 0; i < PERFEV_AMD_DF_EVENTS; i++)
        INTP_EXPECT_EQ((long long)ev[i].config[0], (long long)df[i]);

    INTP_EXPECT_EQ(perfev_arm_cmn_event(pmu_of("arm_cmn", "hnf"), ev), 0);
    INTP_EXPECT_EQ((long long)ev[0].config[0], 0xd0005);
    INTP_EXPECT_EQ(perfev_arm_cmn_event(pmu_of("arm_cmn", "hns"), ev), -1);
}

/* On each CPU that the PMU names, or not at all: without one of them the
 * bandwidth would be too low. */
static void test_every_socket(void)
{
    static const char mask[] = "/sys/bus/event_source/devices/amd_df/cpumask";
    int *fds = NULL;

    if (begin_fake_files() != 0) return;
    put("/sys/bus/event_source/devices/amd_df/type", "10\n");
    put(mask, "0,64\n");

    int n = perfev_open_amd_df(&fds);

    INTP_EXPECT_EQ(n, 2 * PERFEV_AMD_DF_EVENTS);
    INTP_EXPECT_EQ(opened[0], PERFEV_AMD_DF_EVENTS);
    INTP_EXPECT_EQ(opened[64], PERFEV_AMD_DF_EVENTS);
    INTP_EXPECT_EQ(off, 0);
    for (int i = 0; i < n; i++) close(fds[i]);
    free(fds);

    put(mask, "0-64\n"); /* more than there is room for */
    INTP_EXPECT_EQ(perfev_open_amd_df(&fds), -1);
    INTP_EXPECT_EQ(errno, E2BIG);
    put(mask, "\n");
    INTP_EXPECT_EQ(perfev_open_amd_df(&fds), -1);
    INTP_EXPECT_EQ(errno, EINVAL);
    take(mask);
    INTP_EXPECT_EQ(perfev_open_amd_df(&fds), -1);
    INTP_EXPECT_EQ(errno, ENOENT);
    INTP_EXPECT_EQ(opened[0], PERFEV_AMD_DF_EVENTS);
    end_fake_files();
}

/* One that is switched on later can stay off while another program counts a
 * cgroup on that CPU (D48). */
static void test_on_from_the_start(void)
{
    int fd = perfev_open(PERF_TYPE_HARDWARE, 0, -1, 3);

    INTP_EXPECT(fd >= 0);
    INTP_EXPECT_EQ(opened[3], 1);
    INTP_EXPECT_EQ(off, 0);
    close(fd);
}

int main(void)
{
    INTP_TEST_BEGIN("test-perfev-alias");
    test_alias_parser();
    test_imc_events();
    test_other_vendors();
    test_every_socket();
    test_on_from_the_start();
    return INTP_TEST_END();
}
