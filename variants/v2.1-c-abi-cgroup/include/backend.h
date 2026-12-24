/*
 * backend.h -- Backend interface and registry for V2 metrics.
 *
 * A backend is a (probe, init, read, cleanup) tuple that knows how to
 * collect one metric through one specific kernel interface. Multiple
 * backends per metric form an ordered fallback chain.
 *
 * Lifecycle:
 *   probe()   -- 0 if usable on this host (cheap, no side effects)
 *   init()    -- 0 on success, allocates resources (fds, mon_groups, ...) and
 *                takes the baseline of a counter
 *   read()    -- fills *out with what the counters show over interval_sec, the
 *                time since the backend last took its baseline, takes a new one
 *                and returns 0. A negative return means that it read nothing and
 *                left the baseline as it was, so the next value covers this time
 *                too. METRIC_REBASED means a new baseline and no value (D35),
 *                and METRIC_REOPEN that the backend has to be opened again: what
 *                it was opened for has ended, while the target has something
 *                else to count (D45).
 *   cleanup() -- releases all resources, must be safe to call twice
 */

#ifndef INTP_BACKEND_H
#define INTP_BACKEND_H

#include "intp.h"

#include <stdbool.h>

#define METRIC_REBASED 1
#define METRIC_REOPEN  2

typedef struct backend {
    const char *backend_id;             /* short identifier in output         */
    const char *description;            /* human-readable, for --list-backends */
    const char *scope;                  /* "system", "cgroup", "pid" or "vm":
                                         * what it measures, whatever the target
                                         * is; NULL for the target             */
    const char *note;                   /* what its value is not, or NULL      */
    int  (*probe)(void);
    int  (*init)(void);
    int  (*read)(metric_sample_t *out, double interval_sec);
    void (*cleanup)(void);
} backend_t;

/* What a counter counted since *prev, which becomes now. Returns 0, or
 * METRIC_REBASED when it is lower than before: it started over, and what it had
 * counted since the last reading is lost. */
int intp_count(unsigned long long *prev, unsigned long long now,
               unsigned long long *count);

/* The CPUs that the CPU time is compared with: the online ones, or what the
 * target cgroup may use. Returns 0, METRIC_REBASED when *cpus was another
 * number, as none is right for both parts of that interval, or -1 when nobody
 * knows. */
int intp_cpus(double *cpus, bool of_cgroup);

/* The longest clock tick of a kernel, that of CONFIG_HZ_100, in seconds. */
#define INTP_CLOCK_TICK 0.01

/* The CPU time `used` as a percentage of `all` that there is in the sample.
 * The kernel brings the time of what runs up to date only at its clock tick,
 * so a short sample can get more than all, and in what is left of all after
 * the idle time it can get less than none. *left keeps that, up to `most`,
 * for the next one. */
double intp_share(double used, double all, double most, double *left);

/* CLOCK_MONOTONIC, in seconds. */
double intp_now(void);

/* Which cgroup the target is now: the inode number of its directory, which
 * the kernel does not use twice, or 0 when it is not there. */
ino_t intp_target_cgroup(void);

/* Whether a metric was opened again since the last call. */
bool intp_was_reopened(void);

/* Targeting hint -- how the binding maps to a container/VM tenant.           */
typedef enum {
    INTP_TARGET_DEFAULT = 0,    /* system-wide, or raw --pids/--cgroup        */
    INTP_TARGET_CONTAINER,      /* --target-container: cgroup-scoped tenant   */
    INTP_TARGET_VM,             /* --target-vm: VM scope cgroup + host tap netp */
} intp_target_kind_t;

/* Target binding -- set by main before metric_init_all().                    */
typedef struct {
    pid_t       pids[INTP_MAX_PIDS];
    int         n_pids;
    const char *cgroup_path;            /* may be NULL                        */
    const char *iface;                  /* may be NULL = autodetect           */
    const char *disk;                   /* may be NULL = autodetect           */
    const char *tap_iface;              /* VM netp: host tap/vnet iface, NULL = none */
    intp_target_kind_t kind;            /* container/VM targeting hint for backends  */
    long        nic_speed_bps_override; /* 0 = use detection                  */
    long        mem_bw_max_bps_override;/* 0 = use detection                  */
    long        llc_size_bytes_override;/* 0 = use detection                  */
    long        disk_bw_max_bps_override;/* 0 = use detection/assumed default */
    int         cpu_norm_cgroup;        /* 1 = normalize cgroup cpu by the CPUs
                                         * available to the cgroup (cpuset,
                                         * cpu.max); 0 = by online CPUs (default,
                                         * original IntP semantics) */
} intp_target_t;

void intp_target_set(const intp_target_t *t);
const intp_target_t *intp_target_get(void);

/* All seven metrics -- accessors returning the singleton metric_t.            */
metric_t *metric_netp(void);
metric_t *metric_nets(void);
metric_t *metric_blk(void);
metric_t *metric_mbw(void);
metric_t *metric_llcmr(void);
metric_t *metric_llcocc(void);
metric_t *metric_cpu(void);

/* Eight VM-portable metrics (--portable-metrics, C26 / DESIGN §10). A SEPARATE
 * flag-gated benchmark: emitted only on demand, never folded into the canonical
 * 7. Order matches intp_portable_metrics() / portable.c: schedlat psi_mem
 * membw_est psi_io schedthr steal psp idle_preempt. membw_est is a RATE (MB/s),
 * psp + idle_preempt are RATES (events/s, scheduling-regime sub-family); the
 * rest are %. idle_preempt is eBPF-only -> "--" on this C-ABI variant.          */
#define INTP_N_PORTABLE 8
metric_t *metric_schedlat(void);
metric_t *metric_psi_mem(void);
metric_t *metric_membw_est(void);
metric_t *metric_psi_io(void);
metric_t *metric_schedthr(void);
metric_t *metric_steal(void);
metric_t *metric_psp(void);
metric_t *metric_idle_preempt(void);

/* Registry helpers used by main. */
metric_t **intp_all_metrics(int *n_out);

/* The 8 portable metrics in canonical order. NULL-safe; n_out set to 8.        */
metric_t **intp_portable_metrics(int *n_out);

/* Probe and select active backend. Returns 0 if at least one metric bound. */
int  metric_select_backend(metric_t *m);

/* Initialize the previously-selected backend. */
int  metric_init(metric_t *m);

/* Read latest sample using the active backend (or returns UNAVAILABLE).
 *
 * A cgroup can be removed and created again, as at the restart of a service or
 * of a container. While it is gone there is nothing to read. Then its counters
 * start from zero, and what was opened for the one before, such as perf events,
 * counts nothing more: the backend is opened again, and has no value for that
 * sample (D45). */
void metric_read(metric_t *m, metric_sample_t *out);

/* Whether the active backend measures the whole host although the target is not
 * the whole host, and what its value is not (NULL for nothing to say). */
bool metric_of_host(const metric_t *m);
const char *intp_portable_note(const metric_t *m);

/* Whether llcmr counts the generic cache events, or by the raw codes the same,
 * and whether what it counts is not the last-level cache. */
bool intp_llcmr_is_generic(void);
bool intp_llcmr_is_of_lower_level(void);

/* Say what the values of the selected backends are not: of the whole host and
 * not only of the target, a share of a guess, or another quantity (D45). */
void intp_print_caveats(FILE *f, metric_t **all, int n, metric_t **port,
                        int n_port);

/* Cleanup all backends that were init'd. Idempotent. */
void metric_cleanup(metric_t *m);

/* Override selection for --force-backend. Returns 0 if id matched. */
int  metric_force_backend(metric_t *m, const char *backend_id);

/* Disable a metric entirely (--disable-metric). */
void metric_disable(metric_t *m);

/* Public helpers shared with the unit tests -- safe to call at startup. */
/* PIDs separated by commas or blanks. Returns how many were written, up to max;
 * 0 when one item is not a PID, instead of the PIDs before it (D34). */
int  intp_parse_pid_list(const char *spec, pid_t *out, int max);
int  intp_find_pids_by_comm(const char *comm, pid_t *out, int max);

/* Bind what the target options name. It must exist: with a target that did not,
 * the profiler measured the whole host or read 0 (D34). They return 0, or
 *   -ESRCH    no process is left; one that is missing in a list is reported
 *   -EACCES   /proc does not show one to this user, or it is of another PID
 *             namespace
 *   -E2BIG    more than INTP_MAX_PIDS processes
 *   -ENOENT   no such cgroup (-ENAMETOOLONG: its path does not fit) */
int  intp_target_set_processes(intp_target_t *t, const pid_t *ids, int n);
int  intp_target_set_cgroup(intp_target_t *t, const char *path);

/* The kernel's name of a block device given as "sda", "/dev/sda" or a link such
 * as /dev/mapper/vg-lv. NULL when there is none. */
const char *intp_disk_name(const char *name);

#endif /* INTP_BACKEND_H */
