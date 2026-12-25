/*
 * target.c -- see target.h.
 */

#include "target.h"

#include <bpf/bpf.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "perfev.h"
#include "procutil.h"

/* The BPF programs see the IDs of the first PID namespace. In another one, as
 * that of a container, they are those of other processes (D45). */
#define FIRST_PID_NS 0xEFFFFFFCu    /* its inode number */

static bool ids_are_others(void)
{
    char buf[PATH_MAX];
    struct stat ns;
    if (procutil_is_foreign()) return true;
    return stat(procutil_path("/proc/self/ns/pid", buf, sizeof(buf)), &ns) == 0 &&
           ns.st_ino != FIRST_PID_NS;
}

/* Add the process of `id`, once: a list may name one twice, or by the ID of a
 * thread. Returns 0, 1 when it is gone, or -1 after telling why not. */
static int add_process(target_t *t, pid_t id)
{
    for (int i = 0; i < t->n; i++)
        if (t->pids[i] == id) return 0;
    pid_t pid = procutil_read_tgid(id);
    if (pid <= 0) {
        if (!procutil_is_hidden(id)) return 1;
        fprintf(stderr, "/proc does not show a process of the target to this user\n");
        return -1;
    }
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
static int add_cgroup(target_t *t)
{
    pid_t *ids;
    int n = procutil_read_all_cgroup_procs(t->cgroup, &ids), rc = 0;
    if (n < 0) fprintf(stderr, "cannot read the cgroup %s\n", t->cgroup);
    for (int i = 0; i < n && rc >= 0; i++) rc = add_process(t, ids[i]);
    free(ids);
    return n < 0 || rc < 0 ? -1 : 0;
}

/* The processes that a thread has started. */
static int add_children(target_t *t, pid_t pid, pid_t tid)
{
    char path[64];
    int child, rc = 0;
    snprintf(path, sizeof(path), "/proc/%d/task/%d/children", (int)pid, (int)tid);
    FILE *f = procutil_open(path);
    while (f && rc >= 0 && fscanf(f, "%d", &child) == 1)
        rc = add_process(t, (pid_t)child);
    if (f) fclose(f);
    return rc < 0 ? -1 : 0;
}

/* Those that the ones of the list have started, and so on. When a thread ends,
 * the first one of its process that lives gets what it has started: read that
 * one last, and when it has ended by now, the next one again. */
static int add_descendants(target_t *t)
{
    int rc = 0;
    for (int i = 0; i < t->n && rc == 0; i++) {
        const pid_t pid = t->pids[i];
        pid_t *tids;
        int n = perfev_target_threads(&pid, 1, &tids);
        if (n < 0 && errno != ESRCH) {
            fprintf(stderr, "cannot read the threads of the process %d: %s\n",
                    (int)pid, strerror(errno));
            rc = -1;
        }
        for (int j = n - 1; j >= 0 && rc == 0; j--)
            rc = add_children(t, pid, tids[j]);
        for (int j = 1; j < n && rc == 0 && procutil_has_ended(tids[j - 1]); j++)
            rc = add_children(t, pid, tids[j]);
        free(tids);
    }
    return rc;
}

int target_set(target_t *t, const char *pid_list, const char *cgroup)
{
    char procs[PATH_MAX];
    int rc = -1;

    memset(t, 0, sizeof(*t));
    if (!pid_list && !cgroup) return 0;
    if (ids_are_others()) {
        fprintf(stderr, "the processes have other IDs here than in the BPF "
                        "programs; measure them from the PID namespace of the "
                        "host\n");
        return -1;
    }
    t->pids = calloc(TARGET_MAX_PROCESSES, sizeof(*t->pids));
    if (!t->pids) return -1;
    if (pid_list) {
        rc = add_list(t, pid_list);
    } else if ((size_t)snprintf(procs, sizeof(procs), "%s/cgroup.procs", cgroup) >=
                   sizeof(procs) || procutil_access(procs, F_OK) != 0) {
        fprintf(stderr, "no such cgroup: %s\n", cgroup);
    } else {
        t->cgroup    = cgroup;
        t->listed_at = procutil_ticks_since_boot();
        rc = add_cgroup(t);
    }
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
    if (bpf_map_lookup_elem(map_fd, &key, &one) == 0) return 0;
    one = 1;
    if (bpf_map_update_elem(map_fd, &key, &one, BPF_ANY) != 0) {
        fprintf(stderr, "cannot follow every process of the target\n");
        return -1;
    }
    if (kill(pid, 0) == 0 || errno != ESRCH) return 1;
    /* It is gone, so the program that takes it out may have run before. */
    bpf_map_delete_elem(map_fd, &key);
    return 0;
}

int target_follow(target_t *t, int map_fd)
{
    /* The children of a process that is in the map are added when it forks. One
     * that it started just before shows in the next pass, so the map is complete
     * after a pass that finds nothing to add. */
    const int before = t->n;
    int added;
    do {
        added = t->cgroup ? add_cgroup(t) : add_descendants(t);
        for (int i = 0; i < t->n && added >= 0; i++) {
            int rc = add_to_map(map_fd, t->pids[i]);
            added = rc < 0 ? -1 : added + rc;
        }
    } while (added > 0);
    return added < 0 ? -1 : t->n - before;
}

void target_see_end(target_t *t, int map_fd, const __u64 *started)
{
    const __u64 before = __atomic_load_n(started, __ATOMIC_SEQ_CST);
    unsigned int pid, last;

    if (t->n == 0 || t->ended) return;
    /* The map also has those that ended and that the kernel has not freed yet.
     * It starts over from the first one when it has just freed the last. */
    for (int i = 0; i < 2 * TARGET_MAX_PROCESSES; i++) {
        if (bpf_map_get_next_key(map_fd, i > 0 ? &last : NULL, &pid) == 0) {
            if (!procutil_process_has_ended((pid_t)pid)) return;
            last = pid;
            continue;
        }
        /* One that starts in the meantime can be missed: look again after the
         * next sample. */
        if (errno != ENOENT ||
            __atomic_load_n(started, __ATOMIC_SEQ_CST) != before)
            return;
        t->ended = true;
        fprintf(stderr, "warning: the target has ended, as far as IntP could "
                        "follow it; its metrics have no value any more (v3.3 "
                        "follows a cgroup)\n");
        return;
    }
}

void target_free(target_t *t)
{
    free(t->pids);
    memset(t, 0, sizeof(*t));
}
