/*
 * test-detect.c -- minimal sanity checks for detect.c.
 *
 * These tests run on whatever system is doing the build; they assert
 * invariants (e.g. detect_num_cores() > 0) rather than specific hardware,
 * plus the mbw ceiling parsers on fixture trees and text.
 */

#include "detect.h"

#include <sys/stat.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ASSERT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr,                                             \
                    "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                   \
        }                                                               \
    } while (0)

/* ---- fixtures for the mbw ceiling parsers (ported from intp) ----------- */

static char g_tmp[64];

static void mk(const char *rel)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", g_tmp, rel);
    mkdir(path, 0700);
}

static void put(const char *rel, const char *text)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", g_tmp, rel);
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static void dimm(const char *mcdimm, const char *size, const char *loc)
{
    char rel[256];
    mk(mcdimm);
    snprintf(rel, sizeof(rel), "%s/size", mcdimm);
    put(rel, size);
    snprintf(rel, sizeof(rel), "%s/dimm_location", mcdimm);
    put(rel, loc);
}

/* Two sockets, 4 of 32 slots populated, as dmidecode 3.6 prints it:
 * "Volatile Size" and the module's rated "Speed" must not count. */
static const char k_dmi_2s_4dimms[] =
    "# dmidecode 3.6\n"
    "Handle 0x1100, DMI type 17, 100 bytes\n"
    "Memory Device\n"
    "\tSize: 32 GB\n"
    "\tLocator: A1\n"
    "\tSpeed: 5600 MT/s\n"
    "\tConfigured Memory Speed: 4400 MT/s\n"
    "\tVolatile Size: 32 GB\n"
    "\tNon-Volatile Size: None\n"
    "\n"
    "Handle 0x1101, DMI type 17, 100 bytes\n"
    "Memory Device\n"
    "\tSize: 32 GB\n"
    "\tLocator: A2\n"
    "\tConfigured Memory Speed: 4400 MT/s\n"
    "\tVolatile Size: 32 GB\n"
    "\n"
    "Handle 0x1102, DMI type 17, 100 bytes\n"
    "Memory Device\n"
    "\tSize: No Module Installed\n"
    "\tLocator: A3\n"
    "\tConfigured Memory Speed: Unknown\n"
    "\tVolatile Size: None\n"
    "\n"
    "Handle 0x1110, DMI type 17, 100 bytes\n"
    "Memory Device\n"
    "\tSize: 32 GB\n"
    "\tLocator: B1\n"
    "\tConfigured Memory Speed: 4400 MT/s\n"
    "\n"
    "Handle 0x1111, DMI type 17, 100 bytes\n"
    "Memory Device\n"
    "\tSize: 32 GB\n"
    "\tLocator: B2\n"
    "\tConfigured Memory Speed: 4400 MT/s\n";

static int test_mbw_parsers(void)
{
    long speed = 0;
    ASSERT(detect_mbw_parse_dmi(k_dmi_2s_4dimms, &speed) == 4);
    ASSERT(speed == 4400);
    ASSERT(detect_mbw_parse_dmi("Memory Device\n"
                                "\tSize: 16384 MB\n"
                                "\tConfigured Clock Speed: 2666 MHz\n",
                                &speed) == 1);
    ASSERT(speed == 2666);
    ASSERT(detect_mbw_parse_dmi("", &speed) == 0);
    ASSERT(speed == 0);

    snprintf(g_tmp, sizeof(g_tmp), "/tmp/intp-detect-XXXXXX");
    ASSERT(mkdtemp(g_tmp) != NULL);

    /* uncore_imc_<N> boxes only: no free-running pseudo PMUs, no bare
     * uncore_imc, no other uncore units. */
    mk("dev");
    mk("dev/uncore_imc_0");
    mk("dev/uncore_imc_1");
    mk("dev/uncore_imc_10");
    mk("dev/uncore_imc");
    mk("dev/uncore_imc_free_running_0");
    mk("dev/uncore_iio_0");
    char path[512];
    snprintf(path, sizeof(path), "%s/dev", g_tmp);
    ASSERT(detect_mbw_imc_boxes(path) == 3);
    ASSERT(detect_mbw_imc_boxes("/nonexistent") == 0);

    /* EDAC: populated (controller, channel) pairs. Two DIMMs on mc0
     * channel 1 are one channel; an empty slot does not count. */
    mk("mc");
    mk("mc/power");
    put("mc/uevent", "");
    mk("mc/mc0");
    dimm("mc/mc0/dimm0", "32768\n", "channel 0 slot 0 \n");
    dimm("mc/mc0/dimm1", "0\n", "channel 0 slot 1 \n");
    dimm("mc/mc0/dimm2", "32768\n", "channel 1 slot 0 \n");
    dimm("mc/mc0/dimm3", "32768\n", "channel 1 slot 1 \n");
    mk("mc/mc1");
    dimm("mc/mc1/dimm0", "32768\n", "channel 0 slot 0 \n");
    snprintf(path, sizeof(path), "%s/mc", g_tmp);
    ASSERT(detect_mbw_edac_channels(path) == 3);

    /* A populated DIMM whose location names no channel makes EDAC
     * unusable rather than undercounted. */
    mk("mc/mc2");
    dimm("mc/mc2/rank0", "8192\n", "csrow 0 \n");
    ASSERT(detect_mbw_edac_channels(path) == 0);
    ASSERT(detect_mbw_edac_channels("/nonexistent") == 0);

    char cmd[128];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_tmp);
    ASSERT(system(cmd) == 0);
    return 0;
}

int main(void)
{
    cpu_vendor_t v = detect_cpu_vendor();
    ASSERT(v == VENDOR_INTEL || v == VENDOR_AMD ||
           v == VENDOR_ARM   || v == VENDOR_UNKNOWN);

    const char *model = detect_cpu_model();
    ASSERT(model != NULL);
    ASSERT(strlen(model) > 0);

    ASSERT(detect_num_cores() >= 1);
    ASSERT(detect_num_sockets() >= 1);

    int paranoid = detect_perf_paranoid_level();
    ASSERT(paranoid >= -1 && paranoid <= 4);

    int ma = 0, mi = 0;
    ASSERT(detect_kernel_version(&ma, &mi) == 0);
    ASSERT(ma > 0);

    system_capabilities_t caps;
    detect_all(&caps);
    ASSERT(caps.num_cores >= 1);
    ASSERT(strlen(caps.cpu_model) > 0);
    ASSERT(strlen(caps.default_iface) > 0);

    /* mem_bw_max_bps must be positive (default fallback if no detection). */
    ASSERT(caps.mem_bw_max_bps > 0);
    ASSERT(strstr(detect_memory_bandwidth_source(), "memory channels") != NULL);

    if (test_mbw_parsers() != 0) return 1;

    printf("test-detect: OK (vendor=%d cores=%d kernel=%d.%d)\n",
           (int)v, caps.num_cores, ma, mi);
    return 0;
}
