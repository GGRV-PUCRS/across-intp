/*
 * target.c: the processes that --pids or --cgroup names (port of intp 0.11.0,
 * D34).
 */
#include "target.h"
#include "idset.h"

#include <bpf/bpf.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The process that `id`, of a process or of a thread, belongs to; 0 when there
 * is none, or -1 when /proc hides it. */
static pid_t process_of(pid_t id)
{
    char  path[64], line[256];
    int   tgid = 0;
    if (id <= 0) return -1;     /* of another PID namespace */
    snprintf(path, sizeof(path), "/proc/%d/status", (int)id);
    FILE *f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof(line), f) && sscanf(line, "Tgid: %d", &tgid) != 1)
            continue;
        fclose(f);
    }
    if (tgid > 0) return (pid_t)tgid;
    return kill(id, 0) == 0 || errno != ESRCH ? -1 : 0;
}

/* Add the process of `id`, once: a list may name one twice, or by the ID of a
 * thread. Returns 0, 1 when it is gone, or -1 after telling why not. */
static int add_process(target_t *t, pid_t id)
{
    pid_t pid = process_of(id);
    if (pid < 0) {
        fprintf(stderr, "/proc does not show a process of the target to this user\n");
        return -1;
    }
    if (pid == 0) return 1;
    for (int i = 0; i < t->n; i++)
        if (t->pids[i] == pid) return 0;
    if (t->n == TARGET_MAX_PROCESSES) {
        fprintf(stderr, "the target has more than %d processes\n",
                TARGET_MAX_PROCESSES);
        return -1;
    }
    t->pids[t->n++] = pid;
    return 0;
}

/* IDs with commas or blanks between them. A bad one refuses the list. */
static int add_list(target_t *t, const char *list)
{
    static const char sep[] = ", \t\n";
    const char *p = list + strspn(list, sep);
    do {
        char *end;
        long id = strtol(p, &end, 10);
        if (end == p || id <= 0 || id > INT_MAX || (*end && !strchr(sep, *end))) {
            fprintf(stderr, "bad --pids list: %s\n", list);
            return -1;
        }
        int rc = add_process(t, (pid_t)id);
        if (rc < 0) return -1;
        /* One that just ended is no reason to refuse the others. */
        if (rc) fprintf(stderr, "no such process: %ld\n", id);
        p = end + strspn(end, sep);
    } while (*p);
    return 0;
}

/* The processes of a cgroup and of those below it: that of a container or of a
 * slice lists none of its own. */
static int add_cgroup(target_t *t, const char *cgroup)
{
    char   procs[PATH_MAX];
    pid_t *ids;
    if ((size_t)snprintf(procs, sizeof(procs), "%s/cgroup.procs", cgroup) >=
            sizeof(procs) || access(procs, F_OK) != 0) {
        fprintf(stderr, "no such cgroup: %s\n", cgroup);
        return -1;
    }
    int n = idset_read_cgroup(cgroup, "cgroup.procs", &ids), rc = n < 0 ? -1 : 0;
    if (n < 0) fprintf(stderr, "cannot read the cgroup %s\n", cgroup);
    for (int i = 0; i < n && rc == 0; i++)
        if (add_process(t, ids[i]) < 0) rc = -1;
    free(ids);
    return rc;
}

int target_set(target_t *t, const char *pid_list, const char *cgroup)
{
    memset(t, 0, sizeof(*t));
    if (!pid_list && !cgroup) return 0;
    t->cgroup = pid_list ? NULL : cgroup;
    t->pids   = calloc(TARGET_MAX_PROCESSES, sizeof(*t->pids));
    int rc = !t->pids ? -1 : pid_list ? add_list(t, pid_list) : add_cgroup(t, cgroup);
    if (rc == 0 && t->n == 0) {
        fprintf(stderr, "no process left to measure\n");
        rc = -1;
    }
    if (rc != 0) target_free(t);
    return rc;
}

/* Returns 0 when the map has the process already, 1, or -1 when it is full. */
static int add_to_map(int map_fd, pid_t pid)
{
    unsigned int  key = (unsigned int)pid;
    unsigned char one = 1;
    if (pid <= 0 || bpf_map_lookup_elem(map_fd, &key, &one) == 0) return 0;
    one = 1;
    if (bpf_map_update_elem(map_fd, &key, &one, BPF_ANY) != 0) return -1;
    if (kill(pid, 0) == 0 || errno != ESRCH) return 1;
    /* It is gone, so the program that takes it out may have run before. */
    bpf_map_delete_elem(map_fd, &key);
    return 0;
}

int target_track(const target_t *t, int map_fd)
{
    /* The children of a process that is in the map are added when it forks. One
     * that it started just before shows in the next pass, so the map is complete
     * after a pass that finds nothing to add. */
    int added;
    do {
        pid_t *ids;
        int n = t->cgroup ? idset_read_cgroup(t->cgroup, "cgroup.procs", &ids)
                          : idset_read_tree(t->pids, (size_t)t->n, &ids);
        added = n < 0 ? -1 : 0;
        for (int i = 0; i < n && added >= 0; i++) {
            int rc = add_to_map(map_fd, ids[i]);
            added = rc < 0 ? -1 : added + rc;
        }
        free(ids);
    } while (added > 0);
    if (added < 0) fprintf(stderr, "cannot follow every process of the target\n");
    return added;
}

void target_free(target_t *t)
{
    free(t->pids);
    memset(t, 0, sizeof(*t));
}
