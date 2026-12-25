/*
 * programs.h -- the BPF programs of intp_agg.bpf.c and what they count.
 */

#ifndef INTP_PROGRAMS_H
#define INTP_PROGRAMS_H

#include <stdbool.h>

#include "sample.h"
#include "target.h"

struct intp_agg_bpf;

/* The struct is all zero before programs_load(). */
struct programs {
    struct intp_agg_bpf *skel;
    struct intp_counters total; /* the last reading */
    double at;                  /* when that was, see intp_now() */
    bool told_full;
};

/* Load them. Returns 0, or -1 after telling why not. */
int programs_load(struct programs *p, bool verbose);

/* Count for these processes, or without any for the whole host. To be called
 * before programs_attach(). Returns 0, or -1 after telling why not. */
int programs_set_target(struct programs *p, const target_t *t);

/* Start to count. Returns 0, or -1 after telling why not. */
int programs_attach(struct programs *p);

/* target_follow() with the list that the programs have. */
int programs_follow(struct programs *p, target_t *t);

/* target_see_end() with the same list. */
void programs_see_end(const struct programs *p, target_t *t);

/* What they counted since the last reading. Returns 0, or -1 when that cannot
 * be read, and the last reading stays. */
int programs_read(struct programs *p, struct counted *since);

void programs_unload(struct programs *p);

#endif /* INTP_PROGRAMS_H */
