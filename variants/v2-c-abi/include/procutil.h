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

/* Same parser as procutil_read_netdev but against an explicit path. */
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

/* The processes (cgroup.procs) and threads (cgroup.threads) of a cgroup and of
 * its descendants, however many: a parent slice, and a container of incus or
 * lxc, has none of its own. A list that cannot be read whole is a failure.
 * *out is malloc'd, and may be NULL when there is none. Return the count, or
 * -1. */
int procutil_read_all_cgroup_procs(const char *cgroup_path, pid_t **out);
int procutil_read_all_cgroup_threads(const char *cgroup_path, pid_t **out);

/* List the TIDs of process `pid` from /proc/<pid>/task into out[] (up to max).
 * Returns the count; 0 if the process is gone. /proc/<pid>/schedstat describes
 * ONE task_struct (fs/proc/base.c proc_pid_schedstat), so per-task scheduler
 * metrics must be read per TID (C38). */
int procutil_read_proc_tasks(pid_t pid, pid_t *out, size_t max);

#endif /* INTP_PROCUTIL_H */
