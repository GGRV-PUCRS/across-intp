/*
 * files.h -- a directory whose files stand in for those of /proc and /sys, and
 * a clock that goes on when the test says so.
 */

#ifndef INTP_TEST_FILES_H
#define INTP_TEST_FILES_H

#include <ftw.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "procutil.h"

static double g_now = 1000.0;
static char g_dir[] = "/tmp/intp-files-XXXXXX";

int clock_gettime(clockid_t id, struct timespec *ts)
{
    (void)id;
    ts->tv_sec  = (time_t)g_now;
    ts->tv_nsec = (long)((g_now - (double)ts->tv_sec) * 1e9);
    return 0;
}

static inline void files_start(void)
{
    if (!mkdtemp(g_dir)) abort();
    procutil_set_root(g_dir);
}

static inline int remove_one(const char *path, const struct stat *st, int type,
                             struct FTW *ftw)
{
    (void)st;
    (void)type;
    (void)ftw;
    return remove(path);
}

static inline void files_end(void)
{
    (void)nftw(g_dir, remove_one, 8, FTW_DEPTH | FTW_PHYS);
}

/* Write a file, with the directories above it. */
__attribute__((format(printf, 2, 3)))
static inline void put_file(const char *path, const char *text, ...)
{
    char p[512];
    va_list ap;

    snprintf(p, sizeof(p), "%s%s", g_dir, path);
    for (char *s = p + strlen(g_dir) + 1; (s = strchr(s, '/')) != NULL; s++) {
        *s = '\0';
        (void)mkdir(p, 0755);
        *s = '/';
    }
    FILE *f = fopen(p, "w");
    if (!f) abort();
    va_start(ap, text);
    (void)vfprintf(f, text, ap);
    va_end(ap);
    fclose(f);
}

static inline void drop_file(const char *path)
{
    char p[512];

    snprintf(p, sizeof(p), "%s%s", g_dir, path);
    if (unlink(p) != 0) abort();
}

#endif /* INTP_TEST_FILES_H */
