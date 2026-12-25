/*
 * programs.c -- see programs.h.
 */

#include "programs.h"

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "count.h"
#include "intp_agg.skel.h"

static bool g_quiet; /* it is not the first time that something is tried */

static int print_warnings(enum libbpf_print_level lvl, const char *fmt, va_list ap)
{
    return lvl == LIBBPF_WARN && !g_quiet ? vfprintf(stderr, fmt, ap) : 0;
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
    /* The two of cgroup_skb are attached to the target by count_sockets(). */
    bpf_program__set_autoattach(p->skel->progs.cg_skb_egress,  false);
    bpf_program__set_autoattach(p->skel->progs.cg_skb_ingress, false);
    return intp_agg_bpf__load(p->skel) == 0 ? 0 : fail("load BPF");
}

int programs_attach(struct programs *p)
{
    return intp_agg_bpf__attach(p->skel) == 0 ? 0 : fail("attach BPF programs");
}

/* Does the cgroup v2 path have its own css for controller `name`, i.e. is
 * `name` a whole token of <path>/cgroup.controllers? Per-cgroup blk trusts the
 * request owner (bio->bi_blkg) only when the target has its own io css (D25). */
static bool cgroup_has_controller(const char *path, const char *name)
{
    char file[PATH_MAX], buf[512];
    if ((size_t)snprintf(file, sizeof(file), "%s/cgroup.controllers", path) >=
        sizeof(file))
        return false;
    FILE *f = fopen(file, "r");
    if (!f) return false;
    size_t len = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[len] = '\0';
    char *left = NULL;
    for (char *tok = strtok_r(buf, " \t\n", &left); tok;
         tok = strtok_r(NULL, " \t\n", &left))
        if (strcmp(tok, name) == 0) return true;
    return false;
}

/* Attach the programs of cgroup_skb, which count the bytes of the sockets that
 * were made in the target cgroup or below it (C1). */
static bool count_sockets(struct programs *p)
{
    struct intp_agg_bpf *s = p->skel;
    int fd = open(p->cgroup, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    if (fd >= 0 && !s->links.cg_skb_egress)
        s->links.cg_skb_egress =
            bpf_program__attach_cgroup(s->progs.cg_skb_egress, fd);
    if (fd >= 0 && s->links.cg_skb_egress && !s->links.cg_skb_ingress)
        s->links.cg_skb_ingress =
            bpf_program__attach_cgroup(s->progs.cg_skb_ingress, fd);

    bool all = s->links.cg_skb_egress && s->links.cg_skb_ingress;
    /* It is tried again at each sample. */
    if (!all && !g_quiet)
        fprintf(stderr, "warning: the bytes of the target's sockets cannot be "
                        "counted (%s); netp and nets have no value until they "
                        "can\n", strerror(errno));
    g_quiet = !all;
    if (fd >= 0) close(fd);
    return all;
}

int programs_set_target(struct programs *p, const char *cgroup, __u64 cgid,
                        bool exact, bool sockets)
{
    struct intp_agg_bpf *s = p->skel;
    const struct intp_config cfg = {
        .target_cgid   = cgroup ? cgid : 0,
        .system_wide   = !cgroup,
        .exact_flag    = cgroup && exact,
        .target_has_io = cgroup && cgroup_has_controller(cgroup, "io"),
    };
    const __u32 key = 0;
    const __u64 before = p->cfg.target_cgid;

    if (bpf_map__update_elem(s->maps.intp_cfg_map, &key, sizeof(key), &cfg,
                             sizeof(cfg), BPF_ANY) != 0)
        return -1;
    p->cfg    = cfg;
    p->cgroup = cgroup;
    if (before)     /* or the map fills up with cgroups that are gone */
        (void)bpf_map_delete_elem(bpf_map__fd(s->maps.agg_per_cgroup), &before);

    bpf_link__destroy(s->links.cg_skb_egress);
    bpf_link__destroy(s->links.cg_skb_ingress);
    s->links.cg_skb_egress = s->links.cg_skb_ingress = NULL;
    g_quiet         = false;
    p->want_sockets = cgroup && sockets;
    p->has_sockets  = p->want_sockets && count_sockets(p);
    return 0;
}

/* agg_global (PERCPU_ARRAY[key=0]) of all CPUs: the totals of the whole host,
 * and the bytes of the target's sockets. */
static int read_host(const struct programs *p, struct intp_counters *out)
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

/* agg_per_cgroup[cgid], a plain HASH. There is none as long as nothing was
 * charged to the target: all zero. */
static int read_mine(const struct programs *p, struct intp_counters *out)
{
    memset(out, 0, sizeof(*out));
    if (!p->cgroup) return 0;
    return bpf_map_lookup_elem(bpf_map__fd(p->skel->maps.agg_per_cgroup),
                               &p->cfg.target_cgid, out) == 0 ||
           errno == ENOENT ? 0 : -1;
}

int programs_read(struct programs *p, struct counted *since)
{
    const double at = intp_now();
    struct intp_counters host, mine;

    if (read_host(p, &host) != 0 || read_mine(p, &mine) != 0) return -1;
    counters_diff(&host, &p->host, &since->host);
    counters_diff(&mine, &p->mine, &since->mine);
    since->sec     = at - p->at;
    since->sockets = p->has_sockets;
    p->host = host;
    p->mine = mine;
    p->at   = at;
    if (p->want_sockets && !p->has_sockets) p->has_sockets = count_sockets(p);
    return 0;
}

void programs_unload(struct programs *p)
{
    if (p->skel) intp_agg_bpf__destroy(p->skel); /* and the links */
    memset(p, 0, sizeof(*p));
}
