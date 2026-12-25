/*
 * procutil.c -- procfs / sysfs parsing helpers.
 */

#include "procutil.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/vfs.h>

#include <linux/magic.h>
#include <linux/rtnetlink.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *g_root = "";

void procutil_set_root(const char *dir)
{
    g_root = dir;
}

const char *procutil_path(const char *path, char *buf, size_t size)
{
    if (!g_root[0] ||
        (strncmp(path, "/proc/", 6) != 0 && strncmp(path, "/sys/", 5) != 0))
        return path;
    snprintf(buf, size, "%s%s", g_root, path);
    return buf;
}

FILE *procutil_open(const char *path)
{
    char buf[PROCUTIL_CGROUP_FILE_LEN + 64];

    return fopen(procutil_path(path, buf, sizeof(buf)), "r");
}

DIR *procutil_opendir(const char *path)
{
    char buf[PROCUTIL_CGROUP_FILE_LEN + 64];

    return opendir(procutil_path(path, buf, sizeof(buf)));
}

int procutil_access(const char *path, int mode)
{
    char buf[PROCUTIL_CGROUP_FILE_LEN + 64];

    return access(procutil_path(path, buf, sizeof(buf)), mode);
}

int procutil_gone(void)
{
    return errno == 0 || errno == ENOENT || errno == ESRCH || errno == ENODEV;
}

int procutil_read_file(const char *path, char *buf, size_t bufsize)
{
    if (!path || !buf || bufsize == 0) return -1;

    FILE *f = procutil_open(path);

    if (!f) return -1;

    size_t n = fread(buf, 1, bufsize - 1, f);

    fclose(f);
    buf[n] = '\0';
    return (int)n;
}

long procutil_read_long(const char *path)
{
    FILE *f = procutil_open(path);

    if (!f) return -1;

    long v = -1;

    if (fscanf(f, "%ld", &v) != 1) v = -1;
    fclose(f);
    return v;
}

int procutil_read_diskstats(diskstats_entry_t *entries, size_t max)
{
    FILE *f = procutil_open("/proc/diskstats");

    if (!f) return -1;

    char line[512];
    size_t n = 0;

    while (fgets(line, sizeof(line), f) && n < max) {
        unsigned int maj, min;
        char name[32];
        unsigned long r_compl, r_merg, r_sect, r_ms;
        unsigned long w_compl, w_merg, w_sect, w_ms;
        unsigned long inflight, io_ticks, tiq, d_compl = 0, d_ms = 0;
        int matched = sscanf(line,
                             "%u %u %31s %lu %lu %lu %lu %lu %lu %lu "
                             "%lu %lu %lu %lu %lu %*u %*u %lu",
                             &maj, &min, name, &r_compl, &r_merg, &r_sect,
                             &r_ms, &w_compl, &w_merg, &w_sect, &w_ms,
                             &inflight, &io_ticks, &tiq, &d_compl, &d_ms);

        if (matched < 13) continue;

        diskstats_entry_t *e = &entries[n++];

        snprintf(e->name, sizeof(e->name), "%s", name);
        e->reads_completed = r_compl;
        e->writes_completed = w_compl;
        e->discards_completed = d_compl;
        e->read_ms = r_ms;
        e->write_ms = w_ms;
        e->discard_ms = d_ms;
        e->in_flight = inflight;
        e->io_ticks = io_ticks;
        e->time_in_queue = tiq;
    }
    fclose(f);
    return (int)n;
}

int procutil_read_netdev_at(const char *path, netdev_entry_t *entries,
                            size_t max)
{
    FILE *f = procutil_open(path);

    if (!f) return -1;

    char line[512];

    /* Skip the two header lines. */
    if (!fgets(line, sizeof(line), f)) {
        fclose(f);
        return -1;
    }
    if (!fgets(line, sizeof(line), f)) {
        fclose(f);
        return -1;
    }

    size_t n = 0;

    while (fgets(line, sizeof(line), f) && n < max) {
        char *colon = strchr(line, ':');

        if (!colon) continue;
        *colon = ' ';

        char iface[32];
        unsigned long long rx_b, rx_p, rx_e, rx_d, rx_f, rx_fr, rx_c, rx_m;
        unsigned long long tx_b, tx_p, tx_e, tx_d, tx_f, tx_co, tx_ca, tx_co2;
        int matched = sscanf(line,
                             "%31s %llu %llu %llu %llu %llu %llu %llu "
                             "%llu %llu %llu %llu %llu %llu %llu %llu "
                             "%llu",
                             iface, &rx_b, &rx_p, &rx_e, &rx_d, &rx_f, &rx_fr,
                             &rx_c, &rx_m, &tx_b, &tx_p, &tx_e, &tx_d, &tx_f,
                             &tx_co, &tx_ca, &tx_co2);

        if (matched < 17) continue;

        netdev_entry_t *e = &entries[n++];

        snprintf(e->iface, sizeof(e->iface), "%s", iface);
        e->rx_bytes = rx_b;
        e->rx_packets = rx_p;
        e->tx_bytes = tx_b;
        e->tx_packets = tx_p;
    }
    fclose(f);
    return (int)n;
}

int procutil_read_netdev(netdev_entry_t *entries, size_t max)
{
    return procutil_read_netdev_at("/proc/net/dev", entries, max);
}

int procutil_read_all_netdev(const char *path, netdev_entry_t **out)
{
    netdev_entry_t *e = NULL;

    *out = NULL;
    for (size_t max = 32;; max *= 2) {
        netdev_entry_t *p = realloc(e, max * sizeof(*e));
        int n = p ? procutil_read_netdev_at(path, p, max) : -1;

        e = p ? p : e;
        if (n < 0) {
            free(e);
            return -1;
        }
        if ((size_t)n < max) {
            *out = e;
            return n;
        }
    }
}

int procutil_read_all_diskstats(diskstats_entry_t **out)
{
    diskstats_entry_t *e = NULL;

    *out = NULL;
    for (size_t max = 64;; max *= 2) {
        diskstats_entry_t *p = realloc(e, max * sizeof(*e));
        int n = p ? procutil_read_diskstats(p, max) : -1;

        e = p ? p : e;
        if (n < 0) {
            free(e);
            return -1;
        }
        if ((size_t)n < max) {
            *out = e;
            return n;
        }
    }
}

int procutil_read_cgroup_procs(const char *cgroup_path, pid_t *out, size_t max)
{
    if (!cgroup_path || !out || max == 0) return 0;

    char p[PROCUTIL_CGROUP_FILE_LEN];

    snprintf(p, sizeof(p), "%s/cgroup.procs", cgroup_path);

    FILE *f = procutil_open(p);

    if (!f) return 0;

    size_t n = 0;
    int pid;

    while (n < max && fscanf(f, "%d", &pid) == 1) out[n++] = (pid_t)pid;
    fclose(f);
    return (int)n;
}

/* IDs read from one file or from a tree of cgroups: into the caller's array
 * until it is full, or into one that grows. */
struct id_list {
    pid_t *v;
    size_t n, cap;
    bool fixed;
    bool partial; /* one that is there could not be read */
    procutil_ids_fn listed;
    void *arg;
};

static bool id_list_full(const struct id_list *l)
{
    return l->fixed && l->n == l->cap;
}

static void add_ids(struct id_list *l, FILE *f)
{
    int id;

    while (!id_list_full(l) && fscanf(f, "%d", &id) == 1) {
        if (l->n == l->cap) {
            size_t cap = l->cap ? 2 * l->cap : 256;
            pid_t *v = realloc(l->v, cap * sizeof(*v));

            if (!v) {
                l->partial = true;
                return;
            }
            l->v = v;
            l->cap = cap;
        }
        l->v[l->n++] = (pid_t)id;
    }
}

/* Append this cgroup's `file` (cgroup.procs or cgroup.threads), then descend
 * into every child cgroup. */
static void add_cgroup_ids(struct id_list *l, const char *cgroup_path,
                           const char *file, int depth)
{
    char p[1024];

    if (depth > 16 || (size_t)snprintf(p, sizeof(p), "%s/%s", cgroup_path,
                                       file) >= sizeof(p)) {
        l->partial = true;
        return;
    }

    FILE *f = procutil_open(p);

    if (!f && errno == ENOENT && strcmp(file, "cgroup.threads") == 0) {
        /* cgroup v1 lists the threads in "tasks". */
        snprintf(p, sizeof(p), "%s/tasks", cgroup_path);
        f = procutil_open(p);
    }
    if (f) {
        size_t before = l->n;

        add_ids(l, f);
        fclose(f);
        if (l->listed && l->n > before)
            l->listed(l->v + before, l->n - before, l->arg);
    } else if (errno != ENOENT && errno != ENODEV) {
        l->partial = true;
    }

    DIR *d = procutil_opendir(cgroup_path);

    if (!d) {
        l->partial |= errno != ENOENT;
        return;
    }

    struct dirent *de;

    while (!id_list_full(l) && (de = readdir(d)) != NULL) {
        /* Skip ONLY "." and ".." -- NOT every dot-dir:
         * incus/lxc place the container's payload in a
         * ".lxc" child cgroup, so skipping all dot-dirs
         * misses the actual workload (idle
         * systemd-service cgroups are non-dot, so a
         * blanket dot-skip found only those → psp read
         * 0). */
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;

        char child[1024];
        struct stat st;

        /* A cgroup has some 60 files. */
        if (de->d_type != DT_DIR &&
            (de->d_type != DT_UNKNOWN ||
             fstatat(dirfd(d), de->d_name, &st, 0) != 0 ||
             !S_ISDIR(st.st_mode)))
            continue;
        if ((size_t)snprintf(child, sizeof(child), "%s/%s", cgroup_path,
                             de->d_name) >= sizeof(child))
            l->partial = true;
        else
            add_cgroup_ids(l, child, file, depth + 1);
    }
    closedir(d);
}

int procutil_read_cgroup_procs_rec(const char *cgroup_path, pid_t *out,
                                   size_t max)
{
    struct id_list l = {.v = out, .cap = max, .fixed = true};

    if (!cgroup_path || !out || max == 0) return 0;
    add_cgroup_ids(&l, cgroup_path, "cgroup.procs", 0);
    return (int)l.n;
}

/* The count, and the list to the caller; -1 when it is not whole. */
static int give_ids(struct id_list *l, pid_t **out)
{
    *out = NULL;
    if (l->partial) {
        free(l->v);
        return -1;
    }
    *out = l->v;
    return (int)l->n;
}

/* Newer kernels (seen on 7.0) list a task that has just ended as 0 until it
 * is gone, for some microseconds, so a list with a 0 is read again. One that
 * stays is a task of another PID namespace. */
static int read_all_cgroup_ids(const char *cgroup_path, const char *file,
                               pid_t **out, procutil_ids_fn listed, void *arg)
{
    for (int tries = 20;; tries--) {
        struct id_list l = {.listed = listed, .arg = arg};
        size_t i = 0;

        add_cgroup_ids(&l, cgroup_path, file, 0);
        while (i < l.n && l.v[i] != 0) i++;
        if (i == l.n || tries == 0) return give_ids(&l, out);
        free(l.v);
    }
}

int procutil_read_all_cgroup_procs(const char *cgroup_path, pid_t **out)
{
    return read_all_cgroup_ids(cgroup_path, "cgroup.procs", out, NULL, NULL);
}

int procutil_read_all_cgroup_threads(const char *cgroup_path, pid_t **out)
{
    return procutil_list_cgroup_threads(cgroup_path, out, NULL, NULL);
}

int procutil_list_cgroup_threads(const char *cgroup_path, pid_t **out,
                                 procutil_ids_fn listed, void *arg)
{
    return read_all_cgroup_ids(cgroup_path, "cgroup.threads", out, listed, arg);
}

int procutil_read_all_ids(const char *path, pid_t **out)
{
    struct id_list l = {0};
    FILE *f = procutil_open(path);

    if (f) {
        add_ids(&l, f);
        fclose(f);
    } else {
        l.partial = true;
    }
    return give_ids(&l, out);
}

static int cmp_pid(const void *a, const void *b)
{
    pid_t x = *(const pid_t *)a, y = *(const pid_t *)b;

    return (x > y) - (x < y);
}

size_t procutil_ids_missing(pid_t *have, size_t n_have, const pid_t *want,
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

int procutil_read_proc_tasks(pid_t pid, pid_t *out, size_t max)
{
    if (!out || max == 0) return 0;

    char p[64];

    snprintf(p, sizeof(p), "/proc/%d/task", (int)pid);

    DIR *d = procutil_opendir(p);

    if (!d) return procutil_gone() && !procutil_is_hidden(pid) ? 0 : -1;

    size_t n = 0;
    struct dirent *de;

    while (n < max && (de = readdir(d)) != NULL) {
        char *end;
        long tid = strtol(de->d_name, &end, 10);

        if (end == de->d_name || *end != '\0' || tid <= 0) continue;
        out[n++] = (pid_t)tid;
    }
    closedir(d);
    return (int)n;
}

/* if_nametoindex() has room for 15 characters, and an alternative name can
 * have 127. A longer one is an error there, or is cut (musl), and what is
 * left of it may be the name of another interface. */
static unsigned int long_name_to_index(const char *name)
{
    struct {
        struct nlmsghdr h;
        struct ifinfomsg i;
        struct rtattr a;
        char name[128];
    } req = {
        .h.nlmsg_type = RTM_GETLINK,
        .h.nlmsg_flags = NLM_F_REQUEST,
        .a.rta_type = IFLA_ALT_IFNAME,
    };
    struct {
        struct nlmsghdr h;
        union {
            struct ifinfomsg i;
            struct nlmsgerr e;
        } u;
    } ans;
    size_t len = strlen(name) + 1;

    memset(&ans, 0, sizeof(ans));
    if (len > sizeof(req.name)) {
        errno = ENODEV;
        return 0;
    }
    memcpy(req.name, name, len);
    req.a.rta_len = (unsigned short)RTA_LENGTH(len);
    req.h.nlmsg_len = (unsigned int)(NLMSG_SPACE(sizeof(req.i)) +
                                     RTA_SPACE(len));

    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);

    if (fd < 0) return 0;

    /* The answer has more than there is room for, and the start of it is
     * enough. */
    ssize_t n = send(fd, &req, req.h.nlmsg_len, 0);

    if (n >= 0) n = recv(fd, &ans, sizeof(ans), 0);

    int err = n < 0 ? errno : ENODEV;

    close(fd);
    if (n >= (ssize_t)NLMSG_LENGTH(sizeof(ans.u.i)) &&
        ans.h.nlmsg_type == RTM_NEWLINK)
        return (unsigned int)ans.u.i.ifi_index;
    if (n >= (ssize_t)NLMSG_LENGTH(sizeof(ans.u.e)) &&
        ans.h.nlmsg_type == NLMSG_ERROR)
        err = -ans.u.e.error;
    errno = err;
    return 0;
}

int procutil_iface_name(const char *name, char out[IF_NAMESIZE])
{
    unsigned int i = strlen(name) < IF_NAMESIZE ? if_nametoindex(name)
                                                : long_name_to_index(name);

    return i && if_indextoname(i, out) ? 0 : -1;
}

int procutil_read_net_softirqs(unsigned long *net_tx, unsigned long *net_rx)
{
    if (!net_tx || !net_rx) return -1;

    FILE *f = procutil_open("/proc/softirqs");

    if (!f) return -1;

    char line[8192];

    *net_tx = 0;
    *net_rx = 0;

    int found = 0;

    while (fgets(line, sizeof(line), f)) {
        const char *p = line;

        while (*p && isspace((unsigned char)*p)) p++;

        unsigned long *target = NULL;

        if (strncmp(p, "NET_TX:", 7) == 0) {
            target = net_tx;
            p += 7;
        } else if (strncmp(p, "NET_RX:", 7) == 0) {
            target = net_rx;
            p += 7;
        } else {
            continue;
        }

        unsigned long sum = 0;

        while (*p) {
            while (*p && isspace((unsigned char)*p)) p++;
            if (!*p || *p == '\n') break;

            char *end;
            unsigned long v = strtoul(p, &end, 10);

            if (end == p) break;
            sum += v;
            p = end;
        }
        *target = sum;
        found++;
        if (found == 2) break;
    }
    fclose(f);
    return found == 2 ? 0 : -1;
}

int procutil_is_foreign(void)
{
    char buf[64], id[16] = "";
    const char *self = procutil_path("/proc/self", buf, sizeof(buf));
    struct stat sb;

    /* A link that is there and leads nowhere: IntP has no ID there. */
    if (readlink(self, id, sizeof(id) - 1) < 0) return lstat(self, &sb) == 0;
    return atoi(id) != (int)getpid();
}

pid_t procutil_read_tgid(pid_t id)
{
    char path[64], buf[4096];

    snprintf(path, sizeof(path), "/proc/%d/status", (int)id);
    if (procutil_read_file(path, buf, sizeof(buf)) <= 0) return -1;

    const char *p = strstr(buf, "\nTgid:");
    int tgid;

    return p && sscanf(p, "\nTgid: %d", &tgid) == 1 ? (pid_t)tgid : -1;
}

int procutil_is_hidden(pid_t id)
{
    return procutil_read_tgid(id) <= 0 && (kill(id, 0) == 0 || errno != ESRCH);
}

/* Whether the first thread of a process, or the thread, has ended, and how
 * many the process still has. */
static int ended(pid_t id, int *threads)
{
    char path[64], buf[4096], state;

    *threads = 0;
    if (kill(id, 0) != 0 && errno == ESRCH) return 1;
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)id);
    if (procutil_read_file(path, buf, sizeof(buf)) <= 0) return 0;

    /* The state is after the name, which may have parentheses too, and the
     * number of threads is 17 fields later. */
    const char *p = strrchr(buf, ')');

    return p &&
           sscanf(p,
                  ") %c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s "
                  "%*s %*s %*s %*s %d",
                  &state, threads) >= 1 &&
           (state == 'Z' || state == 'X');
}

int procutil_has_ended(pid_t id)
{
    int threads;

    return ended(id, &threads);
}

int procutil_process_has_ended(pid_t pid)
{
    int threads;
    int over = ended(pid, &threads);

    /* Another thread that calls exec() takes the place of the first one. For a
     * moment the file is still that of the first, without any thread. */
    if (over && threads == 0) over = ended(pid, &threads);
    /* The first one stays, as a zombie, while there are others. */
    return over && threads <= 1;
}

long procutil_last_pid(void)
{
    FILE *f = procutil_open("/proc/loadavg");
    struct statfs fs;
    long pid = -1;

    if (!f) return -1;
    /* A container can have a file of its own there (lxcfs), which is not
     * always up to date. */
    if (fstatfs(fileno(f), &fs) != 0 || fs.f_type != PROC_SUPER_MAGIC ||
        fscanf(f, "%*s %*s %*s %*s %ld", &pid) != 1)
        pid = -1;
    fclose(f);
    return pid;
}

int procutil_read_proc_stat(pid_t pid, unsigned long *utime,
                            unsigned long *stime)
{
    if (!utime || !stime) return -1;

    char path[64];

    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);

    char buf[4096];
    int n = procutil_read_file(path, buf, sizeof(buf));

    if (n <= 0) return -1;

    /* Field 2 (comm) may contain spaces and parens; locate the
     * rightmost ')'. After ')' the fields are:
     *   state ppid pgrp session tty_nr tpgid flags
     *   minflt cminflt majflt cmajflt utime stime …
     * '%*lu' (assignment suppression + length modifier) is not
     * portable, so we read into throwaway variables instead. */
    char *rp = strrchr(buf, ')');

    if (!rp) return -1;
    rp++;

    char state;
    int ppid, pgrp, session, tty_nr, tpgid;
    unsigned int flags;
    unsigned long minflt, cminflt, majflt, cmajflt, ut, st;
    int matched = sscanf(rp, " %c %d %d %d %d %d %u %lu %lu %lu %lu %lu %lu",
                         &state, &ppid, &pgrp, &session, &tty_nr, &tpgid,
                         &flags, &minflt, &cminflt, &majflt, &cmajflt, &ut,
                         &st);

    if (matched != 13) return -1;
    *utime = ut;
    *stime = st;
    return 0;
}

int procutil_read_stat_idle(unsigned long long *idle)
{
    FILE *f = procutil_open("/proc/stat");

    if (!f) return -1;

    /* "cpu  user nice system idle iowait irq softirq steal ..." */
    unsigned long long id, io = 0;
    int n = fscanf(f, "cpu %*u %*u %*u %llu %llu", &id, &io);

    fclose(f);
    if (n < 1) return -1;
    *idle = id + io;
    return 0;
}

double procutil_ticks(double sec)
{
    long hz = sysconf(_SC_CLK_TCK);

    return sec * (double)hz;
}

unsigned long long procutil_ticks_since_boot(void)
{
    unsigned long long hz = (unsigned long long)sysconf(_SC_CLK_TCK);
    struct timespec ts;

    clock_gettime(CLOCK_BOOTTIME, &ts);
    return (unsigned long long)ts.tv_sec * hz +
           (unsigned long long)ts.tv_nsec / (1000000000ull / hz);
}

int procutil_read_proc_io(pid_t pid, unsigned long long *read_bytes,
                          unsigned long long *write_bytes)
{
    char path[64];

    snprintf(path, sizeof(path), "/proc/%d/io", (int)pid);

    FILE *f = procutil_open(path);

    if (!f) return -1;

    unsigned long long rb = 0, wb = 0;
    int got = 0;
    char line[256];

    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "read_bytes: %llu", &rb) == 1) got++;
        if (sscanf(line, "write_bytes: %llu", &wb) == 1) got++;
    }
    fclose(f);
    if (got < 2) return -1;
    if (read_bytes) *read_bytes = rb;
    if (write_bytes) *write_bytes = wb;
    return 0;
}

static int usage_from(const char *cgroup_path, const char *file,
                      const char *format, unsigned long long *usec)
{
    char path[PROCUTIL_CGROUP_FILE_LEN], line[128];
    int rc = -1;

    snprintf(path, sizeof(path), "%s/%s", cgroup_path, file);

    FILE *f = procutil_open(path);

    if (!f) return -1;
    while (rc != 0 && fgets(line, sizeof(line), f))
        if (sscanf(line, format, usec) == 1) rc = 0;
    fclose(f);
    return rc;
}

int procutil_cgroup_cpu_usec(const char *cgroup_path, unsigned long long *usec)
{
    if (usage_from(cgroup_path, "cpu.stat", "usage_usec %llu", usec) == 0)
        return 0;
    if (usage_from(cgroup_path, "cpuacct.usage", "%llu", usec) != 0) return -1;
    *usec /= 1000; /* ns */
    return 0;
}

int procutil_process_cpu_ns(pid_t pid, unsigned long long *ns)
{
    struct timespec ts;
    clockid_t clock;
    int rc = clock_getcpuclockid(pid, &clock);

    if (rc != 0) {
        errno = rc;
        return -1;
    }
    if (clock_gettime(clock, &ts) != 0) return -1;
    *ns = (unsigned long long)ts.tv_sec * 1000000000ull +
          (unsigned long long)ts.tv_nsec;
    return 0;
}

int procutil_count_cpulist(const char *list)
{
    if (!list) return -1;

    int count = 0;
    const char *p = list;

    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\n' || *p == '\t') p++;
        if (!*p) break;

        char *end = NULL;
        long a = strtol(p, &end, 10);

        if (end == p || a < 0) return -1;

        long b = a;

        if (*end == '-') {
            const char *q = end + 1;

            b = strtol(q, &end, 10);
            if (end == q || b < a) return -1;
        }
        count += (int)(b - a + 1);
        p = end;
        if (*p && *p != ',' && *p != '\n' && *p != ' ' && *p != '\t') return -1;
    }
    return count;
}

int procutil_online_cpus(void)
{
    char list[4096];
    int n = -1;

    if (procutil_read_file("/sys/devices/system/cpu/online", list,
                           sizeof(list)) > 0)
        n = procutil_count_cpulist(list);
    if (n <= 0) n = (int)sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? n : 1;
}

/* Whether cgroup v1 has the controllers that limit the CPUs and the CPU time.
 * Next to it, v2 has the same cgroups without these limits. */
static bool cpu_limits_in_v1(void)
{
    FILE *f = procutil_open("/proc/self/cgroup");
    char *line = NULL;
    size_t size = 0;
    bool found = false;

    /* "<hierarchy>:<controller>,<controller>:<path>", none for v2 */
    while (f && getline(&line, &size, f) > 0) {
        char *list = strchr(line, ':'), *save;
        char *end = list ? strchr(list + 1, ':') : NULL;

        if (!end) continue;
        *end = '\0';
        for (char *c = strtok_r(list + 1, ",", &save); c;
             c = strtok_r(NULL, ",", &save))
            found |= strcmp(c, "cpu") == 0 || strcmp(c, "cpuset") == 0;
    }
    free(line);
    if (f) fclose(f);
    return found;
}

double procutil_cgroup_cpu_capacity(const char *cgroup_path)
{
    char dir[PATH_MAX], path[PATH_MAX + 32], buf[4096];
    struct statfs fs;

    /* The limits of cgroup v1 are in the directories of two controllers. */
    if (!cgroup_path || !realpath(cgroup_path, dir) || statfs(dir, &fs) != 0 ||
        fs.f_type == CGROUP_SUPER_MAGIC || cpu_limits_in_v1())
        return -1.0;

    double cap = 0.0;
    int cpus = 0;

    /* Up to the root, which has no cpu.max, except in a cgroup namespace:
     * there it is the cgroup of the container. */
    for (;;) {
        /* A cgroup without this file has the CPUs of the one above. */
        snprintf(path, sizeof(path), "%s/cpuset.cpus.effective", dir);
        if (cpus <= 0 && procutil_read_file(path, buf, sizeof(buf)) > 0)
            cpus = procutil_count_cpulist(buf);

        /* This bounds the CPU time of the cgroups below too:
         * "<quota> <period>" or "max <period>". */
        snprintf(path, sizeof(path), "%s/cpu.max", dir);
        if (procutil_read_file(path, buf, sizeof(buf)) > 0) {
            char quota[32];
            long period = 0;

            if (sscanf(buf, "%31s %ld", quota, &period) == 2 &&
                strcmp(quota, "max") != 0 && period > 0) {
                double lim = strtod(quota, NULL) / (double)period;

                if (lim > 0.0 && (cap <= 0.0 || lim < cap)) cap = lim;
            }
        }

        char *slash = strrchr(dir, '/');

        if (slash == dir || strcmp(dir, "/sys/fs/cgroup") == 0) break;
        *slash = '\0';
    }
    if (cpus <= 0) cpus = procutil_online_cpus();
    if (cap <= 0.0 || cap > cpus) cap = cpus;
    /* Without the cgroup its limits are not there either. */
    return access(cgroup_path, F_OK) == 0 ? cap : -1.0;
}

int procutil_cgroup_is_root(const char *cgroup_path)
{
    char path[PROCUTIL_CGROUP_FILE_LEN];

    snprintf(path, sizeof(path), "%s/cgroup.controllers", cgroup_path);
    if (procutil_access(path, F_OK) != 0) return 0;
    snprintf(path, sizeof(path), "%s/cgroup.type", cgroup_path);
    return procutil_access(path, F_OK) != 0;
}
