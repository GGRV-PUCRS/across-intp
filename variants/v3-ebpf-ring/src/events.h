/*
 * events.h -- the records that the BPF programs of intp.bpf.c send.
 */

#ifndef INTP_EVENTS_H
#define INTP_EVENTS_H

#include <stddef.h>
#include <stdio.h>

#include "sample.h"

/* Add a record of `size` bytes to the sums. One that is shorter than its type
 * says, or of a type that is not known, does not count. */
void events_add(struct counted *c, const void *record, size_t size);

/* One line about it, for --trace. */
void events_print(FILE *out, const void *record, size_t size);

#endif /* INTP_EVENTS_H */
