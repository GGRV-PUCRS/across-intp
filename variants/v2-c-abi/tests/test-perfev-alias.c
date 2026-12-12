/*
 * test-perfev-alias.c -- sysfs event-alias resolution for the uncore IMC
 * mbw backend, on the fake trees in tests/fixtures/sysfs/uncore_imc/.
 *
 * The fixture root is $INTP_TEST_FIXTURE_DIR, else the "fixtures"
 * directory next to this binary (tests/fixtures).
 */

#include "perfev.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define EXPECT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr,                                             \
                    "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            failures++;                                                 \
        }                                                               \
    } while (0)

static char g_root[768];
static char g_dir[1024];

static const char *pmu(const char *variant)
{
    snprintf(g_dir, sizeof(g_dir), "%s/sysfs/uncore_imc/%s/uncore_imc_0",
             g_root, variant);
    return g_dir;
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
    EXPECT(perfev_imc_events(pmu("skx"), &ev) == 0);
    EXPECT(ev.source == PERFEV_IMC_SYSFS_ALIAS);
    EXPECT(ev.n_events == 2);
    EXPECT(ev.ev[0].config[0] == 0x0304);
    EXPECT(ev.ev[1].config[0] == 0x0c04);
    EXPECT((ev.ev[0].config[1] | ev.ev[0].config[2]) == 0);
    EXPECT(ev.bytes_per_count == 64.0);

    /* ICX/SNR: umask 0x0f/0x30, not the fixed 0x03/0x0c. */
    EXPECT(perfev_imc_events(pmu("icx"), &ev) == 0);
    EXPECT(ev.source == PERFEV_IMC_SYSFS_ALIAS);
    EXPECT(ev.n_events == 2);
    EXPECT(ev.ev[0].config[0] == 0x0f04);
    EXPECT(ev.ev[1].config[0] == 0x3004);
    EXPECT(ev.bytes_per_count == 64.0);

    /* SPR: event 0x05 with both DDR5 sub-channels in the umask, through
     * the kernel's multi-range umask "config:8-15,32-55". */
    EXPECT(perfev_imc_events(pmu("spr"), &ev) == 0);
    EXPECT(ev.source == PERFEV_IMC_SYSFS_ALIAS);
    EXPECT(ev.n_events == 2);
    EXPECT(ev.ev[0].config[0] == 0xcf05);
    EXPECT(ev.ev[1].config[0] == 0xf005);
    EXPECT(ev.bytes_per_count == 64.0);

    /* GNR/SRF: no cas_count_read/write, one alias per sub-channel
     * (event 0x05 for sch0, 0x06 for sch1): four events. */
    EXPECT(perfev_imc_events(pmu("gnr"), &ev) == 0);
    EXPECT(ev.source == PERFEV_IMC_SYSFS_ALIAS);
    EXPECT(ev.n_events == 4);
    EXPECT(ev.ev[0].config[0] == 0xcf05);
    EXPECT(ev.ev[1].config[0] == 0xcf06);
    EXPECT(ev.ev[2].config[0] == 0xf005);
    EXPECT(ev.ev[3].config[0] == 0xf006);
    EXPECT(ev.bytes_per_count == 64.0);

    /* No cas_count alias at all: the fixed Skylake-SP encoding. */
    EXPECT(perfev_imc_events(pmu("missing"), &ev) == 0);
    EXPECT(ev.source == PERFEV_IMC_FIXED_SKX);
    EXPECT(ev.n_events == 2);
    EXPECT(ev.ev[0].config[0] == 0x0304);
    EXPECT(ev.ev[1].config[0] == 0x0c04);
    EXPECT(ev.bytes_per_count == 64.0);
    EXPECT(perfev_imc_events("/nonexistent/uncore_imc_0", &ev) == 0);
    EXPECT(ev.source == PERFEV_IMC_FIXED_SKX);

    /* Present but unusable or unknown aliases never fall back to a
     * guess. */
    EXPECT(perfev_imc_events(pmu("malformed"), &ev) == -1);
    EXPECT(perfev_imc_events(pmu("half"), &ev) == -1);
    EXPECT(perfev_imc_events(pmu("scale-mismatch"), &ev) == -1);
    EXPECT(perfev_imc_events(pmu("sch-half"), &ev) == -1);
    EXPECT(perfev_imc_events(pmu("unknown-scheme"), &ev) == -1);
}

static void test_alias_parser(void)
{
    struct perfev_alias a;

    EXPECT(resolve("spr", "cas_count_read", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.config[0] == 0xcf05);
    EXPECT(a.bytes_per_count == 64.0);
    EXPECT(resolve("spr", "clockticks", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.config[0] == 0x01);
    EXPECT(a.bytes_per_count == 0.0);
    EXPECT(resolve("spr", "no_such_event", &a) == PERFEV_ALIAS_ABSENT);
    EXPECT(resolve("missing", "cas_count_read", &a) == PERFEV_ALIAS_ABSENT);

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
        EXPECT(rc == PERFEV_ALIAS_BAD);
    }
    EXPECT(resolve("malformed", "cas_count_write", &a) == PERFEV_ALIAS_OK);

    /* umask "config:8-15,32-35": bits 0-7 of the value go to 8-15,
     * bit 8 to 32. */
    EXPECT(resolve("edge", "split_umask", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.config[0] == 0x10000cf05ULL);
    EXPECT(resolve("edge", "bare_flag", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.config[0] == 0x40105ULL);
    EXPECT(resolve("edge", "decimal", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.config[0] == 0xcf05);
    EXPECT(resolve("edge", "config1", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.config[0] == 0x05);
    EXPECT(a.config[1] == 0x03);
    EXPECT(resolve("edge", "raw", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.config[0] == 0xcf05);
    EXPECT(resolve("edge", "raw_word2", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.config[0] == 0x05);
    EXPECT(a.config[2] == 0x07);

    /* Scale and unit: bytes only when both exist and the unit is a byte
     * unit. */
    EXPECT(resolve("edge", "no_scale", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.bytes_per_count == 0.0);
    EXPECT(resolve("edge", "unit_only", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.bytes_per_count == 0.0);
    EXPECT(resolve("edge", "bytes", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.bytes_per_count == 32.0);
    EXPECT(resolve("edge", "odd_unit", &a) == PERFEV_ALIAS_OK);
    EXPECT(a.bytes_per_count == 0.0);
}

int main(int argc, char **argv)
{
    const char *env = getenv("INTP_TEST_FIXTURE_DIR");
    if (env && env[0]) {
        snprintf(g_root, sizeof(g_root), "%s", env);
    } else {
        const char *self  = argc > 0 ? argv[0] : "";
        const char *slash = strrchr(self, '/');
        if (slash)
            snprintf(g_root, sizeof(g_root), "%.*s/fixtures",
                     (int)(slash - self), self);
        else
            snprintf(g_root, sizeof(g_root), "fixtures");
    }

    test_alias_parser();
    test_imc_events();

    if (failures) {
        fprintf(stderr, "test-perfev-alias: %d failure(s) (fixtures: %s)\n",
                failures, g_root);
        return 1;
    }
    printf("test-perfev-alias: OK (fixtures: %s)\n", g_root);
    return 0;
}
