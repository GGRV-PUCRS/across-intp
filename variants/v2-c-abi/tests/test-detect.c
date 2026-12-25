/*
 * test-detect.c -- minimal sanity checks for detect.c.
 *
 * Ported from across-intp:
 *   variants/v2.1-c-abi-cgroup/tests/test-detect.c @ 2e87b30fc762
 *
 * These tests run on whatever system is doing the build; they assert
 * invariants (e.g. detect_num_cores() > 0) rather than specific
 * hardware, plus the mbw ceiling parsers on fixture trees and text.
 */

#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "detect.h"
#include "intp-test.h"

/* The kernel that uname() names, or NULL for that of this machine. */
static const char *kernel;

int uname(struct utsname *u)
{
    int rc = (int)syscall(SYS_uname, u);

    if (rc == 0 && kernel)
        snprintf(u->release, sizeof(u->release), "%s", kernel);
    return rc;
}

/* ---- fixtures for the mbw ceiling parsers ------------------------------- */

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

/* One CPU of a /sys/devices/system/cpu tree: its socket, and an L3 shared by
 * the CPUs of `l3_cpus`. */
static void cpu(int n, const char *pkg, const char *l3_size,
                const char *l3_cpus)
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

static void test_topology(void)
{
    char path[512];

    snprintf(g_tmp, sizeof(g_tmp), "/tmp/intp-detect-XXXXXX");
    if (!mkdtemp(g_tmp)) {
        INTP_EXPECT(0);
        return;
    }
    snprintf(path, sizeof(path), "%s/cpu", g_tmp);
    mk("cpu");
    mk("cpu/cpufreq");
    mk("cpu/cpuidle");
    INTP_EXPECT_EQ(detect_count_sockets(path), 0);
    INTP_EXPECT_EQ(detect_count_llc_bytes(path), 0);
    INTP_EXPECT_EQ(detect_count_llc_bytes("/nonexistent"), 0);

    /* Two sockets of 16 CPUs, those of the first one first: both must
     * count, and each L3 once. */
    for (int i = 0; i < 32; i++)
        cpu(i, i < 16 ? "0\n" : "1\n", "30720K\n",
            i < 16 ? "0-15\n" : "16-31\n");
    INTP_EXPECT_EQ(detect_count_sockets(path), 2);
    INTP_EXPECT_EQ(detect_count_llc_bytes(path), 2 * 30720L * 1024);

    /* One socket with an L3 for every four CPUs, as on AMD EPYC. */
    for (int i = 0; i < 32; i++) {
        char list[16];

        snprintf(list, sizeof(list), "%d-%d\n", i / 4 * 4, i / 4 * 4 + 3);
        cpu(i, "0\n", "32768K\n", list);
    }
    INTP_EXPECT_EQ(detect_count_sockets(path), 1);
    INTP_EXPECT_EQ(detect_count_llc_bytes(path), 8 * 32768L * 1024);

    /* Two cores without an L3: their L2 is not a last-level cache of the
     * host. */
    cpu(32, "0\n", NULL, NULL);
    cpu(33, "0\n", NULL, NULL);
    INTP_EXPECT_EQ(detect_count_llc_bytes(path), 8 * 32768L * 1024);

    char cmd[640];

    snprintf(cmd, sizeof(cmd), "rm -r '%s'", g_tmp);
    INTP_EXPECT_EQ(system(cmd), 0);
}

/* Two sockets, 4 of 32 slots populated, as dmidecode 3.6 prints it:
 * "Volatile Size" and the module's rated "Speed" must not count. */
static const char k_dmi_2s_4dimms[] = "# dmidecode 3.6\n"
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

static void test_mbw_parsers(void)
{
    struct detect_mbw_found f = {.edac = 1, .boxes = 2, .sockets = 3};

    detect_mbw_parse_dmi(k_dmi_2s_4dimms, &f);
    INTP_EXPECT_EQ(f.dimms, 4);
    INTP_EXPECT_EQ(f.named, 0);
    INTP_EXPECT_EQ(f.speed_mt, 4400);
    detect_mbw_parse_dmi("Memory Device\n"
                         "\tSize: 16384 MB\n"
                         "\tConfigured Clock Speed: 2666 MHz\n",
                         &f);
    INTP_EXPECT_EQ(f.dimms, 1);
    INTP_EXPECT_EQ(f.speed_mt, 2666);
    detect_mbw_parse_dmi("", &f);
    INTP_EXPECT_EQ(f.dimms, 0);
    INTP_EXPECT_EQ(f.speed_mt, 0);
    INTP_EXPECT(f.edac == 1 && f.boxes == 2 && f.sockets == 3);

    /* The names that boards give: two DIMMs in a channel, and slots that
     * are empty. */
    detect_mbw_parse_dmi("\tSize: 16 GB\n"
                         "\tLocator: DIMM 0\n"
                         "\tBank Locator: P0 CHANNEL A\n"
                         "\tSize: 16 GB\n"
                         "\tLocator: DIMM 1\n"
                         "\tBank Locator: P0 CHANNEL A\n"
                         "\tSize: No Module Installed\n"
                         "\tLocator: DIMM 0\n"
                         "\tBank Locator: P0 CHANNEL B\n",
                         &f);
    INTP_EXPECT(f.dimms == 2 && f.named == 1);
    detect_mbw_parse_dmi("\tSize: 32 GB\n"
                         "\tLocator: P1-DIMMA1\n"
                         "\tBank Locator: P0_Node0_Channel0_Dimm0\n"
                         "\tSize: 32 GB\n"
                         "\tLocator: P1-DIMMB1\n"
                         "\tBank Locator: P0_Node0_Channel1_Dimm0\n"
                         "\tSize: 32 GB\n"
                         "\tLocator: P2-DIMMA1\n"
                         "\tBank Locator: P1_Node0_Channel0_Dimm0\n",
                         &f);
    INTP_EXPECT(f.dimms == 3 && f.named == 3);
    detect_mbw_parse_dmi("\tSize: 8 GB\n"
                         "\tLocator: Controller0-ChannelA-DIMM0\n"
                         "\tBank Locator: BANK 0\n"
                         "\tSize: 8 GB\n"
                         "\tLocator: Controller1-ChannelA-DIMM0\n"
                         "\tBank Locator: BANK 0\n",
                         &f);
    INTP_EXPECT(f.dimms == 2 && f.named == 2);
    /* Not in all of them. */
    detect_mbw_parse_dmi("\tSize: 8 GB\n"
                         "\tBank Locator: CHANNEL A\n"
                         "\tSize: 8 GB\n"
                         "\tBank Locator: CHANNEL\n",
                         &f);
    INTP_EXPECT(f.dimms == 2 && f.named == 0);

    snprintf(g_tmp, sizeof(g_tmp), "/tmp/intp-detect-XXXXXX");
    if (!mkdtemp(g_tmp)) {
        INTP_EXPECT(0);
        return;
    }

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
    INTP_EXPECT_EQ(detect_mbw_imc_boxes(path), 3);
    INTP_EXPECT_EQ(detect_mbw_imc_boxes("/nonexistent"), 0);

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
    INTP_EXPECT_EQ(detect_mbw_edac_channels(path), 3);

    /* A populated DIMM whose location names no channel makes EDAC
     * unusable rather than undercounted. */
    mk("mc/mc2");
    dimm("mc/mc2/rank0", "8192\n", "csrow 0 \n");
    INTP_EXPECT_EQ(detect_mbw_edac_channels(path), 0);
    INTP_EXPECT_EQ(detect_mbw_edac_channels("/nonexistent"), 0);

    /* netp interface: the up default route with the lowest metric; a
     * bridge listed first or a down default route is not chosen. */
    static const char route_hdr[] =
        "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\t"
        "Mask\t\tMTU\tWindow\tIRTT\n";
    char rt[1024], ifn[64] = {0};

    snprintf(rt, sizeof(rt),
             "%scni0\t002A0A0A\t00000000\t0001\t0\t0\t0\t00FFFFFF\t0\t0\t0\n"
             "eno2\t00000000\t012D200A\t0002\t0\t0\t50\t00000000\t0\t0\t0\n"
             "eno9\t00000000\t012D200A\t0003\t0\t0\t200\t00000000\t0\t0\t0\n"
             "eno1\t00000000\t012D200A\t0003\t0\t0\t100\t00000000\t0\t0\t0"
             "\n",
             route_hdr);
    put("route", rt);
    snprintf(path, sizeof(path), "%s/route", g_tmp);
    INTP_EXPECT_EQ(detect_route_iface(path, ifn, sizeof(ifn)), 0);
    INTP_EXPECT_STREQ(ifn, "eno1");
    snprintf(rt, sizeof(rt),
             "%scni0\t002A0A0A\t00000000\t0001\t0\t0\t0\t00FFFFFF\t0\t0\t0"
             "\n",
             route_hdr);
    put("route", rt);
    INTP_EXPECT_EQ(detect_route_iface(path, ifn, sizeof(ifn)), -1);
    INTP_EXPECT_EQ(detect_route_iface("/nonexistent", ifn, sizeof(ifn)), -1);

    char cmd[128];

    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_tmp);
    INTP_EXPECT_EQ(system(cmd), 0);
}

static int zen1_3(const char *vendor, int family, int model)
{
    char txt[256];

    snprintf(txt, sizeof(txt),
             "processor\t: 0\nvendor_id\t: %s\ncpu family\t: %d\n"
             "model\t\t: %d\nmodel name\t: 9 Eyes\nstepping\t: 1\n",
             vendor, family, model);
    return detect_amd_zen1_3(txt);
}

/* Zen 4 has other events for the memory channels. */
static void test_amd_generations(void)
{
    INTP_EXPECT(zen1_3("AuthenticAMD", 0x17, 0x01));  /* Naples */
    INTP_EXPECT(zen1_3("AuthenticAMD", 0x17, 0x31));  /* Rome */
    INTP_EXPECT(zen1_3("AuthenticAMD", 0x19, 0x01));  /* Milan */
    INTP_EXPECT(zen1_3("AuthenticAMD", 0x19, 0x21));  /* Vermeer */
    INTP_EXPECT(!zen1_3("AuthenticAMD", 0x19, 0x11)); /* Genoa */
    INTP_EXPECT(!zen1_3("AuthenticAMD", 0x19, 0xa0)); /* Bergamo */
    INTP_EXPECT(!zen1_3("AuthenticAMD", 0x1a, 0x02)); /* Turin */
    INTP_EXPECT(!zen1_3("AuthenticAMD", 0x15, 0x02));
    INTP_EXPECT(!zen1_3("GenuineIntel", 0x17, 0x01));
    INTP_EXPECT(!detect_amd_zen1_3("AuthenticAMD\n"));
    INTP_EXPECT(!detect_amd_zen1_3(""));
}

/* What is found of a host with an AMD CPU of this family and name, or with one
 * that intp does not know. */
static const char *cpuinfo(int family, const char *name)
{
    static char txt[256];

    snprintf(txt, sizeof(txt),
             "vendor_id\t: AuthenticAMD\ncpu family\t: %d\n"
             "model\t\t: 1\nmodel name\t: AMD %s\n",
             family, name);
    return txt;
}

static int channels(int edac, int dimms, int boxes, int sockets, int family,
                    const char *name, int *fallback)
{
    struct detect_mbw_found f = {
        .edac = edac, .dimms = dimms, .boxes = boxes, .sockets = sockets};
    char how[128];

    return detect_mbw_channels(&f, cpuinfo(family, name), how, sizeof(how),
                               fallback);
}

/* The same without EDAC, in one socket, with names that have so many
 * channels. */
static int named(int dimms, int names, int family, const char *name,
                 int *fallback)
{
    struct detect_mbw_found f = {.dimms = dimms, .named = names, .sockets = 1};
    char how[128];

    return detect_mbw_channels(&f, cpuinfo(family, name), how, sizeof(how),
                               fallback);
}

static void test_mbw_channels(void)
{
    int guess;

    /* EDAC knows. */
    INTP_EXPECT_EQ(channels(6, 16, 8, 1, 0x19, "EPYC 7763", &guess), 6);
    INTP_EXPECT(!guess);

    /* One DIMM in each of some channels, or two in all of them. */
    INTP_EXPECT_EQ(channels(0, 6, 8, 2, 0, "", &guess), 6);
    INTP_EXPECT_EQ(channels(0, 32, 8, 2, 0, "", &guess), 16);
    INTP_EXPECT_EQ(channels(0, 8, 0, 2, 0x17, "EPYC 7551", &guess), 8);
    INTP_EXPECT_EQ(channels(0, 32, 0, 2, 0x19, "EPYC 7B13", &guess), 16);
    INTP_EXPECT_EQ(channels(0, 4, 0, 1, 0x17, "Ryzen 7 3700X", &guess), 2);
    INTP_EXPECT_EQ(
        channels(0, 8, 0, 1, 0x17, "Ryzen Threadripper 3960X", &guess), 4);
    INTP_EXPECT_EQ(
        channels(0, 8, 0, 1, 0x19, "Ryzen Threadripper PRO 5975WX", &guess), 8);
    INTP_EXPECT(!guess);

    /* Two may be in one channel, and intp cannot tell. */
    INTP_EXPECT_EQ(channels(0, 24, 0, 1, 0x1a, "EPYC 9755", &guess), 24);
    INTP_EXPECT(guess);
    INTP_EXPECT_EQ(channels(0, 4, 0, 1, 0x17, "EPYC 3251", &guess), 4);
    INTP_EXPECT(guess);
    INTP_EXPECT_EQ(channels(0, 8, 0, 1, 0x1a, "Ryzen AI Max+ 395", &guess), 8);
    INTP_EXPECT(guess);

    /* The names of the DIMMs tell, but the firmware could be wrong. */
    INTP_EXPECT_EQ(named(2, 1, 0x19, "Ryzen 9 5950X", &guess), 1);
    INTP_EXPECT(guess);
    INTP_EXPECT_EQ(named(12, 6, 0x19, "EPYC 7763", &guess), 6);
    INTP_EXPECT(guess);
    INTP_EXPECT_EQ(named(24, 12, 0x1a, "EPYC 9755", &guess), 12);
    INTP_EXPECT(guess);
    INTP_EXPECT_EQ(named(8, 8, 0x19, "EPYC 7763", &guess), 8);
    INTP_EXPECT(!guess);
    INTP_EXPECT_EQ(named(6, 6, 0x19, "EPYC 7763", &guess), 6);
    INTP_EXPECT(!guess);
    INTP_EXPECT_EQ(named(16, 8, 0x19, "EPYC 7763", &guess), 8);
    INTP_EXPECT(!guess);

    /* No DIMM is known: all of the channels, or two. */
    INTP_EXPECT_EQ(channels(0, 0, 8, 2, 0, "", &guess), 16);
    INTP_EXPECT_EQ(channels(0, 0, 0, 2, 0x19, "EPYC 7763", &guess), 16);
    INTP_EXPECT(!guess);
    INTP_EXPECT_EQ(channels(0, 0, 0, 2, 0x1a, "EPYC 9755", &guess), 2);
    INTP_EXPECT(guess);

    struct detect_mbw_found f = {.dimms = 2, .sockets = 1};

    f.speed_mt = 3200;
    INTP_EXPECT(detect_mbw_ceiling(&f, cpuinfo(0x19, "Ryzen 9 5950X")) ==
                51200000000);
    INTP_EXPECT(!detect_memory_bandwidth_is_fallback());
    INTP_EXPECT_STREQ(detect_memory_bandwidth_source(),
                      "2 memory channels (dmidecode: 2 DIMMs) x 3200 MT/s "
                      "(dmidecode) x 8 B");
    f.named = 1;
    INTP_EXPECT(detect_mbw_ceiling(&f, cpuinfo(0x19, "Ryzen 9 5950X")) ==
                25600000000);
    INTP_EXPECT(detect_memory_bandwidth_is_fallback());
    f.named = 0;
    f.speed_mt = 0;
    INTP_EXPECT(detect_mbw_ceiling(&f, cpuinfo(0x19, "Ryzen 9 5950X")) ==
                38400000000);
    INTP_EXPECT(detect_memory_bandwidth_is_fallback());
}

/* Whether the version tells which kernels stop the counters of the memory
 * controllers. Where they do not, 6.5.12 for one, the answer may be yes. */
static void test_cgroup_stops_uncore(void)
{
    static const struct {
        const char *kernel;
        bool stops;
    } all[] = {
        {"6.2.0", true},
        {"6.5.0-45-generic", true},
        {"6.6.1-arch1-1", true},
        {"6.6.2", false},
        {"6.6.13+bpo-amd64", false},
        {"6.7.0", false},
        {"6.12.0-124.8.1.el10_1.x86_64", false},
        {"7.0.0-44-generic", false},
        {"5.14.0-362.8.1.el9_3.x86_64", true},
        {"5.14.0-427.13.1.el9_4.x86_64", true},
        {"5.14.0-503.11.1.el9_5.x86_64", false},
    };

    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        kernel = all[i].kernel;
        if (detect_cgroup_stops_uncore() != all[i].stops)
            INTP_FAIL_("%s: %d", kernel, !all[i].stops);
    }
    kernel = NULL;
}

int main(void)
{
    INTP_TEST_BEGIN("test-detect");

    cpu_vendor_t v = detect_cpu_vendor();

    INTP_EXPECT(v == VENDOR_INTEL || v == VENDOR_AMD || v == VENDOR_ARM ||
                v == VENDOR_UNKNOWN);

    const char *model = detect_cpu_model();

    INTP_EXPECT_NOT_NULL(model);
    INTP_EXPECT(strlen(model) > 0);

    INTP_EXPECT(detect_num_cores() >= 1);
    INTP_EXPECT(detect_num_sockets() >= 1);

    int paranoid = detect_perf_paranoid_level();

    INTP_EXPECT(paranoid >= -1 && paranoid <= 4);

    int ma = 0, mi = 0;

    INTP_EXPECT_EQ(detect_kernel_version(&ma, &mi), 0);
    INTP_EXPECT(ma > 0);

    system_capabilities_t caps;

    detect_all(&caps);
    INTP_EXPECT(caps.num_cores >= 1);
    INTP_EXPECT(strlen(caps.cpu_model) > 0);
    INTP_EXPECT(strlen(caps.default_iface) > 0);

    /* mem_bw_max_bps must be positive (default fallback if no
     * detection). */
    INTP_EXPECT(caps.mem_bw_max_bps > 0);

    /* The ceiling says where it came from. Without root dmidecode is
     * skipped, so the speed factor must be the flagged DDR4 default,
     * never a silent one (across-intp C34). */
    const char *src = detect_memory_bandwidth_source();

    INTP_EXPECT_NOT_NULL(src);
    INTP_EXPECT(strstr(src, "memory channels") != NULL);
    if (geteuid() != 0) {
        INTP_EXPECT_EQ(detect_memory_bandwidth_is_fallback(), 1);
        INTP_EXPECT(strstr(src, "needs root") != NULL);
    }

    test_mbw_parsers();
    test_mbw_channels();
    test_topology();
    test_amd_generations();
    test_cgroup_stops_uncore();

    return INTP_TEST_END();
}
