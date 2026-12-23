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
 *                too. METRIC_REBASED means a new baseline and no value (D35).
 *   cleanup() -- releases all resources, must be safe to call twice
 */

#ifndef INTP_BACKEND_H
#define INTP_BACKEND_H

#include "intp.h"

#define METRIC_REBASED 1

typedef struct backend {
    const char *backend_id;             /* short identifier in output         */
    const char *description;            /* human-readable, for --list-backends */
    int  (*probe)(void);
    int  (*init)(void);
    int  (*read)(metric_sample_t *out, double interval_sec);
    void (*cleanup)(void);
} backend_t;

/* Target binding -- set by main before metric_init_all().                    */
typedef struct {
    pid_t       pids[INTP_MAX_PIDS];
    int         n_pids;
    const char *cgroup_path;            /* may be NULL                        */
    const char *iface;                  /* may be NULL = autodetect           */
    const char *disk;                   /* may be NULL = autodetect           */
    long        nic_speed_bps_override; /* 0 = use detection                  */
    long        mem_bw_max_bps_override;/* 0 = use detection                  */
    long        llc_size_bytes_override;/* 0 = use detection                  */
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

/* VM-portable metrics (--portable-metrics, C26) -- a SEPARATE benchmark; the
 * canonical 7 above + intp_all_metrics() stay UNCHANGED. v2 backport (C27/F7):
 * system-wide / per-PID backends only (v2 has no cgroup target). Order matches
 * portable.c / intp_portable_metrics(): schedlat psi_mem membw_est psi_io
 * schedthr steal. */
#define INTP_N_PORTABLE 6
metric_t *metric_schedlat(void);
metric_t *metric_psi_mem(void);
metric_t *metric_membw_est(void);
metric_t *metric_psi_io(void);
metric_t *metric_schedthr(void);
metric_t *metric_steal(void);

/* Registry helpers used by main. */
metric_t **intp_all_metrics(int *n_out);
metric_t **intp_portable_metrics(int *n_out);

/* Probe and select active backend. Returns 0 if at least one metric bound. */
int  metric_select_backend(metric_t *m);

/* Initialize the previously-selected backend. */
int  metric_init(metric_t *m);

/* Read latest sample using the active backend (or returns UNAVAILABLE).      */
void metric_read(metric_t *m, metric_sample_t *out);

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
 *   -ENOENT   no such cgroup (-ENAMETOOLONG, -EIO: it cannot be read) */
int  intp_target_set_processes(intp_target_t *t, const pid_t *ids, int n);
int  intp_target_set_cgroup(intp_target_t *t, const char *path);

/* The kernel's name of a network interface, which can have alternative names,
 * and of a block device given as "sda", "/dev/sda" or a link such as
 * /dev/mapper/vg-lv. NULL when there is none. buf holds IF_NAMESIZE bytes. */
const char *intp_iface_name(const char *name, char *buf);
const char *intp_disk_name(const char *name);
long netp_resolve_speed(const char *iface, int *assumed_out);

#endif /* INTP_BACKEND_H */
