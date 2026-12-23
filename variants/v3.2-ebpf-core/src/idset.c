/*
 * idset.c: lists of process and thread IDs for the resctrl group of the target
 * (port of intp 0.10.0 and 0.11.0).
 */
#include "idset.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    pid_t *v;
    size_t n, cap;
    int    partial;     /* one that is there could not be read */
} id_list_t;

static void add_id(id_list_t *l, int id)
{
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2 * l->cap : 256;
        pid_t *v = realloc(l->v, cap * sizeof(*v));
        if (!v) { l->partial = 1; return; }
        l->v   = v;
        l->cap = cap;
    }
    l->v[l->n++] = (pid_t)id;
}

static void add_file(id_list_t *l, FILE *f)
{
    int id;
    while (!l->partial && fscanf(f, "%d", &id) == 1) add_id(l, id);
}

static int give(id_list_t *l, pid_t **out)
{
    if (l->partial) {
        free(l->v);
        l->v = NULL;
    }
    *out = l->v;
    return l->partial ? -1 : (int)l->n;
}

int idset_read_file(const char *path, pid_t **out)
{
    id_list_t l = { 0 };
    FILE *f = fopen(path, "r");
    if (f) {
        add_file(&l, f);
        fclose(f);
    } else {
        l.partial = 1;
    }
    return give(&l, out);
}

static void add_cgroup(id_list_t *l, const char *cgroup, const char *file, int depth)
{
    char p[512];
    if (depth > 16 ||
        (size_t)snprintf(p, sizeof(p), "%s/%s", cgroup, file) >= sizeof(p)) {
        l->partial = 1;
        return;
    }
    FILE *f = fopen(p, "r");
    if (!f && errno == ENOENT && strcmp(file, "cgroup.threads") == 0) {
        /* cgroup v1 lists the threads in "tasks". */
        snprintf(p, sizeof(p), "%s/tasks", cgroup);
        f = fopen(p, "r");
    }
    if (f) {
        add_file(l, f);
        fclose(f);
    } else if (errno != ENOENT && errno != ENODEV) {
        l->partial = 1;
    }

    DIR *d = opendir(cgroup);
    if (!d) {
        l->partial |= errno != ENOENT;
        return;
    }
    struct dirent *e;
    while (!l->partial && (e = readdir(d)) != NULL) {
        /* Skip only '.'/'..' -- NOT all dot-prefixed names: incus runs the
         * container payload in a child cgroup literally named '.lxc', which
         * holds the workload's processes. */
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        /* cgroupfs (kernfs) can report d_type as DT_UNKNOWN, so stat() to
         * detect child cgroups instead of trusting d_type. */
        char child[512];
        struct stat st;
        if ((size_t)snprintf(child, sizeof(child), "%s/%s", cgroup,
                             e->d_name) >= sizeof(child))
            l->partial = 1;
        else if (stat(child, &st) == 0 && S_ISDIR(st.st_mode))
            add_cgroup(l, child, file, depth + 1);
    }
    closedir(d);
}

/* The kernel can list a task that has just ended as 0 until it is gone, for
 * some microseconds (often on 7.0, seldom on 6.8), so a list with a 0 is read
 * again. One that stays is a task of another PID namespace. */
int idset_read_cgroup(const char *cgroup, const char *file, pid_t **out)
{
    for (int tries = 20;; tries--) {
        id_list_t l = { 0 };
        size_t i = 0;
        add_cgroup(&l, cgroup, file, 0);
        while (i < l.n && l.v[i] != 0) i++;
        if (i == l.n || tries == 0) return give(&l, out);
        free(l.v);
    }
}

/* Append a process that the list does not have yet. */
static void add_process(id_list_t *l, pid_t pid)
{
    for (size_t i = 0; i < l->n; i++)
        if (l->v[i] == pid) return;
    add_id(l, pid);
}

/* Breadth-first through /proc/<pid>/task/<tid>/children. */
int idset_read_tree(const pid_t *roots, size_t n_roots, pid_t **out)
{
    id_list_t l = { 0 };
    for (size_t i = 0; i < n_roots; i++) add_process(&l, roots[i]);
    for (size_t next = 0; next < l.n && !l.partial; next++) {
        int  pid = (int)l.v[next];
        char p[320];
        snprintf(p, sizeof(p), "/proc/%d/task", pid);
        DIR *d = opendir(p);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.') continue;
            snprintf(p, sizeof(p), "/proc/%d/task/%s/children", pid, e->d_name);
            FILE *f = fopen(p, "r");
            if (!f) continue;
            int child;
            while (fscanf(f, "%d", &child) == 1) add_process(&l, (pid_t)child);
            fclose(f);
        }
        closedir(d);
    }
    return give(&l, out);
}

static int cmp_pid(const void *a, const void *b)
{
    pid_t x = *(const pid_t *)a, y = *(const pid_t *)b;
    return (x > y) - (x < y);
}

size_t idset_missing(pid_t *have, size_t n_have, const pid_t *want,
                     size_t n_want, pid_t *out, size_t max)
{
    if (!want || !out || max == 0) return 0;
    if (have && n_have > 1) qsort(have, n_have, sizeof(*have), cmp_pid);
    size_t n = 0;
    for (size_t i = 0; i < n_want && n < max; i++) {
        if (have && n_have &&
            bsearch(&want[i], have, n_have, sizeof(*have), cmp_pid))
            continue;
        out[n++] = want[i];
    }
    return n;
}
