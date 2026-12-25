/*
 * target.h -- the processes that --pids or --cgroup names, with those that they
 * have started, and the kernel side's list of them (port of intp 0.11.0, D34).
 */

#ifndef INTP_TARGET_H
#define INTP_TARGET_H

#include <linux/types.h>
#include <stdbool.h>
#include <sys/types.h>

/* The BPF map descendant_tgids has room for as many. */
#define TARGET_MAX_PROCESSES 8192

typedef struct {
    const char *cgroup;     /* NULL with --pids, which goes before --cgroup */
    pid_t      *pids;       /* each process once */
    int         n;          /* 0 = the whole host */
    unsigned long long listed_at;   /* of a cgroup, see resctrl.h */
    bool        ended;      /* see target_see_end() */
} target_t;

/* Without either option the target is the whole host. Returns 0, or -1 after
 * telling why there is no such target. */
int target_set(target_t *t, const char *pid_list, const char *cgroup);

/* Bring the list up to date, and put every process of it in the BPF map
 * descendant_tgids: those of the cgroup, or what the ones of --pids have
 * started. To be called once the fork and free programs are attached, which
 * keep the map from then on. New ones come at the end of the list, and the
 * others stay where they are. Returns how many are new, or -1 after telling
 * that they do not fit or cannot be read. */
int target_follow(target_t *t, int map_fd);

/* See whether a process of the target still runs, or one that these have started.
 * When none does, say so and set `ended`. It stays set: another program can get
 * the ID of one. `started` is how many processes the fork program has counted. */
void target_see_end(target_t *t, int map_fd, const __u64 *started);

void target_free(target_t *t);

#endif /* INTP_TARGET_H */
