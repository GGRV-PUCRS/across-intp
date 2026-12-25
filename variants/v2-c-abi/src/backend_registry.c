/*
 * backend_registry.c -- target binding and metric_t lifecycle helpers.
 *
 * Holds the singleton intp_target_t and provides metric_select_backend(),
 * metric_init(), metric_read(), metric_cleanup() used by main.
 */

#include "backend.h"
#include "detect.h"
#include "intp.h"
#include "procutil.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static intp_target_t g_target;

void intp_target_set(const intp_target_t *t)
{
    if (t) g_target = *t;
}

const intp_target_t *intp_target_get(void)
{
    return &g_target;
}

int metric_select_backend(metric_t *m)
{
    if (!m) return -1;
    if (m->n_backends == 0) return -1;
    for (int i = 0; i < m->n_backends; i++) {
        backend_t *b = m->backends[i];
        if (!b || !b->probe) continue;
        if (b->probe() == 0) {
            m->active = b;
            return 0;
        }
    }
    m->active = NULL;
    return -1;
}

double intp_now(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int intp_count(unsigned long long *prev, unsigned long long now,
               unsigned long long *count)
{
    unsigned long long before = *prev;

    *prev = now;
    if (now < before) return METRIC_REBASED;
    *count = now - before;
    return 0;
}

int intp_cpus(double *cpus)
{
    double before = *cpus;

    *cpus = procutil_online_cpus();
    return *cpus == before ? 0 : METRIC_REBASED;
}

double intp_share(double used, double all, double most, double *left)
{
    double sum = used + *left;
    double fits = sum < 0.0 ? 0.0 : sum < all ? sum : all;
    double rest = sum - fits;

    *left = rest > most ? most : rest < -most ? -most : rest;
    return all > 0.0 ? fits / all * 100.0 : 0.0;
}

ino_t intp_target_cgroup(void)
{
    const intp_target_t *t = intp_target_get();
    struct stat sb;

    return t->cgroup_path && stat(t->cgroup_path, &sb) == 0 ? sb.st_ino
                                                                 : 0;
}

static bool g_reopened;

bool intp_was_reopened(void)
{
    bool was = g_reopened;

    g_reopened = false;
    return was;
}

/* Note that a backend has just been opened. The first reading gives all the
 * counters the same baseline: to open them can take a while. */
static void start_base(metric_t *m)
{
    const char *scope = m->active->scope;

    m->base_at     = intp_now();
    m->base_cgroup = scope && strcmp(scope, "cgroup") == 0
                         ? intp_target_cgroup() : 0;
    m->closed      = 0;
    m->last        = NAN;
}

int metric_init(metric_t *m)
{
    if (!m) return -1;

    /* Tenta a partir do backend ativo. Se init falhar, avanca para o proximo. */
    int start = 0;
    for (int i = 0; i < m->n_backends; i++) {
        if (m->backends[i] == m->active) { start = i; break; }
    }

    for (int i = start; i < m->n_backends; i++) {
        backend_t *b = m->backends[i];
        if (!b || !b->init) continue;
        /* Se nao e o backend ativo original, re-verifica a probe */
        if (i > start && b->probe && b->probe() != 0) continue;
        if (b->init() == 0) {
            m->active = b;
            start_base(m);
            return 0;
        }
        if (b->cleanup) b->cleanup();
    }

    m->active = NULL;
    return -1;
}

/* What the read() of the active backend returns, with the time since its
 * baseline. That moves when it takes a new one: a value can cover more than one
 * interval, as the reading before it failed, or the profiler was held up.
 * Divided by one, it read too high (D35). */
static int read_active(metric_t *m, metric_sample_t *out)
{
    backend_t *b        = m->active;
    bool       reopened = false;

    if (m->base_cgroup && intp_target_cgroup() != m->base_cgroup) return -1;
    if (m->closed) {
        if (b->cleanup) b->cleanup();
        reopened   = !b->init || b->init() == 0;
        m->closed  = !reopened;
        g_reopened = true;
        if (!reopened) return -1;       /* the next try begins with cleanup() */
    }

    /* Right after init() the value is not used. */
    double now = intp_now();
    int    rc  = b->read(out, now - m->base_at);
    if (rc == METRIC_REOPEN) {
        m->closed = 1;
        return reopened ? -1 : read_active(m, out);
    }
    if (rc >= 0 || reopened) m->base_at = now;
    return rc == 0 && reopened ? METRIC_REBASED : rc;
}

/* Whether it measures the processes of the target. */
static bool is_of_processes(const backend_t *b)
{
    return !b->scope || strcmp(b->scope, "system") != 0;
}

void metric_read(metric_t *m, metric_sample_t *out)
{
    if (!out) return;
    out->value      = NAN;
    out->status     = METRIC_STATUS_UNAVAILABLE;
    out->backend_id = "none";
    out->note       = NULL;

    if (!m || !m->active || !m->active->read) return;
    if ((g_target.ended && is_of_processes(m->active)) ||
        read_active(m, out) != 0) {
        out->value      = NAN;
        out->status     = METRIC_STATUS_UNAVAILABLE;
        out->backend_id = m->active->backend_id;
    }
    m->last = out->status == METRIC_STATUS_UNAVAILABLE ? NAN : out->value;
}

void metric_cleanup(metric_t *m)
{
    if (!m) return;
    for (int i = 0; i < m->n_backends; i++) {
        backend_t *b = m->backends[i];
        if (b && b->cleanup) b->cleanup();
    }
    m->active = NULL;
}

int metric_force_backend(metric_t *m, const char *backend_id)
{
    if (!m || !backend_id) return -1;
    for (int i = 0; i < m->n_backends; i++) {
        backend_t *b = m->backends[i];
        if (b && b->backend_id && strcmp(b->backend_id, backend_id) == 0) {
            if (!b->probe || b->probe() == 0) {
                m->active = b;
                return 0;
            }
            return -1;
        }
    }
    return -1;
}

void metric_disable(metric_t *m)
{
    if (m) m->active = NULL;
}

metric_t **intp_all_metrics(int *n_out)
{
    static metric_t *all[7];
    all[0] = metric_netp();
    all[1] = metric_nets();
    all[2] = metric_blk();
    all[3] = metric_mbw();
    all[4] = metric_llcmr();
    all[5] = metric_llcocc();
    all[6] = metric_cpu();
    if (n_out) *n_out = 7;
    return all;
}

/* The 6 portable metrics in canonical order (schedlat psi_mem membw_est psi_io
 * schedthr steal). A SEPARATE list from intp_all_metrics() so the canonical-7
 * path is byte-identical whether or not --portable-metrics is set (C26). */
metric_t **intp_portable_metrics(int *n_out)
{
    static metric_t *all[INTP_N_PORTABLE];
    all[0] = metric_schedlat();
    all[1] = metric_psi_mem();
    all[2] = metric_membw_est();
    all[3] = metric_psi_io();
    all[4] = metric_schedthr();
    all[5] = metric_steal();
    if (n_out) *n_out = INTP_N_PORTABLE;
    return all;
}

int intp_parse_pid_list(const char *spec, pid_t *out, int max)
{
    if (!spec || !out || max <= 0) return 0;
    static const char sep[] = ", \t\n";
    const char *p = spec + strspn(spec, sep);
    int n = 0;
    while (*p && n < max) {
        char *end;
        long v = strtol(p, &end, 10);
        if (end == p || v <= 0 || v > INT_MAX || (*end && !strchr(sep, *end)))
            return 0;
        out[n++] = (pid_t)v;
        p = end + strspn(end, sep);
    }
    return n;
}

int intp_find_pids_by_comm(const char *comm, pid_t *out, int max)
{
    if (!comm || !out || max <= 0) return 0;
    DIR *d = opendir("/proc");
    if (!d) return 0;
    struct dirent *e;
    int n = 0;
    while ((e = readdir(d)) != NULL && n < max) {
        if (e->d_type != DT_DIR && e->d_type != DT_UNKNOWN) continue;
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char path[320], buf[256];
        snprintf(path, sizeof(path), "/proc/%.32s/comm", e->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        if (fgets(buf, sizeof(buf), f)) {
            size_t len = strlen(buf);
            while (len && (buf[len-1] == '\n' || buf[len-1] == '\r'))
                buf[--len] = '\0';
            if (strcmp(buf, comm) == 0)
                out[n++] = (pid_t)atoi(e->d_name);
        }
        fclose(f);
    }
    closedir(d);
    return n;
}

/* Add the process that `id` names, once. The ID may be that of a thread, and a
 * list may name one process twice, whose use then counted twice. */
static int add_process(intp_target_t *t, pid_t id)
{
    pid_t pid = procutil_read_tgid(id);
    if (pid <= 0) return procutil_is_hidden(id) ? -EACCES : -ESRCH;
    for (int i = 0; i < t->n_pids; i++)
        if (t->pids[i] == pid) return 0;
    if (t->n_pids >= INTP_MAX_PIDS) return -E2BIG;
    t->pids[t->n_pids++] = pid;
    return 0;
}

int intp_target_set_processes(intp_target_t *t, const pid_t *ids, int n)
{
    t->n_pids    = 0;
    t->listed_at = 0;
    for (int i = 0; i < n; i++) {
        int rc = add_process(t, ids[i]);
        if (rc && rc != -ESRCH) return rc;
        /* One that just ended is no reason to refuse the others. */
        if (rc) fprintf(stderr, "no such process: %d\n", (int)ids[i]);
    }
    return t->n_pids > 0 ? 0 : -ESRCH;
}

int intp_target_set_cgroup(intp_target_t *t, const char *path)
{
    char procs[PROCUTIL_CGROUP_FILE_LEN];
    /* Its files have to fit as well, the one with the longest name included. */
    if (strlen(path) + sizeof("/memory.pressure") > sizeof(procs))
        return -ENAMETOOLONG;
    snprintf(procs, sizeof(procs), "%s/cgroup.procs", path);
    if (access(procs, F_OK) != 0) return -ENOENT;
    /* The target is the processes that it and the cgroups below it have now.
     * That of a container (incus ".lxc", systemd init.scope) lists no process
     * of its own, under the no-internal-processes rule. */
    t->cgroup_path = path;
    t->n_pids      = 0;
    t->listed_at   = procutil_ticks_since_boot();
    pid_t *ids;
    int n = procutil_read_all_cgroup_procs(path, &ids), rc = n < 0 ? -EIO : 0;
    for (int i = 0; i < n && rc == 0; i++) {
        rc = add_process(t, ids[i]);
        if (rc == -ESRCH) rc = 0;       /* it ended just now */
    }
    free(ids);
    return rc ? rc : t->n_pids > 0 ? 0 : -ESRCH;
}

static int have_disk(const char *name)
{
    char path[PATH_MAX];
    if (!*name || *name == '.' || strchr(name, '!')) return 0;
    return detect_disk_path(path, sizeof(path), name, "") == 0 &&
           access(path, F_OK) == 0;
}

const char *intp_disk_name(const char *name)
{
    static char real[PATH_MAX];
    if (strncmp(name, "/dev/", 5) != 0) return have_disk(name) ? name : NULL;
    if (!realpath(name, real) || strncmp(real, "/dev/", 5) != 0) return NULL;
    if (have_disk(real + 5)) return real + 5;
    name = strrchr(real, '/') + 1;      /* /dev/block/sda */
    return have_disk(name) ? name : NULL;
}
