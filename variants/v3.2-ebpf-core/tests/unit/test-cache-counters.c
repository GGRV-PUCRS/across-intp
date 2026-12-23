/*
 * test-cache-counters.c -- the perf events of llcmr and membw_est: on every
 * online CPU or on none, and each closed once.
 *
 * This file stands in for the kernel's perf_event_open() and for libbpf, so it
 * needs neither a PMU nor permission. The list of online CPUs comes from
 * sandbox.h. Ported from the fixes of intp 0.11.0 (D34).
 */

#include "cache_counters.h"
#include "sandbox.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/perf_event.h>
#include <stdarg.h>
#include <sys/resource.h>
#include <sys/syscall.h>

#define ASSERT(cond)                                                    \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr,                                             \
                    "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                   \
        }                                                               \
    } while (0)

/* ---- the kernel and libbpf ---------------------------------------------- */

struct bpf_program { int id; };
struct bpf_link { int fd; };

static struct bpf_program refs, misses;

#define MAX_FD 4096
static struct {
    int open;
    const struct bpf_program *prog;     /* attached to it */
    struct perf_event_attr attr;
    pid_t pid;
    int cpu;
    unsigned long flags;
} ev[MAX_FD];

/* errno for an event, or 0; and whether no program attaches to it */
static int (*refuse)(const struct perf_event_attr *a, int cpu);
static int (*no_attach)(const struct perf_event_attr *a, int cpu);
static int bad_closes;                  /* of a descriptor that is not open */

long syscall(long number, ...)
{
    if (number != __NR_perf_event_open) { errno = ENOSYS; return -1; }
    va_list ap;
    va_start(ap, number);
    const struct perf_event_attr *a = va_arg(ap, struct perf_event_attr *);
    pid_t pid = va_arg(ap, pid_t);
    int   cpu = va_arg(ap, int);
    int   group = va_arg(ap, int);
    unsigned long flags = va_arg(ap, unsigned long);
    va_end(ap);
    (void)group;

    int err = refuse ? refuse(a, cpu) : 0;
    if (err) { errno = err; return -1; }
    int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fd >= MAX_FD) return -1;
    ev[fd].open  = 1;
    ev[fd].prog  = NULL;
    ev[fd].attr  = *a;
    ev[fd].pid   = pid;
    ev[fd].cpu   = cpu;
    ev[fd].flags = flags;
    return fd;
}

int close(int fd)
{
    static int (*next)(int);
    if (!next) *(void **)&next = dlsym(RTLD_NEXT, "close");
    if (fd >= 0 && fd < MAX_FD) ev[fd].open = 0;
    int rc = next(fd);
    if (rc != 0) bad_closes++;
    return rc;
}

struct bpf_link *bpf_program__attach_perf_event(const struct bpf_program *prog,
                                                int pfd);
struct bpf_link *bpf_program__attach_perf_event(const struct bpf_program *prog,
                                                int pfd)
{
    if (no_attach && no_attach(&ev[pfd].attr, ev[pfd].cpu)) {
        errno = EINVAL;
        return NULL;
    }
    struct bpf_link *link = malloc(sizeof(*link));
    if (!link) abort();
    link->fd     = pfd;
    ev[pfd].prog = prog;
    return link;
}

int bpf_link__destroy(struct bpf_link *link);
int bpf_link__destroy(struct bpf_link *link)
{
    close(link->fd);        /* as libbpf does */
    free(link);
    return 0;
}

/* The open events of a program (NULL = any) on a CPU (-1 = any). */
static int events(const struct bpf_program *prog, int cpu)
{
    int n = 0;
    for (int i = 0; i < MAX_FD; i++)
        n += ev[i].open && (!prog || ev[i].prog == prog)
                        && (cpu < 0 || ev[i].cpu == cpu);
    return n;
}

static int is_miss(const struct perf_event_attr *a)
{
    return a->type == PERF_TYPE_HW_CACHE
               ? (a->config >> 16) == PERF_COUNT_HW_CACHE_RESULT_MISS
               : a->config == PERF_COUNT_HW_CACHE_MISSES;
}

static int cpu3_offline(const struct perf_event_attr *a, int cpu)
{
    (void)a;
    return cpu == 3 ? ENODEV : 0;
}

static int all_offline(const struct perf_event_attr *a, int cpu)
{
    (void)a; (void)cpu;
    return ENODEV;
}

static int cpu3_out_of_files(const struct perf_event_attr *a, int cpu)
{
    (void)a;
    return cpu == 3 ? EMFILE : 0;
}

static int cpu3_out_of_files_for_misses(const struct perf_event_attr *a, int cpu)
{
    return cpu == 3 && is_miss(a) ? EMFILE : 0;
}

static int no_ll_events(const struct perf_event_attr *a, int cpu)
{
    (void)cpu;
    return a->type == PERF_TYPE_HW_CACHE ? ENOENT : 0;
}

/* ---- cases ---------------------------------------------------------------- */

static cache_counters_t c;

static int start(int cgroup_fd, int flags)
{
    return cache_counters_open(&c, &refs, &misses, cgroup_fd, flags);
}

/* Online are the CPUs 0, 1 and 3. */
static int test_every_online_cpu(void)
{
    ASSERT(sandbox_file("/sys/devices/system/cpu/online", "0-1,3\n") == 0);
    ASSERT(start(-1, 0) == 0 && c.n == 6);
    for (int cpu = 0; cpu < 4; cpu++) {
        ASSERT(events(&refs, cpu) == (cpu != 2));
        ASSERT(events(&misses, cpu) == (cpu != 2));
    }
    cache_counters_close(&c);
    ASSERT(events(NULL, -1) == 0 && c.n == 0 && bad_closes == 0);

    refuse = cpu3_offline;                  /* since the list was read */
    ASSERT(start(-1, 0) == 0 && c.n == 4 && events(NULL, -1) == 4);
    cache_counters_close(&c);
    refuse = all_offline;
    ASSERT(start(-1, 0) == -1 && c.n == 0);
    refuse = NULL;
    ASSERT(events(NULL, -1) == 0 && bad_closes == 0);
    return 0;
}

/* The references of all CPUs with the misses of some give a low ratio. */
static int test_all_or_none(void)
{
    ASSERT(sandbox_file("/sys/devices/system/cpu/online", "0-3\n") == 0);
    refuse = cpu3_out_of_files;
    ASSERT(start(-1, 0) == -1 && c.n == 0 && events(NULL, -1) == 0);
    refuse = cpu3_out_of_files_for_misses;
    ASSERT(start(-1, 0) == -1 && c.n == 0 && events(NULL, -1) == 0);
    refuse    = NULL;
    no_attach = cpu3_offline;
    ASSERT(start(-1, 0) == -1 && c.n == 0 && events(NULL, -1) == 0);
    no_attach = NULL;
    ASSERT(start(-1, 0) == 0 && c.n == 8);
    cache_counters_close(&c);
    cache_counters_close(&c);
    ASSERT(events(NULL, -1) == 0 && bad_closes == 0);

    ASSERT(sandbox_file("/sys/devices/system/cpu/online", "\n") == 0);
    ASSERT(start(-1, 0) == -1 && c.n == 0);
    return 0;
}

/* Every open event has this type, period, wakeup and scope. */
static int all_have(unsigned type, unsigned long long period, unsigned wakeup,
                    pid_t pid, unsigned long flags)
{
    for (int i = 0; i < MAX_FD; i++) {
        if (!ev[i].open) continue;
        if (ev[i].attr.type != type || ev[i].attr.sample_period != period ||
            ev[i].attr.wakeup_events != wakeup || ev[i].pid != pid ||
            ev[i].flags != flags || is_miss(&ev[i].attr) != (ev[i].prog == &misses))
            return 0;
    }
    return 1;
}

static int test_events(void)
{
    ASSERT(sandbox_file("/sys/devices/system/cpu/online", "2-5\n") == 0);
    ASSERT(start(-1, 0) == 0 && c.n == 8);
    ASSERT(all_have(PERF_TYPE_HW_CACHE, 1000, 0, -1, 0));
    cache_counters_close(&c);
    ASSERT(start(-1, CACHE_COUNTERS_WAKEUP) == 0 && c.n == 8);
    ASSERT(all_have(PERF_TYPE_HW_CACHE, 1000, 1, -1, 0));
    cache_counters_close(&c);
    ASSERT(start(77, CACHE_COUNTERS_ARCH) == 0 && c.n == 8);
    ASSERT(all_have(PERF_TYPE_HW_CACHE, 1000, 0, 77, PERF_FLAG_PID_CGROUP));
    cache_counters_close(&c);

    /* a KVM guest */
    ASSERT(sandbox_file("/proc/cpuinfo", "vendor_id\t: GenuineIntel\n") == 0);
    refuse = no_ll_events;
    ASSERT(start(-1, 0) == -1 && c.n == 0 && events(NULL, -1) == 0);
    ASSERT(start(77, CACHE_COUNTERS_ARCH) == 0 && c.n == 8);
    ASSERT(all_have(PERF_TYPE_HARDWARE, 100000, 0, 77, PERF_FLAG_PID_CGROUP));
    cache_counters_close(&c);

    /* On AMD those events are of the L2, on ARM of the L1. */
    ASSERT(sandbox_file("/proc/cpuinfo", "vendor_id\t: AuthenticAMD\n") == 0);
    ASSERT(start(77, CACHE_COUNTERS_ARCH) == -1 && c.n == 0);
    ASSERT(sandbox_file("/proc/cpuinfo", "CPU implementer\t: 0x41\n") == 0);
    ASSERT(start(77, CACHE_COUNTERS_ARCH) == -1 && c.n == 0);
    ASSERT(events(NULL, -1) == 0 && bad_closes == 0);
    return 0;
}

/* A host with more CPUs than the soft limit has descriptors for. */
static int test_descriptor_limit(void)
{
    struct rlimit rl;
    ASSERT(getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_max >= 1024);
    rl.rlim_cur = 64;
    ASSERT(setrlimit(RLIMIT_NOFILE, &rl) == 0);
    ASSERT(sandbox_file("/sys/devices/system/cpu/online", "0-255\n") == 0);
    ASSERT(start(-1, 0) == 0 && c.n == 512 && events(NULL, 255) == 2);
    cache_counters_close(&c);
    ASSERT(events(NULL, -1) == 0 && bad_closes == 0);
    return 0;
}

int main(void)
{
    static const struct { const char *name; int (*fn)(void); } cases[] = {
        { "every online CPU", test_every_online_cpu },
        { "all or none", test_all_or_none },
        { "events", test_events },
        { "descriptor limit", test_descriptor_limit },
    };
    int n = (int)(sizeof(cases) / sizeof(cases[0])), skipped = 0;
    for (int i = 0; i < n; i++) {
        int rc = sandbox_run(cases[i].fn);
        if (rc == SANDBOX_SKIP) {
            skipped++;
        } else if (rc != 0) {
            fprintf(stderr, "FAIL test-cache-counters: %s\n", cases[i].name);
            return 1;
        }
    }
    if (skipped)
        printf("test-cache-counters: SKIP %d of %d cases (no unprivileged namespaces)\n",
               skipped, n);
    else
        printf("test-cache-counters: OK (%d cases)\n", n);
    return 0;
}
