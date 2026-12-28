/*
 * hardware.h -- what the CPU itself counts: the loads and misses of the
 * last-level cache (perf), and the memory traffic and the cache occupancy
 * (resctrl). No BPF program has a part in it.
 *
 * Until D45 the eBPF variants had a BPF program for the cache events, which ran
 * at one event in so many and added that number: a load with few misses read 0,
 * and one with many was slowed down by the interrupts.
 */

#ifndef INTP_HARDWARE_H
#define INTP_HARDWARE_H

#include <stdbool.h>
#include <stdio.h>
#include <sys/types.h>

#include "perfev.h"
#include "resctrl.h"

/* A cgroup with those below it, or processes with what they start, or with
 * neither the whole host. What it points to stays as it is until hw_close(). */
struct hw_target {
    const char *cgroup_path;
    const pid_t *pids;
    int n_pids;
    unsigned long long listed_at; /* of the pids, see resctrl.h */
};

/* What to open. */
#define HW_CACHE         1  /* the ratio of misses */
#define HW_MISS_TRAFFIC  2  /* and what they move, with HW_CACHE only */
#define HW_RESCTRL       4

/* The struct is all zero before the first hw_open(). */
struct hw {
    struct hw_target target;
    int what;

    enum { CACHE_NONE, CACHE_LOST, CACHE_OPEN } cache;
    struct perfev_set loads, misses;
    bool timed;        /* the misses of a cgroup go by a clock on each CPU: */
    struct perfev_set clocks, timed_misses;
    double cache_at;   /* when the baseline was read, see intp_now() */
    bool generic;      /* the events are those that Linux has for every CPU */
    bool lower_level;  /* ... or not those of the last level */

    bool groups;       /* resctrl_target_group_acquire() */
    bool has_mbm, has_occupancy;
    struct resctrl_event mbm, occupancy;
    double mbm_at;
};

/* A value that there is not is NAN. */
struct hw_sample {
    double miss_ratio;     /* misses of all loads, in percent */
    double miss_bps;       /* misses x 64 bytes, per second */
    double mbm_bps;        /* bytes from and to memory, per second */
    double occupancy;      /* bytes in the last-level caches */
};

/* Open what there is of it. Also for a target that was opened before, as when
 * its cgroup was made again. */
void hw_open(struct hw *h, const struct hw_target *t, int what);

/* What was counted since the last call, or since hw_open(). */
void hw_read(struct hw *h, struct hw_sample *out);

void hw_close(struct hw *h);

#endif /* INTP_HARDWARE_H */
