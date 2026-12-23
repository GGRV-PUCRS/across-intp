/*
 * test-detect.c -- tests for detect.c.
 *
 * Purely host-side: no BPF involvement. We check that detect_all()
 * returns plausible values on any Linux host (cores >= 1, a default
 * iface, a kernel version, etc.), and the count of sockets and last-level
 * caches on simulated /sys trees. Run by "make test-unit".
 */

#include "detect.h"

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

    if (test_topology() != 0) return 1;
    printf("test-detect: ok\n");
    return 0;
}
