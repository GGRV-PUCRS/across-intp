/*
 * perfev.c -- perf_event_open wrappers and uncore PMU helpers.
 *
 * Uncore PMUs require root or perf_event_paranoid <= -1. The wrappers
 * fail with the kernel's errno on permission denial; backends translate
 * EACCES into a clear "needs paranoid<=-1" message in their probe().
 *
 * The Intel IMC CAS_COUNT events are encoded from the kernel's sysfs
 * aliases (events/cas_count_{read,write}, or their _sch0/_sch1 split on
 * Granite Rapids and Sierra Forest, through format/) instead of the fixed
 * Skylake-SP event 0x04 umask 0x03/0x0c. That encoding matches the kernel
 * only on SNB-EP through Skylake-SP: on Ice Lake-SP its write umask
 * selects no writes, and on Sapphire Rapids it counts one of the two DDR5
 * sub-channels and so reads half the traffic.
 */

#include "perfev.h"
#include "procutil.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/perf_event.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

static long sys_perf_event_open(struct perf_event_attr *attr,
                                pid_t pid, int cpu,
                                int group_fd, unsigned long flags)
{
    return syscall(__NR_perf_event_open, attr, pid, cpu, group_fd, flags);
}

int perfev_open(uint32_t type, uint64_t config, pid_t pid, int cpu)
{
    /* A cgroup lists a thread of another PID namespace as 0. For the kernel 0
     * is the caller, so the profiler would measure itself. */
    if (pid == 0) {
        errno = EINVAL;
        return -1;
    }
    struct perf_event_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.type           = type;
    attr.size           = sizeof(attr);
    attr.config         = config;
    attr.disabled       = 1;
    attr.exclude_hv     = 1;
    attr.read_format    = PERF_FORMAT_TOTAL_TIME_ENABLED |
                          PERF_FORMAT_TOTAL_TIME_RUNNING;
    if (pid > 0) attr.inherit = 1;

    int fd = (int)sys_perf_event_open(&attr, pid, cpu, -1, 0);
    if (fd < 0)
        return -1;
    if (ioctl(fd, PERF_EVENT_IOC_RESET, 0)  < 0 ||
        ioctl(fd, PERF_EVENT_IOC_ENABLE, 0) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

/* Open a system-wide uncore PMU event with all three config words.
 * Uncore events must NOT have exclude_hv set -- kernel rejects with EINVAL. */
static int perfev_open_uncore_cfg(uint32_t type, const uint64_t config[3],
                                  int cpu)
{
    struct perf_event_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.type        = type;
    attr.size        = sizeof(attr);
    attr.config      = config[0];
    attr.config1     = config[1];
    attr.config2     = config[2];
    attr.disabled    = 1;
    attr.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED |
                       PERF_FORMAT_TOTAL_TIME_RUNNING;
    /* exclude_hv omitted -- uncore PMUs return EINVAL if set */

    int fd = (int)sys_perf_event_open(&attr, -1, cpu, -1, 0);
    if (fd < 0) return -1;
    if (ioctl(fd, PERF_EVENT_IOC_RESET,  0) < 0 ||
        ioctl(fd, PERF_EVENT_IOC_ENABLE, 0) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

/* Open a system-wide uncore PMU event that needs attr.config only. */
static int perfev_open_uncore(uint32_t type, uint64_t config, int cpu)
{
    const uint64_t cfg[3] = { config, 0, 0 };
    return perfev_open_uncore_cfg(type, cfg, cpu);
}

int perfev_read(int fd, uint64_t *value)
{
    if (fd < 0 || !value) return -1;
    struct {
        uint64_t val;
        uint64_t enabled;
        uint64_t running;
    } r;
    ssize_t n = read(fd, &r, sizeof(r));
    if (n != (ssize_t)sizeof(r)) return -1;
    *value = r.val;
    return 0;
}

int perfev_read_scaled(int fd, uint64_t *value,
                       uint64_t *enabled, uint64_t *running)
{
    if (fd < 0 || !value) return -1;
    struct {
        uint64_t val;
        uint64_t enabled;
        uint64_t running;
    } r;
    ssize_t n = read(fd, &r, sizeof(r));
    if (n != (ssize_t)sizeof(r)) return -1;
    if (r.running > 0 && r.running < r.enabled) {
        *value = (uint64_t)((double)r.val *
                            (double)r.enabled / (double)r.running);
    } else {
        *value = r.val;
    }
    if (enabled) *enabled = r.enabled;
    if (running) *running = r.running;
    return 0;
}

int perfev_open_llc_cache(pid_t pid, int cpu, int *fd_loads, int *fd_misses)
{
    if (!fd_loads || !fd_misses) return -1;
    *fd_loads  = -1;
    *fd_misses = -1;
    /* A system-wide event counts one CPU. This used to open it on CPU 0
     * only, so system-wide llcmr and membw_est saw CPU 0 alone; the callers
     * now open one pair per online CPU (ported from intp 0.10.0). */
    if (pid == -1 && cpu < 0) { errno = EINVAL; return -1; }

    uint64_t loads_cfg = (uint64_t)PERF_COUNT_HW_CACHE_LL |
                         ((uint64_t)PERF_COUNT_HW_CACHE_OP_READ << 8) |
                         ((uint64_t)PERF_COUNT_HW_CACHE_RESULT_ACCESS << 16);
    uint64_t miss_cfg  = (uint64_t)PERF_COUNT_HW_CACHE_LL |
                         ((uint64_t)PERF_COUNT_HW_CACHE_OP_READ << 8) |
                         ((uint64_t)PERF_COUNT_HW_CACHE_RESULT_MISS << 16);

    *fd_loads  = perfev_open(PERF_TYPE_HW_CACHE, loads_cfg, pid, cpu);
    if (*fd_loads >= 0) {
        *fd_misses = perfev_open(PERF_TYPE_HW_CACHE, miss_cfg, pid, cpu);
        if (*fd_misses >= 0) return 0;
        close(*fd_loads);
        *fd_loads = -1;
    }
    /* Fallback: the model-specific LL-read events (LLC-loads/LLC-load-misses)
     * are <not supported> under a KVM vPMU even with pmu=on, whereas the
     * ARCHITECTURAL PERF_COUNT_HW_CACHE_REFERENCES/_MISSES ARE virtualized and
     * count -- and they match the W4 ground-truth's cache-references/misses.
     * On bare/host the LL events succeed, so this fallback engages only in the
     * vm-guest (directional llcmr, same event family as the GT). */
    *fd_loads  = perfev_open(PERF_TYPE_HARDWARE,
                             (uint64_t)PERF_COUNT_HW_CACHE_REFERENCES, pid, cpu);
    if (*fd_loads < 0) return -1;
    *fd_misses = perfev_open(PERF_TYPE_HARDWARE,
                             (uint64_t)PERF_COUNT_HW_CACHE_MISSES, pid, cpu);
    if (*fd_misses < 0) {
        int saved = errno;
        close(*fd_loads);
        *fd_loads = -1;
        errno = saved;
        return -1;
    }
    return 0;
}

/* Open a perf event in cgroup mode: counts events for tasks in <cgroup_fd>
 * while they run on <cpu>. cgroup mode requires a specific CPU (not -1), so
 * the caller opens one per online CPU and sums the deltas. */
static int perfev_open_cgroup_one(uint32_t type, uint64_t config,
                                  int cgroup_fd, int cpu)
{
    struct perf_event_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.type        = type;
    attr.size        = sizeof(attr);
    attr.config      = config;
    attr.disabled    = 1;
    attr.exclude_hv  = 1;
    attr.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED |
                       PERF_FORMAT_TOTAL_TIME_RUNNING;
    /* cgroup mode: the pid argument carries the cgroup fd, the flag selects
     * cgroup scope. No inherit -- the cgroup itself defines the task set. */
    int fd = (int)sys_perf_event_open(&attr, cgroup_fd, cpu, -1,
                                      PERF_FLAG_PID_CGROUP);
    if (fd < 0) return -1;
    if (ioctl(fd, PERF_EVENT_IOC_RESET,  0) < 0 ||
        ioctl(fd, PERF_EVENT_IOC_ENABLE, 0) < 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

int perfev_open_llc_cache_cgroup(int cgroup_fd, int cpu,
                                 int *fd_loads, int *fd_misses)
{
    if (!fd_loads || !fd_misses) return -1;
    *fd_loads  = -1;
    *fd_misses = -1;

    uint64_t loads_cfg = (uint64_t)PERF_COUNT_HW_CACHE_LL |
                         ((uint64_t)PERF_COUNT_HW_CACHE_OP_READ << 8) |
                         ((uint64_t)PERF_COUNT_HW_CACHE_RESULT_ACCESS << 16);
    uint64_t miss_cfg  = (uint64_t)PERF_COUNT_HW_CACHE_LL |
                         ((uint64_t)PERF_COUNT_HW_CACHE_OP_READ << 8) |
                         ((uint64_t)PERF_COUNT_HW_CACHE_RESULT_MISS << 16);

    *fd_loads  = perfev_open_cgroup_one(PERF_TYPE_HW_CACHE, loads_cfg, cgroup_fd, cpu);
    if (*fd_loads >= 0) {
        *fd_misses = perfev_open_cgroup_one(PERF_TYPE_HW_CACHE, miss_cfg, cgroup_fd, cpu);
        if (*fd_misses >= 0) return 0;
        close(*fd_loads);
        *fd_loads = -1;
    }
    /* Guest-only fallback to ARCHITECTURAL cache-references/misses: the LL-read
     * events are <not supported> under a KVM vPMU; the architectural events are
     * virtualized and match the W4 GT. bare/host keeps the LL events (they
     * succeed there). Same rationale as perfev_open_llc_cache(). */
    *fd_loads  = perfev_open_cgroup_one(PERF_TYPE_HARDWARE,
                                        (uint64_t)PERF_COUNT_HW_CACHE_REFERENCES, cgroup_fd, cpu);
    if (*fd_loads < 0) return -1;
    *fd_misses = perfev_open_cgroup_one(PERF_TYPE_HARDWARE,
                                        (uint64_t)PERF_COUNT_HW_CACHE_MISSES, cgroup_fd, cpu);
    if (*fd_misses < 0) {
        int saved = errno;
        close(*fd_loads);
        *fd_loads = -1;
        errno = saved;
        return -1;
    }
    return 0;
}

/* Read /sys/devices/<pmu>/type as an integer (perf event type for that PMU). */
static int pmu_type(const char *pmu_dir)
{
    char path[256];
    snprintf(path, sizeof(path), "/sys/devices/%s/type", pmu_dir);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    int t = -1;
    if (fscanf(f, "%d", &t) != 1) t = -1;
    fclose(f);
    return t;
}

/* CPUs listed in /sys/devices/<pmu>/cpumask: one per socket or die for
 * uncore PMUs. Falls back to CPU 0 when the file is missing. */
static int pmu_cpus(const char *pmu_dir, int *cpus, int max)
{
    char path[288]; /* "/sys/devices/" + a 255-byte name + "/cpumask" */
    char buf[1024];
    snprintf(path, sizeof(path), "/sys/devices/%s/cpumask", pmu_dir);
    FILE *f = fopen(path, "r");
    int n = 0;
    if (f) {
        if (fgets(buf, sizeof(buf), f)) {
            const char *p = buf;
            while (*p && n < max) {
                char *end;
                long a = strtol(p, &end, 10);
                if (end == p) break;
                long b = a;
                if (*end == '-') b = strtol(end + 1, &end, 10);
                for (long c = a; c <= b && n < max; c++) cpus[n++] = (int)c;
                p = end;
                if (*p == ',') p++;
            }
        }
        fclose(f);
    }
    if (n == 0) cpus[n++] = 0;
    return n;
}

/* For each PMU directory matching `prefix`, open one fd per (event,umask)
 * pair using the PMU's type. The encoding event|umask<<8 matches the kernel
 * default sysfs format described in
 * /sys/devices/<pmu>/format/{event,umask}. Each event is opened on every
 * CPU of the PMU's cpumask: an uncore PMU opened on CPU 0 alone counts
 * the first socket only. Free-running pseudo PMUs are skipped. */
static int open_pmus_by_prefix(const char *prefix,
                               const uint64_t *configs, int n_configs,
                               int **fds_out)
{
    DIR *d = opendir("/sys/devices");
    if (!d) return -1;

    int  cap = 16;
    int *fds = malloc(sizeof(int) * (size_t)cap);
    if (!fds) { closedir(d); return -1; }
    int n = 0;

    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, prefix, strlen(prefix)) != 0) continue;
        if (strstr(e->d_name, "free_running")) continue;
        int t = pmu_type(e->d_name);
        if (t < 0) continue;
        int cpus[64];
        int n_cpus = pmu_cpus(e->d_name, cpus, 64);
        for (int i = 0; i < n_configs * n_cpus; i++) {
            int fd = perfev_open_uncore((uint32_t)t, configs[i % n_configs],
                                        cpus[i / n_configs]);
            if (fd < 0) continue;
            if (n == cap) {
                cap *= 2;
                int *nfds = realloc(fds, sizeof(int) * (size_t)cap);
                if (!nfds) { close(fd); break; }
                fds = nfds;
            }
            fds[n++] = fd;
        }
    }
    closedir(d);
    if (n == 0) {
        free(fds);
        *fds_out = NULL;
        return -1;
    }
    *fds_out = fds;
    return n;
}

/* ---- sysfs event aliases ------------------------------------------------ */

/* Read a small sysfs text file into buf with surrounding whitespace
 * stripped. Returns 0, or -1 with errno from fopen() (ENOENT when the
 * file is absent) or EINVAL when it is empty or does not fit. */
static int read_sysfs_text(const char *path, char *buf, size_t len)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    size_t n    = fread(buf, 1, len - 1, f);
    int    more = fgetc(f) != EOF;
    fclose(f);
    buf[n] = '\0';
    while (n > 0 && isspace((unsigned char)buf[n - 1]))
        buf[--n] = '\0';
    size_t lead = strspn(buf, " \t\n");
    if (lead)
        memmove(buf, buf + lead, n - lead + 1);
    if (more || !buf[0]) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        s[--n] = '\0';
    return s;
}

/* Alias term value: "0x"-prefixed hex or decimal, as perf parses them.
 * Rejects signs, empty strings, trailing text and "?" placeholders. */
static int parse_term_value(const char *s, uint64_t *v)
{
    int base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    size_t len = strlen(s);
    if (len == 0 || strspn(s, base == 16 ? "0123456789abcdefABCDEF"
                                         : "0123456789") != len)
        return -1;
    char *end;
    errno = 0;
    unsigned long long x = strtoull(s, &end, base);
    if (errno || *end) return -1;
    *v = (uint64_t)x;
    return 0;
}

/* Index of a config word name ("config", "config1", "config2") of length
 * len, or -1. */
static int config_word(const char *name, size_t len)
{
    if (len == 6 && strncmp(name, "config", 6) == 0)  return 0;
    if (len == 7 && strncmp(name, "config1", 7) == 0) return 1;
    if (len == 7 && strncmp(name, "config2", 7) == 0) return 2;
    return -1;
}

/* Place value into the bit ranges of a format/ entry ("config:0-7",
 * "config1:8-15,32-35", "config:18"). The low value bits fill the first
 * range, as perf does. Returns 0, or -1 on a malformed entry or a value
 * wider than the field. */
static int format_place(const char *spec, uint64_t value, uint64_t config[3])
{
    const char *colon = strchr(spec, ':');
    if (!colon) return -1;
    int word = config_word(spec, (size_t)(colon - spec));
    if (word < 0) return -1;

    const char  *p    = colon + 1;
    unsigned int k    = 0;      /* next value bit to place */
    uint64_t     bits = 0;
    do {
        char *end;
        if (!isdigit((unsigned char)*p)) return -1;
        unsigned long lo = strtoul(p, &end, 10);
        unsigned long hi = lo;
        if (*end == '-') {
            if (!isdigit((unsigned char)end[1])) return -1;
            hi = strtoul(end + 1, &end, 10);
        }
        if (lo > 63 || hi > 63 || lo > hi) return -1;
        for (unsigned long b = lo; b <= hi; b++, k++)
            if (k < 64 && ((value >> k) & 1))
                bits |= 1ULL << b;
        p = end;
        if (*p == ',')
            p++;
        else if (*p)
            return -1;
    } while (*p);

    if (k < 64 && (value >> k) != 0) return -1;
    config[word] |= bits;
    return 0;
}

/* Bytes per count from events/<name>.scale and .unit (perf's scaling of
 * the alias), or 0 when either is missing or the unit is not bytes. */
static double alias_bytes_per_count(const char *pmu_dir, const char *name)
{
    static const struct {
        const char *unit;
        double      bytes;
    } units[] = {
        { "B",   1.0 },    { "Bytes", 1.0 },       { "bytes", 1.0 },
        { "KiB", 1024.0 }, { "MiB",   1048576.0 }, { "GiB",   1073741824.0 },
        { "kB",  1e3 },    { "KB",    1e3 },       { "MB",    1e6 },
        { "GB",  1e9 },
    };
    char path[512];
    char scale_s[64];
    char unit_s[32];

    if ((size_t)snprintf(path, sizeof(path), "%s/events/%s.scale",
                         pmu_dir, name) >= sizeof(path) ||
        read_sysfs_text(path, scale_s, sizeof(scale_s)) != 0)
        return 0.0;
    if ((size_t)snprintf(path, sizeof(path), "%s/events/%s.unit",
                         pmu_dir, name) >= sizeof(path) ||
        read_sysfs_text(path, unit_s, sizeof(unit_s)) != 0)
        return 0.0;

    char  *end;
    double scale = strtod(scale_s, &end);
    if (*end || !isfinite(scale) || scale <= 0.0) return 0.0;
    for (size_t i = 0; i < sizeof(units) / sizeof(units[0]); i++) {
        if (strcmp(unit_s, units[i].unit) == 0) {
            double b = scale * units[i].bytes;
            return isfinite(b) ? b : 0.0;
        }
    }
    return 0.0;
}

int perfev_resolve_alias(const char *pmu_dir, const char *name,
                         struct perfev_alias *out)
{
    char path[512];
    char text[512];
    char spec[128];

    if (!pmu_dir || !name || !out) return PERFEV_ALIAS_BAD;
    memset(out, 0, sizeof(*out));
    if ((size_t)snprintf(path, sizeof(path), "%s/events/%s",
                         pmu_dir, name) >= sizeof(path))
        return PERFEV_ALIAS_BAD;
    if (read_sysfs_text(path, text, sizeof(text)) != 0)
        return errno == ENOENT ? PERFEV_ALIAS_ABSENT : PERFEV_ALIAS_BAD;

    int   n_terms = 0;
    char *save    = NULL;
    for (char *tok = strtok_r(text, ",", &save); tok;
         tok = strtok_r(NULL, ",", &save)) {
        char    *eq = strchr(tok, '=');
        uint64_t v  = 1;    /* a bare "field" term sets it to 1 */
        if (eq) {
            *eq = '\0';
            if (parse_term_value(trim(eq + 1), &v) != 0)
                return PERFEV_ALIAS_BAD;
        }
        char  *field = trim(tok);
        size_t len   = strlen(field);
        if (len == 0 || strspn(field, "abcdefghijklmnopqrstuvwxyz"
                                      "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                      "0123456789_") != len)
            return PERFEV_ALIAS_BAD;
        if ((size_t)snprintf(path, sizeof(path), "%s/format/%s",
                             pmu_dir, field) >= sizeof(path))
            return PERFEV_ALIAS_BAD;
        if (read_sysfs_text(path, spec, sizeof(spec)) == 0) {
            if (format_place(spec, v, out->config) != 0)
                return PERFEV_ALIAS_BAD;
        } else {
            /* perf's built-in raw terms config/config1/config2 set the
             * whole word when the PMU has no format/ entry of that name. */
            int w = config_word(field, len);
            if (errno != ENOENT || w < 0) return PERFEV_ALIAS_BAD;
            out->config[w] |= v;
        }
        n_terms++;
    }
    if (n_terms == 0) return PERFEV_ALIAS_BAD;
    out->bytes_per_count = alias_bytes_per_count(pmu_dir, name);
    return PERFEV_ALIAS_OK;
}

/* ---- Intel uncore IMC ---------------------------------------------------- */

/* Resolve the n aliases names[] into ev->ev[]. PERFEV_ALIAS_OK when all
 * resolve, PERFEV_ALIAS_ABSENT when none exists, PERFEV_ALIAS_BAD when
 * any is malformed or only some exist. */
static int imc_resolve_set(const char *pmu_dir, const char *const *names,
                           int n, struct perfev_imc_events *ev)
{
    int ok = 0, absent = 0;
    for (int i = 0; i < n; i++) {
        int rc = perfev_resolve_alias(pmu_dir, names[i], &ev->ev[i]);
        if (rc == PERFEV_ALIAS_OK)          ok++;
        else if (rc == PERFEV_ALIAS_ABSENT) absent++;
    }
    if (ok == n)     return PERFEV_ALIAS_OK;
    if (absent == n) return PERFEV_ALIAS_ABSENT;
    return PERFEV_ALIAS_BAD;
}

/* 1 when events/ holds any cas_count* entry, 0 otherwise (no events/
 * directory included). */
static int imc_has_cas_alias(const char *pmu_dir)
{
    char path[512];
    if ((size_t)snprintf(path, sizeof(path), "%s/events", pmu_dir) >=
        sizeof(path))
        return 0;
    DIR *d = opendir(path);
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d)) != NULL)
        found = strncmp(e->d_name, "cas_count", 9) == 0;
    closedir(d);
    return found;
}

int perfev_imc_events(const char *pmu_dir, struct perfev_imc_events *ev)
{
    /* SNB-EP .. Sapphire/Emerald Rapids: one alias per direction. */
    static const char *const pair[] = { "cas_count_read", "cas_count_write" };
    /* Granite Rapids, Sierra Forest: one alias per direction and DDR5
     * sub-channel (event 0x05 for sch0, 0x06 for sch1). */
    static const char *const sch[] = {
        "cas_count_read_sch0",  "cas_count_read_sch1",
        "cas_count_write_sch0", "cas_count_write_sch1",
    };

    memset(ev, 0, sizeof(*ev));
    int rc = imc_resolve_set(pmu_dir, pair, 2, ev);
    ev->n_events = 2;
    if (rc == PERFEV_ALIAS_ABSENT) {
        memset(ev, 0, sizeof(*ev));
        rc = imc_resolve_set(pmu_dir, sch, 4, ev);
        ev->n_events = 4;
    }
    if (rc == PERFEV_ALIAS_ABSENT) {
        /* A CAS alias of a scheme not known here: do not guess. */
        if (imc_has_cas_alias(pmu_dir)) return -1;
        /* Kernels without the aliases: the original Skylake-SP encoding,
         * CAS_COUNT.RD = event 0x04 umask 0x03, .WR = umask 0x0c. It
         * equals the kernel aliases on SNB-EP through Skylake-SP only;
         * Ice Lake-SP uses umask 0x0f/0x30 and DDR5 parts other events. */
        memset(ev, 0, sizeof(*ev));
        ev->ev[0].config[0] = 0x04ULL | (0x03ULL << 8);
        ev->ev[1].config[0] = 0x04ULL | (0x0cULL << 8);
        ev->n_events        = 2;
        ev->source          = PERFEV_IMC_FIXED_SKX;
        ev->bytes_per_count = PERFEV_IMC_LINE_BYTES;
        return 0;
    }
    if (rc != PERFEV_ALIAS_OK) return -1;

    /* The mbw backend sums the counts of all events before scaling, so
     * every event must have the same bytes per count. */
    double b0 = 0.0;
    for (int i = 0; i < ev->n_events; i++) {
        double b = ev->ev[i].bytes_per_count > 0.0
                       ? ev->ev[i].bytes_per_count
                       : PERFEV_IMC_LINE_BYTES;
        if (i == 0)
            b0 = b;
        else if (fabs(b - b0) > 1e-9 * b0)
            return -1;
    }
    ev->source          = PERFEV_IMC_SYSFS_ALIAS;
    ev->bytes_per_count = b0;
    return 0;
}

/* Every uncore_imc* PMU except the free-running pseudo PMUs, each event
 * on every CPU of the PMU's cpumask (one per socket or die), as
 * open_pmus_by_prefix() does; the events (2, or 4 with per-sub-channel
 * aliases) and their configs come from perfev_imc_events() per PMU. */
int perfev_open_uncore_imc_intel(int **fds_out,
                                 struct perfev_imc_encoding *enc)
{
    struct perfev_imc_encoding local;
    if (!enc) enc = &local;
    memset(enc, 0, sizeof(*enc));
    enc->source = PERFEV_IMC_SYSFS_ALIAS;
    *fds_out = NULL;

    DIR *d = opendir("/sys/devices");
    if (!d) return -1;

    int  cap = 16;
    int *fds = malloc(sizeof(int) * (size_t)cap);
    if (!fds) { closedir(d); return -1; }
    int n = 0, bad = 0;

    struct dirent *e;
    while (!bad && (e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "uncore_imc", 10) != 0 ||
            strstr(e->d_name, "free_running"))
            continue;
        int t = pmu_type(e->d_name);
        if (t < 0) continue;

        char dir[300];
        struct perfev_imc_events ev;
        snprintf(dir, sizeof(dir), "/sys/devices/%s", e->d_name);
        if (perfev_imc_events(dir, &ev) != 0 ||
            (enc->bytes_per_count > 0.0 &&
             fabs(enc->bytes_per_count - ev.bytes_per_count) >
                 1e-9 * ev.bytes_per_count)) {
            snprintf(enc->bad_pmu, sizeof(enc->bad_pmu), "%.63s", e->d_name);
            bad = 1;
            break;
        }
        enc->bytes_per_count = ev.bytes_per_count;
        if (ev.source == PERFEV_IMC_FIXED_SKX)
            enc->source = PERFEV_IMC_FIXED_SKX;

        int cpus[64];
        int n_cpus = pmu_cpus(e->d_name, cpus, 64);
        for (int i = 0; i < ev.n_events * n_cpus; i++) {
            int fd = perfev_open_uncore_cfg((uint32_t)t,
                                            ev.ev[i % ev.n_events].config,
                                            cpus[i / ev.n_events]);
            if (fd < 0) continue;
            if (n == cap) {
                cap *= 2;
                int *nfds = realloc(fds, sizeof(int) * (size_t)cap);
                if (!nfds) { close(fd); break; }
                fds = nfds;
            }
            fds[n++] = fd;
        }
    }
    closedir(d);
    if (bad) {
        for (int i = 0; i < n; i++) close(fds[i]);
        free(fds);
        errno = EINVAL;
        return -1;
    }
    if (n == 0) {
        free(fds);
        return -1;
    }
    *fds_out = fds;
    return n;
}

int perfev_open_amd_df(int **fds_out)
{
    /* AMD Data Fabric Zen2+: event 0x07, umask 0x38 = DRAM read+write data. */
    uint64_t configs[1] = {
        0x07ULL | (0x38ULL << 8)
    };
    return open_pmus_by_prefix("amd_df", configs, 1, fds_out);
}

int perfev_open_arm_cmn(int **fds_out)
{
    /* ARM CMN HN-F: event 0x4 (rdata) is a stable proxy for memory traffic.
     * Real-world deployments may want to override this per-SoC. */
    uint64_t configs[1] = { 0x04ULL };
    return open_pmus_by_prefix("arm_cmn", configs, 1, fds_out);
}

void perfev_close(int fd)
{
    if (fd >= 0) close(fd);
}

/* Parse a kernel CPU list ("0-3,8,10-11\n"); stores up to max ids and
 * returns how many the list names, or -1 when it is malformed. */
static int parse_cpulist(const char *list, int *cpus, int max)
{
    const char *p = list;
    int n = 0;
    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\n') p++;
        if (!*p) break;
        if (!isdigit((unsigned char)*p)) return -1;
        char *end;
        long a = strtol(p, &end, 10), b = a;
        if (*end == '-') {
            if (!isdigit((unsigned char)end[1])) return -1;
            b = strtol(end + 1, &end, 10);
        }
        if (b < a || a > (1 << 20) || b > (1 << 20)) return -1;
        for (long c = a; c <= b; c++, n++)
            if (n < max) cpus[n] = (int)c;
        p = end;
        if (*p == ',') p++;
        else if (*p && *p != ' ' && *p != '\t' && *p != '\n') return -1;
    }
    return n;
}

int perfev_online_cpus(int **cpus_out)
{
    if (!cpus_out) return -1;
    *cpus_out = NULL;
    char buf[4096];
    int n = -1;
    FILE *f = fopen("/sys/devices/system/cpu/online", "r");
    if (f) {
        if (fgets(buf, sizeof(buf), f)) n = parse_cpulist(buf, NULL, 0);
        fclose(f);
    }
    int *cpus;
    if (n > 0) {
        cpus = malloc(sizeof(int) * (size_t)n);
        if (!cpus) return -1;
        (void)parse_cpulist(buf, cpus, n);
    } else {
        long c = sysconf(_SC_NPROCESSORS_ONLN);
        n = c > 0 ? (int)c : 1;
        cpus = malloc(sizeof(int) * (size_t)n);
        if (!cpus) return -1;
        for (int i = 0; i < n; i++) cpus[i] = i;
    }
    *cpus_out = cpus;
    return n;
}

static int cmp_pid(const void *a, const void *b)
{
    pid_t x = *(const pid_t *)a, y = *(const pid_t *)b;
    return (x > y) - (x < y);
}

int perfev_target_threads(const pid_t *pids, int n_pids, pid_t **tids_out)
{
    if (!tids_out) return -1;
    *tids_out = NULL;
    if (!pids || n_pids <= 0) return -1;
    size_t cap = 64, n = 0;
    pid_t *tids = malloc(cap * sizeof(*tids));
    if (!tids) return -1;
    for (int i = 0; i < n_pids;) {
        size_t got = (size_t)procutil_read_proc_tasks(pids[i], tids + n, cap - n);
        if (got < cap - n) {
            n += got;
            i++;
            continue;
        }
        /* Full: grow, and read this process again. */
        pid_t *p = realloc(tids, 2 * cap * sizeof(*tids));
        if (!p) { free(tids); return -1; }
        tids = p;
        cap *= 2;
    }

    /* --pids may name two threads of one process: count each once. */
    qsort(tids, n, sizeof(*tids), cmp_pid);
    size_t kept = 0;
    for (size_t i = 0; i < n; i++)
        if (kept == 0 || tids[i] != tids[kept - 1]) tids[kept++] = tids[i];
    if (kept == 0) { free(tids); return -1; }
    *tids_out = tids;
    return (int)kept;
}
