/*
 * resctrl.h -- resctrl helper for V3.
 *
 * V3 collects software metrics through eBPF, but hardware metrics (mbw,
 * llcocc) must go through the resctrl filesystem: eBPF cannot touch the
 * RDT/MPAM MSRs under the kernel verifier. The helper here creates a
 * mon_group, puts the threads of the target in it, and sums counter files
 * across all mon_L3_* domains at every sample.
 *
 * API shape mirrors what the V3 spec asks for:
 *   resctrl_target_group()      -- mon_group with the threads of the target
 *   resctrl_use_root_group()    -- the whole system
 *   resctrl_read_mbm_delta()    -- normalized utilization %, delta since last call
 *   resctrl_read_llcocc()       -- normalized occupancy %, current reading
 *   resctrl_destroy_group()     -- rmdir + free
 */

#ifndef INTP_V3_RESCTRL_H
#define INTP_V3_RESCTRL_H

#include <stddef.h>
#include <sys/types.h>

#include "detect.h"

#define RESCTRL_PATH_MAX    384
#define RESCTRL_MAX_DOMAINS 32

typedef struct resctrl_group resctrl_group_t;

/* Mount /sys/fs/resctrl if needed. Returns 0 on success, -1 otherwise. */
int resctrl_ensure_mounted(void);

/* Create a monitoring group that holds the threads of the target, all of them
 * and no others, and return an opaque handle: the threads of a cgroup and of
 * the cgroups below it, or, when cgroup is NULL, those of the processes pids[]
 * and of all that they started. NULL on failure, with a warning when it is the
 * kernel that refuses a thread: the counters would not be the target's (D34).
 * The handle tracks the previous mbm sample so resctrl_read_mbm_delta() can
 * compute a delta across intervals. */
resctrl_group_t *resctrl_target_group(const char *name, const char *cgroup,
                                      const pid_t *pids, size_t n_pids);

/* Make the group hold the threads that the cgroup and the ones below it have
 * now (D27 item 9). A task forked inside the group inherits it, but one that
 * enters the cgroup from outside (an exec into a container, a shell that writes
 * cgroup.procs) does not, and one that leaves takes it along. Writes only the
 * threads that changed. No-op for the root group. Returns 0, or -1 when the
 * group is not the target's for now. */
int resctrl_rescan_cgroup(resctrl_group_t *g, const char *cgroup);

/* Return a handle pointing at the resctrl root group (system-wide).
 * The root group's tasks file already contains every task on the
 * system by default, so its mon_data reflects aggregate bandwidth and
 * occupancy. Use this when running without --pid to detect interference
 * anywhere on the box. The destroy path is a no-op for the root handle. */
resctrl_group_t *resctrl_use_root_group(void);

/* Read MBM and compute normalized utilization over the interval.
 *   returned value: (delta_bytes / interval_sec) / max_bw_bps * 100
 * NAN when the counter cannot be read, and on the first call, which has no
 * previous sample to diff against.
 * interval_sec is the wall-clock interval since the last call by the caller.
 * caps is used for max bandwidth and whether MBM is available. */
double resctrl_read_mbm_delta(resctrl_group_t *g,
                              const system_capabilities_t *caps,
                              double interval_sec);

/* Current LLC occupancy as percentage of LLC size in caps. Returns NAN
 * if llcocc is unavailable. */
double resctrl_read_llcocc(resctrl_group_t *g,
                           const system_capabilities_t *caps);

/* Raw readers (sum across mon_L3_* domains). -1 on error. */
long resctrl_raw_mbm_total(const resctrl_group_t *g);
long resctrl_raw_llcocc(const resctrl_group_t *g);

/* Tear down the monitoring group: removes /sys/fs/resctrl/mon_groups/<name>
 * and frees the handle. Safe to call with NULL. */
void resctrl_destroy_group(resctrl_group_t *g);

/* RMID accounting (for capability reporting). */
int resctrl_max_rmids(void);
int resctrl_rmids_in_use(void);

#endif /* INTP_V3_RESCTRL_H */
