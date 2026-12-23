/*
 * idset.h: lists of process and thread IDs for the resctrl group of the target
 * (port of intp 0.10.0 and 0.11.0, D27 item 9 and D34). v3, v3.2 and v3.3 have
 * the same file.
 *
 * Each reader returns the count and gives a malloc'd list, which may be NULL
 * when there is none; -1, and no list, when what is there cannot be read whole.
 */
#ifndef INTP_IDSET_H
#define INTP_IDSET_H

#include <stddef.h>
#include <sys/types.h>

/* Every ID of the file <path>. */
int idset_read_file(const char *path, pid_t **out);

/* Every ID of <file> (cgroup.procs or cgroup.threads) in a cgroup and in the
 * ones below it: cgroup v2 keeps the processes of a container or of a slice in
 * the leaves. */
int idset_read_cgroup(const char *cgroup, const char *file, pid_t **out);

/* The processes of roots[] and all that they started, each once. */
int idset_read_tree(const pid_t *roots, size_t n_roots, pid_t **out);

/* IDs of want[] that are not in have[], written to out[] (up to max) in
 * the order of want[]. Sorts have[] in place. Returns the count. */
size_t idset_missing(pid_t *have, size_t n_have, const pid_t *want,
                     size_t n_want, pid_t *out, size_t max);

#endif
