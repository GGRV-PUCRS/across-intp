/*
 * portable.c -- VM-portable interference metrics (--portable-metrics, C26).
 *
 * A SEPARATE, flag-gated benchmark (DESIGN §10 / docs/DECISIONS-container.md
 * C26). The canonical 7-metric IntP fingerprint (netp nets blk mbw llcmr llcocc
 * cpu), its on-disk schema, and the IADA input vector stay UNTOUCHED -- these
 * eight columns are emitted only when --portable-metrics is given, into their
 * own trailing columns, and analyzed by a dedicated faithfulness pass.
 *
 * Why these: inside a stock KVM guest the RDT metrics (mbw/llcocc) are
 * structurally absent (resctrl is host-only) and the LL-read PMU events that
 * back llcmr are <not supported> by the vPMU. The six portable metrics here are
 * computed by the GUEST'S OWN kernel and therefore survive in-guest; psp and
 * idle_preempt (bottom of this file) are the scheduling-regime pair:
 *
 *   schedlat   run-queue / scheduling latency  -- per-thread
 *              /proc/<tid>/schedstat run-delay (preferred backend), with PSI
 *              cpu.pressure 'some' as the fallback, %-of-interval. The direct
 *              VM-portable scheduling-contention signal (run-queue wait, as
 *              Volpert's PSL; normalized by interval x CPUs instead of per
 *              process). See Documentation/scheduler/sched-stats.rst and
 *              Documentation/accounting/psi.rst.
 *   psi_mem    PSI memory.pressure 'some'       -- %-of-interval. Memory-CAPACITY
 *              contention proxy (capacity, NOT bandwidth -- see membw_est).
 *   membw_est  DRAM-bandwidth estimate          -- LLC misses * 64B cacheline /
 *              interval (MB/s). The bandwidth complement psi_mem is blind to;
 *              uses the architectural cache-misses event (virtualized in-guest)
 *              via perfev_open_llc_cache*'s built-in fallback.
 *   psi_io     PSI io.pressure 'some'           -- %-of-interval. blk's
 *              contention companion.
 *   schedthr   CFS throttling                   -- cpu.stat throttled_usec,
 *              %-of-interval. Confound GUARD (separates an external noisy
 *              neighbour from a tenant hitting its own quota), not a contention
 *              signal; it plays the throttling-indicator role of Volpert's PSP.
 *              cgroup-only (no system analogue). throttled_usec exists whenever
 *              the cpu controller is enabled and reads 0 without a cpu.max
 *              limit; it is NOT hierarchical -- it counts only throttling by
 *              this cgroup's own limit, not an ancestor's
 *              (Documentation/admin-guide/cgroup-v2.rst, cpu.stat).
 *   steal      hypervisor-stolen vCPU time      -- /proc/stat field 8,
 *              %-of-total. VM-global (NOT cgroup-scoped); reflects host CPU
 *              contention only (not memory or IO); 0 on bare/container
 *              (Documentation/virt/kvm/x86/msr.rst, MSR_KVM_STEAL_TIME).
 *   psp        involuntary preemptions/s of the target's threads (NOT
 *              Volpert's PSP; see the psp block).
 *   idle_preempt  idle-CPU takeover rate -- eBPF-only, always "--" here.
 *
 * Claim classes: schedlat=directional; psi_mem/psi_io/membw_est=descriptive;
 * schedthr=descriptive (guard); steal=descriptive, VM-only.
 *
 * Each metric uses the same probe/init/read/cleanup backend chain as the
 * canonical metrics (cpu.c is the file-read template, llcmr.c the perf one).
 * A read returns METRIC_STATUS_UNAVAILABLE (-> "--") where the source is absent
 * (CONFIG_PSI=n, cpu controller not enabled for the cgroup, no cgroup target)
 * rather than a fake 0. schedthr without a cpu.max limit reads 0, not "--".
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "backend.h"
#include "detect.h"
#include "perfev.h"
#include "procutil.h"

/* ---------------- shared file readers ---------------------------------------- */

/* PSI 'some' cumulative stall time (microseconds) from the total= field. */
static int psi_some_total_us(const char *path, unsigned long long *out)
{
    FILE *f = procutil_open(path);

    if (!f) return -1;
    char line[256];
    int rc = -1;

    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "some", 4) != 0) continue;
        char *p = strstr(line, "total=");

        if (p && sscanf(p + 6, "%llu", out) == 1) rc = 0;
        break;
    }
    fclose(f);
    return rc;
}

/* CFS-bandwidth throttled time (microseconds) from a cgroup cpu.stat. */
static int cpu_stat_throttled_us(const char *path, unsigned long long *out)
{
    FILE *f = procutil_open(path);

    if (!f) return -1;
    char line[128];
    int rc = -1;

    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "throttled_usec %llu", out) == 1) {
            rc = 0;
            break;
        }
    }
    fclose(f);
    return rc;
}

/* Field 8 of the first line of /proc/stat, in ticks, of all CPUs. */
static int proc_stat_steal(unsigned long long *steal)
{
    FILE *f = procutil_open("/proc/stat");

    if (!f) return -1;

    /* "cpu  user nice system idle iowait irq softirq steal ..." */
    int n = fscanf(f, "cpu %*u %*u %*u %*u %*u %*u %*u %llu", steal);

    fclose(f);
    return n == 1 ? 0 : -1;
}

/* ---------------- per-TID accounting (C38) ------------------------------------ */

/* /proc/<pid>/schedstat and the *_ctxt_switches lines of /proc/<pid>/status
 * describe ONE task_struct, not the thread group (fs/proc/base.c
 * proc_pid_schedstat prints task->sched_info.run_delay; fs/proc/array.c
 * task_context_switch_counts prints p->nvcsw/p->nivcsw). Reading them per
 * TGID counts only each process's leader thread, so a multi-threaded
 * workload whose leader sleeps (JVM, memcached, nginx workers) read ~0.
 * schedlat and psp therefore enumerate every TID of the target and keep a
 * per-TID baseline:
 *
 *   - known TID:  delta = cur - prev, clamped at 0 per TID (TID reuse);
 *   - new TID:    delta = cur when the thread was born since the last scan:
 *                 its whole counter belongs to the interval. One that is
 *                 older joined the target and only gets a baseline
 *                 (born_since());
 *   - exited TID: drops out of the map; its last partial interval is lost,
 *                 as is all of one that no scan has seen, and so is a part of
 *                 what one did that joined or left. How long they waited does
 *                 not follow from the CPU time that they used, so the sample
 *                 has no value then. See compare().
 *
 * Per-TID baselines replace the old delta over a SUM of counters, where one
 * exiting task made the sum drop and the whole interval read 0. */

#define PORTABLE_MAX_TIDS 16384u /* cap per scan; no value from there on */
#define TIDMAP_SLOTS 32768u      /* power of two, >= 2 x PORTABLE_MAX_TIDS */

struct tid_ent {
    pid_t tid; /* 0 = empty slot */
    unsigned long long val;
    unsigned long long cpu; /* its CPU time, in ns */
    double at;              /* when it was read last, in seconds */
    double first;           /* ... and when that scan read it first */
    bool ran;               /* since the scan before that one */
};

/* Read the counter of a thread and its CPU time, which *e has as they were
 * read last, or 0. */
typedef int (*tid_reader_fn)(pid_t tid, struct tid_ent *e);

/* What a scan has found. */
struct tidscan {
    int threads;
    int known;                 /* how many of them the last scan had, ... */
    unsigned long long seen;   /* ... and what all have run since, in ns */
    unsigned long long late;   /* of that, by those of find_late() */
    double shift;              /* how long after the first readings it began */
    int procs;                 /* of how many processes the next three are */
    unsigned long long start;  /* the CPU time of the target, in ns, ... */
    unsigned long long before; /* ... when the scan began, and before ... */
    unsigned long long after;  /* ... and after the end of read_again() */
    long first_pid; /* the last one that the kernel had given to a ... */
    long last_pid;  /* ... thread when it began and ended, or -1 */
};

struct tidacc {
    struct tid_ent *prev; /* last interval's baselines */
    struct tid_ent *cur;  /* scratch, swapped with prev after each scan */
    int valid;
    unsigned long long at; /* of the last scan, in ticks since boot */
    struct tidscan last;
    bool compared; /* once, before the first sample: that is not shown */
};

static pid_t tid_buf[PORTABLE_MAX_TIDS];

/* Collect the target's current TIDs: re-scan cgroup.threads over the cgroup
 * subtree each call when a cgroup is targeted (recursive -- catches workers
 * forked after start AND payloads that live in CHILD cgroups, as incus/lxc
 * and nested k8s pods place them under the cgroup v2 "no internal
 * processes" rule), else /proc/<pid>/task of each static --pids PID.
 * *capped is set when the PORTABLE_MAX_TIDS cap was reached. Returns the
 * count, or -1 when a list cannot be read or has a thread without an ID
 * here, one of another PID namespace. */
static int collect_target_tids(pid_t *out, int max, int *capped)
{
    const intp_target_t *t = intp_target_get();
    int n = 0;

    *capped = 0;
    if (!t) return 0;
    if (t->cgroup_path) {
        pid_t *all;
        int got = procutil_read_all_cgroup_threads(t->cgroup_path, &all);

        if (got < 0) return -1;
        got = got < max ? got : max;
        for (; n < got && all[n] != 0; n++) out[n] = all[n];
        free(all);
        if (n < got) {
            errno = ESRCH;
            return -1;
        }
    } else {
        for (int i = 0; i < t->n_pids && n < max; i++) {
            int got = procutil_read_proc_tasks(t->pids[i], out + n,
                                               (size_t)(max - n));

            if (got < 0) return -1;
            n += got;
        }
    }
    if (n >= max) *capped = 1;
    return n;
}

static unsigned tid_hash(pid_t tid)
{
    return ((unsigned)tid * 2654435761u) & (TIDMAP_SLOTS - 1u);
}

static const struct tid_ent *tidmap_find(const struct tid_ent *map, pid_t tid)
{
    for (unsigned h = tid_hash(tid), i = 0; i < TIDMAP_SLOTS;
         i++, h = (h + 1u) & (TIDMAP_SLOTS - 1u)) {
        if (map[h].tid == tid) return &map[h];
        if (map[h].tid == 0) return NULL;
    }
    return NULL;
}

static void tidmap_put(struct tid_ent *map, const struct tid_ent *e)
{
    for (unsigned h = tid_hash(e->tid), i = 0; i < TIDMAP_SLOTS;
         i++, h = (h + 1u) & (TIDMAP_SLOTS - 1u)) {
        if (map[h].tid == 0 || map[h].tid == e->tid) {
            map[h] = *e;
            return;
        }
    }
}

/* The CPU time of the target in ns, also that of its threads that have ended.
 * Returns the number of processes that it is of, 1 for a cgroup, or -1. */
static int target_cpu_ns(unsigned long long *ns)
{
    const intp_target_t *t = intp_target_get();
    unsigned long long one;
    int n = 0;

    *ns = 0;
    if (t->cgroup_path) {
        if (procutil_cgroup_cpu_usec(t->cgroup_path, ns) != 0) return -1;
        *ns *= 1000;
        return 1;
    }
    for (int i = 0; i < t->n_pids; i++) {
        if (procutil_process_cpu_ns(t->pids[i], &one) != 0)
            continue; /* it has ended */
        *ns += one;
        n++;
    }
    return n;
}

/* That of a cgroup is in microseconds. */
#define CPU_TIME_SLACK 10000ull

enum fit { FITS, TOO_LITTLE, OTHERS };

/* Whether the threads of the target are still those of the last scan, with
 * those that they have started since. What a thread did that started and ended
 * in between, or joined and left, is in no scan, but it is in the CPU time of
 * the target, which then grew by more than what the scans have seen.
 *
 * It also does when a thread that had been idle runs after the scan has read
 * it. find_late() looks for these, and where no thread has started on the host
 * since the last scan there are no others: what is missing can then be all that
 * the target used during this scan. Otherwise it is what it used while
 * read_again() was at work, and what others did while find_late() was: about
 * as much as it has found, and three times that to be sure. But it is no more
 * than a twentieth of the whole, also when there are too many threads for
 * read_again(). */
static enum fit compare(const struct tidscan *last, const struct tidscan *now)
{
    bool no_new = now->known == now->threads && now->last_pid >= 0 &&
                  now->last_pid == last->first_pid;
    unsigned long long from = no_new ? now->start : now->before;

    if (now->known < last->threads || now->procs < last->procs ||
        from < last->after ||
        now->seen > now->after - last->start + CPU_TIME_SLACK)
        return OTHERS;

    unsigned long long seen = now->seen + CPU_TIME_SLACK;
    unsigned long long least = from - last->after;
    unsigned long long most = now->after - last->before;

    return seen + 3 * now->late >= least &&
                   (no_new || seen >= (least + most) / 40 * 19)
               ? FITS
               : TOO_LITTLE;
}

static void tell_missing(void)
{
    static bool told;

    if (!told)
        fprintf(stderr, "warning: schedlat, psp: no value for a sample in which "
                        "threads of the target ended, joined or left, or may "
                        "have, because /proc does not have all that they did "
                        "(v3.3 has, for a cgroup)\n");
    told = true;
}

/* Whether a thread is not older than `at`: field 22 of its stat. One that a
 * scan did not have can be: it moved in. */
static int born_since(pid_t tid, unsigned long long at)
{
    char path[80], buf[1024];

    snprintf(path, sizeof(path), "/proc/%d/task/%d/stat", (int)tid, (int)tid);

    const char *p = procutil_read_file(path, buf, sizeof(buf)) > 0
                        ? strrchr(buf, ')')
                        : NULL;

    /* From the state, which is field 3. */
    for (int field = 2; p && field < 22; field++) p = strchr(p + 1, ' ');
    return p && strtoull(p, NULL, 10) >= at;
}

/* Read a thread, of which `known` is what was read last, or NULL. Returns 1, 0
 * when it has ended, or -1. */
static int read_tid(tid_reader_fn rd, pid_t tid, const struct tid_ent *known,
                    struct tid_ent *e)
{
    *e = known ? *known : (struct tid_ent){0};
    e->tid = tid;
    errno = 0;
    if (rd(tid, e) != 0)
        return procutil_gone() && !procutil_is_hidden(tid) ? 0 : -1;
    e->at = intp_now();
    return 1;
}

/* Put one of the others after the `ran` ones of tid_buf that have run since the
 * last scan. */
static void move_up(int *ran, int i)
{
    pid_t tid = tid_buf[i];

    tid_buf[i] = tid_buf[*ran];
    tid_buf[(*ran)++] = tid;
}

/* Read those that have run since the last scan once more, between two readings
 * of the CPU time of the target that are close together. What it uses from one
 * to the other can hide the time of a thread that is missing, and what busy
 * threads use during the whole scan is more than many have in their life. The
 * kernel brings these times up to date at its clock tick: when one falls in
 * between, read them again. So many that they take as long as the scan are not
 * read again. */
static int read_again(struct tidacc *a, tid_reader_fn rd, int ran,
                      struct tidscan *now)
{
    int tries = ran <= 25 ? 5 : ran <= 64 ? 2 : ran <= now->threads / 4 ? 1 : 0;

    while (tries-- > 0) {
        if (target_cpu_ns(&now->before) < 0) return -1;
        for (int i = 0; i < ran; i++) {
            struct tid_ent e;
            int rc = read_tid(rd, tid_buf[i], tidmap_find(a->cur, tid_buf[i]),
                              &e);

            if (rc < 0) return -1;
            if (rc > 0) tidmap_put(a->cur, &e);
        }
        now->procs = target_cpu_ns(&now->after);
        if (now->procs < 0) return -1;
        if (now->after - now->before <= CPU_TIME_SLACK) break;
    }
    return 0;
}

/* Threads that have not run since the last scan can do so after they were read,
 * and then their CPU time is missing in this one. Others can while IntP looks
 * for them, for which compare() allows. Returns how many have run by now, or
 * -1. */
static int find_late(struct tidacc *a, tid_reader_fn rd, int ran,
                     struct tidscan *now)
{
    for (int i = ran; i < now->threads; i++) {
        const struct tid_ent *p = tidmap_find(a->cur, tid_buf[i]);
        struct tid_ent e;
        int rc = read_tid(rd, tid_buf[i], p, &e);

        if (rc < 0) return -1;
        if (rc == 0) continue;
        if (e.cpu != p->cpu) {
            now->late += e.cpu > p->cpu ? e.cpu - p->cpu : 0;
            e.ran = true;
            move_up(&ran, i);
        }
        tidmap_put(a->cur, &e);
    }
    now->procs = target_cpu_ns(&now->after);
    return now->procs < 0 ? -1 : ran;
}

/* By how much the counters of all threads grew in a second since the last scan,
 * which was `sec` seconds ago. With thousands of threads, and when some are
 * read again, one is read long after another: each goes by the time between its
 * own readings. But one that seldom runs is read again because it has run, and
 * with that time it would be too low. So one that had not run by the last scan
 * goes by when this one had read it last if it had still not run. */
static double add_up(const struct tidacc *a, double sec, struct tidscan *now)
{
    double sum = 0.0;

    now->known = 0;
    now->seen = 0;
    for (int i = 0; i < now->threads; i++) {
        const struct tid_ent *e = tidmap_find(a->cur, tid_buf[i]);
        const struct tid_ent *p = tidmap_find(a->prev, tid_buf[i]);

        /* Its CPU time falls when another thread has the ID by now. */
        if (p && e->cpu >= p->cpu) {
            double t = (p->ran ? e->at : e->first + now->shift) - p->at;

            if (e->val > p->val && t > 0.0)
                sum += (double)(e->val - p->val) / t;
            now->seen += e->cpu - p->cpu;
            now->known++;
        } else if (born_since(e->tid, a->at)) {
            sum += (double)e->val / sec;
            now->seen += e->cpu;
        }
    }
    return sum;
}

/* Read every target TID into a->cur and, when `rate` is non-NULL, add up by how
 * much the counters grew in a second since the last scan, `sec` seconds ago.
 * Returns -1 when all processes have ended, when there are too many threads for
 * one scan (E2BIG), or when one that is there was not readable: left out of the
 * baselines, it would count in the next scan as a thread that was born since
 * this one. METRIC_REBASED when there was nothing to compare with, see
 * tidacc_init(), or when something is missing. */
static int tidacc_scan(struct tidacc *a, tid_reader_fn rd, double sec,
                       double *rate)
{
    unsigned long long at = procutil_ticks_since_boot();
    struct tidscan now = {.first_pid = procutil_last_pid()};
    int capped;

    now.procs = target_cpu_ns(&now.start);
    if (now.procs < 0) return -1;

    int n = collect_target_tids(tid_buf, (int)PORTABLE_MAX_TIDS, &capped);

    if (n < 0) return -1;
    /* The sum over a part of them is too low. */
    if (capped) {
        static bool told;

        if (!told)
            fprintf(stderr,
                    "warning: schedlat and psp from /proc have no "
                    "value while the target has %u threads or "
                    "more\n",
                    PORTABLE_MAX_TIDS);
        told = true;
        a->at = 0; /* many may end before the next one: start again */
        errno = E2BIG;
        return -1;
    }
    memset(a->cur, 0, TIDMAP_SLOTS * sizeof(struct tid_ent));

    double begin = intp_now();
    int ran = 0; /* since the last scan: the first ones of tid_buf */

    for (int i = 0; i < n; i++) {
        struct tid_ent e;

        /* A cgroup can list one twice while others come and go. */
        if (tidmap_find(a->cur, tid_buf[i])) continue;

        const struct tid_ent *p = tidmap_find(a->prev, tid_buf[i]);
        int rc = read_tid(rd, tid_buf[i], p, &e);

        if (rc < 0) return -1;
        if (rc == 0) continue; /* exited mid-scan */
        e.first = e.at;
        e.ran = !p || p->cpu != e.cpu;
        tidmap_put(a->cur, &e);
        tid_buf[now.threads] = e.tid;
        if (e.ran) move_up(&ran, now.threads);
        now.threads++;
    }
    /* A cgroup can be empty, and then nothing in it waits. */
    if (now.threads == 0 && !intp_target_get()->cgroup_path) {
        errno = ESRCH;
        return -1;
    }
    now.before = now.start;
    now.procs = target_cpu_ns(&now.after);
    if (now.procs < 0) return -1;

    bool none = rate && a->at == 0;

    if (rate && !none) {
        enum fit fit = TOO_LITTLE;

        for (int looks = 0; fit == TOO_LITTLE && looks < 2; looks++) {
            if (looks > 0) {
                now.shift = intp_now() - begin;
                ran = find_late(a, rd, ran, &now);
            }
            if (ran < 0 || read_again(a, rd, ran, &now) != 0) return -1;
            now.last_pid = procutil_last_pid();
            *rate = add_up(a, sec, &now);
            fit = compare(&a->last, &now);
        }
        none = fit != FITS;
        if (none && a->compared) tell_missing();
    }

    struct tid_ent *tmp = a->prev;

    a->compared = rate != NULL;
    a->prev = a->cur;
    a->cur = tmp;
    a->at = at;
    a->last = now;
    return none ? METRIC_REBASED : 0;
}

/* All of schedstat is 0 where the kernel does not count (CONFIG_SCHED_INFO).
 * The last field is how often a thread got a CPU, so that of IntP is not. */
static bool kernel_counts_waits(void)
{
    unsigned long long runs = 0;
    FILE *f = procutil_open("/proc/self/schedstat");

    if (!f) return false;

    int n = fscanf(f, "%*u %*u %llu", &runs);

    fclose(f);
    return n == 1 && runs > 0;
}

/* Whether a cgroup in which no thread was found is empty: before Linux 4.14
 * there is no list of the threads in cgroup v2. */
static bool lists_threads(const char *cgroup)
{
    char v2[PROCUTIL_CGROUP_FILE_LEN], v1[PROCUTIL_CGROUP_FILE_LEN];

    snprintf(v2, sizeof(v2), "%s/cgroup.threads", cgroup);
    snprintf(v1, sizeof(v1), "%s/tasks", cgroup);
    return procutil_access(v2, R_OK) == 0 || procutil_access(v1, R_OK) == 0;
}

/* Whether the counter can be read of the threads of the target, if it has
 * any. The CPU time of the root cgroup is not that of its threads, so it does
 * not tell when one is missing. */
static int tidacc_probe(tid_reader_fn rd)
{
    const char *cgroup = intp_target_get()->cgroup_path;
    unsigned long long used;

    if (!kernel_counts_waits() || target_cpu_ns(&used) < 0 ||
        (cgroup && procutil_cgroup_is_root(cgroup)))
        return -1;

    int capped;
    int n = collect_target_tids(tid_buf, (int)PORTABLE_MAX_TIDS, &capped);

    for (int i = 0; i < n; i++) {
        struct tid_ent e = {0};

        if (rd(tid_buf[i], &e) == 0) return 0;
    }
    return cgroup && n == 0 && lists_threads(cgroup) ? 0 : -1;
}

static void tidacc_free(struct tidacc *a)
{
    free(a->prev);
    free(a->cur);
    memset(a, 0, sizeof(*a));
}

/* Allocate the maps and seed the baselines with the TIDs present at init. When
 * they are too many, the first scan that can read them all does it. */
static int tidacc_init(struct tidacc *a, tid_reader_fn rd)
{
    tidacc_free(a);
    a->prev = calloc(TIDMAP_SLOTS, sizeof(struct tid_ent));
    a->cur = calloc(TIDMAP_SLOTS, sizeof(struct tid_ent));
    if (!a->prev || !a->cur ||
        (tidacc_scan(a, rd, 0.0, NULL) != 0 && errno != E2BIG)) {
        tidacc_free(a);
        return -1;
    }
    a->valid = 1;
    return 0;
}

/* /proc/<tid>/task/<tid>/schedstat: this thread's CPU time and its cumulative
 * run-queue wait (ns). The /proc/<tid>/task/<tid> form resolves for any
 * TID, leader or not, without knowing its TGID. */
static int read_tid_runqdelay(pid_t tid, struct tid_ent *e)
{
    char path[80];

    snprintf(path, sizeof(path), "/proc/%d/task/%d/schedstat", (int)tid,
             (int)tid);

    FILE *f = procutil_open(path);

    if (!f) return -1;

    int rc = fscanf(f, "%llu %llu", &e->cpu, &e->val) == 2 ? 0 : -1;

    fclose(f);
    return rc;
}

/* nonvoluntary_ctxt_switches of /proc/<tid>/task/<tid>/status, and the CPU
 * time from schedstat. A thread that has not run was not preempted either, and
 * most of many have not: their status, which takes longer, is not read. */
static int read_tid_nonvol(pid_t tid, struct tid_ent *e)
{
    struct tid_ent known = *e;
    char path[80];

    if (read_tid_runqdelay(tid, e) != 0) return -1;
    if (e->cpu == known.cpu) {
        e->val = known.val;
        return 0;
    }
    snprintf(path, sizeof(path), "/proc/%d/task/%d/status", (int)tid, (int)tid);

    FILE *f = procutil_open(path);

    if (!f) return -1;

    char line[256];
    int rc = -1;

    while (rc != 0 && fgets(line, sizeof(line), f))
        if (sscanf(line, "nonvoluntary_ctxt_switches: %llu", &e->val) == 1)
            rc = 0;
    fclose(f);
    return rc;
}

static double clamp_pct(double v)
{
    if (v < 0.0) v = 0.0;
    if (v > 100.0) v = 100.0;
    return v;
}

/* ==================================================================
 * Generic PSI metric (schedlat / psi_mem / psi_io share this core)
 * ================================================================== */

typedef struct {
    int valid;
    unsigned long long prev_us;
    char path[PROCUTIL_CGROUP_FILE_LEN];
} psi_state_t;

static int psi_seed(psi_state_t *s, const char *path)
{
    snprintf(s->path, sizeof(s->path), "%s", path);
    if (psi_some_total_us(s->path, &s->prev_us) != 0) return -1;
    s->valid = 1;
    return 0;
}

static int psi_sample(psi_state_t *s, metric_sample_t *out, double interval_sec,
                      const char *bid)
{
    if (!s->valid) return -1;
    unsigned long long cur = 0, d = 0;

    if (psi_some_total_us(s->path, &cur) != 0) return -1;
    if (intp_count(&s->prev_us, cur, &d) != 0) return METRIC_REBASED;

    double iv_us = interval_sec * 1.0e6;

    out->value = (iv_us > 0.0) ? clamp_pct((double)d / iv_us * 100.0) : 0.0;
    out->status = METRIC_STATUS_OK;
    out->backend_id = bid;
    out->note = NULL;
    return 0;
}

/* Build a cgroup-relative PSI path, or fail if no cgroup target. */
static int cg_psi_path(const char *basename, char *out, size_t n)
{
    const intp_target_t *t = intp_target_get();

    if (!t || !t->cgroup_path) return -1;
    snprintf(out, n, "%s/%s", t->cgroup_path, basename);
    return access(out, R_OK) == 0 ? 0 : -1;
}

/* ---------------- schedlat (cpu.pressure / schedstat / /proc/pressure/cpu)
 * ---- */

static psi_state_t schedlat_st;

static int schedlat_cg_probe(void)
{
    char p[PROCUTIL_CGROUP_FILE_LEN];

    return cg_psi_path("cpu.pressure", p, sizeof(p));
}
static int schedlat_cg_init(void)
{
    char p[PROCUTIL_CGROUP_FILE_LEN];

    if (cg_psi_path("cpu.pressure", p, sizeof(p)) != 0) return -1;
    return psi_seed(&schedlat_st, p);
}
static int schedlat_cg_read(metric_sample_t *out, double iv)
{
    return psi_sample(&schedlat_st, out, iv, "psi_cpu_cgroup");
}
static void schedlat_cg_cleanup(void)
{
    schedlat_st.valid = 0;
}

/* schedstat run-delay over the target's threads (no PSI dependency).
 * Its scale matches the v3.3 eBPF schedlat: Σ per-thread run-queue wait ÷
 * (interval × ncpus), so it is the stable-ABI fallback for that backend.
 * The PSI cpu.pressure backends below are fallbacks only -- PSI 'some' is a
 * core-count-independent wall-clock stall FRACTION, a different (non-cored)
 * quantity that must not be mixed with this series in a
 * cross-variant/cross-env comparison. Per-TID, not per-TGID (C38). */
static struct tidacc schedstat_acc;
static double schedstat_cpus;

static int schedlat_pid_probe(void)
{
    return tidacc_probe(read_tid_runqdelay);
}
static int schedlat_pid_init(void)
{
    if (tidacc_init(&schedstat_acc, read_tid_runqdelay) != 0) return -1;
    (void)intp_cpus(&schedstat_cpus, false);
    return 0;
}
static int schedlat_pid_read(metric_sample_t *out, double iv)
{
    if (!schedstat_acc.valid || iv <= 0.0) return -1;

    double waited = 0.0; /* ns in a second */
    int rc = tidacc_scan(&schedstat_acc, read_tid_runqdelay, iv, &waited);

    if (rc != 0) return rc;
    if (intp_cpus(&schedstat_cpus, false) != 0) return METRIC_REBASED;
    out->value = clamp_pct(waited / (1.0e9 * schedstat_cpus) * 100.0);
    out->status = METRIC_STATUS_OK;
    out->backend_id = "schedstat_pid";
    out->note = NULL;
    return 0;
}
static void schedlat_pid_cleanup(void)
{
    tidacc_free(&schedstat_acc);
}

static int schedlat_sys_probe(void)
{
    return procutil_access("/proc/pressure/cpu", R_OK) == 0 ? 0 : -1;
}
static int schedlat_sys_init(void)
{
    return psi_seed(&schedlat_st, "/proc/pressure/cpu");
}
static int schedlat_sys_read(metric_sample_t *out, double iv)
{
    return psi_sample(&schedlat_st, out, iv, "psi_cpu_system");
}

#define PSI_CPU_NOTE                                                           \
    "the share of the time in which a task waited, not "                       \
    "comparable with the other backends"

static backend_t schedlat_cg = {
    .backend_id  = "psi_cpu_cgroup",
    .description = "PSI cpu.pressure 'some' over the target cgroup",
    .note        = PSI_CPU_NOTE,
    .probe = schedlat_cg_probe, .init = schedlat_cg_init,
    .read  = schedlat_cg_read, .cleanup = schedlat_cg_cleanup,
};
static backend_t schedlat_pid = {
    .backend_id  = "schedstat_pid",
    .description = "per-thread /proc/<tid>/schedstat run-queue wait",
    .probe = schedlat_pid_probe, .init = schedlat_pid_init,
    .read  = schedlat_pid_read, .cleanup = schedlat_pid_cleanup,
};
static backend_t schedlat_sys = {
    .backend_id  = "psi_cpu_system",
    .description = "system PSI /proc/pressure/cpu 'some'",
    .scope       = "system",
    .note        = PSI_CPU_NOTE,
    .probe = schedlat_sys_probe, .init = schedlat_sys_init,
    .read  = schedlat_sys_read, .cleanup = schedlat_cg_cleanup,
};
/* Order matters: schedstat (cored, eBPF-scale-consistent) is PREFERRED; the
 * PSI cpu.pressure backends are fallbacks whose 'some' stall fraction is on
 * a different (non-cored) scale and carry a distinct backend_id so the
 * divergence is visible in the output provenance (DESIGN §5.2). */
static metric_t schedlat_m = {
    .metric_name = "schedlat",
    .backends = {&schedlat_pid, &schedlat_cg, &schedlat_sys},
    .n_backends = 3,
};
metric_t *metric_schedlat(void) { return &schedlat_m; }

/* ---------------- psi_mem (memory.pressure / /proc/pressure/memory) ----------
 */

static psi_state_t psi_mem_st;

static int psi_mem_cg_probe(void)
{
    char p[PROCUTIL_CGROUP_FILE_LEN];

    return cg_psi_path("memory.pressure", p, sizeof(p));
}
static int psi_mem_cg_init(void)
{
    char p[PROCUTIL_CGROUP_FILE_LEN];

    if (cg_psi_path("memory.pressure", p, sizeof(p)) != 0) return -1;
    return psi_seed(&psi_mem_st, p);
}
static int psi_mem_cg_read(metric_sample_t *out, double iv)
{
    return psi_sample(&psi_mem_st, out, iv, "psi_mem_cgroup");
}
static void psi_mem_cleanup(void)
{
    psi_mem_st.valid = 0;
}

static int psi_mem_sys_probe(void)
{
    return procutil_access("/proc/pressure/memory", R_OK) == 0 ? 0 : -1;
}
static int psi_mem_sys_init(void)
{
    return psi_seed(&psi_mem_st, "/proc/pressure/memory");
}
static int psi_mem_sys_read(metric_sample_t *out, double iv)
{
    return psi_sample(&psi_mem_st, out, iv, "psi_mem_system");
}

static backend_t psi_mem_cg = {
    .backend_id  = "psi_mem_cgroup",
    .description = "PSI memory.pressure 'some' over the target cgroup",
    .probe = psi_mem_cg_probe, .init = psi_mem_cg_init,
    .read  = psi_mem_cg_read, .cleanup = psi_mem_cleanup,
};
static backend_t psi_mem_sys = {
    .backend_id  = "psi_mem_system",
    .description = "system PSI /proc/pressure/memory 'some'",
    .scope       = "system",
    .probe = psi_mem_sys_probe, .init = psi_mem_sys_init,
    .read  = psi_mem_sys_read, .cleanup = psi_mem_cleanup,
};
static metric_t psi_mem_m = {
    .metric_name = "psi_mem",
    .backends = {&psi_mem_cg, &psi_mem_sys},
    .n_backends = 2,
};
metric_t *metric_psi_mem(void) { return &psi_mem_m; }

/* ---------------- psi_io (io.pressure / /proc/pressure/io) -------------------
 */

static psi_state_t psi_io_st;

static int psi_io_cg_probe(void)
{
    char p[PROCUTIL_CGROUP_FILE_LEN];

    return cg_psi_path("io.pressure", p, sizeof(p));
}
static int psi_io_cg_init(void)
{
    char p[PROCUTIL_CGROUP_FILE_LEN];

    if (cg_psi_path("io.pressure", p, sizeof(p)) != 0) return -1;
    return psi_seed(&psi_io_st, p);
}
static int psi_io_cg_read(metric_sample_t *out, double iv)
{
    return psi_sample(&psi_io_st, out, iv, "psi_io_cgroup");
}
static void psi_io_cleanup(void)
{
    psi_io_st.valid = 0;
}

static int psi_io_sys_probe(void)
{
    return procutil_access("/proc/pressure/io", R_OK) == 0 ? 0 : -1;
}
static int psi_io_sys_init(void)
{
    return psi_seed(&psi_io_st, "/proc/pressure/io");
}
static int psi_io_sys_read(metric_sample_t *out, double iv)
{
    return psi_sample(&psi_io_st, out, iv, "psi_io_system");
}

static backend_t psi_io_cg = {
    .backend_id  = "psi_io_cgroup",
    .description = "PSI io.pressure 'some' over the target cgroup",
    .probe = psi_io_cg_probe, .init = psi_io_cg_init,
    .read  = psi_io_cg_read, .cleanup = psi_io_cleanup,
};
static backend_t psi_io_sys = {
    .backend_id  = "psi_io_system",
    .description = "system PSI /proc/pressure/io 'some'",
    .scope       = "system",
    .probe = psi_io_sys_probe, .init = psi_io_sys_init,
    .read  = psi_io_sys_read, .cleanup = psi_io_cleanup,
};
static metric_t psi_io_m = {
    .metric_name = "psi_io",
    .backends = {&psi_io_cg, &psi_io_sys},
    .n_backends = 2,
};
metric_t *metric_psi_io(void) { return &psi_io_m; }

/* ---------------- schedthr (cpu.stat throttled_usec, cgroup-only) ------------
 */

static struct {
    int valid;
    unsigned long long prev_us;
    char path[PROCUTIL_CGROUP_FILE_LEN];
} schedthr_st;

static int schedthr_probe(void)
{
    const intp_target_t *t = intp_target_get();

    if (!t || !t->cgroup_path) return -1; /* no system analogue */
    char p[PROCUTIL_CGROUP_FILE_LEN];

    snprintf(p, sizeof(p), "%s/cpu.stat", t->cgroup_path);
    unsigned long long v;

    return cpu_stat_throttled_us(p, &v) == 0 ? 0 : -1;
}
static int schedthr_init(void)
{
    const intp_target_t *t = intp_target_get();

    snprintf(schedthr_st.path, sizeof(schedthr_st.path), "%s/cpu.stat",
             t->cgroup_path);
    if (cpu_stat_throttled_us(schedthr_st.path, &schedthr_st.prev_us) != 0)
        return -1;
    schedthr_st.valid = 1;
    return 0;
}
static int schedthr_read(metric_sample_t *out, double iv)
{
    if (!schedthr_st.valid) return -1;
    unsigned long long cur = 0, d = 0;

    if (cpu_stat_throttled_us(schedthr_st.path, &cur) != 0) return -1;
    if (intp_count(&schedthr_st.prev_us, cur, &d) != 0) return METRIC_REBASED;

    double iv_us = iv * 1.0e6;

    out->value = (iv_us > 0.0) ? clamp_pct((double)d / iv_us * 100.0) : 0.0;
    out->status = METRIC_STATUS_OK;
    out->backend_id = "cpu.stat";
    out->note = NULL;
    return 0;
}
static void schedthr_cleanup(void)
{
    schedthr_st.valid = 0;
}

static backend_t schedthr_b = {
    .backend_id  = "cpu.stat",
    .description = "CFS throttled_usec over the target cgroup",
    .probe = schedthr_probe, .init = schedthr_init,
    .read  = schedthr_read, .cleanup = schedthr_cleanup,
};
static metric_t schedthr_m = {
    .metric_name = "schedthr",
    .backends = {&schedthr_b},
    .n_backends = 1,
};
metric_t *metric_schedthr(void) { return &schedthr_m; }

/* ---------------- steal (/proc/stat field 8, VM-global) ----------------------
 */

static struct {
    int valid;
    unsigned long long prev;
    double cpus;
} steal_st;

static int steal_probe(void)
{
    unsigned long long now;

    return proc_stat_steal(&now);
}
static int steal_init(void)
{
    if (proc_stat_steal(&steal_st.prev) != 0) return -1;
    (void)intp_cpus(&steal_st.cpus, false);
    steal_st.valid = 1;
    return 0;
}
static int steal_read(metric_sample_t *out, double iv)
{
    unsigned long long now, stolen = 0;

    if (!steal_st.valid || iv <= 0 || proc_stat_steal(&now) != 0) return -1;

    int back = intp_count(&steal_st.prev, now, &stolen);

    if (intp_cpus(&steal_st.cpus, false) != 0 || back) return METRIC_REBASED;

    /* Of the time that has passed, which the sum of the fields is not
     * (cpu.c). */
    out->value = clamp_pct((double)stolen /
                           (procutil_ticks(iv) * steal_st.cpus) * 100.0);
    out->status = METRIC_STATUS_OK;
    out->backend_id = "proc_stat";
    out->note = NULL;
    return 0;
}
static void steal_cleanup(void)
{
    steal_st.valid = 0;
}

static backend_t steal_b = {
    .backend_id  = "proc_stat",
    .description = "/proc/stat field 8 (hypervisor-stolen) %",
    .scope       = "system",
    .probe = steal_probe, .init = steal_init,
    .read  = steal_read, .cleanup = steal_cleanup,
};
static metric_t steal_m = {
    .metric_name = "steal",
    .backends = {&steal_b},
    .n_backends = 1,
};
metric_t *metric_steal(void) { return &steal_m; }

/* ---------------- membw_est (LLC misses * 64B / interval -> MB/s) ------------- */

#define CACHELINE_BYTES 64.0

static struct {
    struct perfev_set misses;
    struct perfev_set clocks; /* of a cgroup, for its misses */
    int valid;
    bool generic; /* not the events of the last-level cache */
    const char *bid;
} mb;

static void mb_cleanup(void)
{
    perfev_set_free(&mb.clocks);
    perfev_set_free(&mb.misses);
    memset(&mb, 0, sizeof(mb));
}

/* Take the baseline of the counters that were opened with this result. The
 * generic misses are those of the last-level cache on Intel, but of the L1 on
 * ARM. */
static int mb_start(const char *bid, int family)
{
    if (family == PERFEV_LLC_ARCH && detect_cached()->vendor != VENDOR_INTEL) {
        errno = EOPNOTSUPP;
        family = -1;
    }
    if (family < 0 || (mb.clocks.v ? perfev_pair_start(&mb.clocks, &mb.misses)
                                   : perfev_set_start(&mb.misses)) != 0) {
        mb_cleanup();
        return -1;
    }
    mb.bid = bid;
    mb.generic = family == PERFEV_LLC_ARCH;
    mb.valid = 1;
    return 0;
}

/* membw_est does NOT reject ENV_VM: perfev_open_llc_cache* fall back to the
 * ARCHITECTURAL cache-misses event, which IS virtualized in a KVM guest
 * (C26) -- so this is exactly the metric that recovers the memory-bandwidth
 * dimension in-guest where the LL-read llcmr cannot. */
static int mb_perf_ok(int need_sys)
{
    const system_capabilities_t *c = detect_cached();

    /* All that a core of AMD counts is the misses of the L2. */
    if (!c->perf_usable || c->vendor == VENDOR_AMD) return -1;
    if (c->perf_paranoid > (need_sys ? 0 : 1) && !perfev_privileged())
        return -1;
    return 0;
}

/* cgroup-mode: one architectural/LL miss counter per online CPU. */
static int mb_cg_probe(void)
{
    const intp_target_t *t = intp_target_get();

    if (!t || !t->cgroup_path) return -1;
    if (mb_perf_ok(1) != 0) return -1;
    int fd = open(t->cgroup_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    if (fd < 0) return -1;
    close(fd);
    return 0;
}
static int mb_cg_init(void)
{
    const intp_target_t *t = intp_target_get();
    int cgfd = open(t->cgroup_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    if (cgfd < 0) return -1;

    int rc = perfev_open_cpus(cgfd, perfev_open_llc_misses_cgroup, &mb.clocks,
                              &mb.misses);

    close(cgfd);
    return mb_start("membw_cgroup", rc);
}

/* hwcache: one miss counter per thread of the target's processes or,
 * system-wide, per online CPU. */
static int mb_hw_probe(void)
{
    const intp_target_t *t = intp_target_get();

    return mb_perf_ok(t->n_pids == 0 && !t->cgroup_path);
}
static int mb_hw_init(void)
{
    const intp_target_t *t = intp_target_get();

    return mb_start("perf_hwcache",
                    perfev_open_target(t->pids, t->n_pids, t->cgroup_path,
                                       perfev_open_llc_cache, NULL,
                                       &mb.misses));
}

static int mb_read(metric_sample_t *out, double iv)
{
    double misses;

    if (!mb.valid || iv <= 0.0) return -1;

    int rc = mb.clocks.v ? perfev_clocked_read(&mb.clocks, &mb.misses, iv,
                                               &misses)
                         : perfev_set_read(&mb.misses, iv, &misses);

    if (perfev_set_outdated(&mb.misses)) return METRIC_REOPEN;
    if (rc != 0) return -1;
    perfev_set_advance(&mb.clocks);
    perfev_set_advance(&mb.misses);
    /* MB/s, NOT a percentage */
    out->value = misses * CACHELINE_BYTES / iv / 1.0e6;
    out->status = METRIC_STATUS_OK;
    out->backend_id = mb.bid;
    out->note = NULL;
    return 0;
}

static backend_t membw_est_cg = {
    .backend_id  = "membw_cgroup",
    .description = "per-cgroup LLC misses * 64B / interval (cgroup-mode "
                   "perf)",
    .probe = mb_cg_probe, .init = mb_cg_init,
    .read  = mb_read, .cleanup = mb_cleanup,
};
static backend_t membw_est_hw = {
    .backend_id  = "perf_hwcache",
    .description = "LLC misses * 64B / interval (per-PID / system perf)",
    .probe = mb_hw_probe, .init = mb_hw_init,
    .read  = mb_read, .cleanup = mb_cleanup,
};
static metric_t membw_est_m = {
    .metric_name = "membw_est",
    .backends = {&membw_est_cg, &membw_est_hw},
    .n_backends = 2,
};
metric_t *metric_membw_est(void) { return &membw_est_m; }

/* ---------------- psp (involuntary preemption rate of the target's threads) --- */
/* Not Volpert's PSP, which counts switches from an observed task to PID 0 as
 * a throttling indicator; the throttling guard here is schedthr. psp sums
 * nonvoluntary_ctxt_switches (/proc/<tid>/task/<tid>/status) over every
 * thread of the target; the per-interval per-TID delta / interval =
 * involuntary preemptions/s. Per-thread stable-ABI analogue of v3.3's
 * sched_switch (prev-still-RUNNABLE) BPF counter. Scheduling-regime. */
static struct tidacc psp_acc;

static int psp_probe(void)
{
    return tidacc_probe(read_tid_nonvol);
}
static int psp_init(void)
{
    return tidacc_init(&psp_acc, read_tid_nonvol);
}
static int psp_read(metric_sample_t *out, double iv)
{
    if (!psp_acc.valid || iv <= 0.0) return -1;

    double preempted = 0.0; /* times in a second */
    int rc = tidacc_scan(&psp_acc, read_tid_nonvol, iv, &preempted);

    if (rc != 0) return rc;
    out->value = preempted;
    out->status = METRIC_STATUS_OK;
    out->backend_id = "nonvol_ctxt_pid";
    out->note = NULL;
    return 0;
}
static void psp_cleanup(void)
{
    tidacc_free(&psp_acc);
}
static backend_t psp_pid = {
    .backend_id  = "nonvol_ctxt_pid",
    .description = "per-thread /proc/<tid>/status "
                   "nonvoluntary_ctxt_switches over target, ev/s",
    .probe = psp_probe, .init = psp_init,
    .read  = psp_read, .cleanup = psp_cleanup,
};
static metric_t psp_m = {
    .metric_name = "psp",
    .backends = {&psp_pid},
    .n_backends = 1,
};
metric_t *metric_psp(void) { return &psp_m; }

/* ---------------- idle_preempt (idle-CPU takeover rate) --------------------- */
/* Not derivable per-process from /proc (idle is a global CPU concept); v3.3
 * measures it via the sched_switch BPF program. This C-ABI placeholder's probe
 * always fails, so the metric reads "--" rather than a fake 0. */
static int idle_preempt_probe(void)
{
    return -1;
}
static backend_t idle_preempt_none = {
    .backend_id  = "unavailable",
    .description = "idle-CPU takeover rate -- eBPF-only (not derivable from /proc)",
    .probe = idle_preempt_probe,
};
static metric_t idle_preempt_m = {
    .metric_name = "idle_preempt",
    .backends = {&idle_preempt_none},
    .n_backends = 1,
};
metric_t *metric_idle_preempt(void) { return &idle_preempt_m; }

/* What a value of the metric is not, for the messages at the start, or NULL. */
const char *intp_portable_note(const metric_t *p)
{
    if (!p->active) return NULL;
    if (p == &membw_est_m && mb.generic)
        return "from the generic cache events, not comparable with other hosts";
    /* A thread that goes to sleep can stay in the queue of its CPU for a while
     * since then. When it is moved to another CPU meanwhile, the kernel counts
     * from there on until it runs again. */
    if (p->active == &schedlat_pid && !detect_kernel_before(6, 12))
        return "can be far too high for threads that sleep, since Linux 6.12 "
               "and later count some of that as waiting (v3.3 measures it, for "
               "a cgroup)";
    return p->active->note;
}
