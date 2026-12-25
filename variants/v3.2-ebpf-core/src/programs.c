/*
 * programs.c -- see programs.h.
 */

#include "programs.h"

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "count.h"
#include "intp_agg.skel.h"

static int print_warnings(enum libbpf_print_level lvl, const char *fmt, va_list ap)
{
    return lvl == LIBBPF_WARN ? vfprintf(stderr, fmt, ap) : 0;
}

static int fail(const char *what)
{
    fprintf(stderr, "failed to %s: %s\n", what, strerror(errno));
    return -1;
}

int programs_load(struct programs *p, bool verbose)
{
    if (!verbose) libbpf_set_print(print_warnings);
    p->skel = intp_agg_bpf__open();
    if (!p->skel) return fail("open BPF skeleton");
    return intp_agg_bpf__load(p->skel) == 0 ? 0 : fail("load BPF");
}

/* With the first n processes of the target, next to those in descendant_tgids. */
static int write_config(struct programs *p, const target_t *t, int n)
{
    struct intp_config cfg = { .system_wide = t->n == 0 };
    const __u32 key = 0;

    while (cfg.num_target_pids < INTP_MAX_PIDS && (int)cfg.num_target_pids < n) {
        cfg.target_pids[cfg.num_target_pids] = (__u32)t->pids[cfg.num_target_pids];
        cfg.num_target_pids++;
    }
    return bpf_map__update_elem(p->skel->maps.intp_cfg_map, &key, sizeof(key), &cfg,
                                sizeof(cfg), BPF_ANY) == 0
               ? 0 : fail("write intp_config");
}

int programs_set_target(struct programs *p, const target_t *t)
{
    return write_config(p, t, t->n);
}

int programs_attach(struct programs *p)
{
    return intp_agg_bpf__attach(p->skel) == 0 ? 0 : fail("attach BPF programs");
}

int programs_follow(struct programs *p, target_t *t)
{
    const int later = target_follow(t, bpf_map__fd(p->skel->maps.descendant_tgids));

    /* The map has all of them now, and loses each when it is gone. The list of
     * the configuration would count another program that gets its ID (D49). */
    return later < 0 || write_config(p, t, 0) != 0 ? -1 : later;
}

void programs_see_end(const struct programs *p, target_t *t)
{
    target_see_end(t, bpf_map__fd(p->skel->maps.descendant_tgids),
                   &p->skel->bss->started);
}

/* agg_global (PERCPU_ARRAY[key=0]) of all CPUs. It is never set back to zero:
 * the programs could be adding to it. */
static int read_total(const struct programs *p, struct intp_counters *out)
{
    int n_cpus = libbpf_num_possible_cpus();
    if (n_cpus <= 0) return -1;

    struct intp_counters *per_cpu = calloc((size_t)n_cpus, sizeof(*per_cpu));
    if (!per_cpu) return -1;

    const __u32 key = 0;
    int rc = bpf_map_lookup_elem(bpf_map__fd(p->skel->maps.agg_global), &key,
                                 per_cpu);
    if (rc == 0) counters_sum(out, per_cpu, n_cpus);
    free(per_cpu);
    return rc == 0 ? 0 : -1;
}

int programs_read(struct programs *p, struct counted *since)
{
    const double at = intp_now();
    struct intp_counters total;

    if (p->skel->bss->untracked > 0 && !p->told_full) {
        fprintf(stderr, "warning: the target has more than %u processes; "
                        "some of them do not count\n",
                bpf_map__max_entries(p->skel->maps.descendant_tgids));
        p->told_full = true;
    }
    if (read_total(p, &total) != 0) return -1;
    counters_diff(&total, &p->total, &since->n);
    since->sec = at - p->at;
    p->total = total;
    p->at    = at;
    return 0;
}

void programs_unload(struct programs *p)
{
    if (p->skel) intp_agg_bpf__destroy(p->skel); /* and the links */
    memset(p, 0, sizeof(*p));
}
