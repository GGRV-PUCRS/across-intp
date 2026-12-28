/*
 * perfev.c -- perf_event_open wrappers and uncore PMU helpers.
 *
 * Uncore PMUs require root, CAP_PERFMON or perf_event_paranoid <= -1. The
 * wrappers fail with the kernel's errno on permission denial; backends
 * translate EACCES into a clear "needs paranoid<=-1" message in their probe().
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

#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/types.h>

#include <linux/capability.h>
#include <linux/perf_event.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "procutil.h"

#ifndef CAP_PERFMON
#define CAP_PERFMON 38 /* Linux 5.8 */
#endif

bool perfev_privileged(void)
{
    struct __user_cap_header_struct h = {
        .version = _LINUX_CAPABILITY_VERSION_3,
    };
    struct __user_cap_data_struct d[_LINUX_CAPABILITY_U32S_3] = {{0}};

    if (syscall(__NR_capget, &h, d) != 0) return geteuid() == 0;
    return (d[CAP_TO_INDEX(CAP_SYS_ADMIN)].effective &
            CAP_TO_MASK(CAP_SYS_ADMIN)) ||
           (d[CAP_TO_INDEX(CAP_PERFMON)].effective & CAP_TO_MASK(CAP_PERFMON));
}

static long sys_perf_event_open(struct perf_event_attr *attr, pid_t pid,
                                int cpu, int group_fd, unsigned long flags)
{
    return syscall(__NR_perf_event_open, attr, pid, cpu, group_fd, flags);
}

int perfev_open(uint32_t type, uint64_t config, pid_t pid, int cpu)
{
    struct perf_event_attr attr;

    /* A cgroup lists a thread of another PID namespace as 0. For the
     * kernel 0 is the caller, so IntP would measure itself. */
    if (pid == 0) {
        errno = EINVAL;
        return -1;
    }
    memset(&attr, 0, sizeof(attr));
    attr.type = type;
    attr.size = sizeof(attr);
    attr.config = config;
    /* Those of a CPU are on from the start. One that is switched on later can
     * stay off while another program counts a cgroup on that CPU (D48). */
    attr.disabled = pid != -1;
    attr.exclude_hv = 1;
    attr.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED |
                       PERF_FORMAT_TOTAL_TIME_RUNNING;
    if (pid > 0) attr.inherit = 1;

    int fd = (int)sys_perf_event_open(&attr, pid, cpu, -1, 0);

    if (fd < 0) return -1;
    if (ioctl(fd, PERF_EVENT_IOC_RESET, 0) < 0 ||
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
    attr.type = type;
    attr.size = sizeof(attr);
    attr.config = config[0];
    attr.config1 = config[1];
    attr.config2 = config[2];
    attr.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED |
                       PERF_FORMAT_TOTAL_TIME_RUNNING;
    /* exclude_hv omitted -- uncore PMUs return EINVAL if set */

    int fd = (int)sys_perf_event_open(&attr, -1, cpu, -1, 0);

    if (fd < 0) return -1;
    if (ioctl(fd, PERF_EVENT_IOC_RESET, 0) < 0 ||
        ioctl(fd, PERF_EVENT_IOC_ENABLE, 0) < 0) {
        int saved = errno;

        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

int perfev_set_alloc(struct perfev_set *s, int n)
{
    memset(s, 0, sizeof(*s));
    s->v = n > 0 ? calloc((size_t)n, sizeof(*s->v)) : NULL;
    s->n = s->v ? n : 0;
    for (int i = 0; i < s->n; i++) s->v[i].fd = s->v[i].clock_fd = -1;
    return s->v ? 0 : -1;
}

void perfev_set_free(struct perfev_set *s)
{
    int saved = errno;

    for (int i = 0; i < s->n; i++) {
        perfev_close(s->v[i].fd);
        if (!s->other_clocks) perfev_close(s->v[i].clock_fd);
    }
    free(s->v);
    free(s->online);
    memset(s, 0, sizeof(*s));
    errno = saved;
}

static double seconds(clockid_t clock)
{
    struct timespec t;

    clock_gettime(clock, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static struct perfev_time time_now(void)
{
    return (struct perfev_time){.mono = seconds(CLOCK_MONOTONIC),
                                .raw = seconds(CLOCK_MONOTONIC_RAW)};
}

/* How long it was, at least, by the clock of the counters: that is the raw one
 * or, where the TSC is not stable, CLOCK_MONOTONIC. */
static double passed(struct perfev_time from, struct perfev_time to)
{
    double mono = to.mono - from.mono, raw = to.raw - from.raw;

    return mono < raw ? mono : raw;
}

static double since(uint64_t now, uint64_t base)
{
    return now > base ? (double)(now - base) : 0.0;
}

/* The three words are those of the read_format that every event here has. */
static bool read_count(int fd, struct perfev_count *c)
{
    return read(fd, c, sizeof(*c)) == (ssize_t)sizeof(*c);
}

/* The CPU time of the cgroup, and how much of it the counters did not see since
 * they were opened. They never see the end of a process and the switch from
 * one to the next: a tenth may be that. */
static struct perfev_cpu cgroup_cpu(const struct perfev_set *s)
{
    struct perfev_cpu cpu = {.used = -1.0, .missed = INFINITY};
    unsigned long long usec;
    double seen = 0.0;

    if (procutil_cgroup_cpu_usec(s->cgroup, &usec) != 0) return cpu;
    cpu.used = (double)usec / 1e6;
    for (int i = 0; i < s->n; i++)
        seen += since(s->v[i].now.enabled, s->v[i].base.enabled) / 1e9;
    if (s->cpu_base.used >= 0.0)
        cpu.missed = s->cpu_base.missed - seen +
                     0.9 * (cpu.used - s->cpu_base.used);
    if (cpu.missed < 0.0) cpu.missed = 0.0;
    return cpu;
}

/* t: the time, which goes on. */
static bool read_counter(struct perfev_counter *c, struct perfev_time *t)
{
    struct perfev_count clock = {0};

    if (c->fd < 0) return true;
    c->now_from = *t;
    if (!read_count(c->fd, &c->now) ||
        (c->clock_fd >= 0 && !read_count(c->clock_fd, &clock)))
        return false;
    if (clock.enabled > c->now.enabled) c->now.enabled = clock.enabled;
    c->now_at = *t = time_now();
    c->stood = passed(c->base_at, c->now_from) -
               since(c->now.enabled, c->base.enabled) / 1e9;
    return true;
}

/* with: the other set of a pair, or NULL. The two counters of a thread or a
 * CPU are read one right after the other. */
static int read_counters(struct perfev_set *s, struct perfev_set *with)
{
    struct perfev_time t = time_now();
    bool all = true;

    for (int i = 0; i < s->n; i++) {
        all &= read_counter(&s->v[i], &t);
        if (with) all &= read_counter(&with->v[i], &t);
    }
    if (!all) return -1;
    if (s->cgroup) s->cpu_now = cgroup_cpu(s);
    if (with && with->cgroup) with->cpu_now = cgroup_cpu(with);
    return 0;
}

static void start(struct perfev_set *s)
{
    if (s->cpu_now.used >= 0.0) s->cpu_now.missed = 0.0;
    perfev_set_advance(s);
}

int perfev_set_start(struct perfev_set *s)
{
    if (read_counters(s, NULL) != 0) return -1;
    start(s);
    return 0;
}

int perfev_pair_start(struct perfev_set *loads, struct perfev_set *misses)
{
    if (read_counters(loads, misses) != 0) return -1;
    start(loads);
    start(misses);
    return 0;
}

void perfev_set_advance(struct perfev_set *s)
{
    for (int i = 0; i < s->n; i++) {
        s->v[i].base = s->v[i].now;
        s->v[i].base_from = s->v[i].now_from;
        s->v[i].base_at = s->v[i].now_at;
        s->v[i].stood = 0.0;
    }
    s->cpu_base = s->cpu_now;
}

/* clocks: count the time (ns) of the cgroup on the CPU of each counter, or
 * NULL. */
static int add_up(const struct perfev_set *s, const struct perfev_set *clocks,
                  double interval, double *events)
{
    double sum = 0.0, untimed = 0.0;
    double enabled = 0.0, running = 0.0, counted = 0.0;

    for (int i = 0; i < s->n; i++) {
        const struct perfev_counter *c = &s->v[i];
        double took = c->now_from.raw - c->base_from.raw;
        double scale = interval > 0.0 && took > 0.0 ? interval / took : 1.0;
        double n = scale * since(c->now.value, c->base.value);
        double on = scale * since(c->now.enabled, c->base.enabled);
        double ran = scale * since(c->now.running, c->base.running);
        bool timed = on > 0.0;

        /* Since Linux 6.12, the counter of a cgroup on a CPU that is
         * busy with it counts at once, but its times stand still until
         * a task of another cgroup runs there. They can then start with
         * the time since the boot of the machine. */
        if (clocks) {
            const struct perfev_counter *k = &clocks->v[i];

            on = scale * since(k->now.value, k->base.value);
            timed = on > 0.0 && (ran > 0.0 || n <= 0.0) &&
                    ran <= 1.01 * on + 1e7;
        }
        if (!timed) {
            untimed += n;
            continue;
        }
        enabled += on;
        running += ran;
        if (ran <= 0.0) continue;
        counted += on;
        sum += n * (ran < on ? on / ran : 1.0);
    }
    if (counted <= 0.0 && enabled > 0.0) return -1;
    if (counted > 0.0) sum *= enabled / counted;
    *events = sum + untimed * (running < enabled ? enabled / running : 1.0);
    return 0;
}

int perfev_set_read(struct perfev_set *s, double interval, double *events)
{
    return read_counters(s, NULL) != 0 ? -1
                                       : add_up(s, NULL, interval, events);
}

int perfev_clocked_read(struct perfev_set *clocks, struct perfev_set *s,
                        double interval, double *events)
{
    return read_counters(clocks, s) != 0 ? -1
                                         : add_up(s, clocks, interval, events);
}

int perfev_pair_read(struct perfev_set *loads, struct perfev_set *misses,
                     double *n_loads, double *n_misses)
{
    if (read_counters(loads, misses) != 0 ||
        add_up(loads, NULL, 0, n_loads) != 0)
        return -1;
    return add_up(misses, NULL, 0, n_misses);
}

/* The CPUs that are online, as the kernel lists them, or NULL. The caller
 * frees it. */
static char *online_list(void)
{
    char buf[4096], *list = NULL;
    FILE *f = procutil_open("/sys/devices/system/cpu/online");

    if (!f) return NULL;
    if (fgets(buf, sizeof(buf), f)) list = strdup(buf);
    fclose(f);
    return list;
}

/* How long the machine has been suspended since its boot, sec. */
static double slept_sec(void)
{
    double awake = seconds(CLOCK_MONOTONIC);

    return seconds(CLOCK_BOOTTIME) - awake;
}

static void watch_cpus(struct perfev_set *s, bool steady, const char *online)
{
    s->per_cpu = true;
    s->steady = steady;
    s->online = online ? strdup(online) : NULL;
    s->slept = slept_sec();
}

void perfev_set_watch_cpus(struct perfev_set *s, bool steady)
{
    char *online = online_list();

    watch_cpus(s, steady, online);
    free(online);
}

/* Whether the times of a counter go on, by a second reading. */
static bool goes_on(const struct perfev_counter *c)
{
    struct perfev_count later;

    return read_count(c->fd, &later) && later.enabled > c->now.enabled;
}

static bool cpus_changed(const struct perfev_set *s)
{
    char *online = online_list();
    bool other = online && s->online && strcmp(online, s->online) != 0;

    free(online);
    /* IntP may be held up between the two clocks. */
    if (other || slept_sec() - s->slept > 0.1) return true;
    /* A CPU can be back before the next sample. It takes some
     * milliseconds to go and to come, and the clocks of the kernel do not
     * run at quite the same rate. Its counters stand still from then on.
     * Those of a CPU that is there can fall behind too, but go on: while any
     * program counts a cgroup, the kernel stops their times for a moment at
     * each change from one cgroup to another. Those of the memory controllers
     * also go on when the kernel moves them to another CPU, and miss what the
     * memory does until then, for some 10 ms. */
    for (int i = 0; s->steady && i < s->n; i++) {
        const struct perfev_counter *c = &s->v[i];

        if (c->fd >= 0 &&
            (c->now.value < c->base.value || /* it was set to 0 */
             (c->stood > 0.002 + 0.002 * passed(c->base_at, c->now_at) &&
              (s->stops_count || !goes_on(c)))))
            return true;
    }
    return false;
}

/* sec: the kernel brings the CPU time of a cgroup up to date at each tick. */
#define MISSED_ENOUGH 0.02

bool perfev_set_outdated(const struct perfev_set *s)
{
    pid_t *tids;

    if (s->per_cpu) return cpus_changed(s);
    if (!s->cgroup || s->n == 0 || s->cpu_now.missed <= MISSED_ENOUGH)
        return false;
    for (int i = 0; i < s->n; i++)
        if (s->v[i].fd >= 0 && !procutil_has_ended(s->v[i].tid)) return false;

    int n = procutil_read_all_cgroup_threads(s->cgroup, &tids);

    free(tids);
    return n > 0;
}

int perfev_open_llc_cache(pid_t pid, int cpu, int *fd_loads, int *fd_misses)
{
    if (!fd_loads || !fd_misses) return -1;
    *fd_loads = -1;
    *fd_misses = -1;
    /* A system-wide event counts one CPU: the caller opens one pair per online
     * CPU. */
    if (pid == -1 && cpu < 0) {
        errno = EINVAL;
        return -1;
    }

    uint64_t loads_cfg = (uint64_t)PERF_COUNT_HW_CACHE_LL |
                         ((uint64_t)PERF_COUNT_HW_CACHE_OP_READ << 8) |
                         ((uint64_t)PERF_COUNT_HW_CACHE_RESULT_ACCESS << 16);
    uint64_t miss_cfg = (uint64_t)PERF_COUNT_HW_CACHE_LL |
                        ((uint64_t)PERF_COUNT_HW_CACHE_OP_READ << 8) |
                        ((uint64_t)PERF_COUNT_HW_CACHE_RESULT_MISS << 16);

    *fd_loads = perfev_open(PERF_TYPE_HW_CACHE, loads_cfg, pid, cpu);
    if (*fd_loads >= 0) {
        *fd_misses = perfev_open(PERF_TYPE_HW_CACHE, miss_cfg, pid, cpu);
        if (*fd_misses >= 0) return 0;
        close(*fd_loads);
        *fd_loads = -1;
    }
    /* Fallback: the model-specific LL-read events
     * (LLC-loads/LLC-load-misses) are <not supported> under a KVM vPMU even
     * with pmu=on, whereas the ARCHITECTURAL
     * PERF_COUNT_HW_CACHE_REFERENCES/_MISSES ARE virtualized and count --
     * and they match the W4 ground-truth's cache-references/misses. On an
     * Intel host the LL events succeed, so there this fallback engages only
     * in the vm-guest (directional llcmr, same event family as the GT). On
     * AMD and ARM hosts it counts a lower cache level. */
    *fd_loads = perfev_open(PERF_TYPE_HARDWARE,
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
    return PERFEV_LLC_ARCH;
}

/* Open a perf event in cgroup mode: counts events for tasks in <cgroup_fd>
 * while they run on <cpu>. cgroup mode requires a specific CPU (not -1), so
 * the caller opens one per online CPU and sums the deltas. */
static int perfev_open_cgroup_one(uint32_t type, uint64_t config, int cgroup_fd,
                                  int cpu)
{
    struct perf_event_attr attr;

    memset(&attr, 0, sizeof(attr));
    attr.type = type;
    attr.size = sizeof(attr);
    attr.config = config;
    attr.disabled = 1;
    attr.exclude_hv = 1;
    attr.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED |
                       PERF_FORMAT_TOTAL_TIME_RUNNING;
    /* cgroup mode: the pid argument carries the cgroup fd, the flag selects
     * cgroup scope. No inherit -- the cgroup itself defines the task set. */
    int fd = (int)sys_perf_event_open(&attr, cgroup_fd, cpu, -1,
                                      PERF_FLAG_PID_CGROUP);

    if (fd < 0) return -1;
    if (ioctl(fd, PERF_EVENT_IOC_RESET, 0) < 0 ||
        ioctl(fd, PERF_EVENT_IOC_ENABLE, 0) < 0) {
        int saved = errno;

        close(fd);
        errno = saved;
        return -1;
    }
    return fd;
}

int perfev_open_llc_cache_cgroup(int cgroup_fd, int cpu, int *fd_loads,
                                 int *fd_misses)
{
    if (!fd_loads || !fd_misses) return -1;
    *fd_loads = -1;
    *fd_misses = -1;

    uint64_t loads_cfg = (uint64_t)PERF_COUNT_HW_CACHE_LL |
                         ((uint64_t)PERF_COUNT_HW_CACHE_OP_READ << 8) |
                         ((uint64_t)PERF_COUNT_HW_CACHE_RESULT_ACCESS << 16);
    uint64_t miss_cfg = (uint64_t)PERF_COUNT_HW_CACHE_LL |
                        ((uint64_t)PERF_COUNT_HW_CACHE_OP_READ << 8) |
                        ((uint64_t)PERF_COUNT_HW_CACHE_RESULT_MISS << 16);

    *fd_loads = perfev_open_cgroup_one(PERF_TYPE_HW_CACHE, loads_cfg, cgroup_fd,
                                       cpu);
    if (*fd_loads >= 0) {
        *fd_misses = perfev_open_cgroup_one(PERF_TYPE_HW_CACHE, miss_cfg,
                                            cgroup_fd, cpu);
        if (*fd_misses >= 0) return 0;
        close(*fd_loads);
        *fd_loads = -1;
    }
    /* Guest-only fallback to ARCHITECTURAL cache-references/misses: the
     * LL-read events are <not supported> under a KVM vPMU; the
     * architectural events are virtualized and match the W4 GT. bare/host
     * keeps the LL events (they succeed there). Same rationale as
     * perfev_open_llc_cache(). */
    *fd_loads = perfev_open_cgroup_one(PERF_TYPE_HARDWARE,
                                       (uint64_t)PERF_COUNT_HW_CACHE_REFERENCES,
                                       cgroup_fd, cpu);
    if (*fd_loads < 0) return -1;
    *fd_misses = perfev_open_cgroup_one(PERF_TYPE_HARDWARE,
                                        (uint64_t)PERF_COUNT_HW_CACHE_MISSES,
                                        cgroup_fd, cpu);
    if (*fd_misses < 0) {
        int saved = errno;

        close(*fd_loads);
        *fd_loads = -1;
        errno = saved;
        return -1;
    }
    return PERFEV_LLC_ARCH;
}

int perfev_open_llc_misses_cgroup(int cgroup_fd, int cpu, int *fd_clock,
                                  int *fd_misses)
{
    int loads = -1;
    int family = perfev_open_llc_cache_cgroup(cgroup_fd, cpu, &loads,
                                              fd_misses);

    *fd_clock = -1;
    if (family < 0) return -1;
    perfev_close(loads);
    *fd_clock = perfev_open_cgroup_one(PERF_TYPE_SOFTWARE,
                                       PERF_COUNT_SW_CPU_CLOCK, cgroup_fd, cpu);
    if (*fd_clock < 0) {
        int saved = errno;

        close(*fd_misses);
        *fd_misses = -1;
        errno = saved;
        return -1;
    }
    return family;
}

/* Highest CPU id accepted in a CPU list; the kernel's NR_CPUS limit is
 * far below it. */
#define PERFEV_MAX_CPU_ID (1 << 20)

int perfev_parse_cpulist(const char *list, int *cpus, int max)
{
    if (!list || max < 0 || (max > 0 && !cpus)) return -1;

    const char *p = list;
    int n = 0;

    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\n') p++;
        if (!*p) break;
        if (!isdigit((unsigned char)*p)) return -1;

        char *end;
        long a = strtol(p, &end, 10);
        long b = a;

        if (*end == '-') {
            if (!isdigit((unsigned char)end[1])) return -1;
            b = strtol(end + 1, &end, 10);
        }
        if (a > PERFEV_MAX_CPU_ID || b > PERFEV_MAX_CPU_ID || b < a ||
            b - a + 1 > (long)(INT_MAX - n))
            return -1;
        for (long c = a; c <= b && n + (c - a) < max; c++)
            cpus[n + (c - a)] = (int)c;
        n += (int)(b - a + 1);

        p = end;
        if (*p == ',') {
            if (!isdigit((unsigned char)p[1])) return -1;
            p++;
        } else if (*p && *p != ' ' && *p != '\t' && *p != '\n') {
            return -1;
        }
    }
    return n;
}

/* The CPUs of a kernel list, or as many as there are when it is unknown. */
static int listed_cpus(const char *online, int **cpus_out)
{
    int n = online ? perfev_parse_cpulist(online, NULL, 0) : -1;
    int *cpus;

    if (n > 0) {
        cpus = malloc(sizeof(int) * (size_t)n);
        if (!cpus) return -1;
        (void)perfev_parse_cpulist(online, cpus, n);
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

int perfev_online_cpus(int **cpus_out)
{
    if (!cpus_out) return -1;
    *cpus_out = NULL;

    char *online = online_list();
    int n = listed_cpus(online, cpus_out);

    free(online);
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
        int got = procutil_read_proc_tasks(pids[i], tids + n, cap - n);

        if (got < 0) {
            free(tids);
            return -1;
        }
        if ((size_t)got < cap - n) {
            n += (size_t)got;
            i++;
            continue;
        }
        /* Full: grow, and read this process again. */
        pid_t *p = realloc(tids, 2 * cap * sizeof(*tids));

        if (!p) {
            free(tids);
            return -1;
        }
        tids = p;
        cap *= 2;
    }

    /* --pids may name two threads of one process: count each once. */
    qsort(tids, n, sizeof(*tids), cmp_pid);

    size_t kept = 0;

    for (size_t i = 0; i < n; i++)
        if (kept == 0 || tids[i] != tids[kept - 1]) tids[kept++] = tids[i];
    if (kept == 0) {
        free(tids);
        errno = ESRCH;
        return -1;
    }
    *tids_out = tids;
    return (int)kept;
}

/* When a child of a thread ends while its counter waits for a turn on the PMU,
 * the kernel leaves out how long it had been waiting, so that the counter
 * seems to have had more turns than it did (perf_event_exit_event(), at least
 * from Linux 5.15 to 7.3). An event of the kernel's own never waits: this one
 * counts nothing, but has the right time.
 *
 * The clocks are the first to go without when there are too many threads for
 * the descriptors that IntP may have. */
static void open_clocks(struct perfev_set *loads, struct perfev_set *misses)
{
    struct perfev_set *own = loads ? loads : misses;
    long max = sysconf(_SC_OPEN_MAX);
    static bool told;
    /* With them, llcmr and membw_est take five for each thread. */
    int why = max > 0 && own->n > max / 8 ? EMFILE : 0;

    for (int i = 0; i < own->n && !why; i++) {
        struct perfev_counter *c = &own->v[i];

        if (c->fd < 0) continue;
        c->clock_fd = perfev_open(PERF_TYPE_SOFTWARE, PERF_COUNT_SW_DUMMY,
                                  c->tid, -1);
        if (c->clock_fd < 0 &&
            (errno == EMFILE || errno == ENFILE || errno == ENOMEM))
            why = errno;
    }
    if (why) {
        for (int i = 0; i < own->n; i++) {
            perfev_close(own->v[i].clock_fd);
            own->v[i].clock_fd = -1;
        }
        if (!told)
            fprintf(stderr,
                    "warning: %s: llcmr and membw_est can be too low "
                    "when other profilers use the PMU while "
                    "processes of the target end\n",
                    why == ENOMEM ? strerror(why)
                                  : "too few file descriptors "
                                    "(ulimit -n)");
        told = true;
    }
    if (own == misses) return;
    misses->other_clocks = true;
    for (int i = 0; i < own->n; i++) misses->v[i].clock_fd = own->v[i].clock_fd;
}

/* A pair in each of the n places: the threads of tids or, without them, pid on
 * each of cpus. */
static int open_pairs(const pid_t *tids, pid_t pid, const int *cpus, int n,
                      perfev_open_fn open_pair, struct perfev_set *loads,
                      struct perfev_set *misses)
{
    int opened = 0, family = PERFEV_LLC_LL;
    int bad = perfev_set_alloc(misses, n);

    if (loads) bad |= perfev_set_alloc(loads, n);
    if (bad) goto fail;
    for (int i = 0; i < n; i++) {
        int fd_loads, fd_misses;
        int rc = open_pair(tids ? tids[i] : pid, tids ? -1 : cpus[i], &fd_loads,
                           &fd_misses);

        if (rc < 0) {
            if (errno == (tids ? ESRCH : ENODEV)) continue;
            goto fail;
        }
        if (loads)
            loads->v[i].fd = fd_loads;
        else
            perfev_close(fd_loads);
        misses->v[i].fd = fd_misses;
        if (tids) {
            misses->v[i].tid = tids[i];
            if (loads) loads->v[i].tid = tids[i];
        }
        if (rc == PERFEV_LLC_ARCH) family = PERFEV_LLC_ARCH;
        opened++;
    }
    if (tids && opened > 0) open_clocks(loads, misses);
    if (opened > 0) return family;
fail:
    if (loads) perfev_set_free(loads);
    perfev_set_free(misses);
    return -1;
}

int perfev_open_cpus(pid_t pid, perfev_open_fn open_pair,
                     struct perfev_set *loads, struct perfev_set *misses)
{
    char *online = online_list();
    int *cpus = NULL;
    int n = listed_cpus(online, &cpus);
    int rc = n > 0 ? open_pairs(NULL, pid, cpus, n, open_pair, loads, misses)
                   : -1;

    if (rc >= 0) {
        if (loads) watch_cpus(loads, pid < 0, online);
        watch_cpus(misses, pid < 0, online);
    }
    free(cpus);
    free(online);
    return rc;
}

static int target_threads(const pid_t *pids, int n_pids,
                          const char *cgroup_path, pid_t **tids)
{
    return cgroup_path ? procutil_read_all_cgroup_threads(cgroup_path, tids)
                       : perfev_target_threads(pids, n_pids, tids);
}

#define OPEN_TRIES 8

int perfev_open_target(const pid_t *pids, int n_pids, const char *cgroup_path,
                       perfev_open_fn open_pair, struct perfev_set *loads,
                       struct perfev_set *misses)
{
    if (!cgroup_path && n_pids <= 0)
        return perfev_open_cpus(-1, open_pair, loads, misses);

    for (int tries = 1;; tries++) {
        pid_t *tids, *later, one;
        int n = target_threads(pids, n_pids, cgroup_path, &tids);
        int rc = -1;

        if (n > 0)
            rc = open_pairs(tids, 0, NULL, n, open_pair, loads, misses);
        else if (n == 0)
            errno = ESRCH;
        if (rc < 0) {
            free(tids);
            return -1;
        }

        /* The pair of a thread counts the threads that it starts from
         * now on. Nothing counts one that it started before, after
         * the list was read, and nothing tells the two apart. */
        int m = target_threads(pids, n_pids, cgroup_path, &later);
        bool born = m > 0 && procutil_ids_missing(tids, (size_t)n, later,
                                                  (size_t)m, &one, 1) > 0;

        free(later);
        free(tids);
        if (loads) loads->cgroup = cgroup_path;
        misses->cgroup = cgroup_path;
        if (!born) return rc;
        if (tries == OPEN_TRIES) {
            static bool told;

            if (!told)
                fprintf(stderr, "warning: the target kept starting "
                                "threads while IntP opened their "
                                "counters; llcmr and membw_est can "
                                "leave some of them out\n");
            told = true;
            return rc;
        }
        if (loads) perfev_set_free(loads);
        perfev_set_free(misses);
        nanosleep(&(struct timespec){.tv_nsec = 1000000L << tries}, NULL);
    }
}

/* Every PMU of the kernel. In /sys/devices itself, those with a parent device
 * are missing, such as arm_cmn since Linux 6.10. */
#define PMU_DIR "/sys/bus/event_source/devices"

/* Read <pmu>/type as an integer (perf event type for that PMU). */
static int pmu_type(const char *pmu_dir)
{
    char path[sizeof(PMU_DIR) + 272]; /* + a 255-byte name + "/type" */

    snprintf(path, sizeof(path), PMU_DIR "/%s/type", pmu_dir);

    FILE *f = procutil_open(path);

    if (!f) return -1;

    int t = -1;

    if (fscanf(f, "%d", &t) != 1) t = -1;
    fclose(f);
    return t;
}

/* The CPUs in <pmu>/cpumask, one per socket or die for uncore PMUs. Returns how
 * many there are, or -1 with errno. */
static int pmu_cpus(const char *pmu_dir, int *cpus, int max)
{
    char path[sizeof(PMU_DIR) + 272]; /* + a 255-byte name + "/cpumask" */
    char list[1024];

    snprintf(path, sizeof(path), PMU_DIR "/%s/cpumask", pmu_dir);
    if (procutil_read_file(path, list, sizeof(list)) < 0) return -1;

    int n = perfev_parse_cpulist(list, cpus, max);

    errno = n > max ? E2BIG : EINVAL;
    return n > 0 && n <= max ? n : -1;
}

/* The counters of the memory controllers, all of them or none: without one the
 * bandwidth would be too low. */
struct uncore_fds {
    int *v;
    int n, cap;
    int err; /* why one of them is missing */
};

static void uncore_add(struct uncore_fds *l, int fd)
{
    if (fd >= 0 && l->n == l->cap) {
        int cap = l->cap ? 2 * l->cap : 16;
        int *v = realloc(l->v, (size_t)cap * sizeof(*v));

        if (v) {
            l->v = v;
            l->cap = cap;
        }
    }
    if (fd >= 0 && l->n < l->cap) {
        l->v[l->n++] = fd;
        return;
    }
    l->err = errno ? errno : EIO;
    perfev_close(fd);
}

/* Returns how many there are, or -1 with errno. */
static int uncore_give(struct uncore_fds *l, int **fds_out)
{
    *fds_out = l->v;
    if (l->err == 0 && l->n > 0) return l->n;
    for (int i = 0; i < l->n; i++) close(l->v[i]);
    free(l->v);
    *fds_out = NULL;
    errno = l->err ? l->err : ENOENT;
    return -1;
}

/* Open the n events of the PMU `name` on every CPU of its cpumask: an uncore
 * PMU opened on CPU 0 alone counts the first socket only. */
static void uncore_open(struct uncore_fds *l, const char *name,
                        const struct perfev_alias *ev, int n)
{
    int cpus[64];
    int n_cpus = pmu_cpus(name, cpus, 64);

    if (n_cpus < 0) uncore_add(l, -1);

    int t = pmu_type(name);

    for (int i = 0; l->err == 0 && i < n * n_cpus; i++)
        uncore_add(l, t < 0 ? -1
                            : perfev_open_uncore_cfg(
                                  (uint32_t)t, ev[i % n].config, cpus[i / n]));
}

/* ---- sysfs event aliases ------------------------------------------------ */

/* Read a small sysfs text file into buf with surrounding whitespace
 * stripped. Returns 0, or -1 with errno from fopen() (ENOENT when the
 * file is absent) or EINVAL when it is empty or does not fit. */
static int read_sysfs_text(const char *path, char *buf, size_t len)
{
    FILE *f = procutil_open(path);

    if (!f) return -1;

    size_t n = fread(buf, 1, len - 1, f);
    int more = fgetc(f) != EOF;

    fclose(f);
    buf[n] = '\0';
    while (n > 0 && isspace((unsigned char)buf[n - 1])) buf[--n] = '\0';

    size_t lead = strspn(buf, " \t\n");

    if (lead) memmove(buf, buf + lead, n - lead + 1);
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

    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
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

    if (len == 0 ||
        strspn(s, base == 16 ? "0123456789abcdefABCDEF" : "0123456789") != len)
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
    if (len == 6 && strncmp(name, "config", 6) == 0) return 0;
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

    const char *p = colon + 1;
    unsigned int k = 0; /* next value bit to place */
    uint64_t bits = 0;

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
            if (k < 64 && ((value >> k) & 1)) bits |= 1ULL << b;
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
        double bytes;
    } units[] = {
        {"B", 1.0},      {"Bytes", 1.0},     {"bytes", 1.0},
        {"KiB", 1024.0}, {"MiB", 1048576.0}, {"GiB", 1073741824.0},
        {"kB", 1e3},     {"KB", 1e3},        {"MB", 1e6},
        {"GB", 1e9},
    };
    char path[512];
    char scale_s[64];
    char unit_s[32];

    if ((size_t)snprintf(path, sizeof(path), "%s/events/%s.scale", pmu_dir,
                         name) >= sizeof(path) ||
        read_sysfs_text(path, scale_s, sizeof(scale_s)) != 0)
        return 0.0;
    if ((size_t)snprintf(path, sizeof(path), "%s/events/%s.unit", pmu_dir,
                         name) >= sizeof(path) ||
        read_sysfs_text(path, unit_s, sizeof(unit_s)) != 0)
        return 0.0;

    char *end;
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
    if ((size_t)snprintf(path, sizeof(path), "%s/events/%s", pmu_dir, name) >=
        sizeof(path))
        return PERFEV_ALIAS_BAD;
    if (read_sysfs_text(path, text, sizeof(text)) != 0)
        return errno == ENOENT ? PERFEV_ALIAS_ABSENT : PERFEV_ALIAS_BAD;

    int n_terms = 0;
    char *save = NULL;

    for (char *tok = strtok_r(text, ",", &save); tok;
         tok = strtok_r(NULL, ",", &save)) {
        char *eq = strchr(tok, '=');
        uint64_t v = 1; /* a bare "field" term sets it to 1 */

        if (eq) {
            *eq = '\0';
            if (parse_term_value(trim(eq + 1), &v) != 0)
                return PERFEV_ALIAS_BAD;
        }

        char *field = trim(tok);
        size_t len = strlen(field);

        if (len == 0 || strspn(field, "abcdefghijklmnopqrstuvwxyz"
                                      "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                      "0123456789_") != len)
            return PERFEV_ALIAS_BAD;
        if ((size_t)snprintf(path, sizeof(path), "%s/format/%s", pmu_dir,
                             field) >= sizeof(path))
            return PERFEV_ALIAS_BAD;
        if (read_sysfs_text(path, spec, sizeof(spec)) == 0) {
            if (format_place(spec, v, out->config) != 0)
                return PERFEV_ALIAS_BAD;
        } else {
            /* perf's built-in raw terms config/config1/config2
             * set the whole word when the PMU has no format/
             * entry of that name. */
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
static int imc_resolve_set(const char *pmu_dir, const char *const *names, int n,
                           struct perfev_imc_events *ev)
{
    int ok = 0, absent = 0;

    for (int i = 0; i < n; i++) {
        int rc = perfev_resolve_alias(pmu_dir, names[i], &ev->ev[i]);

        if (rc == PERFEV_ALIAS_OK)
            ok++;
        else if (rc == PERFEV_ALIAS_ABSENT)
            absent++;
    }
    if (ok == n) return PERFEV_ALIAS_OK;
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

    DIR *d = procutil_opendir(path);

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
    static const char *const pair[] = {"cas_count_read", "cas_count_write"};
    /* Granite Rapids, Sierra Forest: one alias per direction and DDR5
     * sub-channel (event 0x05 for sch0, 0x06 for sch1). */
    static const char *const sch[] = {
        "cas_count_read_sch0",
        "cas_count_read_sch1",
        "cas_count_write_sch0",
        "cas_count_write_sch1",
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
        /* Kernels without the aliases: the Skylake-SP encoding,
         * CAS_COUNT.RD = event 0x04 umask 0x03, .WR = umask 0x0c. It equals
         * the kernel aliases on SNB-EP through Skylake-SP only; Ice Lake-SP
         * uses umask 0x0f/0x30 and DDR5 parts other events. */
        memset(ev, 0, sizeof(*ev));
        ev->ev[0].config[0] = 0x04ULL | (0x03ULL << 8);
        ev->ev[1].config[0] = 0x04ULL | (0x0cULL << 8);
        ev->n_events = 2;
        ev->source = PERFEV_IMC_FIXED_SKX;
        ev->bytes_per_count = PERFEV_IMC_LINE_BYTES;
        return 0;
    }
    if (rc != PERFEV_ALIAS_OK) return -1;

    /* The mbw backend sums the counts of all events before scaling,
     * so every event must have the same bytes per count. */
    double b0 = 0.0;

    for (int i = 0; i < ev->n_events; i++) {
        double b = ev->ev[i].bytes_per_count > 0.0 ? ev->ev[i].bytes_per_count
                                                   : PERFEV_IMC_LINE_BYTES;

        if (i == 0)
            b0 = b;
        else if (fabs(b - b0) > 1e-9 * b0)
            return -1;
    }
    ev->source = PERFEV_IMC_SYSFS_ALIAS;
    ev->bytes_per_count = b0;
    return 0;
}

/* Every uncore_imc* PMU except the free-running pseudo PMUs, each event
 * on every CPU of the PMU's cpumask (one per socket or die); the events (2,
 * or 4 with per-sub-channel aliases) and their configs come from
 * perfev_imc_events() per PMU. */
int perfev_open_uncore_imc_intel(int **fds_out, struct perfev_imc_encoding *enc)
{
    struct perfev_imc_encoding local;
    struct uncore_fds l = {0};

    if (!enc) enc = &local;
    memset(enc, 0, sizeof(*enc));
    enc->source = PERFEV_IMC_SYSFS_ALIAS;
    *fds_out = NULL;

    DIR *d = procutil_opendir(PMU_DIR);
    struct dirent *e;

    if (!d) return -1;
    while (l.err == 0 && (e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "uncore_imc", 10) != 0 ||
            strstr(e->d_name, "free_running"))
            continue;

        char dir[sizeof(PMU_DIR) + 272];
        struct perfev_imc_events ev;

        snprintf(dir, sizeof(dir), PMU_DIR "/%s", e->d_name);
        if (perfev_imc_events(dir, &ev) != 0 ||
            (enc->bytes_per_count > 0.0 &&
             fabs(enc->bytes_per_count - ev.bytes_per_count) >
                 1e-9 * ev.bytes_per_count)) {
            snprintf(enc->bad_pmu, sizeof(enc->bad_pmu), "%.63s", e->d_name);
            l.err = EINVAL;
            break;
        }
        enc->bytes_per_count = ev.bytes_per_count;
        if (ev.source == PERFEV_IMC_FIXED_SKX)
            enc->source = PERFEV_IMC_FIXED_SKX;
        uncore_open(&l, e->d_name, ev.ev, ev.n_events);
    }
    closedir(d);
    return uncore_give(&l, fds_out);
}

void perfev_amd_df_events(struct perfev_alias ev[PERFEV_AMD_DF_EVENTS])
{
    memset(ev, 0, PERFEV_AMD_DF_EVENTS * sizeof(*ev));
    for (uint64_t i = 0; i < PERFEV_AMD_DF_EVENTS; i++) {
        uint64_t event = 0x07 | i << 6;

        /* Bits 8 to 11 of an event are the bits 32 to 35. */
        ev[i].config[0] = (event & 0xff) | (event >> 8) << 32;
        ev[i].config[0] |= 0x38 << 8; /* umask */
    }
}

/* The PMU has four counters, so the events take turns. */
int perfev_open_amd_df(int **fds_out)
{
    struct perfev_alias ev[PERFEV_AMD_DF_EVENTS];
    struct uncore_fds l = {0};

    perfev_amd_df_events(ev);
    uncore_open(&l, "amd_df", ev, PERFEV_AMD_DF_EVENTS);
    return uncore_give(&l, fds_out);
}

int perfev_arm_cmn_event(const char *pmu_dir, struct perfev_alias *ev)
{
    return perfev_resolve_alias(pmu_dir, "hnf_mc_reqs", ev) == PERFEV_ALIAS_OK
               ? 0
               : -1;
}

int perfev_open_arm_cmn(int **fds_out)
{
    struct uncore_fds l = {0};
    DIR *d = procutil_opendir(PMU_DIR);
    struct dirent *e;

    if (!d) return -1;
    while (l.err == 0 && (e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "arm_cmn", 7) != 0) continue;

        char dir[sizeof(PMU_DIR) + 272];
        struct perfev_alias ev;

        snprintf(dir, sizeof(dir), PMU_DIR "/%s", e->d_name);
        if (perfev_arm_cmn_event(dir, &ev) != 0) l.err = ENOENT;
        uncore_open(&l, e->d_name, &ev, 1);
    }
    closedir(d);
    return uncore_give(&l, fds_out);
}

void perfev_close(int fd)
{
    if (fd >= 0) close(fd);
}
