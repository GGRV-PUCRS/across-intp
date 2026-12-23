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

/* Lower-level helper for callers that need per-domain values. */
int  resctrl_enumerate_domains(const char *group_name,
                               const char *filename,
                               char paths[][RESCTRL_PATH_MAX],
                               int max_domains);
long resctrl_sum_paths(char paths[][RESCTRL_PATH_MAX], int n_paths, int *without);

/* Make the mon_group <name> hold the threads of <cgroup_path> and of its
 * descendant cgroups (C38: a parent slice has no processes of its own), and no
 * others: one that joined since the last call is added, one that left goes
 * back to the default group. sample_idx is not used. No-op when cgroup_path is
 * NULL and for the root group. Returns 0, or -1 when the group does not hold
 * exactly the target: a list could not be read, or a thread was refused. */
int resctrl_rescan_cgroup(const char *name, const char *cgroup_path, int sample_idx);

/* Shared per-target monitoring group (D12). mbm_total_bytes and
 * llc_occupancy both live in ONE mon_group's mon_data, and a task can be
 * in only one RMID -- so the mbw and llcocc backends must SHARE a single
 * group per target, or each steals the cgroup/PID tasks from the other
 * and the loser reads 0. Refcounted: first acquire creates+populates,
 * second reuses, removed when the last releases. With no pids and no
 * cgroup it yields the root group (no RMID cost). acquire() fails, and
 * rescan() returns -1, when the group cannot hold every thread of the target:
 * its counters are then not the target's. */
int  resctrl_target_group_acquire(const pid_t *pids, size_t n_pids,
                                  const char *cgroup_path,
                                  char *out, size_t out_sz);
int  resctrl_target_group_rescan(const char *cgroup_path);
void resctrl_target_group_release(void);

#endif /* INTP_RESCTRL_H */
