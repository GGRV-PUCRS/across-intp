/*
 * fake-files.h -- for the tests of what a backend reads from /proc and /sys:
 * the files are those of a directory of the test, and read() is called with
 * the interval, so the values are exact.
 */

#ifndef INTP_FAKE_FILES_H
#define INTP_FAKE_FILES_H

#include <sys/stat.h>

#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "procutil.h"
#include "backend.h"
#include "intp-test.h"

static char root[] = "/tmp/intp-proc-XXXXXX";
static intp_target_t target;

/* ---- the files ---------------------------------------------------------- */

static inline const char *in_root(const char *path)
{
    static char p[512];

    snprintf(p, sizeof(p), "%s%s", root, path);
    return p;
}

/* Write a file, and make the directories above it. One that is there stays
 * the same file. */
__attribute__((format(printf, 2, 3))) static inline void
put(const char *path, const char *fmt, ...)
{
    char p[512];
    struct stat sb;
    va_list ap;

    snprintf(p, sizeof(p), "%s", in_root(path));
    for (char *s = p + strlen(root) + 1; (s = strchr(s, '/')); s++) {
        *s = '\0';
        (void)mkdir(p, 0755);
        *s = '/';
    }
    if (lstat(p, &sb) == 0 && !S_ISREG(sb.st_mode))
        (void)unlink(p); /* see block() */

    FILE *f = fopen(p, "w");

    if (!f) {
        INTP_FAIL_("cannot write %s", p);
        return;
    }
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
}

static inline void take(const char *path)
{
    INTP_EXPECT(unlink(in_root(path)) == 0);
}

/* A file that is there and that nobody can open, root included. */
static inline void block(const char *path)
{
    char p[512];

    take(path);
    snprintf(p, sizeof(p), "%s", in_root(path));
    INTP_EXPECT(symlink(p, p) == 0);
}

static inline void remove_tree(const char *dir);

static inline void empty_dir(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;

    while (d && (e = readdir(d)) != NULL) {
        char p[512];
        struct stat sb;

        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0 ||
            snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >= (int)sizeof(p))
            continue;
        if (lstat(p, &sb) == 0 && S_ISDIR(sb.st_mode))
            remove_tree(p);
        else
            (void)unlink(p);
    }
    if (d) closedir(d);
}

static inline void remove_tree(const char *dir)
{
    empty_dir(dir);
    (void)rmdir(dir);
}

/* ---- the backends ------------------------------------------------------- */

static inline metric_t *metric(const char *name)
{
    int n, k;
    metric_t **all = intp_all_metrics(&n), **port = intp_portable_metrics(&k);

    for (int i = 0; i < n + k; i++) {
        metric_t *m = i < n ? all[i] : port[i - n];

        if (strcmp(m->metric_name, name) == 0) return m;
    }
    INTP_FAIL_("no metric %s", name);
    exit(1);
}

static inline backend_t *backend(const char *name, const char *id)
{
    metric_t *m = metric(name);

    for (int k = 0; k < m->n_backends; k++)
        if (strcmp(m->backends[k]->backend_id, id) == 0) return m->backends[k];
    INTP_FAIL_("no backend %s:%s", name, id);
    exit(1);
}

/* What read() returns, or its value when it has one: neither of the codes is
 * a value that a test expects. */
static inline double sample(const backend_t *b, double interval_sec)
{
    metric_sample_t s = {.value = NAN};
    int rc = b->read(&s, interval_sec);

    if (rc != 0) return rc < 0 ? -1.0 : -2.0;
    return s.value;
}

#define UNREAD -1.0  /* no value, and the baseline stays */
#define REBASED -2.0 /* no value, and a new baseline */

#define EXPECT_SAMPLE(b, interval_sec, want)                                   \
    do {                                                                       \
        double got_ = sample((b), (interval_sec));                             \
                                                                               \
        if (!(fabs(got_ - (want)) < 0.001))                                    \
            INTP_FAIL_("%s reads %g, not %g", (b)->backend_id, got_,           \
                       (double)(want));                                        \
    } while (0)

/* ---- the portable metrics, in the order of the output -------------------- */

static inline metric_t *nth_portable(size_t i)
{
    int n;

    return intp_portable_metrics(&n)[i];
}

static const char *left_out; /* one that the next start leaves out */

/* Choose a backend for each and open it. Returns 0 when there is any. */
static inline int start_portable(void)
{
    int rc = -1;

    for (size_t i = 0; i < INTP_N_PORTABLE; i++) {
        metric_t *m = nth_portable(i);

        if (left_out && strcmp(m->metric_name, left_out) == 0) continue;

        metric_select_backend(m);
        if (m->active && metric_init(m) == 0) rc = 0;
    }
    return rc;
}

static inline void stop_portable(void)
{
    for (size_t i = 0; i < INTP_N_PORTABLE; i++) {
        metric_cleanup(nth_portable(i));
        nth_portable(i)->active = NULL;
    }
    left_out = NULL;
}

static inline const char *portable_name(size_t i)
{
    return nth_portable(i)->metric_name;
}

static inline const char *portable_backend(size_t i)
{
    return nth_portable(i)->active ? nth_portable(i)->active->backend_id : NULL;
}

static inline bool portable_of_host(size_t i)
{
    return metric_of_host(nth_portable(i));
}

static inline const char *portable_note(size_t i)
{
    return intp_portable_note(nth_portable(i));
}

static inline void read_portable_into(size_t i, metric_sample_t *s)
{
    metric_read(nth_portable(i), s);
}

/* ---- start and end ------------------------------------------------------ */

static inline int begin_fake_files(void)
{
    if (!mkdtemp(root)) {
        INTP_EXPECT(0 && "mkdtemp failed");
        return -1;
    }
    intp_target_set(&target);
    procutil_set_root(root);
    return 0;
}

static inline void end_fake_files(void)
{
    procutil_set_root("");
    remove_tree(root);
}

#endif /* INTP_FAKE_FILES_H */
