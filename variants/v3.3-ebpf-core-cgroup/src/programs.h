/*
 * programs.h -- the BPF programs of intp_agg.bpf.c and what they count.
 */

#ifndef INTP_PROGRAMS_H
#define INTP_PROGRAMS_H

#include <stdbool.h>

#include "sample.h"

struct intp_agg_bpf;

/* The struct is all zero before programs_load(). */
struct programs {
    struct intp_agg_bpf *skel;
    struct intp_config cfg;          /* of the target */
    const char *cgroup;              /* its path, or NULL */
    bool want_sockets, has_sockets;  /* the programs of cgroup_skb */
    struct intp_counters host, mine; /* the last reading */
    double at;                       /* when that was, see intp_now() */
};

/* Load them. Returns 0, or -1 after telling why not. */
int programs_load(struct programs *p, bool verbose);

/* From now on the target is the cgroup v2 directory with this inode number,
 * alone (exact) or with those below it, or with cgroup NULL the whole host.
 * sockets: count the bytes of its sockets. The path stays as it is. */
int programs_set_target(struct programs *p, const char *cgroup, __u64 cgid,
                        bool exact, bool sockets);

/* Start to count. Returns 0, or -1 after telling why not. */
int programs_attach(struct programs *p);

/* What they counted since the last reading. Returns 0, or -1 when that cannot
 * be read, and the last reading stays. */
int programs_read(struct programs *p, struct counted *since);

void programs_unload(struct programs *p);

#endif /* INTP_PROGRAMS_H */
