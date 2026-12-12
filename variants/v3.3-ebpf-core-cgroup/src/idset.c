/*
 * idset.c: TID lists for the resctrl rescan (port of intp 0.10.0).
 */
#include "idset.h"

#include <stdio.h>
#include <stdlib.h>

int idset_read_file(const char *path, pid_t *out, size_t max)
{
    if (!path || !out || max == 0) return 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = 0;
    int id;
    while (n < max && fscanf(f, "%d", &id) == 1) out[n++] = (pid_t)id;
    fclose(f);
    return (int)n;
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
