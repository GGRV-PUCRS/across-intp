/*
 * programs.c -- see programs.h.
 */

#include "programs.h"

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "count.h"
#include "events.h"
#include "intp.bpf.h"
#include "intp.skel.h"

static int print_warnings(enum libbpf_print_level lvl, const char *fmt, va_list ap)
{
    return lvl == LIBBPF_WARN ? vfprintf(stderr, fmt, ap) : 0;
}

static int fail(const char *what)
{
    fprintf(stderr, "failed to %s: %s\n", what, strerror(errno));
    return -1;
}

static bool kernel_has(const char *function)
{
    char line[512], name[256];
    bool found = false;
    FILE *f = fopen("/proc/kallsyms", "r");     /* address, type, name */

    if (!f) return false;
    while (!found && fgets(line, sizeof(line), f))
        found = sscanf(line, "%*s %*c %255s", name) == 1 &&
                strcmp(name, function) == 0;
    fclose(f);
    return found;
}

/* The function is napi_poll in some kernels and __napi_poll in others, and the
 * program of one that is not there would keep all of them from starting. */
static void choose_napi_poll(struct programs *p, bool verbose)
{
    const bool plain = kernel_has("napi_poll");
    const bool other = !plain && kernel_has("__napi_poll");

    bpf_program__set_autoload(p->skel->progs.kp_napi_poll_enter,     plain);
    bpf_program__set_autoload(p->skel->progs.krp_napi_poll_exit,     plain);
    bpf_program__set_autoload(p->skel->progs.kp_napi_poll_alt_enter, other);
    bpf_program__set_autoload(p->skel->progs.krp_napi_poll_alt_exit, other);
    p->nets_source = plain ? "kprobe:napi_poll"
                   : other ? "kprobe:__napi_poll"
                           : "degraded(tx-only-no-napi-symbol)";
    if (!plain && !other && verbose)
        fprintf(stderr, "warn: neither napi_poll nor __napi_poll found; nets RX "
                        "latency path disabled\n");
}

int programs_load(struct programs *p, int ringbuf_mib, bool verbose)
{
    if (!verbose) libbpf_set_print(print_warnings);
    p->skel = intp_bpf__open();
    if (!p->skel) return fail("open BPF skeleton");
    if (ringbuf_mib > 0)
        bpf_map__set_max_entries(p->skel->maps.events,
                                 (__u32)ringbuf_mib * 1024 * 1024);
    choose_napi_poll(p, verbose);
    return intp_bpf__load(p->skel) == 0 ? 0 : fail("load BPF");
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

static int on_event(void *ctx, void *record, size_t size)
{
    struct programs *p = ctx;
    if (p->trace) events_print(stderr, record, size);
    events_add(&p->sums, record, size);
    return 0;
}

int programs_attach(struct programs *p)
{
    p->events = ring_buffer__new(bpf_map__fd(p->skel->maps.events), on_event, p, NULL);
    if (!p->events) return fail("create ring_buffer");
    return intp_bpf__attach(p->skel) == 0 ? 0 : fail("attach BPF programs");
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

void programs_wait(struct programs *p, double sec)
{
    /* Not for long: a signal can come just before, and would not end it. */
    ring_buffer__poll(p->events, (int)ceil(fmin(sec, 0.2) * 1e3));
}

void programs_read(struct programs *p, struct counted *since)
{
    ring_buffer__consume(p->events);

    const double at = intp_now();
    const unsigned long long dropped = p->skel->bss->dropped;

    *since = p->sums;
    since->sec = at - p->at;
    memset(&p->sums, 0, sizeof(p->sums));

    if (p->skel->bss->untracked > 0 && !p->told_full) {
        fprintf(stderr, "warning: the target has more than %u processes; "
                        "some of them do not count\n",
                bpf_map__max_entries(p->skel->maps.descendant_tgids));
        p->told_full = true;
    }
    /* The first reading only starts the first interval. */
    if (p->at > 0.0 && dropped > p->dropped && !p->told_dropped) {
        fprintf(stderr, "warning: the ring buffer was full, and events were lost: "
                        "netp, nets, blk and cpu can be too low (--ringbuf-size)\n");
        p->told_dropped = true;
    }
    p->dropped = dropped;
    p->at      = at;
}

void programs_unload(struct programs *p)
{
    ring_buffer__free(p->events);
    if (p->skel) intp_bpf__destroy(p->skel);    /* and the links */
    memset(p, 0, sizeof(*p));
}
