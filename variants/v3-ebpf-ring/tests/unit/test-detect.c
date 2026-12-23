/*
 * test-detect.c -- tests for detect.c.
 *
 * Purely host-side: no BPF involvement. We check that detect_all()
 * returns plausible values on any Linux host (cores >= 1, a default
 * iface, a kernel version, etc.), and the count of sockets and last-level
 * caches and the mbw ceiling on simulated trees. Run by "make test-unit".
 */

#include "detect.h"
#include "sandbox.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define OK(expr, msg) do { \
    if (!(expr)) { fprintf(stderr, "FAIL: %s  (%s)\n", msg, #expr); return 1; } \
    printf("ok: %s\n", msg); \
} while (0)

#define ASSERT(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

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

/* ---- sockets and last-level caches (ported from intp, D34) -------------- */

/* One CPU of a /sys/devices/system/cpu tree: its socket, and an L3 shared by
 * the CPUs of `l3_cpus`. */
static void cpu(int n, const char *pkg, const char *l3_size, const char *l3_cpus)
{
    char rel[64], file[128];
    snprintf(rel, sizeof(rel), "cpu/cpu%d", n);
    mk(rel);
    snprintf(file, sizeof(file), "%s/topology", rel);
    mk(file);
    snprintf(file, sizeof(file), "%s/topology/physical_package_id", rel);
    put(file, pkg);
    snprintf(file, sizeof(file), "%s/cache", rel);
    mk(file);
    snprintf(file, sizeof(file), "%s/cache/index2", rel);
    mk(file);
    snprintf(file, sizeof(file), "%s/cache/index2/level", rel);
    put(file, "2\n");
    snprintf(file, sizeof(file), "%s/cache/index2/size", rel);
    put(file, "2048K\n");
    snprintf(file, sizeof(file), "%s/cache/index2/shared_cpu_list", rel);
    snprintf(rel, sizeof(rel), "%d\n", n);
    put(file, rel);
    if (!l3_size) return;
    snprintf(file, sizeof(file), "cpu/cpu%d/cache/index3", n);
    mk(file);
    snprintf(file, sizeof(file), "cpu/cpu%d/cache/index3/level", n);
    put(file, "3\n");
    snprintf(file, sizeof(file), "cpu/cpu%d/cache/index3/size", n);
    put(file, l3_size);
    snprintf(file, sizeof(file), "cpu/cpu%d/cache/index3/shared_cpu_list", n);
    put(file, l3_cpus);
}

static int test_topology(void)
{
    char path[512];
    snprintf(g_tmp, sizeof(g_tmp), "/tmp/intp-detect-XXXXXX");
    ASSERT(mkdtemp(g_tmp) != NULL);
    snprintf(path, sizeof(path), "%s/cpu", g_tmp);
    mk("cpu");
    mk("cpu/cpufreq");
    mk("cpu/cpuidle");
    ASSERT(detect_count_sockets(path) == 0);
    ASSERT(detect_count_llc_bytes(path) == 0);
    ASSERT(detect_count_sockets("/nonexistent") == 0);
    ASSERT(detect_count_llc_bytes("/nonexistent") == 0);

    /* Two sockets of 16 CPUs, those of the first one first: both must count,
     * and each L3 once. */
    for (int i = 0; i < 32; i++)
        cpu(i, i < 16 ? "0\n" : "1\n", "30720K\n", i < 16 ? "0-15\n" : "16-31\n");
    ASSERT(detect_count_sockets(path) == 2);
    ASSERT(detect_count_llc_bytes(path) == 2 * 30720L * 1024);

    /* One socket with an L3 for every four CPUs, as on AMD EPYC. */
    for (int i = 0; i < 32; i++) {
        char list[32];
        snprintf(list, sizeof(list), "%d-%d\n", i / 4 * 4, i / 4 * 4 + 3);
        cpu(i, "0\n", "32768K\n", list);
    }
    ASSERT(detect_count_sockets(path) == 1);
    ASSERT(detect_count_llc_bytes(path) == 8 * 32768L * 1024);

    /* Two cores without an L3: their L2 is not a last-level cache of the
     * host. */
    cpu(32, "0\n", NULL, NULL);
    cpu(33, "0\n", NULL, NULL);
    ASSERT(detect_count_llc_bytes(path) == 8 * 32768L * 1024);

    char cmd[128];
    snprintf(cmd, sizeof(cmd), "rm -r '%s'", g_tmp);
    ASSERT(system(cmd) == 0);
    return 0;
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
    snprintf(cmd, sizeof(cmd), "rm -r '%s'", g_tmp);
    ASSERT(system(cmd) == 0);
    return 0;
}

/* The whole detection as root, on a host of two sockets without EDAC. */
static int case_ceiling(void)
{
    if (sandbox_dir("/sys/devices") != 0) return SANDBOX_SKIP;
    sandbox_mkdir("/sys/devices/system/cpu/cpu0/topology");
    sandbox_mkdir("/sys/devices/system/cpu/cpu1/topology");
    sandbox_write("/sys/devices/system/cpu/cpu0/topology/physical_package_id", "0\n");
    sandbox_write("/sys/devices/system/cpu/cpu1/topology/physical_package_id", "1\n");
    sandbox_mkdir("/sys/devices/uncore_imc_0");
    sandbox_mkdir("/sys/devices/uncore_imc_1");
    sandbox_mkdir("/sys/devices/uncore_imc_free_running_0");
    sandbox_write("/tmp/dmi", k_dmi_2s_4dimms);
    sandbox_write("/tmp/dmidecode", "#!/bin/sh\nwhile read -r l; do echo \"$l\"; done </tmp/dmi\n");
    chmod("/tmp/dmidecode", 0755);
    setenv("PATH", "/tmp", 1);
    long got = detect_memory_bandwidth_max_bps();
    if (got != 4 * 4400L * 1000000 * 8) {
        fprintf(stderr, "FAIL: ceiling %ld bytes/s (%s)\n", got,
                detect_memory_bandwidth_source());
        return 1;
    }
    return 0;
}

int main(void)
{
    system_capabilities_t c;
    detect_all(&c);

    OK(c.num_cores >= 1,              "detects >=1 core");
    OK(c.num_sockets >= 1,            "detects >=1 socket");
    OK(c.kernel_major >= 3,           "kernel version looks sane");
    OK(c.vendor != VENDOR_UNKNOWN
       || strlen(c.cpu_model) > 0,    "vendor or model populated");
    OK(c.llc_size_bytes >= 0,         "LLC size non-negative");
    OK(c.mem_bw_max_bps >  0,         "memory bandwidth has a default");
    OK(strlen(c.default_iface) > 0,   "default iface populated");

    /* Cached accessor returns the same content. */
    const system_capabilities_t *cc = detect_cached();
    OK(cc != NULL,                    "detect_cached returns non-NULL");
    OK(cc->num_cores == c.num_cores,  "cached matches fresh read");

    /* Printing should not crash. */
    FILE *null = fopen("/dev/null", "w");
    OK(null != NULL,                  "opens /dev/null");
    print_capabilities(&c, null);
    fclose(null);

    if (test_topology() != 0 || test_mbw_parsers() != 0) return 1;
    int rc = sandbox_run(case_ceiling);
    if (rc != 0 && rc != SANDBOX_SKIP) return 1;
    printf("%s: the mbw ceiling as root\n", rc ? "skipped" : "ok");
    printf("test-detect: ok\n");
    return 0;
}
