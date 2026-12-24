/*
 * stall.h -- the time in which work had to wait, which the kernel adds up in a
 * file: for memory or I/O (PSI), for the CPU limit of its cgroup, or while the
 * hypervisor ran something else on the CPU (steal).
 */

#ifndef INTP_STALL_H
#define INTP_STALL_H

#include <limits.h>

struct stall {
    char path[PATH_MAX];
    const char *line;           /* what the line with the number starts with */
    unsigned long long last;    /* us, or for steal clock ticks */
    double at;                  /* when that was read, or 0 */
    double cpus;                /* online then */
};

/* Take the first reading of a file: with "some" as the line, that of PSI, with
 * "throttled_usec" the cpu.stat of a cgroup, and with "cpu " /proc/stat. When
 * there is no such file, or no such line, there is no value. */
void stall_open(struct stall *s, const char *dir, const char *file,
                const char *line);

/* The part of the time since the last reading, in percent, or NAN. */
double stall_read(struct stall *s);

#endif /* INTP_STALL_H */
