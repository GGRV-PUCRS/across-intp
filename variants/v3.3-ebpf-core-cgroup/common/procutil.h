/*
 * procutil.h -- procfs/sysfs parsing helpers.
 *
 * Each function is side-effect-free and reads the entire target file.
 * Intended for use by the metric backends and the unit tests.
 */

#ifndef INTP_PROCUTIL_H
#define INTP_PROCUTIL_H

#include <sys/types.h>

#include <dirent.h>
#include <net/if.h>
#include <stddef.h>
#include <stdio.h>

/* For the unit tests: the files of /proc and /sys are those below this
 * directory. "" goes back to the ones of the system. */
void procutil_set_root(const char *dir);

/* fopen() for reading, opendir() and access() of any path, where the tests
 * can put files of theirs in the place of those of /proc and /sys. */
FILE *procutil_open(const char *path);
DIR *procutil_opendir(const char *path);
int procutil_access(const char *path, int mode);

/* The path that these open, for any other call: path itself, or the one of
 * the tests, written to buf. */
const char *procutil_path(const char *path, char *buf, size_t size);

/* Whether a failure to read a file of /proc, with errno set to 0 before it,
 * means that the process or the device is gone. Any other one, such as the
 * lack of descriptors, says nothing about it. A process that /proc hides can
 * look like one that is gone: see procutil_is_hidden(). */
int procutil_gone(void);

/* Room for the path of a file in the cgroup of a target. A path that is cut
 * names no file, and the metric would go to what measures the whole host. */
#define PROCUTIL_CGROUP_FILE_LEN 544

int procutil_read_file(const char *path, char *buf, size_t bufsize);
long procutil_read_long(const char *path); /* -1 on failure */

typedef struct {
    char name[32];
    unsigned long reads_completed;
    unsigned long writes_completed;
    unsigned long discards_completed;
    unsigned long read_ms;
    unsigned long write_ms;
    unsigned long discard_ms;
    unsigned long in_flight; /* requests that have not ended */
    unsigned long io_ticks;  /* field 13: busy time (ms) */
    unsigned long time_in_queue;
} diskstats_entry_t;

/* Returns count of entries, or -1 on error. */
int procutil_read_diskstats(diskstats_entry_t *entries, size_t max);

typedef struct {
    char iface[32];
    unsigned long long rx_bytes, tx_bytes;
    unsigned long long rx_packets, tx_packets;
} netdev_entry_t;

int procutil_read_netdev(netdev_entry_t *entries, size_t max);

/* Same parser as procutil_read_netdev but against an explicit path, so
 * the caller can read another task's network namespace via
 * /proc/<pid>/net/dev (per-container netp attribution). */
int procutil_read_netdev_at(const char *path, netdev_entry_t *entries,
                            size_t max);

/* Every entry, however many: a host with many containers or a storage
 * network has more than a fixed array holds. The processes and threads are
 * those of the cgroup and of all below it, and a list that cannot be read
 * whole is a failure; the IDs are those of a file such as the tasks of a
 * resctrl group. A thread or a process of another PID namespace has the ID 0.
 * *out is malloc'd, and may be NULL when there is nothing to return. Return
 * the count, or -1. */
int procutil_read_all_netdev(const char *path, netdev_entry_t **out);
int procutil_read_all_diskstats(diskstats_entry_t **out);
int procutil_read_all_cgroup_procs(const char *cgroup_path, pid_t **out);
int procutil_read_all_cgroup_threads(const char *cgroup_path, pid_t **out);

/* The same, and `listed` gets those of each cgroup right after they are read:
 * with many cgroups, a thread can have ended when all have been read. */
typedef void (*procutil_ids_fn)(const pid_t *ids, size_t n, void *arg);
int procutil_list_cgroup_threads(const char *cgroup_path, pid_t **out,
                                 procutil_ids_fn listed, void *arg);
int procutil_read_all_ids(const char *path, pid_t **out);

/* The name in sysfs of the interface that has `name`, also as an alternative
 * one (enp7s0 of eth0). Returns 0, or -1 with the reason in errno. */
int procutil_iface_name(const char *name, char out[IF_NAMESIZE]);

/* Sum NET_TX and NET_RX softirq columns across all CPUs. */
int procutil_read_net_softirqs(unsigned long *net_tx, unsigned long *net_rx);

/* Whether /proc shows another PID namespace than that of IntP, as after
 * unshare --pid without --mount-proc. The kernel takes the IDs that are there
 * for its own, which are those of other processes. */
int procutil_is_foreign(void);

/* The process (thread group) that `id` belongs to: /proc/<id> exists for
 * the ID of any thread. -1 when it is gone or cannot be read. */
pid_t procutil_read_tgid(pid_t id);

/* Whether the process exists and /proc hides it from this user (hidepid).
 * No backend can read such a process. */
int procutil_is_hidden(pid_t id);

/* Whether the thread has ended, also when nobody has collected its exit
 * status yet and /proc still lists it. */
int procutil_has_ended(pid_t id);

/* The same for a process: whether all of its threads have ended. */
int procutil_process_has_ended(pid_t pid);

/* The last PID that the kernel has given to a thread in the PID namespace of
 * this process, or -1. While it stays the same no thread has started there,
 * but for one whose ID its parent chose (clone3). Threads can have moved from
 * one cgroup to another. */
long procutil_last_pid(void);

/* Read /proc/<pid>/stat utime + stime in jiffies. */
int procutil_read_proc_stat(pid_t pid, unsigned long *utime,
                            unsigned long *stime);

/* The time that the CPUs were idle, iowait included, from the first line of
 * /proc/stat, in ticks. The kernel measures it, while it finds most of the
 * other fields by what runs at a timer tick: their sum is not the time that
 * has passed. */
int procutil_read_stat_idle(unsigned long long *idle);

/* The ticks of `sec` seconds, in the unit of the times in /proc (USER_HZ). */
double procutil_ticks(double sec);

/* The time since boot in these ticks, as in the start time of a process. */
unsigned long long procutil_ticks_since_boot(void);

/* /proc/<pid>/io for read_bytes / write_bytes. */
int procutil_read_proc_io(pid_t pid, unsigned long long *read_bytes,
                          unsigned long long *write_bytes);

/* Read PIDs from <cgroup_path>/cgroup.procs into out[] (up to max).
 * Returns the count. Used to (re-)populate a resctrl mon_group from a
 * cgroup's live member set. */
int procutil_read_cgroup_procs(const char *cgroup_path, pid_t *out, size_t max);

/* Like procutil_read_cgroup_procs, but recurses into descendant cgroups
 * too. cgroup v2's "no internal processes" rule places a container's
 * payload in LEAF cgroups (incus/lxc, nested k8s pods), so a
 * non-recursive read of the targeted cgroup misses them. A task lives
 * in exactly one cgroup, so the subtree union is disjoint (no dedup
 * needed). Used for target resolution and the resctrl rescan so a
 * container whose top cgroup holds no processes is still enrolled. */
int procutil_read_cgroup_procs_rec(const char *cgroup_path, pid_t *out,
                                   size_t max);

/* List the TIDs of process `pid` from /proc/<pid>/task into out[] (up to
 * max). Returns the count; 0 if the process is gone, -1 if it is there and
 * the list cannot be read. */
int procutil_read_proc_tasks(pid_t pid, pid_t *out, size_t max);

/* IDs of want[] that are not in have[], written to out[] (up to max) in
 * the order of want[]. Sorts have[] in place. Returns the count. */
size_t procutil_ids_missing(pid_t *have, size_t n_have, const pid_t *want,
                            size_t n_want, pid_t *out, size_t max);

/* Number of CPUs in a cpuset list such as "0-3,8,10-11"; -1 on a parse
 * error. */
int procutil_count_cpulist(const char *list);

/* How many CPUs are online. sysconf() has an answer of its own in musl: the
 * CPUs that IntP may run on. */
int procutil_online_cpus(void);

/* The CPU time (us) of all tasks that are or were in a cgroup and below it.
 * That of cgroup v1 is where the cpuacct controller is. Returns 0 or -1. */
int procutil_cgroup_cpu_usec(const char *cgroup_path, unsigned long long *usec);

/* The CPU time of all threads of a process, in ns, with those that have ended.
 * Returns 0, or -1 when there is no such process. */
int procutil_process_cpu_ns(pid_t pid, unsigned long long *ns);

/* CPUs available to a cgroup v2 path: the CPU count of its
 * cpuset.cpus.effective, or of the nearest ancestor's that has one (online
 * CPUs when none has), capped by the tightest cpu.max quota/period on the
 * path or any ancestor. Fractional when a quota applies (e.g. 1.5). Returns
 * <= 0 when it cannot be determined, as when the limits are those of cgroup
 * v1. Through v0.2.8 it looked for the first file in the cgroup only, and for
 * no limit at the root (D45). */
double procutil_cgroup_cpu_capacity(const char *cgroup_path);

/* Whether the path is the root of cgroup v2, where the kernel makes the files
 * from the counters of the whole host: it has no cgroup.type, which the root
 * of a cgroup namespace has. Returns 1 or 0. */
int procutil_cgroup_is_root(const char *cgroup_path);

#endif /* INTP_PROCUTIL_H */
