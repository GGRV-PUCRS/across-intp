/*
 * test-idset.c: host-side unit test for the resctrl rescan TID diff.
 * The rescan writes only the TIDs of the cgroup that the group lacks.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "idset.h"

#define ASSERT(c) do { if (!(c)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

int main(void)
{
    char path[] = "/tmp/intp-idset-XXXXXX";
    int fd = mkstemp(path);
    ASSERT(fd >= 0);
    close(fd);
    FILE *f = fopen(path, "w");
    ASSERT(f);
    fputs("3007\n3001\n3005\n", f);
    fclose(f);

    pid_t have[8], miss[8];
    ASSERT(idset_read_file(path, have, 8) == 3);
    unlink(path);
    ASSERT(idset_read_file("/nonexistent/tasks", have, 8) == 0);

    pid_t held[] = {3007, 3001, 3005};
    const pid_t want[] = {3001, 3002, 3005, 3009};
    ASSERT(idset_missing(held, 3, want, 4, miss, 8) == 2);
    ASSERT(miss[0] == 3002 && miss[1] == 3009);
    ASSERT(idset_missing(NULL, 0, want, 4, miss, 8) == 4);
    ASSERT(idset_missing(held, 3, want, 4, miss, 1) == 1 && miss[0] == 3002);

    printf("test-idset: ok\n");
    return 0;
}
