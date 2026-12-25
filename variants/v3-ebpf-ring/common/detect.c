/*
 * detect.c -- runtime hardware/kernel/environment detection.
 *
 * Read-only inspection of /proc, /sys, and (optionally) dmidecode. The
 * results populate system_capabilities_t, which the per-metric backends
 * consult during their probe() phase. Detection is run exactly once at
 * startup and cached -- detect_cached() returns the cached struct.
 */

#include "detect.h"
#include "procutil.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <linux/perf_event.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

static system_capabilities_t g_caps;
static int                   g_caps_ready;

static int file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static int dir_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int read_first_line(const char *path, char *buf, size_t bufsz)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    if (!fgets(buf, (int)bufsz, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    size_t n = strlen(buf);
    while (n && (buf[n-1] == '\n' || buf[n-1] == '\r' || buf[n-1] == ' '))
        buf[--n] = '\0';
    return 0;
}

static int read_long_file(const char *path, long *out)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    int matched = fscanf(f, "%ld", out);
    fclose(f);
    return matched == 1 ? 0 : -1;
}

/* Copy /proc/cpuinfo into a buffer. */
static const char *cpuinfo_text(void)
{
    static char buf[16384];
    static int  loaded;
    if (loaded)
        return buf;
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (!f) {
        buf[0] = '\0';
        loaded = 1;
        return buf;
    }
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    loaded = 1;
    return buf;
}

/* True if /proc/cpuinfo flags line contains the given token. */
static int cpu_flag_present(const char *flag)
{
    const char *txt = cpuinfo_text();
    const char *line = strstr(txt, "\nflags");
    if (!line) line = strstr(txt, "\nFeatures");   /* arm uses "Features" */
    if (!line) return 0;
    const char *eol = strchr(line + 1, '\n');
    if (!eol) eol = line + strlen(line);
    size_t len = strlen(flag);
    for (const char *p = line; p < eol; p++) {
        if ((p == line || isspace((unsigned char)p[-1])) &&
            strncmp(p, flag, len) == 0 &&
            (p + len == eol || isspace((unsigned char)p[len]))) {
            return 1;
        }
    }
    return 0;
}

cpu_vendor_t detect_cpu_vendor(void)
{
    const char *txt = cpuinfo_text();
    if (strstr(txt, "GenuineIntel")) return VENDOR_INTEL;
    if (strstr(txt, "AuthenticAMD")) return VENDOR_AMD;
    if (strstr(txt, "ARM") || strstr(txt, "aarch64") ||
        strstr(txt, "CPU implementer"))
        return VENDOR_ARM;
    return VENDOR_UNKNOWN;
}

const char *detect_cpu_model(void)
{
    static char model[128];
    if (model[0])
        return model;

    const char *txt   = cpuinfo_text();
    const char *line  = strstr(txt, "model name");
    if (!line) line   = strstr(txt, "Model");           /* arm */
    if (!line) line   = strstr(txt, "Hardware");        /* arm */
    if (!line) {
        snprintf(model, sizeof(model), "unknown");
        return model;
    }
    const char *colon = strchr(line, ':');
    if (!colon) {
        snprintf(model, sizeof(model), "unknown");
        return model;
    }
    colon++;
    while (*colon == ' ' || *colon == '\t') colon++;
    const char *eol = strchr(colon, '\n');
    size_t len = eol ? (size_t)(eol - colon) : strlen(colon);
    if (len >= sizeof(model)) len = sizeof(model) - 1;
    memcpy(model, colon, len);
    model[len] = '\0';
    return model;
}

/* The number N of a "cpu<N>" entry of /sys/devices/system/cpu, or -1. */
static int cpu_entry(const char *name)
{
    if (strncmp(name, "cpu", 3) != 0 || !isdigit((unsigned char)name[3]))
        return -1;
    return atoi(name + 3);
}

int detect_count_sockets(const char *cpu_dir)
{
    DIR *d = opendir(cpu_dir);
    if (!d) return 0;
    long ids[256];
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (cpu_entry(e->d_name) < 0) continue;
        char path[320];
        snprintf(path, sizeof(path), "%s/%.31s/topology/physical_package_id",
                 cpu_dir, e->d_name);
        long id = -1;
        if (read_long_file(path, &id) != 0 || id < 0)
            continue;                        /* offline, or no topology */
        int k = 0;
        while (k < n && ids[k] != id) k++;
        if (k == n && n < (int)(sizeof(ids) / sizeof(ids[0]))) ids[n++] = id;
    }
    closedir(d);
    return n;
}

int detect_num_sockets(void)
{
    int n = detect_count_sockets("/sys/devices/system/cpu");
    if (n > 0) return n;

    /* Count distinct "physical id" values in /proc/cpuinfo. This used to be
     * the only source, and cpuinfo_text() ends after about ten CPUs: a host
     * that numbers the CPUs of one socket first had one socket (D34). */
    const char *txt = cpuinfo_text();
    int seen[128] = {0};
    int max = 0;
    const char *p = txt;
    while ((p = strstr(p, "physical id")) != NULL) {
        const char *colon = strchr(p, ':');
        if (!colon) break;
        int id = atoi(colon + 1);
        if (id >= 0 && id < (int)(sizeof(seen)/sizeof(seen[0]))) {
            if (!seen[id]) { seen[id] = 1; max++; }
        }
        p = colon;
    }
    return max > 0 ? max : 1;
}

int detect_num_cores(void)
{
    return procutil_online_cpus();
}

/* RDT/QoS detection prefers /sys/fs/resctrl/info/L3_MON/mon_features (the
 * authoritative kernel view). cpuinfo flags are a softer hint. */
static int resctrl_feature_listed(const char *needle)
{
    FILE *f = fopen("/sys/fs/resctrl/info/L3_MON/mon_features", "r");
    if (!f) return 0;
    char line[128];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, needle)) { found = 1; break; }
    }
    fclose(f);
    return found;
}

int detect_rdt_cmt(void)
{
    if (resctrl_feature_listed("llc_occupancy")) return 1;
    return cpu_flag_present("cqm_occup_llc") || cpu_flag_present("cqm_llc");
}

int detect_rdt_mbm(void)
{
    if (resctrl_feature_listed("mbm_total_bytes")) return 1;
    return cpu_flag_present("cqm_mbm_total") || cpu_flag_present("cqm_mbm_local");
}

int detect_amd_qos(void)
{
    if (detect_cpu_vendor() != VENDOR_AMD) return 0;
    /* AMD reports cqm_* flags too once kernel resctrl is enabled. */
    return detect_rdt_cmt() || detect_rdt_mbm();
}

int detect_arm_mpam(void)
{
    if (detect_cpu_vendor() != VENDOR_ARM) return 0;
    /* MPAM landed upstream in 6.19. Detect via resctrl features file. */
    return dir_exists("/sys/fs/resctrl/info/L3_MON") ||
           dir_exists("/sys/fs/resctrl/info/MB_MON");
}

int detect_resctrl_mounted(void)
{
    return dir_exists("/sys/fs/resctrl/info") ||
           dir_exists("/sys/fs/resctrl/mon_groups");
}

int detect_resctrl_mountable(void)
{
    if (detect_resctrl_mounted()) return 1;
    if (geteuid() != 0)            return 0;
    if (!dir_exists("/sys/fs/resctrl")) return 0;
    /* Try to mount, then unmount. */
    if (mount("resctrl", "/sys/fs/resctrl", "resctrl", 0, NULL) == 0) {
        umount("/sys/fs/resctrl");
        return 1;
    }
    return 0;
}

int detect_perf_available(void)
{
    return file_exists("/proc/sys/kernel/perf_event_paranoid");
}

int detect_perf_paranoid_level(void)
{
    long v = 4;
    if (read_long_file("/proc/sys/kernel/perf_event_paranoid", &v) < 0)
        return 4;
    return (int)v;
}

static int dir_glob_present(const char *parent, const char *prefix)
{
    DIR *d = opendir(parent);
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, prefix, strlen(prefix)) == 0) {
            found = 1;
            break;
        }
    }
    closedir(d);
    return found;
}

/* Every PMU of the kernel. In /sys/devices itself, those with a parent device
 * are missing, such as arm_cmn since Linux 6.10. */
#define PMU_DIR "/sys/bus/event_source/devices"

int detect_perf_uncore_imc(void)
{
    return dir_glob_present(PMU_DIR, "uncore_imc");
}

/* The number of the first line "key : number", or -1. */
static int cpuinfo_number(const char *txt, const char *key)
{
    size_t len = strlen(key);
    for (; txt; txt = strchr(txt, '\n')) {
        txt += *txt == '\n';
        if (strncmp(txt, key, len) != 0) continue;
        const char *p = txt + len + strspn(txt + len, " \t");
        if (*p == ':') return atoi(p + 1);
    }
    return -1;
}

int detect_amd_zen1_3(const char *cpuinfo)
{
    int family = cpuinfo_number(cpuinfo, "cpu family");
    int model  = cpuinfo_number(cpuinfo, "model") >> 4;
    /* The families and models of perf's mapfile.csv. */
    return strstr(cpuinfo, "AuthenticAMD") &&
           (family == 0x17 ||
            (family == 0x19 &&
             (model == 0 || model == 2 || model == 4 || model == 5)));
}

/* From Zen 4 on the PMU is there too, but the same numbers are other events
 * (D39). */
int detect_perf_amd_df(void)
{
    return detect_amd_zen1_3(cpuinfo_text()) &&
           dir_exists(PMU_DIR "/amd_df");
}

int detect_perf_arm_cmn(void)
{
    return dir_glob_present(PMU_DIR, "arm_cmn");
}

int detect_kernel_version(int *major, int *minor)
{
    struct utsname u;
    if (uname(&u) != 0) return -1;
    int ma = 0, mi = 0;
    if (sscanf(u.release, "%d.%d", &ma, &mi) != 2) return -1;
    if (major) *major = ma;
    if (minor) *minor = mi;
    return 0;
}

bool detect_kernel_before(int major, int minor)
{
    int ma, mi;

    return detect_kernel_version(&ma, &mi) == 0 &&
           (ma < major || (ma == major && mi < minor));
}

/* The build of a kernel of Red Hat Enterprise Linux 9, which has changes of
 * later versions than its own (5.14), or 0. */
static int rhel9_build(const char *release)
{
    int build = 0;

    if (!strstr(release, ".el9") || sscanf(release, "5.14.0-%d", &build) != 1)
        return 0;
    return build;
}

bool detect_disk_time_old(void)
{
    struct utsname u;

    /* Red Hat Enterprise Linux 8, with 4.18, counts like later ones. */
    return detect_kernel_before(5, 0) && uname(&u) == 0 &&
           !strstr(u.release, ".el8");
}

bool detect_disk_time_late(void)
{
    struct utsname u;
    int update = 0;

    if (!detect_kernel_before(5, 18) || detect_disk_time_old() ||
        uname(&u) != 0)
        return false;
    /* Red Hat has the count of Linux 6.10 since 9.5, and in 8.10 since an
     * update. */
    if (sscanf(u.release, "4.18.0-553.%d", &update) == 1 && update >= 22)
        return false;
    return rhel9_build(u.release) < 503;
}

bool detect_cgroup_stops_uncore(void)
{
    struct utsname u;
    int patch = 0;

    /* Red Hat has the correction of Linux 6.7 since 9.5. */
    return detect_kernel_before(6, 7) && uname(&u) == 0 &&
           rhel9_build(u.release) < 503 &&
           !(sscanf(u.release, "6.6.%d", &patch) == 1 && patch >= 2);
}

bool detect_nohz_full(void)
{
    char list[4096];

    /* Without such CPUs it is an empty line, or "(null)". */
    return procutil_read_file("/sys/devices/system/cpu/nohz_full", list,
                              sizeof(list)) > 0 &&
           list[0] >= '0' && list[0] <= '9';
}

/* The next word of the command line of the kernel at *line, or NULL; between
 * two blanks it is empty. A blank within double quotes does not end it, and
 * those around it are not a part of it (next_arg()). */
static char *next_kernel_word(char **line)
{
    char *word = *line, *p = word;
    bool quoted = false;

    if (*p == '\0') return NULL;
    /* Its isspace() has the no-break space of Latin-1 as well. */
    for (; *p && (quoted ||
                  !(isspace((unsigned char)*p) || (unsigned char)*p == 0xa0));
         p++)
        quoted ^= *p == '"';
    *line = p + (*p != '\0');
    *p = '\0';
    if (*word == '"') {
        word++;
        if (p > word && p[-1] == '"') p[-1] = '\0';
    }
    return word;
}

/* What the kernel takes a word for (kstrtobool()): 1, 0, or -1 when it does not
 * know it. It goes by the first letter, or by the second one of "on" and
 * "off". */
static int kernel_bool(const char *s)
{
    struct utsname u;

    if (strspn(s, "1yY") > 0 || strncasecmp(s, "on", 2) == 0) return 1;
    if (strspn(s, "0nN") > 0 || strncasecmp(s, "of", 2) == 0) return 0;
    /* Red Hat 9.3 has it as well. */
    if (strspn(s, "tTfF") > 0 &&
        (!detect_kernel_before(5, 19) ||
         (uname(&u) == 0 && rhel9_build(u.release) >= 362)))
        return *s == 't' || *s == 'T';
    if (strspn(s, "eEdD") > 0 && !detect_kernel_before(6, 16))
        return *s == 'e' || *s == 'E';
    return -1;
}

bool detect_nohz_off(void)
{
    char line[4096], *next = line, *p;
    bool off = false;

    if (procutil_read_file("/proc/cmdline", line, sizeof(line)) <= 0)
        return false;
    /* The last value that the kernel knows counts. What is after "--" is
     * for init. */
    while ((p = next_kernel_word(&next)) && strcmp(p, "--") != 0) {
        if (strncmp(p, "nohz=", 5) != 0) continue;

        int on = kernel_bool(p + (p[5] == '"' ? 6 : 5));

        if (on >= 0) off = !on;
    }
    return off;
}

exec_env_t detect_execution_environment(void)
{
    if (file_exists("/sys/hypervisor/type") || cpu_flag_present("hypervisor")) {
        /* hypervisor flag plus no container indicator -> VM */
        if (!file_exists("/.dockerenv") && !file_exists("/run/.containerenv"))
            return ENV_VM;
    }
    if (file_exists("/.dockerenv") || file_exists("/run/.containerenv"))
        return ENV_CONTAINER;

    /* Heuristic: PID 1's cgroup contains "docker" / "containerd" / "lxc". */
    char buf[256];
    FILE *f = fopen("/proc/1/cgroup", "r");
    if (f) {
        while (fgets(buf, sizeof(buf), f)) {
            if (strstr(buf, "docker") || strstr(buf, "containerd") ||
                strstr(buf, "lxc")    || strstr(buf, "kubepods")) {
                fclose(f);
                return ENV_CONTAINER;
            }
        }
        fclose(f);
    }
    return ENV_BAREMETAL;
}

/* Open a PERF_COUNT_HW_CPU_CYCLES counter on the current process, run a short
 * busy loop, and read the counter. Returns the observed cycle count, or -1 if
 * perf_event_open / read fails. Always closes the fd before returning. */
static long pmu_probe_cycles(void)
{
    struct perf_event_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.type         = PERF_TYPE_HARDWARE;
    attr.size         = sizeof(attr);
    attr.config       = PERF_COUNT_HW_CPU_CYCLES;
    attr.disabled     = 1;
    attr.exclude_hv   = 1;
    attr.exclude_idle = 1;

    int fd = (int)syscall(__NR_perf_event_open, &attr, 0, -1, -1, 0UL);
    if (fd < 0) return -1;

    if (ioctl(fd, PERF_EVENT_IOC_RESET, 0) < 0 ||
        ioctl(fd, PERF_EVENT_IOC_ENABLE, 0) < 0) {
        close(fd);
        return -1;
    }

    /* Spin for ~10 ms of monotonic time. The volatile sink prevents the
     * compiler from eliminating the loop. 10 ms on any modern CPU produces
     * tens of millions of cycles when the PMU is actually counting. */
    struct timespec t0, now;
    if (clock_gettime(CLOCK_MONOTONIC, &t0) != 0) {
        close(fd);
        return -1;
    }
    volatile unsigned long sink = 0;
    do {
        for (int i = 0; i < 1000; i++) sink += (unsigned long)i;
        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) break;
    } while ((now.tv_sec  - t0.tv_sec)  * 1000000000L +
             (now.tv_nsec - t0.tv_nsec) < 10000000L);
    (void)sink;

    if (ioctl(fd, PERF_EVENT_IOC_DISABLE, 0) < 0) {
        close(fd);
        return -1;
    }
    uint64_t cycles = 0;
    ssize_t n = read(fd, &cycles, sizeof(cycles));
    close(fd);
    if (n != (ssize_t)sizeof(cycles)) return -1;
    return (long)cycles;
}

int detect_pmu_passthrough(void)
{
    /* Bare-metal: always assume the PMU is usable. Callers that actually
     * need to open a counter will surface a specific error. */
    if (detect_execution_environment() != ENV_VM) return 1;

    /* Inside a VM, perf_event_open can succeed even when the underlying PMU
     * is not passed through -- the counter will simply never increment. An
     * active probe catches this: run a 10 ms busy loop while a hardware
     * cycle counter is enabled and see whether it moved. */
    if (!detect_perf_available()) return 0;
    long cycles = pmu_probe_cycles();
    if (cycles < 0)    return 0;   /* open / read failed */
    if (cycles < 1000) return 0;   /* counter frozen -> no passthrough */
    return 1;
}

long detect_nic_speed_bps(const char *iface)
{
    if (!iface || !*iface) return -1;
    char path[256];
    snprintf(path, sizeof(path), "/sys/class/net/%.63s/speed", iface);
    long mbps = 0;
    if (read_long_file(path, &mbps) < 0 || mbps <= 0)
        return -1;
    return mbps * 1000000L / 8;       /* Mbps -> bytes/sec */
}

/* The last-level cache of one CPU: its size, and the first CPU that shares
 * it. Returns the level, or 0 when there is none to read. */
static int cpu_llc(const char *base, long *bytes_out, int *first_cpu)
{
    DIR *d = opendir(base);
    if (!d) return 0;

    int  best_level = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "index", 5) != 0) continue;

        char path[384];
        snprintf(path, sizeof(path), "%s/%.63s/level", base, e->d_name);
        long lvl = 0;
        if (read_long_file(path, &lvl) < 0) continue;
        if (lvl <= best_level) continue;

        snprintf(path, sizeof(path), "%s/%.63s/size", base, e->d_name);
        char raw[64];
        if (read_first_line(path, raw, sizeof(raw)) < 0) continue;

        char *end;
        long n = strtol(raw, &end, 10);
        if (n <= 0) continue;
        long bytes = n;
        if (*end == 'K' || *end == 'k') bytes *= 1024L;
        else if (*end == 'M' || *end == 'm') bytes *= 1024L * 1024L;
        else continue;

        snprintf(path, sizeof(path), "%s/%.63s/shared_cpu_list", base, e->d_name);
        if (read_first_line(path, raw, sizeof(raw)) < 0 ||
            !isdigit((unsigned char)raw[0])) continue;

        best_level = (int)lvl;
        *bytes_out = bytes;
        *first_cpu = atoi(raw);
    }
    closedir(d);
    return best_level;
}

long detect_count_llc_bytes(const char *cpu_dir)
{
    DIR *d = opendir(cpu_dir);
    if (!d) return 0;

    int  best_level = 0;
    long total = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        int cpu = cpu_entry(e->d_name);
        if (cpu < 0) continue;
        char base[288];
        snprintf(base, sizeof(base), "%s/%.31s/cache", cpu_dir, e->d_name);
        long bytes = 0;
        int  first = -1;
        int  level = cpu_llc(base, &bytes, &first);
        if (level > best_level) {
            /* A core without the last level, as the low-power cores of some
             * laptops, does not count. */
            best_level = level;
            total = 0;
        }
        /* Each cache once, at the first CPU that shares it. */
        if (level == best_level && first == cpu) total += bytes;
    }
    closedir(d);
    return total;
}

long detect_llc_size_bytes(void)
{
    return detect_count_llc_bytes("/sys/devices/system/cpu");
}

/* ---- mbw ceiling --------------------------------------------------------
 *
 * ceiling = populated memory channels, all sockets x configured MT/s x 8 B
 *
 * The channels are the ones that hold a DIMM, not the ones the controller
 * has: a host with 2 of 8 channels populated per socket peaks at a quarter
 * of what its uncore_imc boxes suggest. The count is system-wide because
 * the mbw numerators are: the uncore backend reads every socket and
 * resctrl MBM sums every L3 domain.
 *
 * Channel sources, best first:
 *   1. EDAC (no root): distinct (memory controller, channel) pairs whose
 *      DIMM has a size;
 *   2. dmidecode type 17 (root): populated DIMMs, capped at the channels of
 *      all sockets when two DIMMs share one, or flagged as a fallback where
 *      nothing says how many there are: twice too many is possible. When
 *      the names of the DIMMs have fewer channels, those are taken, and
 *      flagged too, since every firmware has names of its own;
 *   3. the channels of all sockets, each assumed populated;
 *   4. 2 channels, flagged as a fallback.
 * The speed comes from dmidecode (root) or is the flagged DDR4 default.
 * The DDR4 default is what produced the 42656 MB/s ceiling in the banked
 * cross-deployment campaign (C34): a silent fallback there understates the
 * ceiling ~6x on a DDR5 host, so it is recorded and surfaced, not hidden. */
static char g_mbw_source[256];
static int g_mbw_fallback;

int detect_mbw_imc_boxes(const char *devices_dir)
{
    /* uncore_imc_<N> only: uncore_imc_free_running_<N> are pseudo PMUs
     * over the same controllers. One PMU per box index covers every
     * socket, so this is the channel count of one socket. */
    DIR *d = opendir(devices_dir);
    int n = 0;

    if (!d) return 0;

    struct dirent *e;

    while ((e = readdir(d)) != NULL) {
        const char *p = e->d_name;

        if (strncmp(p, "uncore_imc_", 11) != 0 || !p[11]) continue;
        p += 11;
        while (isdigit((unsigned char)*p)) p++;
        if (!*p) n++;
    }
    closedir(d);
    return n;
}

/* The memory channels that a socket has, or 0 if unknown. cpuinfo: the text of
 * /proc/cpuinfo. */
static int socket_channels(int boxes, const char *cpuinfo)
{
    static const struct {
        const char *name;
        int channels;
    } amd[] = {
        {"EPYC 7", 8}, {"Threadripper PRO", 8}, {"Threadripper", 4},
        {"Ryzen", 2},  {"Athlon", 2},
    };

    if (boxes > 0) return boxes;
    if (detect_amd_zen1_3(cpuinfo))
        for (size_t i = 0; i < sizeof(amd) / sizeof(amd[0]); i++)
            if (strstr(cpuinfo, amd[i].name)) return amd[i].channels;
    return 0;
}

int detect_mbw_channels(const struct detect_mbw_found *f, const char *cpuinfo,
                        char *how, size_t len, int *fallback)
{
    int each = socket_channels(f->boxes, cpuinfo), most = each * f->sockets;
    const char *what = f->boxes > 0 ? "uncore_imc" : "channels";

    *fallback = 0;
    if (f->edac > 0) {
        snprintf(how, len, "EDAC");
        return f->edac;
    }
    if (f->named > 0 && f->named < f->dimms && (most == 0 || f->named < most)) {
        *fallback = 1;
        snprintf(how, len,
                 "dmidecode: %d DIMMs, which share channels by their "
                 "names",
                 f->dimms);
        return f->named;
    }
    if (f->dimms > 0 && most > 0 && f->dimms > most) {
        snprintf(how, len, "dmidecode: %d DIMMs, capped at %d %s x %d sockets",
                 f->dimms, each, what, f->sockets);
        return most;
    }
    if (f->dimms > 0) {
        *fallback = most == 0;
        snprintf(how, len, "dmidecode: %d DIMMs%s", f->dimms,
                 most == 0 ? ", which may share channels" : "");
        return f->dimms;
    }
    if (most > 0) {
        snprintf(how, len, "%d %s x %d sockets, population unknown", each, what,
                 f->sockets);
        return most;
    }
    *fallback = 1;
    snprintf(how, len, "default, no EDAC, dmidecode or uncore_imc");
    return 2;
}

int detect_mbw_edac_channels(const char *mc_dir)
{
    DIR *d = opendir(mc_dir);

    if (!d) return 0;

    int keys[512];
    int n = 0;
    int usable = 1;
    struct dirent *e;

    while (usable && (e = readdir(d)) != NULL) {
        int mc;
        char tail;

        if (sscanf(e->d_name, "mc%d%c", &mc, &tail) != 1 || mc < 0) continue;

        char mcpath[512];

        snprintf(mcpath, sizeof(mcpath), "%s/%s", mc_dir, e->d_name);

        DIR *m = opendir(mcpath);

        if (!m) continue;

        struct dirent *f;

        while ((f = readdir(m)) != NULL) {
            if (strncmp(f->d_name, "dimm", 4) != 0 &&
                strncmp(f->d_name, "rank", 4) != 0)
                continue;

            char path[800];
            char buf[128];

            snprintf(path, sizeof(path), "%s/%s/size", mcpath, f->d_name);
            if (read_first_line(path, buf, sizeof(buf)) < 0 || atol(buf) <= 0)
                continue;
            snprintf(path, sizeof(path), "%s/%s/dimm_location", mcpath,
                     f->d_name);

            int ch = -1;
            const char *c = NULL;

            if (read_first_line(path, buf, sizeof(buf)) == 0)
                c = strstr(buf, "channel ");
            if (!c || sscanf(c, "channel %d", &ch) != 1 || ch < 0) {
                /* A DIMM with a size but no channel: the
                 * driver's layers do not say which channels
                 * are populated. */
                usable = 0;
                break;
            }

            int key = mc * 1024 + ch;
            int seen = 0;

            for (int i = 0; i < n; i++) seen |= keys[i] == key;
            if (!seen && n < (int)(sizeof(keys) / sizeof(keys[0])))
                keys[n++] = key;
        }
        closedir(m);
    }
    closedir(d);
    return usable ? n : 0;
}

/* The memory channels in the names of the DIMMs. */
struct channel_names {
    struct {
        const char *name;
        size_t len;
    } seen[512];
    int n;
};

/* Count the channel in the name of a DIMM, as in "P0 CHANNEL A" or
 * "P0_Node0_Channel0_Dimm0", once. Returns false when it names none. */
static bool add_channel(struct channel_names *c, const char *name)
{
    size_t end = strcspn(name, "\n"), len = 0;

    while (len < end && strncasecmp(name + len, "channel", 7) != 0) len++;
    if (len == end) return false;
    len += 7;
    len += strspn(name + len, " _-");
    if (!isalnum((unsigned char)name[len])) return false;
    while (isalnum((unsigned char)name[len])) len++;

    for (int i = 0; i < c->n; i++)
        if (c->seen[i].len == len && memcmp(c->seen[i].name, name, len) == 0)
            return true;
    if (c->n == (int)(sizeof(c->seen) / sizeof(c->seen[0]))) return false;
    c->seen[c->n].name = name;
    c->seen[c->n++].len = len;
    return true;
}

void detect_mbw_parse_dmi(const char *text, struct detect_mbw_found *f)
{
    /* `dmidecode -t 17` output: one "Memory Device" block per slot.
     * "Size: 32 GB" marks a populated slot ("Size: No Module
     * Installed" an empty one); "Volatile Size:" and friends are other
     * fields. The two names of the slot come after it, and either can have
     * the channel. "Configured Clock Speed" is the label dmidecode < 3.1
     * printed for "Configured Memory Speed". */
    struct channel_names channels = {.n = 0};
    int with_name = 0;
    bool wanted = false; /* a DIMM whose channel is not known yet */
    const char *line = text;

    f->dimms = 0;
    f->speed_mt = 0;
    while (line && *line) {
        const char *p = line + strspn(line, " \t");
        const char *v = p + strcspn(p, ":\n");

        if (*v == ':') v += 1 + strspn(v + 1, " ");
        if (strncmp(p, "Size:", 5) == 0) {
            wanted = isdigit((unsigned char)*v);
            f->dimms += wanted;
        } else if (strncmp(p, "Locator:", 8) == 0 ||
                   strncmp(p, "Bank Locator:", 13) == 0) {
            if (wanted && add_channel(&channels, v)) {
                wanted = false;
                with_name++;
            }
        } else if (strncmp(p, "Configured Memory Speed:", 24) == 0 ||
                   strncmp(p, "Configured Clock Speed:", 23) == 0) {
            if (atol(v) > f->speed_mt) f->speed_mt = atol(v);
        }
        line = strchr(line, '\n');
        if (line) line++;
    }
    f->named = with_name == f->dimms ? channels.n : 0;
}

/* Whole output of `cmd`, NUL-terminated; NULL on failure. Caller frees. */
static char *read_command(const char *cmd)
{
    FILE *f = popen(cmd, "r");

    if (!f) return NULL;

    size_t cap = 1 << 16;
    size_t len = 0;
    char *buf = malloc(cap);

    while (buf) {
        if (cap - len < 4096) {
            char *nb = cap < (1 << 22) ? realloc(buf, cap * 2) : NULL;

            if (!nb) break;
            buf = nb;
            cap *= 2;
        }

        size_t r = fread(buf + len, 1, cap - len - 1, f);

        if (r == 0) break;
        len += r;
    }
    pclose(f);
    if (buf) buf[len] = '\0';
    return buf;
}

long detect_memory_bandwidth_max_bps(void)
{
    int sockets = detect_num_sockets();
    struct detect_mbw_found found = {
        .edac = detect_mbw_edac_channels("/sys/devices/system/edac/mc"),
        .boxes = detect_mbw_imc_boxes(PMU_DIR),
        .sockets = sockets < 1 ? 1 : sockets,
    };

    if (geteuid() == 0) {
        char *dmi = read_command("dmidecode -t 17 2>/dev/null");

        if (dmi) {
            detect_mbw_parse_dmi(dmi, &found);
            free(dmi);
        }
    }
    return detect_mbw_ceiling(&found, cpuinfo_text());
}

long detect_mbw_ceiling(const struct detect_mbw_found *f, const char *cpuinfo)
{
    char how[128];
    int channel_fallback, speed_fallback = 0;
    int channels = detect_mbw_channels(f, cpuinfo, how, sizeof(how),
                                       &channel_fallback);
    long speed_mt = f->speed_mt;

    if (speed_mt <= 0) {
        speed_mt = 2400; /* conservative DDR4 default */
        speed_fallback = 1;
    }

    g_mbw_fallback = channel_fallback || speed_fallback;
    snprintf(g_mbw_source, sizeof(g_mbw_source),
             "%d memory channels (%s) x %ld MT/s (%s) x 8 B", channels, how,
             speed_mt,
             speed_fallback ? (geteuid() == 0 ? "DDR4 default, dmidecode "
                                                "gave no speed"
                                              : "DDR4 default, dmidecode "
                                                "needs root")
                            : "dmidecode");

    return (long)channels * speed_mt * 1000000L * 8L;
}

const char *detect_memory_bandwidth_source(void)
{
    if (!g_mbw_source[0]) (void)detect_memory_bandwidth_max_bps();
    return g_mbw_source;
}

int detect_memory_bandwidth_is_fallback(void)
{
    if (!g_mbw_source[0]) (void)detect_memory_bandwidth_max_bps();
    return g_mbw_fallback;
}

/* Interface of the IPv4 default route with the lowest metric in a
 * /proc/net/route table: 0 and out filled, or -1 without one. */
int detect_route_iface(const char *route_path, char *out, size_t out_sz)
{
    FILE *f = fopen(route_path, "r");
    if (!f) return -1;
    char line[256], best[64] = {0};
    unsigned long best_metric = 0;
    if (!fgets(line, sizeof(line), f)) { fclose(f); return -1; }   /* header */
    while (fgets(line, sizeof(line), f)) {
        char ifn[64];
        unsigned long dest, gw, flags, refcnt, use, metric, mask;
        if (sscanf(line, "%63s %lx %lx %lx %lu %lu %lu %lx", ifn, &dest, &gw,
                   &flags, &refcnt, &use, &metric, &mask) != 8) continue;
        if (dest != 0 || mask != 0 || !(flags & 0x1UL)) continue;   /* RTF_UP */
        if (!best[0] || metric < best_metric) {
            best_metric = metric;
            snprintf(best, sizeof(best), "%s", ifn);
        }
    }
    fclose(f);
    if (!best[0]) return -1;
    snprintf(out, out_sz, "%s", best);
    return 0;
}

/* The interface whose speed is the netp denominator: the default-route
 * interface; without one, the first interface that is up and backed by a
 * device (a physical NIC, not a bridge or veth), by name; then the first
 * that is up, then the first non-loopback one. This used to take the first
 * interface that was up in readdir order, which the kernel sets: on a host
 * with a k3s bridge that could be the 10 Gbit/s cni0 instead of the NIC
 * (ported from intp 0.10.0). */
const char *detect_default_iface(void)
{
    static char iface[64];
    if (iface[0]) return iface;
    if (detect_route_iface("/proc/net/route", iface, sizeof(iface)) == 0)
        return iface;

    char phys[64] = {0}, up[64] = {0}, any[64] = {0};
    DIR *d = opendir("/sys/class/net/");
    if (!d) { snprintf(iface, sizeof(iface), "eth0"); return iface; }
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' || strcmp(e->d_name, "lo") == 0) continue;
        if (!any[0] || strcmp(e->d_name, any) < 0)
            snprintf(any, sizeof(any), "%.63s", e->d_name);

        char path[320];
        char state[32] = {0};
        snprintf(path, sizeof(path), "/sys/class/net/%.63s/operstate", e->d_name);
        if (read_first_line(path, state, sizeof(state)) != 0 ||
            strcmp(state, "up") != 0) continue;
        if (!up[0] || strcmp(e->d_name, up) < 0)
            snprintf(up, sizeof(up), "%.63s", e->d_name);
        snprintf(path, sizeof(path), "/sys/class/net/%.63s/device", e->d_name);
        if (access(path, F_OK) == 0 && (!phys[0] || strcmp(e->d_name, phys) < 0))
            snprintf(phys, sizeof(phys), "%.63s", e->d_name);
    }
    closedir(d);
    snprintf(iface, sizeof(iface), "%s",
             phys[0] ? phys : up[0] ? up : any[0] ? any : "eth0");
    return iface;
}

int detect_default_disk(char *out, size_t out_sz)
{
    /* Pick the block device with the largest io_ticks delta presence in
     * /proc/diskstats. Skip virtual devices (loop/ram/zram/dm) and partitions. */
    FILE *f = procutil_open("/proc/diskstats");
    if (!f) return -1;

    char  line[512];
    char  best[64] = {0};
    while (fgets(line, sizeof(line), f)) {
        unsigned int maj, min;
        char name[64];
        if (sscanf(line, "%u %u %63s", &maj, &min, name) != 3) continue;
        if (strncmp(name, "loop", 4) == 0) continue;
        if (strncmp(name, "ram",  3) == 0) continue;
        if (strncmp(name, "zram", 4) == 0) continue;
        if (strncmp(name, "dm-",  3) == 0) continue;
        size_t len = strlen(name);
        if (len > 0 && name[len-1] >= '0' && name[len-1] <= '9') {
            /* allow nvme0n1, mmcblk0 (device, not partition).
             * Reject if a 'p' precedes trailing digits. */
            char *p = strrchr(name, 'p');
            if (p && p > name && p[-1] >= '0' && p[-1] <= '9')
                continue;
            if (strncmp(name, "nvme", 4) != 0 &&
                strncmp(name, "mmcblk", 6) != 0)
                continue;
        }
        snprintf(best, sizeof(best), "%s", name);
        /* prefer first non-virtual whole device; do not break, the last one
         * tends to be the fastest device on multi-disk systems but the first
         * is conventionally the boot disk -- keep the first match. */
        break;
    }
    fclose(f);
    if (!best[0]) return -1;
    snprintf(out, out_sz, "%s", best);
    return 0;
}

/* The path of a file of a disk or partition, whose slash (cciss/c0d0) is a
 * "!" in sysfs. */
int detect_disk_path(char *out, size_t size, const char *disk, const char *file)
{
    static const char dir[] = "/sys/class/block/";
    int n = snprintf(out, size, "%s%s/%s", dir, disk, file);
    if (n < 0 || (size_t)n >= size) return -1;
    for (size_t i = 0; disk[i]; i++)
        if (disk[i] == '/') out[sizeof(dir) - 1 + i] = '!';
    return 0;
}

/* Estimate a device's max sustained bandwidth (bytes/sec) for blk
 * normalization. There is no rated disk-bandwidth value in sysfs (unlike
 * /sys/class/net/<if>/speed for NICs), so this is a zero-I/O class estimate
 * from the device name and queue/rotational flag: NVMe, SATA/SAS SSD, or
 * rotational HDD. Returns -1 when the class can't be determined (caller then
 * falls back to a flat default). Operators wanting an exact denominator pass
 * --disk-bw-max-bps. */
long detect_disk_max_bps(const char *disk)
{
    char dev[64];
    if (disk && disk[0]) {
        snprintf(dev, sizeof(dev), "%s", disk);
    } else if (detect_default_disk(dev, sizeof(dev)) != 0) {
        return -1;
    }
    if (strncmp(dev, "nvme", 4) == 0)
        return 3500L * 1000 * 1000;          /* NVMe class */
    /* A partition has no queue/ of its own: its disk, one level up, has it.
     * Looking for the partition in /sys/block found nothing, and blk took the
     * 500 MB/s default for any SATA or SAS disk (D34). */
    static const char *const files[] = { "queue/rotational", "../queue/rotational" };
    char path[128];
    long rot = -1;
    for (int i = 0; i < 2 && rot < 0; i++)
        if (detect_disk_path(path, sizeof(path), dev, files[i]) == 0)
            (void)read_long_file(path, &rot);
    if (rot < 0)
        return -1;                           /* unclassifiable */
    return (rot == 0) ? 550L * 1000 * 1000   /* SATA/SAS SSD */
                      : 180L * 1000 * 1000;  /* rotational HDD */
}

void detect_all(system_capabilities_t *caps)
{
    if (!caps) return;
    memset(caps, 0, sizeof(*caps));

    caps->vendor      = detect_cpu_vendor();
    snprintf(caps->cpu_model, sizeof(caps->cpu_model), "%s", detect_cpu_model());
    caps->num_sockets = detect_num_sockets();
    caps->num_cores   = detect_num_cores();

    caps->has_rdt_cmt  = detect_rdt_cmt();
    caps->has_rdt_mbm  = detect_rdt_mbm();
    caps->has_amd_qos  = detect_amd_qos();
    caps->has_arm_mpam = detect_arm_mpam();
    caps->resctrl_usable = detect_resctrl_mounted() || detect_resctrl_mountable();

    caps->perf_usable     = detect_perf_available();
    caps->perf_paranoid   = detect_perf_paranoid_level();
    caps->perf_uncore_imc = detect_perf_uncore_imc();
    caps->perf_amd_df     = detect_perf_amd_df();
    caps->perf_arm_cmn    = detect_perf_arm_cmn();

    caps->env             = detect_execution_environment();
    caps->pmu_passthrough = detect_pmu_passthrough();
    detect_kernel_version(&caps->kernel_major, &caps->kernel_minor);

    snprintf(caps->default_iface, sizeof(caps->default_iface),
             "%s", detect_default_iface());
    caps->nic_speed_bps   = detect_nic_speed_bps(caps->default_iface);
    caps->llc_size_bytes  = detect_llc_size_bytes();
    caps->mem_bw_max_bps  = detect_memory_bandwidth_max_bps();
    detect_default_disk(caps->default_disk, sizeof(caps->default_disk));

    g_caps      = *caps;
    g_caps_ready = 1;
}

const system_capabilities_t *detect_cached(void)
{
    if (!g_caps_ready)
        detect_all(&g_caps);
    return &g_caps;
}

static const char *vendor_name(cpu_vendor_t v)
{
    switch (v) {
    case VENDOR_INTEL:   return "Intel";
    case VENDOR_AMD:     return "AMD";
    case VENDOR_ARM:     return "ARM";
    default:             return "unknown";
    }
}

static const char *env_name(exec_env_t e)
{
    switch (e) {
    case ENV_BAREMETAL: return "bare-metal";
    case ENV_CONTAINER: return "container";
    case ENV_VM:        return "vm";
    default:            return "unknown";
    }
}

void print_capabilities(const system_capabilities_t *c, const char *version,
                        FILE *out)
{
    if (!c || !out) return;
    fprintf(out, "# IntP %s capability report\n", version);
    fprintf(out, "  vendor          %s\n", vendor_name(c->vendor));
    fprintf(out, "  model           %s\n", c->cpu_model);
    fprintf(out, "  sockets/cores   %d / %d\n", c->num_sockets, c->num_cores);
    fprintf(out, "  kernel          %d.%d\n", c->kernel_major, c->kernel_minor);
    fprintf(out, "  environment     %s\n", env_name(c->env));
    const char *pmu_str = "n/a";
    if (c->env == ENV_BAREMETAL || c->env == ENV_VM)
        pmu_str = c->pmu_passthrough ? "yes" : "no";
    fprintf(out, "  pmu_passthrough: %s\n", pmu_str);
    fprintf(out, "  resctrl mounted %s\n",
            detect_resctrl_mounted() ? "yes" : "no");
    fprintf(out, "  resctrl usable  %s\n", c->resctrl_usable ? "yes" : "no");
    fprintf(out, "  RDT CMT/MBM     %s / %s\n",
            c->has_rdt_cmt ? "yes" : "no",
            c->has_rdt_mbm ? "yes" : "no");
    fprintf(out, "  AMD QoS         %s\n", c->has_amd_qos  ? "yes" : "no");
    fprintf(out, "  ARM MPAM        %s\n", c->has_arm_mpam ? "yes" : "no");
    fprintf(out, "  perf paranoid   %d (%s)\n", c->perf_paranoid,
            c->perf_paranoid <= -1 ? "uncore allowed" :
            c->perf_paranoid <=  1 ? "per-task allowed"
                                   : "restricted");
    fprintf(out, "  perf uncore IMC %s\n", c->perf_uncore_imc ? "yes" : "no");
    fprintf(out, "  perf AMD DF     %s\n", c->perf_amd_df    ? "yes" : "no");
    fprintf(out, "  perf ARM CMN    %s\n", c->perf_arm_cmn   ? "yes" : "no");
    fprintf(out, "  default iface   %s (%ld bytes/sec)\n",
            c->default_iface, c->nic_speed_bps);
    fprintf(out, "  default disk    %s\n",
            c->default_disk[0] ? c->default_disk : "(none)");
    fprintf(out, "  LLC size        %ld bytes\n", c->llc_size_bytes);
    fprintf(out, "  mem BW max      %ld bytes/sec (%s)\n", c->mem_bw_max_bps,
            detect_memory_bandwidth_source());
}
