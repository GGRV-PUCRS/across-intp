/*
 * simresctrl.c -- the kernel's side of a simulated /sys/fs/resctrl, which is a
 * tmpfs in test-simulated.sh. Loaded into the profiler with LD_PRELOAD.
 *
 * A new monitoring group has its files, and takes a second to make, as with
 * thousands of threads to put in it. The bandwidth counters grow by 5 GB/s.
 */

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *const files[] = {
    "tasks", "mon_data/mon_L3_00/llc_occupancy", "mon_data/mon_L3_00/mbm_total_bytes",
};
#define N_FILES (sizeof(files) / sizeof(files[0]))

/* Of the default control group, which is "." for the profiler. */
static int is_group(const char *path)
{
    const char *name = strstr(path, "/mon_groups/");
    return strncmp(path, "/sys/fs/resctrl/", 16) == 0 && name && name[12];
}

static int ends_with(const char *s, const char *end)
{
    size_t n = strlen(s), m = strlen(end);
    return n >= m && strcmp(s + n - m, end) == 0;
}

FILE *fopen(const char *path, const char *mode)
{
    static FILE *(*next)(const char *, const char *);
    if (!next) *(void **)&next = dlsym(RTLD_NEXT, "fopen");
    if (ends_with(path, "/mbm_total_bytes") && mode[0] == 'r') {
        struct timespec t;
        FILE *f = next(path, "r+");
        if (!f) return NULL;
        clock_gettime(CLOCK_MONOTONIC, &t);
        fprintf(f, "%lld\n", t.tv_sec * 5000000000LL + t.tv_nsec * 5LL);
        fclose(f);
    }
    return next(path, mode);
}

int mkdir(const char *path, mode_t mode)
{
    static int (*next)(const char *, mode_t);
    if (!next) *(void **)&next = dlsym(RTLD_NEXT, "mkdir");
    int rc = next(path, mode);
    if (rc != 0 || !is_group(path)) return rc;
    char p[512];
    snprintf(p, sizeof(p), "%s/mon_data", path);
    next(p, 0755);
    snprintf(p, sizeof(p), "%s/mon_data/mon_L3_00", path);
    next(p, 0755);
    for (size_t i = 0; i < N_FILES; i++) {
        snprintf(p, sizeof(p), "%s/%s", path, files[i]);
        FILE *f = fopen(p, "a");
        if (!f) continue;
        if (i == 1) fputs("3000000\n", f);
        fclose(f);
    }
    sleep(1);
    return 0;
}

int rmdir(const char *path)
{
    static int (*next)(const char *);
    if (!next) *(void **)&next = dlsym(RTLD_NEXT, "rmdir");
    if (is_group(path)) {
        char p[512];
        for (size_t i = 0; i < N_FILES; i++) {
            snprintf(p, sizeof(p), "%s/%s", path, files[i]);
            unlink(p);
        }
        snprintf(p, sizeof(p), "%s/mon_data/mon_L3_00", path);
        next(p);
        snprintf(p, sizeof(p), "%s/mon_data", path);
        next(p);
    }
    return next(path);
}
