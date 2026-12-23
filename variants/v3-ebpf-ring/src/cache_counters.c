/*
 * cache_counters.c: the perf events behind llcmr and membw_est (port of intp
 * 0.11.0, D34).
 */
#include "cache_counters.h"

#include <bpf/libbpf.h>
#include <errno.h>
#include <linux/perf_event.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

static int perf_open(struct perf_event_attr *attr, int cpu, int cgroup_fd)
{
    /* In cgroup mode the counter only accrues while a task of that cgroup is
     * on-CPU; otherwise it is system-wide (pid -1). */
    return (int)syscall(__NR_perf_event_open, attr,
                        (pid_t)(cgroup_fd >= 0 ? cgroup_fd : -1), cpu, -1,
                        cgroup_fd >= 0 ? PERF_FLAG_PID_CGROUP : 0UL);
}

/* Each event takes two descriptors, its own and that of its link: four per CPU,
 * and the usual soft limit is 1024. */
static void raise_fd_limit(void)
{
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < rl.rlim_max) {
        rl.rlim_cur = rl.rlim_max;
        (void)setrlimit(RLIMIT_NOFILE, &rl);
    }
}

/* The numbers of the online CPUs, which have gaps when one is offline. */
static int online_cpus(int **out)
{
    int n = 0, a, b;
    FILE *f = fopen("/sys/devices/system/cpu/online", "r");
    *out = NULL;
    while (f && fscanf(f, "%d", &a) == 1 && a >= 0) {
        int c = fgetc(f);
        b = a;
        if (c == '-') {
            if (fscanf(f, "%d", &b) != 1 || b < a) break;
            c = fgetc(f);
        }
        int *v = realloc(*out, (size_t)(n + b - a + 1) * sizeof(*v));
        if (!v) break;
        *out = v;
        while (a <= b) v[n++] = a++;
        if (c != ',') {
            fclose(f);
            return n;
        }
    }
    if (f) fclose(f);
    free(*out);
    *out = NULL;
    return -1;
}

/* The architectural events are those of the last level on Intel, but of the L2
 * on AMD and of the L1 on ARM (D39). */
static int arch_events_are_of_the_llc(void)
{
    char line[256];
    int  intel = 0;
    FILE *f = fopen("/proc/cpuinfo", "r");
    while (f && !intel && fgets(line, sizeof(line), f) && line[0] != '\n')
        intel = strstr(line, "GenuineIntel") != NULL;
    if (f) fclose(f);
    return intel;
}

static int open_events(cache_counters_t *c, struct bpf_program *prog,
                       unsigned long cache_result, const int *cpus, int n_cpus,
                       int cgroup_fd, int flags)
{
    const int   verbose = flags & CACHE_COUNTERS_VERBOSE;
    const int   miss    = cache_result == PERF_COUNT_HW_CACHE_RESULT_MISS;
    const char *what    = miss ? "misses" : "references";

    struct perf_event_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.type   = PERF_TYPE_HW_CACHE;
    attr.size   = sizeof(attr);
    attr.config = (PERF_COUNT_HW_CACHE_LL)
                | (PERF_COUNT_HW_CACHE_OP_READ << 8)
                | (cache_result << 16);
    /* sample_period 1000 so even ~1k LLC events/sec trigger at least one BPF
     * invocation per interval. The kernel-side increment scales by
     * sample_period so the absolute count stays correct. */
    attr.sample_period = 1000;
    /* wakeup_events is NOT set in v3.2 and v3.3 (D11, 2026-06-11): the attached
     * BPF program handles every overflow and the counts live in the counter
     * maps -- nothing ever consumes this perf fd, so per-overflow wakeups are
     * pure waste (~6.7k ctxsw/s on a hybrid client CPU, 6.84x on the
     * amplification gate; invisible on the Sapphire Rapids testbed). Metric
     * values are unchanged: the handler still runs per overflow, scaled by the
     * period. */
    attr.wakeup_events = flags & CACHE_COUNTERS_WAKEUP ? 1 : 0;
    attr.disabled      = 0;

    /* vm-guest fallback (C25/P5): the model-specific LL-read events are <not
     * supported> under a KVM vPMU even with pmu=on, while the ARCHITECTURAL
     * PERF_COUNT_HW_CACHE_REFERENCES/_MISSES are virtualized (and match the W4
     * ground-truth). Probe the LL event on one CPU; if it cannot open, switch
     * all CPUs to the architectural event (raise sample_period: it is much
     * higher rate, and the BPF side scales by the period so counts stay
     * correct). bare/host keeps the LL events -- the probe succeeds there. */
    if (flags & CACHE_COUNTERS_ARCH && arch_events_are_of_the_llc()) {
        int probe = perf_open(&attr, cpus[0], cgroup_fd);
        if (probe >= 0) {
            close(probe);
        } else {
            attr.type   = PERF_TYPE_HARDWARE;
            attr.config = miss ? PERF_COUNT_HW_CACHE_MISSES
                               : PERF_COUNT_HW_CACHE_REFERENCES;
            attr.sample_period = 100000;
            if (verbose)
                fprintf(stderr, "warn: HW_CACHE LL perf unsupported (vPMU?); "
                        "using architectural cache %s\n", what);
        }
    }

    int opened = 0;
    for (int i = 0; i < n_cpus; i++) {
        int fd = perf_open(&attr, cpus[i], cgroup_fd);
        if (fd < 0 && errno == ENODEV) continue;    /* offline since the list was read */
        struct bpf_link *link = fd >= 0 ? bpf_program__attach_perf_event(prog, fd)
                                        : NULL;
        if (!link) {
            if (verbose)
                fprintf(stderr, "warn: cannot %s cache %s on cpu %d: %s\n",
                        fd < 0 ? "count" : "attach to", what, cpus[i],
                        strerror(errno));
            if (fd >= 0) close(fd);
            return -1;
        }
        c->links[c->n++] = link;
        opened++;
    }
    return opened > 0 ? 0 : -1;
}

int cache_counters_open(cache_counters_t *c, struct bpf_program *refs,
                        struct bpf_program *misses, int cgroup_fd, int flags)
{
    int *cpus, n = online_cpus(&cpus);
    raise_fd_limit();
    c->n     = 0;
    c->links = n > 0 ? calloc(2 * (size_t)n, sizeof(struct bpf_link *)) : NULL;
    int ok = c->links &&
        open_events(c, refs, PERF_COUNT_HW_CACHE_RESULT_ACCESS, cpus, n,
                    cgroup_fd, flags) == 0 &&
        open_events(c, misses, PERF_COUNT_HW_CACHE_RESULT_MISS, cpus, n,
                    cgroup_fd, flags) == 0;
    free(cpus);
    if (!ok) cache_counters_close(c);
    return ok ? 0 : -1;
}

void cache_counters_close(cache_counters_t *c)
{
    /* Destroying a link closes its perf event. The programs used to close the
     * number once more, and by then it may be another file. */
    for (int i = 0; i < c->n; i++) bpf_link__destroy(c->links[i]);
    free(c->links);
    c->links = NULL;
    c->n     = 0;
}
