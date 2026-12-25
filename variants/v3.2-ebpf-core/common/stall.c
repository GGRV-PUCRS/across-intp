/*
 * stall.c -- see stall.h.
 */

#include "stall.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "count.h"
#include "procutil.h"

static bool is_steal(const struct stall *s)
{
    return strcmp(s->line, "cpu ") == 0;
}

static int read_total(const struct stall *s, unsigned long long *total)
{
    char line[512];
    FILE *f = procutil_open(s->path);
    int n = 0;

    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        const char *total_of_psi = strstr(line, "total=");

        if (strncmp(line, s->line, strlen(s->line)) != 0) continue;
        if (is_steal(s))
            /* user nice system idle iowait irq softirq steal */
            n = sscanf(line, "cpu %*u %*u %*u %*u %*u %*u %*u %llu", total);
        else
            n = total_of_psi ? sscanf(total_of_psi, "total=%llu", total)
                             : sscanf(line, "%*s %llu", total);
        break;
    }
    fclose(f);
    return n == 1 ? 0 : -1;
}

void stall_open(struct stall *s, const char *dir, const char *file,
                const char *line)
{
    memset(s, 0, sizeof(*s));
    s->line = line;
    if ((size_t)snprintf(s->path, sizeof(s->path), "%s/%s", dir, file) >=
        sizeof(s->path))
        s->path[0] = '\0';
    (void)stall_read(s);
}

double stall_read(struct stall *s)
{
    const double at = intp_now(), since = s->at, cpus = s->cpus;
    unsigned long long now, passed = 0;

    if (read_total(s, &now) != 0) return NAN;

    int back = intp_count(&s->last, now, &passed);

    s->at   = at;
    s->cpus = procutil_online_cpus();
    if (since == 0.0 || at <= since || back) return NAN;

    double part = (double)passed / 1e6 / (at - since);

    if (is_steal(s)) {
        if (s->cpus <= 0.0 || s->cpus != cpus) return NAN;
        part = (double)passed / (procutil_ticks(at - since) * cpus);
    }
    return part < 1.0 ? part * 100.0 : 100.0;
}
