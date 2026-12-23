/*
 * target.h: the processes that --pids or --cgroup names, and the kernel side's
 * list of them (port of intp 0.11.0, D34). v3 and v3.2 have the same file.
 */
#ifndef INTP_TARGET_H
#define INTP_TARGET_H

#include <sys/types.h>

#define TARGET_MAX_PROCESSES 4096

typedef struct {
    const char *cgroup;     /* NULL with --pids, which goes before --cgroup */
    pid_t      *pids;       /* the processes at the start, each once */
    int         n;          /* 0 = the whole host */
} target_t;

/* Without either option the target is the whole host. Returns 0, or -1 after
 * telling why there is no such target. */
int target_set(target_t *t, const char *pid_list, const char *cgroup);

/* Put every process of the target in the BPF map descendant_tgids: those of
 * now, with what the ones of --pids have started. To be called once the fork
 * and exit programs are attached, which keep the map from then on. Returns 0,
 * or -1 after telling that they do not fit or cannot be read. */
int target_track(const target_t *t, int map_fd);

void target_free(target_t *t);

#endif
