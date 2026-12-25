/*
 * programs.h -- the BPF programs of intp.bpf.c, and the ring buffer with their
 * events.
 */

#ifndef INTP_PROGRAMS_H
#define INTP_PROGRAMS_H

#include <stdbool.h>

#include "sample.h"
#include "target.h"

struct intp_bpf;
struct ring_buffer;

/* The struct is all zero before programs_load(). */
struct programs {
    struct intp_bpf *skel;
    struct ring_buffer *events;
    bool trace;                 /* print each event */
    const char *nets_source;    /* the kernel function with the time of nets */

    struct counted sums;        /* of the events since the last reading */
    double at;                  /* when that was, see intp_now() */
    unsigned long long dropped; /* until then */
    bool told_full, told_dropped;
};

/* Load them, with a ring buffer of so many MiB, or as many as it has by default
 * for 0. Returns 0, or -1 after telling why not. */
int programs_load(struct programs *p, int ringbuf_mib, bool verbose);

/* Count for these processes, or without any for the whole host. To be called
 * before programs_attach(). Returns 0, or -1 after telling why not. */
int programs_set_target(struct programs *p, const target_t *t);

/* Start to count. Returns 0, or -1 after telling why not. */
int programs_attach(struct programs *p);

/* target_follow() with the list that the programs have. */
int programs_follow(struct programs *p, target_t *t);

/* target_see_end() with the same list. */
void programs_see_end(const struct programs *p, target_t *t);

/* Take events out of the ring buffer. Without any, wait for the next ones, for
 * `sec` seconds at most, and also return when a signal comes. */
void programs_wait(struct programs *p, double sec);

/* What the events since the last reading add up to. */
void programs_read(struct programs *p, struct counted *since);

void programs_unload(struct programs *p);

#endif /* INTP_PROGRAMS_H */
