/*
 * test-counters.c -- which perf events the backends open, and what they do
 * when one cannot be opened or read.
 *
 * This file stands in for the kernel: it defines syscall(), ioctl() and read()
 * for the events, so it needs neither a PMU nor permission. The /proc and /sys
 * files come from sandbox.h. Ported from the fixes of intp 0.11.0 (D34).
 */

#include "backend.h"
#include "clock.h"
#include "detect.h"
#include "perfev.h"
#include "sandbox.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/perf_event.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#define ASSERT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr,                                             \
                    "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                   \
        }                                                               \
    } while (0)

/* ---- the kernel side --------------------------------------------------- */

#define MAX_FD 4096

static struct {
    int      open;          /* this descriptor is one of our events */
    int      misses;        /* else references or loads */
    pid_t    pid;
    int      cpu;
    uint64_t value;
} ev[MAX_FD];

/* The events that llcmr and membw_est use for misses; the others are the
 * references, or loads. */
static int is_miss(const struct perf_event_attr *a)
{
    switch (a->type) {
    case PERF_TYPE_HW_CACHE:
        return (int)(a->config >> 16) == PERF_COUNT_HW_CACHE_RESULT_MISS;
    case PERF_TYPE_RAW:         /* Intel, AMD, ARM: raw_table in llcmr.c */
        return a->config == 0x412E || a->config == 0x06 || a->config == 0x37;
    default:
        return a->config == PERF_COUNT_HW_CACHE_MISSES;
    }
}

static int   n_opened;                       /* events opened so far */
static int (*refuse)(pid_t pid, int cpu);    /* errno for an event, or 0 */
static int   read_fails_on_cpu = -1;
static uid_t euid;

uid_t geteuid(void) { return euid; }

long syscall(long number, ...)
{
    if (number != __NR_perf_event_open) { errno = ENOSYS; return -1; }
    va_list ap;
    va_start(ap, number);
    const struct perf_event_attr *a = va_arg(ap, struct perf_event_attr *);
    pid_t pid = va_arg(ap, pid_t);
    int   cpu = va_arg(ap, int);
    va_end(ap);

    int err = refuse ? refuse(pid, cpu) : 0;
    if (err) { errno = err; return -1; }
    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fd >= MAX_FD) { errno = EMFILE; return -1; }
    ev[fd].open   = 1;
    ev[fd].misses = is_miss(a);
    ev[fd].pid    = pid;
    ev[fd].cpu    = cpu;
    ev[fd].value  = 1000000;
    n_opened++;
    return fd;
}

int ioctl(int fd, unsigned long request, ...)
{
    (void)request;
    if (fd >= 0 && fd < MAX_FD && ev[fd].open) return 0;
    errno = ENOTTY;
    return -1;
}

int close(int fd)
{
    static int (*next)(int);
    if (!next) *(void **)&next = dlsym(RTLD_NEXT, "close");
    if (fd >= 0 && fd < MAX_FD) ev[fd].open = 0;
    return next(fd);
}

ssize_t read(int fd, void *buf, size_t n)
{
    static ssize_t (*next)(int, void *, size_t);
    if (!next) *(void **)&next = dlsym(RTLD_NEXT, "read");
    if (fd < 0 || fd >= MAX_FD || !ev[fd].open) return next(fd, buf, n);
    if (ev[fd].cpu >= 0 && ev[fd].cpu == read_fails_on_cpu) return 0;
    uint64_t r[3] = { ev[fd].value, 1, 1 };
    if (n > sizeof(r)) n = sizeof(r);
    memcpy(buf, r, n);
    return (ssize_t)n;
}

static int n_open(void)
{
    int n = 0;
    for (int i = 0; i < MAX_FD; i++) n += ev[i].open;
    return n;
}

static int on_cpu(int cpu)
{
    int n = 0;
    for (int i = 0; i < MAX_FD; i++) n += ev[i].open && ev[i].cpu == cpu;
    return n;
}

/* Each open event of `pid` (0 = any) and `cpu` (-1 = any) counts. */
static void count(pid_t pid, int cpu, uint64_t loads, uint64_t misses)
{
    for (int i = 0; i < MAX_FD; i++)
        if (ev[i].open && (!pid || ev[i].pid == pid) && (cpu < 0 || ev[i].cpu == cpu))
            ev[i].value += ev[i].misses ? misses : loads;
}

/* ---- threads that were running before the profiler ---------------------- */

#define N_THREADS 70                /* more than the first allocation holds */

static pthread_barrier_t started;
static pid_t tids[N_THREADS];
static pid_t gone;

static void *worker(void *arg)
{
    *(pid_t *)arg = gettid();
    pthread_barrier_wait(&started);
    for (;;) pause();
    return NULL;
}

static int start_threads(void)
{
    pthread_barrier_init(&started, NULL, N_THREADS + 1);
    for (int i = 0; i < N_THREADS; i++) {
        pthread_t th;
        if (pthread_create(&th, NULL, worker, &tids[i]) != 0) return -1;
    }
    pthread_barrier_wait(&started);
    return 0;
}

static int thread_ended(pid_t pid, int cpu)
{
    (void)cpu;
    return pid > 0 && pid == gone ? ESRCH : 0;
}

static int out_of_files(pid_t pid, int cpu)
{
    (void)pid; (void)cpu;
    return n_open() >= 20 ? EMFILE : 0;
}

static int cpu3_offline(pid_t pid, int cpu)
{
    (void)pid;
    return cpu == 3 ? ENODEV : 0;
}

static int cpu3_out_of_files(pid_t pid, int cpu)
{
    (void)pid;
    return cpu == 3 ? EMFILE : 0;
}

/* One sample, 1 s after the last one; NAN when it is unavailable. */
static double sample(metric_t *m)
{
    metric_sample_t s;
    clock_sec += 1;
    metric_read(m, &s);
    return s.status == METRIC_STATUS_UNAVAILABLE ? NAN : s.value;
}

static metric_t *start(metric_t *m, const char *id)
{
    if (metric_force_backend(m, id) != 0 || metric_init(m) != 0) return NULL;
    return strcmp(m->active->backend_id, id) == 0 ? m : NULL;
}

static int test_target_threads(void)
{
    pid_t *all;
    ASSERT(start_threads() == 0);
    pid_t pids[3] = { getpid(), tids[3], getpid() };
    ASSERT(perfev_target_threads(pids, 3, &all) == N_THREADS + 1);
    for (int i = 1; i <= N_THREADS; i++) ASSERT(all[i - 1] < all[i]);
    free(all);
    pids[0] = 0x7ffffff0;
    ASSERT(perfev_target_threads(pids, 1, &all) == -1 && all == NULL);
    ASSERT(perfev_target_threads(pids, 0, &all) == -1);

    /* PID 0 is the caller, not the thread that a cgroup lists as 0. */
    int loads, misses;
    n_opened = 0;
    errno = 0;
    ASSERT(perfev_open_llc_cache(0, -1, &loads, &misses) == -1);
    ASSERT(errno == EINVAL && n_opened == 0);
    return 0;
}

/* A process whose main thread only waits: its workers have the misses. */
static int check_process(const char *llcmr_backend)
{
    metric_t *mr = start(metric_llcmr(), llcmr_backend);
    ASSERT(mr != NULL);
    ASSERT(n_open() == 2 * (N_THREADS + 1));
    count(tids[5], -1, 1000, 250);
    count(tids[69], -1, 1000, 250);
    ASSERT(fabs(sample(mr) - 25.0) < 0.01);
    metric_cleanup(mr);
    ASSERT(n_open() == 0);

    metric_t *bw = start(metric_membw_est(), "perf_hwcache");
    ASSERT(bw != NULL);
    ASSERT(n_open() == N_THREADS + 1);
    count(tids[5], -1, 0, 1000000);
    ASSERT(fabs(sample(bw) - 64.0) < 0.01);         /* MB/s */
    metric_cleanup(bw);

    /* A thread that ended since the list was read is left out. */
    gone   = tids[7];
    refuse = thread_ended;
    ASSERT(start(mr, llcmr_backend) != NULL);
    ASSERT(n_open() == 2 * N_THREADS);
    count(0, -1, 100, 10);
    ASSERT(fabs(sample(mr) - 10.0) < 0.01);
    metric_cleanup(mr);
    ASSERT(start(bw, "perf_hwcache") != NULL && n_open() == N_THREADS);
    metric_cleanup(bw);

    /* Part of the threads is not the target: no counter, no value. */
    refuse = out_of_files;
    ASSERT(start(mr, llcmr_backend) == NULL);
    ASSERT(n_open() == 0 && isnan(sample(mr)));
    ASSERT(start(bw, "perf_hwcache") == NULL);
    ASSERT(n_open() == 0 && isnan(sample(bw)));
    refuse = NULL;
    return 0;
}

static int test_process(void)
{
    ASSERT(start_threads() == 0);
    intp_target_t t = { .pids = { getpid() }, .n_pids = 1 };
    intp_target_set(&t);
    ASSERT(check_process("perf_hwcache") == 0);
    ASSERT(check_process("perf_raw") == 0);
    return 0;
}

/* Without root there is no counter per cgroup, but one per thread of it. */
static int test_cgroup_without_root(void)
{
    char ids[N_THREADS * 12] = "";
    ASSERT(start_threads() == 0);
    ASSERT(sandbox_file("/proc/sys/kernel/perf_event_paranoid", "1\n") == 0);
    sandbox_mkdir("/tmp/cg/leaf");
    for (int i = 0; i < N_THREADS; i++)
        snprintf(ids + strlen(ids), sizeof(ids) - strlen(ids), "%d\n", (int)tids[i]);
    snprintf(ids + strlen(ids), sizeof(ids) - strlen(ids), "%d\n", (int)getpid());
    sandbox_write("/tmp/cg/cgroup.threads", "");
    sandbox_write("/tmp/cg/leaf/cgroup.threads", ids);

    euid = 1000;
    intp_target_t t = { .pids = { getpid() }, .n_pids = 1, .cgroup_path = "/tmp/cg" };
    intp_target_set(&t);
    ASSERT(metric_force_backend(metric_llcmr(), "cgroup") == -1);
    ASSERT(check_process("perf_hwcache") == 0);

    /* The processes are in child cgroups, which --cgroup does not list. */
    t.n_pids = 0;
    intp_target_set(&t);
    ASSERT(check_process("perf_hwcache") == 0);

    /* A thread of another PID namespace is not this process. */
    sandbox_write("/tmp/cg/leaf/cgroup.threads", "0\n");
    ASSERT(start(metric_llcmr(), "perf_hwcache") == NULL);
    ASSERT(start(metric_membw_est(), "perf_hwcache") == NULL);
    return 0;
}

/* Online are the CPUs 0, 1 and 3. */
static int check_cpus(const char *llcmr_backend, const char *membw_backend)
{
    metric_t *mr = metric_llcmr(), *bw = metric_membw_est();
    ASSERT(start(mr, llcmr_backend) != NULL);
    ASSERT(n_open() == 6 && !on_cpu(2));
    count(0, 3, 1000, 250);
    ASSERT(fabs(sample(mr) - 25.0) < 0.01);

    /* A counter that cannot be read is left out, not taken as 0. */
    read_fails_on_cpu = 3;
    count(0, 0, 1000, 500);
    ASSERT(fabs(sample(mr) - 50.0) < 0.01);
    read_fails_on_cpu = -1;
    metric_cleanup(mr);
    ASSERT(start(bw, membw_backend) != NULL);
    ASSERT(n_open() == 3 && !on_cpu(2));
    count(0, 3, 0, 1000000);
    ASSERT(fabs(sample(bw) - 64.0) < 0.01);         /* MB/s */
    metric_cleanup(bw);

    refuse = cpu3_offline;                  /* since the list was read */
    ASSERT(start(mr, llcmr_backend) != NULL && n_open() == 4);
    metric_cleanup(mr);
    ASSERT(start(bw, membw_backend) != NULL && n_open() == 2);
    metric_cleanup(bw);

    refuse = cpu3_out_of_files;
    ASSERT(start(mr, llcmr_backend) == NULL && n_open() == 0);
    ASSERT(start(bw, membw_backend) == NULL && n_open() == 0);
    refuse = NULL;
    return 0;
}

static int test_every_online_cpu(void)
{
    ASSERT(sandbox_file("/sys/devices/system/cpu/online", "0-1,3\n") == 0);
    intp_target_t t = { .n_pids = 0 };
    intp_target_set(&t);
    ASSERT(check_cpus("perf_hwcache", "perf_hwcache") == 0);

    sandbox_mkdir("/tmp/cg");
    t.cgroup_path = "/tmp/cg";
    intp_target_set(&t);
    ASSERT(check_cpus("cgroup", "membw_cgroup") == 0);
    return 0;
}

/* The uncore counters are one sum: with one missing it would fall. */
static int test_uncore_read(void)
{
    ASSERT(sandbox_dir("/sys/devices") == 0);
    sandbox_mkdir("/sys/devices/uncore_imc_0/events");
    sandbox_mkdir("/sys/devices/uncore_imc_0/format");
    sandbox_write("/sys/devices/uncore_imc_0/type", "20\n");
    sandbox_write("/sys/devices/uncore_imc_0/cpumask", "0,8\n");
    ASSERT(sandbox_file("/proc/cpuinfo", "vendor_id\t: GenuineIntel\n") == 0);
    intp_target_t t = { .mem_bw_max_bps_override = 64000000 };
    intp_target_set(&t);
    metric_t *bw = start(metric_mbw(), "perf_uncore_imc");
    ASSERT(bw != NULL && n_open() == 4);
    count(0, 8, 250000, 250000);
    ASSERT(fabs(sample(bw) - 50.0) < 0.01);
    read_fails_on_cpu = 0;
    ASSERT(isnan(sample(bw)));
    read_fails_on_cpu = -1;
    ASSERT(fabs(sample(bw)) < 0.01);
    return 0;
}

int main(void)
{
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        { "threads of a process", test_target_threads },
        { "process target", test_process },
        { "every online CPU", test_every_online_cpu },
        { "uncore counters", test_uncore_read },
        { "cgroup target without root", test_cgroup_without_root },
    };
    int n = (int)(sizeof(cases) / sizeof(cases[0])), skipped = 0;
    for (int i = 0; i < n; i++) {
        int rc = sandbox_run(cases[i].fn);
        if (rc == SANDBOX_SKIP) {
            skipped++;
        } else if (rc != 0) {
            fprintf(stderr, "FAIL test-counters: %s\n", cases[i].name);
            return 1;
        }
    }
    if (skipped)
        printf("test-counters: SKIP %d of %d cases (no unprivileged namespaces)\n",
               skipped, n);
    else
        printf("test-counters: OK (%d cases)\n", n);
    return 0;
}
