/*
 * perfev.h -- perf_event_open(2) wrappers used by llcmr and mbw backends.
 */

#ifndef INTP_PERFEV_H
#define INTP_PERFEV_H

#include <stdint.h>
#include <sys/types.h>

/* Open a perf event. pid/cpu rules per perf_event_open(2), but a pid of 0 is
 * refused: it would count the profiler itself. Returns fd, or -1 with errno
 * set. The returned fd is enabled+reset. */
int perfev_open(uint32_t type, uint64_t config, pid_t pid, int cpu);

/* Read raw counter value. */
int perfev_read(int fd, uint64_t *value);

/* One reading of a counter: its events, and for how long (ns) it was enabled
 * and did count. With more events open than the PMU has counters, the kernel
 * makes them take turns. */
struct perfev_count {
    uint64_t value;
    uint64_t enabled;
    uint64_t running;
};
int perfev_read_count(int fd, struct perfev_count *c);

/* Events per second between two readings, by the time that the event was
 * counted: so it does not matter that it had to take turns, nor when the other
 * counters were read. -1 when it was not counted in between, or the count
 * fell. */
double perfev_rate(const struct perfev_count *from, const struct perfev_count *to);

/* Convenience: open LL cache "loads" and "misses" for one perf_event_open
 * (pid, cpu) pair: pid > 0 with cpu == -1 counts that task on any CPU;
 * pid == -1 with cpu >= 0 counts every task on that one CPU. A system-wide
 * count therefore needs one pair per online CPU (perfev_online_cpus()),
 * summed by the caller. pid == -1 with cpu == -1 fails with EINVAL.
 * Returns PERFEV_LLC_LL for these events, or PERFEV_LLC_ARCH when the kernel
 * has none and the generic cache-references and cache-misses are open in their
 * place: those of the last level on Intel, of the L2 on AMD, of the L1 on ARM.
 * On failure both fd_loads and fd_misses are -1, return -1. */
#define PERFEV_LLC_LL   0
#define PERFEV_LLC_ARCH 1
int perfev_open_llc_cache(pid_t pid, int cpu, int *fd_loads, int *fd_misses);

/* Online CPU ids from /sys/devices/system/cpu/online, else
 * 0 .. sysconf(_SC_NPROCESSORS_ONLN) - 1. Allocates *cpus_out with malloc;
 * the caller frees it. Returns the number of CPUs (>= 1), or -1. */
int perfev_online_cpus(int **cpus_out);

/* The threads of a set of processes, for per-task events: every entry of
 * /proc/<pid>/task, each once, in ascending order. An event on a PID counts
 * its main thread and what that thread creates later. The threads that a
 * server started before the profiler would be missed, and a process whose
 * main thread only waits would read 0. A process that is gone adds nothing.
 * Allocates *tids_out with malloc; the caller frees it. Returns the count, or
 * -1 when there is no thread or the allocation fails. */
int perfev_target_threads(const pid_t *pids, int n_pids, pid_t **tids_out);

/* Convenience: open LL cache "loads" and "misses" in cgroup mode for the
 * given cgroup fd on one CPU (PERF_FLAG_PID_CGROUP). cgroup mode requires a
 * specific CPU, so the caller opens one per online CPU and sums. Returns as
 * perfev_open_llc_cache(). */
int perfev_open_llc_cache_cgroup(int cgroup_fd, int cpu,
                                 int *fd_loads, int *fd_misses);

/* A kernel PMU event alias (/sys/devices/<pmu>/events/<name>, e.g.
 * "event=0x05,umask=0xcf") resolved through the PMU's format/ directory
 * into the perf_event_attr config words. */
struct perfev_alias {
    uint64_t config[3];      /* attr.config, attr.config1, attr.config2 */
    /* Bytes per count from events/<name>.scale x .unit, or 0 when the
     * kernel gives no scale or a unit that is not a byte unit. */
    double   bytes_per_count;
};

/* perfev_resolve_alias() return values. */
#define PERFEV_ALIAS_OK       0
#define PERFEV_ALIAS_ABSENT   1    /* no events/<name> file */
#define PERFEV_ALIAS_BAD    (-1)   /* unparsable alias or format/ entry */

/* Resolve events/<name> of the PMU directory pmu_dir (a sysfs path such
 * as /sys/devices/uncore_imc_0). Each alias term "field=value" (or a bare
 * "field", value 1) is placed into the bit ranges format/<field> gives,
 * e.g. "config:0-7" or "config:8-15,32-35", low value bits first. The
 * terms config, config1 and config2 without a format/ entry set the
 * whole word. A term whose field has no format/ entry, a "?" parameter
 * placeholder, a value wider than its field, or a format/ entry outside
 * config..config2 make the alias PERFEV_ALIAS_BAD. */
int perfev_resolve_alias(const char *pmu_dir, const char *name,
                         struct perfev_alias *out);

/* Where perfev_open_uncore_imc_intel() took its CAS_COUNT encoding. */
#define PERFEV_IMC_SYSFS_ALIAS 0   /* events/cas_count_* aliases */
#define PERFEV_IMC_FIXED_SKX   1   /* event 0x04, umask 0x03 / 0x0c */

/* Bytes per CAS count when the kernel gives no scale: one 64 B line. */
#define PERFEV_IMC_LINE_BYTES 64.0

/* Most CAS_COUNT events opened per IMC PMU: read and write on each of
 * two DDR5 sub-channels (Granite Rapids, Sierra Forest). */
#define PERFEV_IMC_MAX_EVENTS 4

/* CAS_COUNT read and write configs of one uncore IMC PMU directory. The
 * mbw backend sums the counts of all n_events events. */
struct perfev_imc_events {
    struct perfev_alias ev[PERFEV_IMC_MAX_EVENTS];
    int    n_events;          /* 2, or 4 with per-sub-channel aliases */
    int    source;            /* PERFEV_IMC_SYSFS_ALIAS or _FIXED_SKX */
    double bytes_per_count;   /* scale of every event, > 0 */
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
    int    source;            /* _FIXED_SKX if any PMU fell back */
    double bytes_per_count;   /* common to every opened event */
    char   bad_pmu[64];       /* on -1 with errno EINVAL: offending PMU */
};

/* Convenience: open the Intel uncore IMC CAS_COUNT read and write events
 * on every uncore_imc_* PMU (free-running pseudo PMUs skipped), encoded
 * per perfev_imc_events(). Allocates fds_out via malloc; caller frees both
 * fds_out (after closing each fd). Returns number of fds (== events per
 * PMU (2 or 4) * channels) or -1 on failure; errno EINVAL means a PMU's
 * aliases were unusable (enc->bad_pmu names it) or PMUs disagree on bytes
 * per count. enc may be NULL. */
int perfev_open_uncore_imc_intel(int **fds_out,
                                 struct perfev_imc_encoding *enc);

/* The DRAM data beats, 64 bytes each, of the memory channels 0 to 7 of a
 * socket with AMD Zen to Zen 3: dram_channel_data_controller_<i> of the Linux
 * event tables. Only for the CPUs of detect_perf_amd_df(). */
#define PERFEV_AMD_DF_EVENTS 8
void perfev_amd_df_events(struct perfev_alias ev[PERFEV_AMD_DF_EVENTS]);

/* Convenience: open them on every CPU of the cpumask of amd_df. */
int perfev_open_amd_df(int **fds_out);

/* Convenience: open hnf_mc_reqs, the requests of 64 bytes to the memory
 * controllers, on every arm_cmn_* PMU. A CMN-S3 mesh has other events, and
 * then this fails. It used to open event 0x04, which is none (D39). */
int perfev_open_arm_cmn(int **fds_out);

void perfev_close(int fd);

#endif /* INTP_PERFEV_H */
