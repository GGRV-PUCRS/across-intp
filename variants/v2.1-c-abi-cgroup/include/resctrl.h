/*
 * resctrl.h -- thin wrapper over /sys/fs/resctrl for IntP backends.
 *
 * resctrl is the cross-vendor cache/bandwidth monitoring API:
 *   Intel CMT/MBM (4.10+), AMD QoS (5.1+ for Rome+), ARM MPAM (6.19+).
 *
 * RMID is a scarce resource (typically 32-256 per system). To keep our
 * footprint small we use one monitoring group per IntP run, named after
 * the run's PID, in each control group that has a thread of the target:
 * nearly always the default one only. Every monitored task goes into it.
 */

#ifndef INTP_RESCTRL_H
#define INTP_RESCTRL_H

#include <sys/types.h>

#include <stddef.h>

/* Shared per-target monitoring groups (D12).
 *
 * mbm_total_bytes and llc_occupancy both live in ONE mon_group's
 * mon_data, and a task can be in only one RMID -- so the mbw and llcocc
 * backends must SHARE the groups of a target. Otherwise each assigns
 * the cgroup/PID tasks to its own group and steals them from the other
 * (the loser's group ends up empty and reads 0). These calls keep the
 * groups of the active target, refcounted: the first backend to acquire
 * creates and populates them, the second reuses them, and they are removed
 * when the last releases.
 *
 *   acquire()  returns 0, or -1 with errno if over the RMID budget / a
 *              group can't be created / a thread of the target cannot join
 *              one. With no pids and no cgroup it takes the whole host (no
 *              RMID cost). Backends pass their target's pids/cgroup, which
 *              stay as they are until release(), so this module stays
 *              decoupled from the core target type. listed_at is 0, or when
 *              the pids were listed as those of a cgroup, in clock ticks
 *              since boot: what they had started before is in another one
 *              (v3 and v3.2 do that, D45). When another IntP has a
 *              thread of the target, or the kernel refuses one that has just
 *              got another control group, or for another reason that ends, it
 *              returns 0: there may be nothing to read, and rescan() tries
 *              again.
 *   rescan()   makes the groups hold the live threads of the target again,
 *              and for a cgroup no others, every sample. Returns -1 when it
 *              had to move a thread since the event was read, or could not:
 *              what that did in the wrong place is missing in the counts, or
 *              is in them. No-op for the whole host.
 *   release()  drops the refcount; removes the groups at zero. */
struct resctrl_event;
int resctrl_target_group_acquire(const pid_t *pids, size_t n_pids,
                                 unsigned long long listed_at,
                                 const char *cgroup_path);
int resctrl_target_group_rescan(const struct resctrl_event *ev);
void resctrl_target_group_release(void);

/* One event of the target, as a backend last read it: a counter for each L3
 * cache (mon_data/mon_L3_*) in each group. All zero before the first
 * reading. */
struct resctrl_counter;
struct resctrl_event {
    struct resctrl_counter *v;
    int n;
    int counting;      /* so many of them have a count */
    unsigned int gaps; /* for rescan() */
};

/* Read an event ("llc_occupancy", "mbm_total_bytes") everywhere: what the
 * counters hold now, in bytes, and what they counted per second since the last
 * reading. The sample began at `began`, interval_sec after the one of the last
 * reading; to look at the threads and to read many counters takes a while, and
 * not the same at each sample, so each counter goes by its own time.
 * Returns 0; or METRIC_REBASED, with only *held, when they are not the ones
 * of the last reading, or one started over, or there is none; or -1 with
 * errno when one cannot be read, and the last reading stays, or when the
 * kernel has no counter for a group. */
int resctrl_read_event(const char *file, struct resctrl_event *ev, double began,
                       double interval_sec, unsigned long long *held,
                       double *per_sec);
void resctrl_event_free(struct resctrl_event *ev);

#endif /* INTP_RESCTRL_H */
