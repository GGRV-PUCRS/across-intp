/*
 * test-idset.c: host-side unit test of the ID lists of the resctrl group: every
 * ID of a file or of a cgroup subtree, however many, and the ones that a group
 * lacks.
 */
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "idset.h"

#define ASSERT(c) do { if (!(c)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

/* The IDs first, first + 1, ... in a file. */
static void put_ids(const char *path, int first, int n)
{
    FILE *f = fopen(path, "w");
    if (!f) abort();
    for (int i = 0; i < n; i++) fprintf(f, "%d\n", first + i);
    fclose(f);
}

static int sum_ok(const pid_t *v, int n, int first)
{
    long long sum = 0;
    for (int i = 0; i < n; i++) sum += v[i];
    return sum == (long long)n * (2LL * first + n - 1) / 2;
}

int main(void)
{
    char dir[] = "/tmp/intp-idset-XXXXXX";
    ASSERT(mkdtemp(dir) && chdir(dir) == 0);
    pid_t *v;

    put_ids("tasks", 3000, 20000);
    ASSERT(idset_read_file("tasks", &v) == 20000 && sum_ok(v, 20000, 3000));
    free(v);
    ASSERT(idset_read_file("/nonexistent/tasks", &v) == -1 && !v);

    /* Incus keeps the processes of a container in a cgroup named ".lxc". */
    ASSERT(mkdir("cg", 0755) == 0 && mkdir("cg/.lxc", 0755) == 0 &&
           mkdir("cg/.lxc/app", 0755) == 0);
    put_ids("cg/cgroup.procs", 0, 0);
    ASSERT(idset_read_cgroup("cg", "cgroup.procs", &v) == 0);
    free(v);
    put_ids("cg/.lxc/cgroup.procs", 100, 1);
    put_ids("cg/.lxc/app/cgroup.procs", 101, 9000);
    ASSERT(idset_read_cgroup("cg", "cgroup.procs", &v) == 9001 && sum_ok(v, 9001, 100));
    free(v);
    /* cgroup v1 names the list of threads differently. */
    put_ids("cg/tasks", 7, 3);
    ASSERT(idset_read_cgroup("cg", "cgroup.threads", &v) == 3 && sum_ok(v, 3, 7));
    free(v);

    pid_t held[] = {3007, 3001, 3005}, miss[8];
    const pid_t want[] = {3001, 3002, 3005, 3009};
    ASSERT(idset_missing(held, 3, want, 4, miss, 8) == 2);
    ASSERT(miss[0] == 3002 && miss[1] == 3009);
    ASSERT(idset_missing(NULL, 0, want, 4, miss, 8) == 4);
    ASSERT(idset_missing(held, 3, want, 4, miss, 1) == 1 && miss[0] == 3002);

    const char *const made[] = { "tasks", "cg/cgroup.procs", "cg/tasks",
        "cg/.lxc/cgroup.procs", "cg/.lxc/app/cgroup.procs", "cg/.lxc/app",
        "cg/.lxc", "cg", dir };
    for (size_t i = 0; i < sizeof(made) / sizeof(made[0]); i++) ASSERT(remove(made[i]) == 0);

    printf("test-idset: ok\n");
    return 0;
}
