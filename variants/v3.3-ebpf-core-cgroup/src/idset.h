/*
 * idset.h: TID lists for the resctrl rescan (port of intp 0.10.0).
 */
#ifndef INTP_IDSET_H
#define INTP_IDSET_H

#include <stddef.h>
#include <sys/types.h>

/* Read whitespace-separated IDs from <path> into out[] (up to max).
 * Returns the count; 0 when the file cannot be opened. */
int idset_read_file(const char *path, pid_t *out, size_t max);

/* IDs of want[] that are not in have[], written to out[] (up to max) in
 * the order of want[]. Sorts have[] in place. Returns the count. */
size_t idset_missing(pid_t *have, size_t n_have, const pid_t *want,
                     size_t n_want, pid_t *out, size_t max);

#endif
