/*
 * resctrl.h -- thin wrapper over /sys/fs/resctrl for IntP backends.
 *
 * resctrl is the cross-vendor cache/bandwidth monitoring API:
 *   Intel CMT/MBM (4.10+), AMD QoS (5.1+ for Rome+), ARM MPAM (6.19+).
 *
 * RMID is a scarce resource (typically 32-256 per system). To keep our
 * footprint small we use a single monitoring group per IntP run, named
 * after the run's PID, and assign every monitored task into it.
 */

#ifndef INTP_RESCTRL_H
#define INTP_RESCTRL_H

#include <sys/types.h>
#include <stddef.h>

#define RESCTRL_PATH_MAX     384
#define RESCTRL_MAX_DOMAINS  32

/* Mount /sys/fs/resctrl if needed and possible. Returns 0 on success or
 * if already mounted; -1 if not mountable (no perms / no kernel support). */
int resctrl_ensure_mounted(void);

/* Create a monitoring group "<name>" under /sys/fs/resctrl/mon_groups/.
 * Idempotent: returns 0 if it already exists. */
int resctrl_create_mongroup(const char *name);

/* Write every thread of the PIDs and of their descendants to <group>/tasks.
 * Returns 0 if one was accepted and none refused; a thread that ended meanwhile
 * (ESRCH) is neither. */
int resctrl_assign_pids(const char *name,
                        const pid_t *pids,
                        size_t n_pids);

/* Sum a counter file (e.g. "llc_occupancy", "mbm_total_bytes",
 * "mbm_local_bytes") across every mon_L3_* domain in the group.
 * Returns -1 when none has a count, otherwise the summed value (bytes).
 * *without is the number of domains that gave none, as the kernel answers
 * "Unavailable" where the group has had no traffic yet and, on AMD, while the
 * CPU has given the counter to another group. */
long resctrl_read_llc_occupancy(const char *name, int *without);
long resctrl_read_mbm_total(const char *name, int *without);
long resctrl_read_mbm_local(const char *name, int *without);

/* Remove monitoring group. Safe to call when it doesn't exist. */
int resctrl_remove_mongroup(const char *name);

/* RMID budget */
int resctrl_max_rmids(void);          /* num_rmids from info, -1 if unknown   */
int resctrl_rmids_in_use(void);       /* count CTRL_MON + mon_groups, -1 err  */

/* The monitoring group of the target, shared by mbw and llcocc: a task can be
 * in only one RMID, so with a group each the second one took the threads from
 * the first, whose counters then stood still (D12, D34). The first acquire
 * creates it with every thread of the target, as it is then; the last release
 * removes it. Without PIDs it is the root group (no RMID cost). acquire()
 * fails when the group cannot hold every thread of the target: its counters
 * are then not the target's. */
int  resctrl_target_group_acquire(const pid_t *pids, size_t n_pids,
                                  const char *cgroup_path,
                                  char *out, size_t out_sz);
void resctrl_target_group_release(void);

/* Lower-level helper for callers that need per-domain values. */
int  resctrl_enumerate_domains(const char *group_name,
                               const char *filename,
                               char paths[][RESCTRL_PATH_MAX],
                               int max_domains);
long resctrl_sum_paths(char paths[][RESCTRL_PATH_MAX], int n_paths, int *without);

#endif /* INTP_RESCTRL_H */
