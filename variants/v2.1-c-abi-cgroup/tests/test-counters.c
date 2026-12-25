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
#include <sys/utsname.h>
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
    int      clock;         /* it counts nothing: perfev.c has its time */
    int      misses;        /* else references or loads */
    pid_t    pid;
    int      cpu;
    uint64_t config;
    uint64_t value, enabled, running;
} ev[MAX_FD];

/* The events that llcmr and membw_est use for misses; the others are the
 * references, or loads. */
static int is_miss(const struct perf_event_attr *a)
{
    switch (a->type) {
    case PERF_TYPE_HW_CACHE:
        return (int)(a->config >> 16) == PERF_COUNT_HW_CACHE_RESULT_MISS;
    case PERF_TYPE_RAW:         /* RAW_MISSES in llcmr.c */
        return a->config == 0x412E;
    default:
        return a->config == PERF_COUNT_HW_CACHE_MISSES;
    }
}

static int   n_opened;                       /* events opened so far */
static int (*refuse)(pid_t pid, int cpu);    /* errno for an event, or 0 */
static int   read_fails_on_cpu = -1;
static int   no_ll_events;                   /* the kernel has none for the CPU */
static double share = 1;                     /* of the time that events count */
static double behind;                        /* s, that the times of the events
                                              * lose in each one, but go on */
static const char *kernel;                   /* that uname() names, or NULL */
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

    int err = no_ll_events && a->type == PERF_TYPE_HW_CACHE ? ENOENT
              : refuse ? refuse(pid, cpu) : 0;
    if (err) { errno = err; return -1; }
    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fd >= MAX_FD) { errno = EMFILE; return -1; }
    ev[fd].open   = 1;
    ev[fd].clock  = a->type == PERF_TYPE_SOFTWARE;
    ev[fd].misses = is_miss(a);
    ev[fd].pid    = pid;
    ev[fd].cpu    = cpu;
    ev[fd].config = a->config;
    ev[fd].value  = 1000000;
    ev[fd].enabled = ev[fd].running = 1000;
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

int uname(struct utsname *u)
{
    static int (*next)(struct utsname *);
    if (!next) *(void **)&next = dlsym(RTLD_NEXT, "uname");
    int rc = next(u);
    if (rc == 0 && kernel) snprintf(u->release, sizeof(u->release), "%s", kernel);
    return rc;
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
    if (behind) { ev[fd].enabled += 1000; ev[fd].running += 1000; }
    uint64_t r[3] = { ev[fd].value, ev[fd].enabled, ev[fd].running };
    if (n > sizeof(r)) n = sizeof(r);
    memcpy(buf, r, n);
    return (ssize_t)n;
}

static int n_open(void)
{
    int n = 0;
    for (int i = 0; i < MAX_FD; i++) n += ev[i].open && !ev[i].clock;
    return n;
}

static int n_clocks(void)
{
    int n = 0;
    for (int i = 0; i < MAX_FD; i++) n += ev[i].open && ev[i].clock;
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

static int with_config(uint64_t config)
{
    int n = 0;
    for (int i = 0; i < MAX_FD; i++) n += ev[i].open && ev[i].config == config;
    return n;
}

/* One second goes by. */
static void pass(void)
{
    clock_sec += 1;
    for (int i = 0; i < MAX_FD; i++) {
        ev[i].enabled += (uint64_t)((1 - behind) * 1e9);
        ev[i].running += (uint64_t)((1 - behind) * share * 1e9);
    }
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

static int cpu8_out_of_files(pid_t pid, int cpu)
{
    (void)pid;
    return cpu == 8 ? EMFILE : 0;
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
    pass();
    metric_read(m, &s);
    return s.status == METRIC_STATUS_UNAVAILABLE ? NAN : s.value;
}

static metric_t *start(metric_t *m, const char *id)
{
    if (metric_force_backend(m, id) != 0 || metric_init(m) != 0) return NULL;
    return strcmp(m->active->backend_id, id) == 0 ? m : NULL;
}

/* Whether the profiler has a note about `m` with `backend` when it starts. On
 * stderr is the only place where a reader of the TSV can see it. */
static int notes(metric_t *m, const char *backend, const char *what)
{
    char  text[1024] = "", want[64];
    int   ok = start(m, backend) != NULL;
    FILE *f = fmemopen(text, sizeof(text), "w");
    if (!f) return 0;
    intp_print_caveats(f, &m, 1, NULL, 0);
    fclose(f);
    metric_cleanup(m);
    snprintf(want, sizeof(want), "note: %s: %s", m->metric_name, what);
    return ok && strstr(text, want) != NULL;
}

#define A_GUESS    "100 % is a guess"
#define LOWER      "not of the last-level cache"
#define GENERIC    "from the generic cache events"

/* Without it, a case has the CPU of the host where it runs, and what the
 * backends do depends on its vendor (D39). */
static int on_intel(void)
{
    return sandbox_file("/proc/cpuinfo", "vendor_id\t: GenuineIntel\n");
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
    ASSERT(n_clocks() == N_THREADS + 1);
    metric_cleanup(mr);
    ASSERT(n_open() == 0 && n_clocks() == 0);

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
    ASSERT(on_intel() == 0);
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
    ASSERT(on_intel() == 0);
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

    /* With a counter that cannot be read there is no value: the others are
     * not the target. The next sample has the time of both. */
    read_fails_on_cpu = 3;
    count(0, 0, 1000, 500);
    ASSERT(isnan(sample(mr)));
    read_fails_on_cpu = -1;
    ASSERT(fabs(sample(mr) - 50.0) < 0.01);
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
    ASSERT(on_intel() == 0);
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

/* A PMU of the kernel, with one event unless `event` is NULL. */
#define PMUS "/sys/bus/event_source/devices"
static void pmu(const char *name, const char *cpus, const char *event,
                const char *terms)
{
    char path[256];
    snprintf(path, sizeof(path), PMUS "/%s/events", name);
    sandbox_mkdir(path);
    snprintf(path, sizeof(path), PMUS "/%s/format", name);
    sandbox_mkdir(path);
    snprintf(path, sizeof(path), PMUS "/%s/type", name);
    sandbox_write(path, "20\n");
    snprintf(path, sizeof(path), PMUS "/%s/cpumask", name);
    sandbox_write(path, cpus);
    if (!event) return;
    snprintf(path, sizeof(path), PMUS "/%s/events/%s", name, event);
    sandbox_write(path, terms);
}

/* The kernel has it in /sys/devices too, where it was looked for before D39. */
static int also_in_devices(const char *name)
{
    char from[256], to[256];
    snprintf(from, sizeof(from), PMUS "/%s", name);
    snprintf(to, sizeof(to), "/sys/devices/%s", name);
    return sandbox_dir("/sys/devices") == 0 ? symlink(from, to) : -1;
}

static int amd_named(int family, int model, const char *name)
{
    char text[160];
    snprintf(text, sizeof(text),
             "vendor_id\t: AuthenticAMD\ncpu family\t: %d\nmodel\t\t: %d\n"
             "model name\t: AMD %s\n", family, model, name);
    return sandbox_file("/proc/cpuinfo", text);
}

static int amd(int family, int model)
{
    return amd_named(family, model, "EPYC 7702 64-Core Processor");
}

static int arm(void)
{
    return sandbox_file("/proc/cpuinfo", "CPU implementer\t: 0x41\n");
}

/* It is the memory of the whole host, so not of a process. */
static int refused_for_a_process(metric_t *bw, const char *id)
{
    intp_target_t t = { .pids = { getpid() }, .n_pids = 1,
                        .mem_bw_max_bps_override = 128000000 };
    intp_target_set(&t);
    return start(bw, id) == NULL && n_open() == 0;
}

/* The eight memory channels of each socket. This used to count the first one.
 * The events are dram_channel_data_controller_<i> of Linux, in
 * tools/perf/pmu-events/arch/x86/amdzen{1,2,3}/data-fabric.json, with
 * event=config:0-7,32-35,59-60 and umask=config:8-15. */
static int check_amd_memory(int family, int model)
{
    static const uint64_t want[] = {
        0x3807, 0x3847, 0x3887, 0x38c7,
        0x100003807, 0x100003847, 0x100003887, 0x1000038c7,
    };
    ASSERT(amd(family, model) == 0);
    ASSERT(sandbox_dir(PMUS) == 0);
    pmu("amd_df", "0,8\n", NULL, NULL);
    intp_target_t t = { .mem_bw_max_bps_override = 128000000 };
    intp_target_set(&t);

    metric_t *bw = start(metric_mbw(), "perf_amd_df");
    ASSERT(bw != NULL && n_open() == 16);
    for (int i = 0; i < 8; i++) ASSERT(with_config(want[i]) == 2);

    count(0, -1, 62500, 62500);
    ASSERT(fabs(sample(bw) - 50.0) < 0.01);

    /* The PMU has four counters, so each event is counted half of the time. */
    share = 0.5;
    count(0, -1, 31250, 31250);
    ASSERT(fabs(sample(bw) - 50.0) < 0.01);

    /* No turn in this sample: no value, and the next one has this time too. */
    share = 0;
    ASSERT(isnan(sample(bw)));
    share = 0.5;
    count(0, -1, 31250, 31250);
    ASSERT(fabs(sample(bw) - 50.0) < 0.01);
    share = 1;
    metric_cleanup(bw);
    ASSERT(n_open() == 0);

    /* Not a part of the memory. */
    refuse = cpu8_out_of_files;
    ASSERT(start(bw, "perf_amd_df") == NULL && n_open() == 0);
    refuse = NULL;
    ASSERT(refused_for_a_process(bw, "perf_amd_df"));

    /* More dies than there is room for: not the first ones only. */
    intp_target_set(&t);
    sandbox_write(PMUS "/amd_df/cpumask", "0-63\n");
    ASSERT(start(bw, "perf_amd_df") != NULL && n_open() == 512);
    metric_cleanup(bw);
    sandbox_write(PMUS "/amd_df/cpumask", "0-64\n");
    ASSERT(start(bw, "perf_amd_df") == NULL && n_open() == 0);
    return 0;
}

static int test_amd_rome(void)  { return check_amd_memory(0x17, 0x31); }
static int test_amd_milan(void) { return check_amd_memory(0x19, 0x01); }

/* From Zen 4 on these numbers are other events. */
static int test_amd_genoa(void)
{
    ASSERT(amd(0x19, 0x11) == 0);
    ASSERT(sandbox_dir(PMUS) == 0);
    pmu("amd_df", "0,8\n", NULL, NULL);
    ASSERT(also_in_devices("amd_df") == 0);
    intp_target_t t = { .mem_bw_max_bps_override = 128000000 };
    intp_target_set(&t);
    ASSERT(start(metric_mbw(), "perf_amd_df") == NULL && n_open() == 0);
    return 0;
}

/* The driver adds what the register of amd_df advanced, and a suspend sets the
 * register to 0: then the count falls. */
static int test_count_that_falls(void)
{
    ASSERT(amd(0x17, 0x31) == 0);
    ASSERT(sandbox_dir(PMUS) == 0);
    pmu("amd_df", "0,8\n", NULL, NULL);
    intp_target_t t = { .mem_bw_max_bps_override = 128000000 };
    intp_target_set(&t);
    metric_t *bw = start(metric_mbw(), "perf_amd_df");
    ASSERT(bw != NULL);
    count(0, -1, 62500, 62500);
    ASSERT(fabs(sample(bw) - 50.0) < 0.01);
    count(0, 8, (uint64_t)-500000, (uint64_t)-500000);
    ASSERT(isnan(sample(bw)));
    count(0, -1, 62500, 62500);
    ASSERT(fabs(sample(bw) - 50.0) < 0.01);
    metric_cleanup(bw);
    ASSERT(n_open() == 0);
    return 0;
}

/* Two sockets and no EDAC. */
static int two_sockets(void)
{
    if (sandbox_dir("/sys/devices") != 0) return -1;
    sandbox_mkdir("/sys/devices/system/cpu/cpu0/topology");
    sandbox_mkdir("/sys/devices/system/cpu/cpu1/topology");
    sandbox_write("/sys/devices/system/cpu/cpu0/topology/physical_package_id", "0\n");
    sandbox_write("/sys/devices/system/cpu/cpu1/topology/physical_package_id", "1\n");
    return detect_num_sockets() == 2 ? 0 : -1;
}

/* Without EDAC the channels are those of the DIMMs that dmidecode lists. */
static int fake_dmidecode(int dimms)
{
    char line[128];
    sandbox_mkdir("/tmp/bin");
    snprintf(line, sizeof(line), "#!/bin/sh\nfor i in $(seq 1 %d); do "
             "echo 'Size: 32 GB'; echo 'Configured Memory Speed: 3200 MT/s'; "
             "done\n", dimms);
    if (sandbox_write("/tmp/bin/dmidecode", line) != 0) return -1;
    setenv("PATH", "/tmp/bin:/usr/bin:/bin", 1);
    return chmod("/tmp/bin/dmidecode", 0755);
}

/* An EPYC with Zen to Zen 3 has eight channels, each with up to two DIMMs. */
static int test_amd_ceiling(void)
{
    const long channel = 3200L * 1000 * 1000 * 8;
    ASSERT(amd(0x17, 0x31) == 0);
    ASSERT(two_sockets() == 0 && sandbox_dir(PMUS) == 0);
    pmu("amd_df", "0,8\n", NULL, NULL);
    ASSERT(fake_dmidecode(16) == 0);
    ASSERT(detect_memory_bandwidth_max_bps() == 16 * channel);
    ASSERT(fake_dmidecode(32) == 0);
    ASSERT(detect_memory_bandwidth_max_bps() == 16 * channel);
    ASSERT(!notes(metric_mbw(), "perf_amd_df", A_GUESS));
    ASSERT(fake_dmidecode(0) == 0);
    ASSERT(notes(metric_mbw(), "perf_amd_df", A_GUESS));
    return 0;
}

/* A desktop has two, and most of the boards four slots. */
static int test_ryzen_ceiling(void)
{
    ASSERT(amd_named(0x17, 0x71, "Ryzen 7 3700X 8-Core Processor") == 0);
    ASSERT(sandbox_dir("/sys/devices") == 0 && sandbox_dir(PMUS) == 0);
    pmu("amd_df", "0\n", NULL, NULL);
    ASSERT(fake_dmidecode(4) == 0);
    ASSERT(detect_memory_bandwidth_max_bps() == 2 * 3200L * 1000 * 1000 * 8);
    ASSERT(!notes(metric_mbw(), "perf_amd_df", A_GUESS));
    return 0;
}

/* Nothing says how many channels an ARM host has. */
static int test_arm_ceiling(void)
{
    ASSERT(arm() == 0);
    ASSERT(two_sockets() == 0 && sandbox_dir(PMUS) == 0);
    pmu("arm_cmn_0", "0\n", "hnf_mc_reqs", "type=0x5,eventid=0xd\n");
    sandbox_write(PMUS "/arm_cmn_0/format/type", "config:0-15\n");
    sandbox_write(PMUS "/arm_cmn_0/format/eventid", "config:16-26\n");
    ASSERT(fake_dmidecode(16) == 0);
    ASSERT(notes(metric_mbw(), "perf_arm_cmn", A_GUESS));
    intp_target_t t = { .mem_bw_max_bps_override = 128000000 };
    intp_target_set(&t);
    ASSERT(!notes(metric_mbw(), "perf_arm_cmn", A_GUESS));
    return 0;
}

static int check_arm_memory(const char *event, const char *terms)
{
    ASSERT(arm() == 0);
    ASSERT(sandbox_dir(PMUS) == 0);
    pmu("arm_cmn_0", "0\n", event, terms);
    ASSERT(also_in_devices("arm_cmn_0") == 0);
    sandbox_write(PMUS "/arm_cmn_0/format/type", "config:0-15\n");
    sandbox_write(PMUS "/arm_cmn_0/format/eventid", "config:16-26\n");
    intp_target_t t = { .mem_bw_max_bps_override = 128000000 };
    intp_target_set(&t);
    metric_t *bw = start(metric_mbw(), "perf_arm_cmn");
    if (!bw) return n_open() == 0 ? 2 : 1;
    ASSERT(n_open() == 1 && with_config(0xd0005) == 1);
    count(0, -1, 1000000, 1000000);
    ASSERT(fabs(sample(bw) - 50.0) < 0.01);
    metric_cleanup(bw);
    ASSERT(refused_for_a_process(bw, "perf_arm_cmn"));
    return 0;
}

static int test_arm_memory(void)
{
    return check_arm_memory("hnf_mc_reqs", "type=0x5,eventid=0xd\n");
}

/* The mesh CMN-S3 has other events. */
static int test_arm_other_mesh(void)
{
    ASSERT(check_arm_memory("hns_mc_reqs_local_all", "type=0x200,eventid=0xd\n") == 2);
    return 0;
}

/* What the cache events are of: the status of llcmr by `backend`, or -1 when
 * it does not start. */
static int cache_status(const char *backend)
{
    metric_sample_t s;
    metric_t *mr = start(metric_llcmr(), backend);
    if (!mr) return n_open() == 0 ? -1 : -2;
    count(0, -1, 1000, 250);
    pass();
    metric_read(mr, &s);
    metric_cleanup(mr);
    return fabs(s.value - 25.0) < 0.01 ? (int)s.status : -2;
}

static int has_membw_est(const char *backend)
{
    metric_t *bw = start(metric_membw_est(), backend);
    if (bw) metric_cleanup(bw);
    return bw != NULL;
}

/* A core of AMD counts nothing beyond its L2. Linux has no last-level events
 * for Zen, and those of the L2 for older ones. */
static int test_amd_cache(void)
{
    ASSERT(amd(0x17, 0x31) == 0);
    sandbox_mkdir("/tmp/cg");
    for (no_ll_events = 0; no_ll_events < 2; no_ll_events++) {
        intp_target_t t = { .n_pids = 0 };
        intp_target_set(&t);
        ASSERT(cache_status("perf_hwcache") == METRIC_STATUS_DEGRADED);
        ASSERT(cache_status("perf_raw") == -1);
        ASSERT(!has_membw_est("perf_hwcache"));
        t.cgroup_path = "/tmp/cg";
        intp_target_set(&t);
        ASSERT(cache_status("cgroup") == METRIC_STATUS_DEGRADED);
        ASSERT(!has_membw_est("membw_cgroup"));
        ASSERT(notes(metric_llcmr(), "cgroup", LOWER));
        t.cgroup_path = NULL;
        intp_target_set(&t);
        ASSERT(notes(metric_llcmr(), "perf_hwcache", LOWER));
    }
    return 0;
}

/* On ARM the generic events are those of the L1. */
static int test_arm_cache(void)
{
    ASSERT(arm() == 0);
    sandbox_mkdir("/tmp/cg");
    for (no_ll_events = 0; no_ll_events < 2; no_ll_events++) {
        int status = no_ll_events ? METRIC_STATUS_DEGRADED : METRIC_STATUS_OK;
        intp_target_t t = { .n_pids = 0 };
        intp_target_set(&t);
        ASSERT(cache_status("perf_hwcache") == status);
        ASSERT(has_membw_est("perf_hwcache") == !no_ll_events);
        t.cgroup_path = "/tmp/cg";
        intp_target_set(&t);
        ASSERT(cache_status("cgroup") == status);
        ASSERT(has_membw_est("membw_cgroup") == !no_ll_events);
    }

    /* The kernel opens a raw event that an ARM CPU does not have, and it stays
     * 0: llcmr read 0. The first backend has those that the CPU has. */
    ASSERT(cache_status("perf_raw") == -1);
    return 0;
}

/* Those of a KVM guest on Intel are of the last level. */
static int test_intel_guest_cache(void)
{
    ASSERT(on_intel() == 0);
    intp_target_t t = { .n_pids = 0 };
    intp_target_set(&t);
    no_ll_events = 1;
    ASSERT(cache_status("perf_hwcache") == METRIC_STATUS_OK);
    ASSERT(has_membw_est("perf_hwcache"));
    ASSERT(!notes(metric_llcmr(), "perf_hwcache", LOWER));
    ASSERT(notes(metric_llcmr(), "perf_hwcache", GENERIC));
    no_ll_events = 0;
    ASSERT(!notes(metric_llcmr(), "perf_hwcache", GENERIC));
    ASSERT(notes(metric_llcmr(), "perf_raw", GENERIC));
    return 0;
}

/* Only Intel has last-level events under the generic names. A Hygon Dhyana, for
 * one, is a Zen. */
static int test_other_vendor_cache(void)
{
    ASSERT(sandbox_file("/proc/cpuinfo", "vendor_id\t: HygonGenuine\n") == 0);
    intp_target_t t = { .n_pids = 0 };
    intp_target_set(&t);
    no_ll_events = 1;
    ASSERT(cache_status("perf_hwcache") == METRIC_STATUS_DEGRADED);
    ASSERT(!has_membw_est("perf_hwcache"));
    return 0;
}

/* The uncore counters are one sum: with one missing it would fall. */
static int test_uncore_read(void)
{
    ASSERT(sandbox_dir(PMUS) == 0);
    pmu("uncore_imc_0", "0,8\n", NULL, NULL);
    ASSERT(on_intel() == 0);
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
    metric_cleanup(bw);
    refuse = cpu8_out_of_files;
    ASSERT(start(bw, "perf_uncore_imc") == NULL && n_open() == 0);
    refuse = NULL;
    ASSERT(refused_for_a_process(bw, "perf_uncore_imc"));
    return 0;
}

/* While any program counts a cgroup, the kernel stops the times of the counters
 * of a CPU at each change from one cgroup to another. Linux 6.2 to 6.6.1 does
 * not count the memory in the meantime: no value there, rather than one that is
 * too low (D48). */
static int check_behind(const char *release, int counts)
{
    kernel = release;
    ASSERT(sandbox_dir(PMUS) == 0);
    pmu("uncore_imc_0", "0,8\n", NULL, NULL);
    ASSERT(on_intel() == 0);
    intp_target_t t = { .mem_bw_max_bps_override = 64000000 };
    intp_target_set(&t);
    metric_t *bw = start(metric_mbw(), "perf_uncore_imc");
    ASSERT(bw != NULL && n_open() == 4);
    behind = 0.01;
    for (int i = 0; i < 2; i++) {
        count(0, 8, 250000, 250000);
        double v = sample(bw);
        ASSERT(counts ? fabs(v - 50.0) < 0.01 : isnan(v));
    }
    behind = 0;
    count(0, 8, 250000, 250000);
    ASSERT(fabs(sample(bw) - 50.0) < 0.01);
    metric_cleanup(bw);
    ASSERT(n_open() == 0);
    return 0;
}

static int test_behind(void)      { return check_behind("7.0.0-44-generic", 1); }
static int test_behind_6_5(void)  { return check_behind("6.5.0-45-generic", 0); }

int main(void)
{
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        { "threads of a process", test_target_threads },
        { "process target", test_process },
        { "every online CPU", test_every_online_cpu },
        { "uncore counters", test_uncore_read },
        { "uncore counters next to a cgroup counter", test_behind },
        { "the same on Linux 6.5", test_behind_6_5 },
        { "memory of AMD Zen 2", test_amd_rome },
        { "memory of AMD Zen 3", test_amd_milan },
        { "memory of AMD Zen 4", test_amd_genoa },
        { "memory counter that falls", test_count_that_falls },
        { "memory ceiling of AMD", test_amd_ceiling },
        { "memory ceiling of a Ryzen", test_ryzen_ceiling },
        { "memory ceiling of ARM", test_arm_ceiling },
        { "memory of ARM", test_arm_memory },
        { "memory of ARM, another mesh", test_arm_other_mesh },
        { "cache events of AMD", test_amd_cache },
        { "cache events of ARM", test_arm_cache },
        { "cache events of a guest on Intel", test_intel_guest_cache },
        { "cache events of another vendor", test_other_vendor_cache },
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
