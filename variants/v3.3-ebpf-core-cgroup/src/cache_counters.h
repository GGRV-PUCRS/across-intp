/*
 * cache_counters.h: the perf events behind llcmr and membw_est, which are the
 * last-level cache references and misses of every online CPU, each with its BPF
 * program (port of intp 0.11.0, D34). v3, v3.2 and v3.3 have the same file.
 */
#ifndef INTP_CACHE_COUNTERS_H
#define INTP_CACHE_COUNTERS_H

struct bpf_link;
struct bpf_program;

typedef struct {
    struct bpf_link **links;    /* each owns its perf event */
    int n;                      /* 0 = not available */
} cache_counters_t;

#define CACHE_COUNTERS_VERBOSE 1    /* tell why an event does not open */
#define CACHE_COUNTERS_WAKEUP  2    /* v3: wake the reader on every overflow */
#define CACHE_COUNTERS_ARCH    4    /* v3.3: on Intel, the architectural events
                                     * where the last-level ones are not
                                     * supported */

/* Open both events on every online CPU, for the tasks of a cgroup (its
 * directory's descriptor) or, with cgroup_fd < 0, for all. Returns 0, or -1 and
 * leaves none open when one cannot be opened: with references of more CPUs than
 * misses the ratio would read low. */
int cache_counters_open(cache_counters_t *c, struct bpf_program *refs,
                        struct bpf_program *misses, int cgroup_fd, int flags);

void cache_counters_close(cache_counters_t *c);

#endif
