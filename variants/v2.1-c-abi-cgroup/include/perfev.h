/*
 * perfev.h -- perf_event_open(2) wrappers used by llcmr and mbw backends.
 */

#ifndef INTP_PERFEV_H
#define INTP_PERFEV_H

#include <sys/types.h>

#include <stdbool.h>
#include <stdint.h>

/* Open a perf event. pid/cpu rules per perf_event_open(2), but a pid of
 * 0 is refused: it would count IntP itself. Returns fd, or -1 with errno
 * set. The returned fd is enabled+reset. */
int perfev_open(uint32_t type, uint64_t config, pid_t pid, int cpu);

/* Whether IntP may count whatever kernel.perf_event_paranoid says: as root, or
 * with CAP_PERFMON or CAP_SYS_ADMIN. */
bool perfev_privileged(void);

/* One reading of a counter: its events, and for how long (ns) there was
 * something to count and it did count. The kernel makes the counters take
 * turns when more of them are open than the PMU has. */
struct perfev_count {
    uint64_t value;
    uint64_t enabled;
    uint64_t running;
};

/* When something was, in seconds. A time daemon makes CLOCK_MONOTONIC faster
 * or slower for a while to correct it, but not the raw clock. */
struct perfev_time {
    double mono, raw;
};

/* Counters that are read together and added up: one per thread, per CPU or
 * per memory channel. A free place has the fd -1. */
struct perfev_set {
    struct perfev_counter {
        int fd;
        int clock_fd; /* measures `enabled` for it, or -1 */
        pid_t tid;    /* the thread that it was opened for, or 0 */
        struct perfev_count base, now;
        /* When IntP began to read each, and when it had read it. */
        struct perfev_time base_from, now_from, base_at, now_at;
        double stood; /* for how long, at least, `enabled` stood still
				 since the baseline */
    } *v;
    int n;
    bool other_clocks; /* another set closes them */

    /* What perfev_set_outdated() goes by. */
    bool per_cpu;
    bool steady;        /* their times do not stand still for long */
    bool stops_count;   /* what happens while they do is not counted */
    char *online;       /* the CPUs that were there, or NULL if unknown */
    double slept;       /* how long (s) the machine had been suspended */
    const char *cgroup; /* the one whose threads they count, or NULL */
    struct perfev_cpu {
        double used;   /* CPU time (s) of the cgroup, or -1 */
        double missed; /* as much of it the counters did not see */
    } cpu_base, cpu_now;
};

/* Make n free places. Returns 0 or -1. */
int perfev_set_alloc(struct perfev_set *s, int n);

/* Close the counters. */
void perfev_set_free(struct perfev_set *s);

/* Read the counters as the baseline. Returns 0, or -1 when one of them
 * cannot be read. */
int perfev_set_start(struct perfev_set *s);

/* The events since the baseline, which stays the same. Those of the time in
 * which a counter was not on the PMU are estimated from the rest of its time,
 * or from the other counters when it had none or the kernel did not measure
 * it. interval is the time (s) that the caller divides them by: when IntP
 * loses its CPU between two of the counters, they are not of the same time, so
 * each one goes by that between its own readings. With 0 the events are those
 * that were counted. Returns 0, or -1 when a counter cannot be read or when
 * none of them counted what there was. */
int perfev_set_read(struct perfev_set *s, double interval, double *events);

/* The same two for loads and misses that were opened together. Those of a
 * thread, or of a CPU, are of the same time. */
int perfev_pair_start(struct perfev_set *loads, struct perfev_set *misses);
int perfev_pair_read(struct perfev_set *loads, struct perfev_set *misses,
                     double *n_loads, double *n_misses);

/* As perfev_set_read(), for counters of a cgroup, each with a clock that says
 * for how long (ns) a task of the cgroup was on its CPU. `enabled` does not:
 * the kernel can go on with it on a CPU that the cgroup has left, most of all
 * while another program reads counters of the cgroup (D59). */
int perfev_clocked_read(struct perfev_set *clocks, struct perfev_set *s,
                        double interval, double *events);

/* Make the last reading the baseline. */
void perfev_set_advance(struct perfev_set *s);

/* The counters are there for each CPU, or for a PMU of the whole machine: note
 * which CPUs are online. steady: nothing but their end stops their times for
 * longer than a moment, as the absence of a cgroup does. */
void perfev_set_watch_cpus(struct perfev_set *s, bool steady);

/* Whether, as of the last reading, the counters are no longer those that the
 * target needs, so that they have to be opened again:
 *   - A CPU went offline or came online, or the machine was suspended. The
 *     kernel removes the counters of a CPU that goes offline and does not put
 *     them back.
 *   - Every thread of the cgroup that they were opened for has ended, and the
 *     cgroup used CPU time that they did not see. They follow what a thread
 *     starts and nothing else: a service manager may start a helper in the
 *     cgroup first, and then the main process. */
bool perfev_set_outdated(const struct perfev_set *s);

/* Return values of the two LL-cache openers below. PERFEV_LLC_ARCH
 * means the model-specific LL-read events were refused (KVM vPMU) and
 * the ARCHITECTURAL cache-references/misses were opened instead: a
 * different event family, directional only, never comparable with
 * host LL-read values. */
#define PERFEV_LLC_LL 0
#define PERFEV_LLC_ARCH 1

/* Convenience: open LL cache "loads" and "misses" for one perf_event_open
 * (pid, cpu) pair: pid > 0 with cpu == -1 counts that task (and, through
 * inherit, the children it spawns later) on any CPU; pid == -1 with
 * cpu >= 0 counts every task on that one CPU. A system-wide count
 * therefore needs one pair per online CPU (perfev_online_cpus()), summed
 * by the caller. pid == -1 with cpu == -1 fails with EINVAL. Returns
 * PERFEV_LLC_LL or PERFEV_LLC_ARCH. On failure both fd_loads and
 * fd_misses are -1, return -1. */
int perfev_open_llc_cache(pid_t pid, int cpu, int *fd_loads, int *fd_misses);

/* Parse a kernel CPU list such as "0-3,8,10-11\n" (the format of
 * /sys/devices/system/cpu/online). Stores the first max CPU ids in cpus,
 * which may be NULL when max is 0, and returns how many CPUs the list
 * names (possibly more than max), 0 for an empty list, or -1 when the
 * list is malformed. */
int perfev_parse_cpulist(const char *list, int *cpus, int max);

/* Online CPU ids from /sys/devices/system/cpu/online, else
 * 0 .. sysconf(_SC_NPROCESSORS_ONLN) - 1. Allocates *cpus_out with
 * malloc; the caller frees it. Returns the number of CPUs (>= 1), or -1
 * when the allocation fails. */
int perfev_online_cpus(int **cpus_out);

/* The threads of a set of processes, for per-task events: every entry of
 * /proc/<pid>/task, each once, in ascending order. An event on a PID
 * counts its main thread and what that thread creates later. The threads
 * that a server started before IntP would be missed, and a process whose
 * main thread only waits would read 0. A process that is gone adds
 * nothing. Allocates *tids_out with malloc; the caller frees it. Returns
 * the count, or -1 when there is no thread or the allocation fails. */
int perfev_target_threads(const pid_t *pids, int n_pids, pid_t **tids_out);

/* Convenience: open LL cache "loads" and "misses" in cgroup mode for the
 * given cgroup fd on one CPU (PERF_FLAG_PID_CGROUP). cgroup mode requires a
 * specific CPU, so the caller opens one per online CPU and sums. Returns
 * PERFEV_LLC_LL or PERFEV_LLC_ARCH. On failure both fds are -1, return
 * -1. */
int perfev_open_llc_cache_cgroup(int cgroup_fd, int cpu, int *fd_loads,
                                 int *fd_misses);

/* The misses alone, with a clock for perfev_clocked_read() in the place of the
 * loads. */
int perfev_open_llc_misses_cgroup(int cgroup_fd, int cpu, int *fd_clock,
                                  int *fd_misses);

/* One of those above, or another one that opens such a pair. */
typedef int (*perfev_open_fn)(pid_t pid, int cpu, int *fd_loads,
                              int *fd_misses);

/* Open a pair for each thread of a target, on any CPU: the threads in the
 * cgroup, or those of the processes. For the whole system (neither of them),
 * open one for each online CPU: a system-wide event counts a single CPU. A
 * thread that ended, or a CPU that went offline, after the list was read has
 * a free place. Any other failure closes them all, rather than count a part
 * of the target. A thread that starts while they open may have no pair, so
 * they are opened again, up to eight times in a quarter of a second; then
 * IntP says that some may be missing. loads may be NULL when only the misses
 * are wanted. Returns PERFEV_LLC_LL, PERFEV_LLC_ARCH when any pair is of that
 * family, or -1 with errno set. */
int perfev_open_target(const pid_t *pids, int n_pids, const char *cgroup_path,
                       perfev_open_fn open_pair, struct perfev_set *loads,
                       struct perfev_set *misses);

/* The same for each online CPU, with the given pid (or cgroup fd). */
int perfev_open_cpus(pid_t pid, perfev_open_fn open_pair,
                     struct perfev_set *loads, struct perfev_set *misses);

/* A kernel PMU event alias (events/<name> of the PMU, e.g.
 * "event=0x05,umask=0xcf") resolved through the PMU's format/ directory
 * into the perf_event_attr config words. */
struct perfev_alias {
    uint64_t config[3]; /* attr.config, attr.config1, attr.config2 */
    /* Bytes per count from events/<name>.scale x .unit, or 0 when the
     * kernel gives no scale or a unit that is not a byte unit. */
    double bytes_per_count;
};

/* perfev_resolve_alias() return values. */
#define PERFEV_ALIAS_OK 0
#define PERFEV_ALIAS_ABSENT 1 /* no events/<name> file */
#define PERFEV_ALIAS_BAD -1   /* unparsable alias or format/ entry */

/* Resolve events/<name> of the PMU directory pmu_dir (a sysfs path such
 * as /sys/bus/event_source/devices/uncore_imc_0). Each alias term
 * "field=value" (or a bare "field", value 1) is placed into the bit ranges
 * format/<field> gives, e.g. "config:0-7" or "config:8-15,32-35", low value
 * bits first. The terms config, config1 and config2 without a format/ entry
 * set the whole word. A term whose field has no format/ entry, a "?"
 * parameter placeholder, a value wider than its field, or a format/ entry
 * outside config..config2 make the alias PERFEV_ALIAS_BAD. */
int perfev_resolve_alias(const char *pmu_dir, const char *name,
                         struct perfev_alias *out);

/* Where perfev_open_uncore_imc_intel() took its CAS_COUNT encoding. */
#define PERFEV_IMC_SYSFS_ALIAS 0 /* events/cas_count_* aliases */
#define PERFEV_IMC_FIXED_SKX 1   /* event 0x04, umask 0x03 / 0x0c */

/* Bytes per CAS count when the kernel gives no scale: one 64 B line. */
#define PERFEV_IMC_LINE_BYTES 64.0

/* Most CAS_COUNT events opened per IMC PMU and CPU: read and write on
 * each of two DDR5 sub-channels (Granite Rapids, Sierra Forest). */
#define PERFEV_IMC_MAX_EVENTS 4

/* CAS_COUNT read and write configs of one uncore IMC PMU directory. The
 * backend sums the counts of all n_events events. */
struct perfev_imc_events {
    struct perfev_alias ev[PERFEV_IMC_MAX_EVENTS];
    int n_events;           /* 2, or 4 with per-sub-channel aliases */
    int source;             /* PERFEV_IMC_SYSFS_ALIAS or _FIXED_SKX */
    double bytes_per_count; /* scale of every event, > 0 */
};

/* Build the CAS_COUNT configs of the IMC PMU at pmu_dir from the kernel's
 * aliases, in this order:
 *   - cas_count_read, cas_count_write (SNB-EP .. SPR/EMR): 2 events;
 *   - cas_count_{read,write}_sch{0,1} (GNR, SRF: one alias per DDR5
 *     sub-channel, event 0x05 and 0x06): 4 events;
 *   - no events/cas_count* entry at all: the fixed Skylake-SP encoding
 *     (source _FIXED_SKX, 64 B per count).
 * Returns 0, or -1 when a set is present but incomplete or malformed,
 * when the scales disagree, or when the PMU has cas_count* aliases of
 * another naming scheme: such a PMU must not be counted with a guessed
 * encoding. */
int perfev_imc_events(const char *pmu_dir, struct perfev_imc_events *ev);

/* Summary of the encoding perfev_open_uncore_imc_intel() used. */
struct perfev_imc_encoding {
    int source;             /* _FIXED_SKX if any PMU fell back */
    double bytes_per_count; /* common to every opened event */
    char bad_pmu[64];       /* on -1 with errno EINVAL: offending PMU */
};

/* Convenience: open the Intel uncore IMC CAS_COUNT read and write events
 * on every uncore_imc_* PMU, encoded per perfev_imc_events(). Allocates
 * fds_out via malloc; caller frees both fds_out (after closing each fd).
 * Returns number of fds (== events per PMU (2 or 4) * channels * cpumask
 * CPUs) or -1 when one of them cannot be opened. If enc->bad_pmu is set
 * then, the aliases of that PMU were unusable or it disagrees with another
 * on bytes per count. enc may be NULL. */
int perfev_open_uncore_imc_intel(int **fds_out,
                                 struct perfev_imc_encoding *enc);

/* The data that the AMD data fabric moves to and from DRAM, in counts of 64
 * bytes: one event per memory channel, dram_channel_data_controller_0 to _7
 * in the event lists of perf. Only Zen to Zen 3 have them, see
 * detect_perf_amd_df(). */
#define PERFEV_AMD_DF_EVENTS 8
void perfev_amd_df_events(struct perfev_alias ev[PERFEV_AMD_DF_EVENTS]);
int perfev_open_amd_df(int **fds_out);

/* The requests of the home nodes of an ARM CMN mesh to the memory controllers,
 * each of one line of 64 bytes at most. -1 for a mesh that has no
 * hnf_mc_reqs; the bandwidth of the others alone would be too low, so
 * perfev_open_arm_cmn() fails then. */
int perfev_arm_cmn_event(const char *pmu_dir, struct perfev_alias *ev);
int perfev_open_arm_cmn(int **fds_out);

void perfev_close(int fd);

#endif /* INTP_PERFEV_H */
