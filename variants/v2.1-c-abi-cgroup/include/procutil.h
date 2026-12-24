/*
 * procutil.h -- procfs/sysfs parsing helpers.
 *
 * Each function is side-effect-free and reads the entire target file.
 * Intended for use by the metric backends and the unit tests.
 */

#ifndef INTP_PROCUTIL_H
#define INTP_PROCUTIL_H

#include <stddef.h>
#include <sys/types.h>

int  procutil_read_file(const char *path, char *buf, size_t bufsize);
long procutil_read_long(const char *path);   /* -1 on failure */

typedef struct {
    char           name[32];
    unsigned long  reads_completed;
    unsigned long  writes_completed;
    unsigned long  read_ms;
    unsigned long  write_ms;
    unsigned long  io_ticks;          /* field 13: weighted busy time (ms) */
    unsigned long  time_in_queue;
} diskstats_entry_t;

/* Returns count of entries, or -1 on error. */
int procutil_read_diskstats(diskstats_entry_t *entries, size_t max);

typedef struct {
    char           iface[32];
    unsigned long  rx_bytes, tx_bytes;
    unsigned long  rx_packets, tx_packets;
} netdev_entry_t;

int procutil_read_netdev(netdev_entry_t *entries, size_t max);

/* Same parser as procutil_read_netdev but against an explicit path, so the
 * caller can read another task's network namespace via /proc/<pid>/net/dev
 * (per-container netp attribution). */
int procutil_read_netdev_at(const char *path, netdev_entry_t *entries, size_t max);

/* Every entry, however many: a host with many containers or a storage network
 * has more than a fixed array holds (D34). *out is malloc'd and is NULL on
 * failure. Return the count, or -1. */
int procutil_read_all_netdev(const char *path, netdev_entry_t **out);
int procutil_read_all_diskstats(diskstats_entry_t **out);

/* Sum NET_TX and NET_RX softirq columns across all CPUs. */
int procutil_read_net_softirqs(unsigned long *net_tx,
                               unsigned long *net_rx);

/* Read /proc/<pid>/stat utime + stime in jiffies. */
int procutil_read_proc_stat(pid_t pid,
                            unsigned long *utime,
                            unsigned long *stime);

/* CPU time of a process, that of its threads that have ended included. Returns
 * -1 when it is gone. */
int procutil_process_cpu_ns(pid_t pid, unsigned long long *ns);

/* The process (thread group) of a thread, from /proc/<id>/status; -1 when it
 * cannot be read. */
pid_t procutil_read_tgid(pid_t id);

/* 1 when the process is there and /proc does not show it to this user (the
 * mount option hidepid): what it uses cannot be read. 0 when it is gone. */
int procutil_is_hidden(pid_t id);

/* Read aggregate /proc/stat first line. total includes user+nice+sys+
 * idle+iowait+irq+softirq+steal+guest+guest_nice. */
int procutil_read_stat_total(unsigned long *total_jiffies,
                             unsigned long *idle_jiffies);

/* /proc/<pid>/io for read_bytes / write_bytes. */
int procutil_read_proc_io(pid_t pid,
                          unsigned long long *read_bytes,
                          unsigned long long *write_bytes);

/* Read PIDs from <cgroup_path>/cgroup.procs into out[] (up to max). Returns the
 * count. Used to (re-)populate a resctrl mon_group from a cgroup's live member
 * set. */
int procutil_read_cgroup_procs(const char *cgroup_path, pid_t *out, size_t max);

/* usage_usec of a cgroup v2 directory's cpu.stat: the CPU time of all that has
 * run in it and below it. Returns -1 when it cannot be read. */
int procutil_cgroup_cpu_usec(const char *cgroup_path, unsigned long long *usec);

/* Number of CPUs in a cpuset list such as "0-3,8,10-11"; -1 on a parse error. */
int procutil_count_cpulist(const char *list);

/* CPUs available to a cgroup v2 path: the CPU count of its
 * cpuset.cpus.effective (online CPUs when the file is absent), capped by the
 * tightest cpu.max quota/period found on the path or any ancestor. Fractional
 * when a quota applies (e.g. 1.5). Returns <= 0 when it cannot be determined. */
double procutil_cgroup_cpu_capacity(const char *cgroup_path);

/* Like procutil_read_cgroup_procs, but recurses into descendant cgroups too.
 * cgroup v2's "no internal processes" rule places a container's payload in LEAF
 * cgroups (incus/lxc, nested k8s pods), so a non-recursive read of the targeted
 * cgroup misses them. A task lives in exactly one cgroup, so the subtree union is
 * disjoint (no dedup needed). Used for the per-task portable metrics (psp,
 * per-PID schedlat) so they scope the whole container subtree, not just its root.
 * Also used by the resctrl rescan (C38): a compose suite's parent slice holds no
 * processes of its own, so a non-recursive rescan enrolled nothing. */
int procutil_read_cgroup_procs_rec(const char *cgroup_path, pid_t *out, size_t max);

/* Like procutil_read_cgroup_procs_rec, but reads cgroup.threads: every TID in the
 * subtree, not only thread-group leaders. /proc/<pid>/schedstat and the
 * *_ctxt_switches lines of /proc/<pid>/status describe ONE task_struct
 * (fs/proc/base.c proc_pid_schedstat, fs/proc/array.c
 * task_context_switch_counts), so per-task scheduler metrics must be read per
 * TID or a multi-threaded workload's worker threads are never counted (C38). */
int procutil_read_cgroup_threads_rec(const char *cgroup_path, pid_t *out, size_t max);

/* The same processes and threads, however many. A list that cannot be read
 * whole is a failure. *out is malloc'd, and may be NULL when there is none.
 * Return the count, or -1. */
int procutil_read_all_cgroup_procs(const char *cgroup_path, pid_t **out);
int procutil_read_all_cgroup_threads(const char *cgroup_path, pid_t **out);

/* List the TIDs of process `pid` from /proc/<pid>/task into out[] (up to max).
 * Returns the count; 0 if the process is gone. */
int procutil_read_proc_tasks(pid_t pid, pid_t *out, size_t max);

/* Read every ID of <path> (a resctrl group's tasks file). *out is malloc'd, and
 * may be NULL when there is none. Returns the count, or -1. */
int procutil_read_all_ids(const char *path, pid_t **out);

/* IDs of want[] that are not in have[], written to out[] (up to max) in the
 * order of want[]. Sorts have[] in place. Returns the count. */
size_t procutil_ids_missing(pid_t *have, size_t n_have, const pid_t *want,
                            size_t n_want, pid_t *out, size_t max);

#endif /* INTP_PROCUTIL_H */
