/*
 * blk.c -- block I/O utilization.
 *
 *   blk_cgroup      native per-cgroup I/O throughput via cgroup v2 io.stat
 *                   rbytes+wbytes, normalized to a device max-bandwidth
 *                   reference. Selected when --cgroup names a cgroup v2 path.
 *   blk_diskstats   /proc/diskstats io_ticks (sum across non-virtual whole
 *                   devices, or single device when --disk specified). This
 *                   is iostat's %util.
 *   blk_sysfs       /sys/class/block/<dev>/stat (same fields, per-device).
 *
 * Each device has a baseline of its own, and what a cgroup does on a volume
 * counts once (D45).
 */

#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "backend.h"
#include "detect.h"
#include "procutil.h"

/* ---- what each device has counted ---------------------------------------- */

/* Why the count of a disk did not move: it had no I/O, or a reason why the
 * kernel does not show it. */
enum why { IDLE, WAITS, OFF, PART, RAM, REASONS };

struct dev {
    char name[32];
    unsigned long long count; /* bytes, or milliseconds busy */

    /* Of the bytes. */
    unsigned long long moved; /* since the last sample */
    unsigned long long above; /* by the devices that stand on this one */
    bool part;                /* a volume has partitions of it and others */

    /* Of the time. */
    unsigned long long done; /* requests */
    unsigned int took;       /* all of these together, in milliseconds */
    unsigned int waits;      /* for so many that have not ended */
    unsigned int own;        /* of these, not of its partitions */
    double left;             /* what did not fit into the sample */
    double quiet;            /* ms since the kernel counted something */
    bool on;                 /* it counts those that the disk waits for */
    char path_to[32];        /* the disk that it is a path to, or "" */
    int parts;               /* so many partitions of it come next */
    enum why why;
    double silent;     /* seconds that it waits with no count */
    unsigned int told; /* a bit for each reason */
};

struct devs {
    struct dev *v;
    int n, cap;
};

/* A new entry with its name and count, or NULL. */
static struct dev *devs_add(struct devs *l, const char *name,
                            unsigned long long count)
{
    if (l->n == l->cap) {
        int cap = l->cap ? 2 * l->cap : 16;
        struct dev *v = realloc(l->v, (size_t)cap * sizeof(*v));

        if (!v) return NULL;
        l->v = v;
        l->cap = cap;
    }

    struct dev *d = &l->v[l->n++];

    memset(d, 0, sizeof(*d));
    snprintf(d->name, sizeof(d->name), "%s", name);
    d->count = count;
    return d;
}

static void devs_free(struct devs *l)
{
    free(l->v);
    memset(l, 0, sizeof(*l));
}

/* The order seldom changes: the search starts at position i. */
static const struct dev *devs_find(const struct devs *l, const char *name,
                                   int i)
{
    for (int k = 0; k < l->n; k++)
        if (strcmp(l->v[(i + k) % l->n].name, name) == 0)
            return &l->v[(i + k) % l->n];
    return NULL;
}

/* The last reading takes the place of the one before. */
static void devs_keep(struct devs *prev, struct devs *cur)
{
    devs_free(prev);
    *prev = *cur;
    memset(cur, 0, sizeof(*cur));
}

/* ---- cgroup backend: native per-cgroup block I/O via cgroup v2 io.stat ----
 *
 * v2.1's distinguishing feature for blk: attribute by cgroup, not
 * device-wide. io.stat reports cumulative rbytes/wbytes per backing
 * device for every task in the cgroup (and its descendants), so
 * children spawned after startup are counted automatically -- no
 * cgroup.procs re-scan, no churn. Selected ahead of the device-wide
 * io_ticks backends when the target names a cgroup v2 path.
 *
 * Semantic note: this measures the cgroup's I/O *throughput* normalized
 * to a device max-bandwidth reference -- NOT the device-busy %util the
 * diskstats backend reports. cgroup v2 exposes per-cgroup bytes, not
 * per-cgroup busy time (the kernel does not track the latter), so the
 * two backends report different physical quantities. backend_id and
 * status make that explicit. Denominator precedence: disk_bw_max_bps
 * override (status ok, no note) -> detect_disk_max_bps() host class
 * estimate (status ok, note detected_disk_bw) -> flat 500 MB/s fallback
 * when even the class can't be read (degraded).
 */
#define BLK_DEFAULT_BW_BPS (500L * 1000 * 1000) /* SATA-SSD-ish fallback */

static struct {
    int valid;
    int bw_ok; /* 1 => status ok; 0 => degraded (flat default) */
    long bw_bps;
    const char *bw_note; /* NULL for an explicit override */
    struct devs prev[2]; /* rbytes, wbytes */
} cg;

/* rbytes and wbytes of each device in <cgroup>/io.stat, in a list each. Line
 * format: "<maj>:<min> rbytes=N wbytes=N rios=N wios=N dbytes=N dios=N" */
static int blk_cgroup_bytes(const char *cgpath, struct devs l[2])
{
    char path[PROCUTIL_CGROUP_FILE_LEN];

    snprintf(path, sizeof(path), "%s/io.stat", cgpath);

    FILE *f = procutil_open(path);

    if (!f) return -1;

    char *line = NULL;
    size_t size = 0;
    int rc = 0;

    while (rc == 0 && getline(&line, &size, f) > 0) {
        unsigned int maj, min;
        unsigned long long r = 0, w = 0;
        char *p = strstr(line, " rbytes="), *dev = line;
        char name[32];

        if (!p) continue;
        (void)sscanf(p, " rbytes=%llu", &r);
        if ((p = strstr(p + 1, " wbytes=")))
            (void)sscanf(p, " wbytes=%llu", &w);
        /* Linux 5.15 leaves the numbers of devices without I/O at the
         * start of the line of the next one. */
        *strstr(line, " rbytes=") = '\0';
        if ((p = strrchr(line, ' '))) dev = p + 1;
        /* A path of a multipath NVMe disk is "(unknown)", and its
         * bytes are in the line of the disk. */
        if (sscanf(dev, "%u:%u", &maj, &min) != 2) continue;
        snprintf(name, sizeof(name), "%u:%u", maj, min);
        rc = devs_add(&l[0], name, r) && devs_add(&l[1], name, w) ? 0 : -1;
    }
    free(line);
    fclose(f);
    if (rc != 0) {
        devs_free(&l[0]);
        devs_free(&l[1]);
    }
    return rc;
}

/* The disks that a device stands on, as an LVM or LUKS volume and an md array
 * do. Returns whether these are several, not all of them whole. */
static bool devs_below(const char *dev, struct devs *l)
{
    char dir[64], path[512], disk[32];
    bool parts = false;

    snprintf(dir, sizeof(dir), "/sys/dev/block/%s/slaves", dev);

    DIR *slaves = procutil_opendir(dir);
    struct dirent *e;

    while (slaves && (e = readdir(slaves)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof(path), "%s/%s/partition", dir, e->d_name);

        bool part = procutil_access(path, F_OK) == 0;

        parts |= part;
        snprintf(path, sizeof(path), "%s/%s/%s", dir, e->d_name,
                 part ? "../dev" : "dev");

        FILE *f = procutil_open(path);

        if (f && fscanf(f, "%31s", disk) == 1) (void)devs_add(l, disk, 0);
        if (f) fclose(f);
    }
    if (slaves) closedir(slaves);
    return parts && l->n > 1;
}

/* How many disks of an md array are in use: a spare one and one that failed
 * have no slot. */
static unsigned long long md_members(const char *dir)
{
    DIR *d = procutil_opendir(dir);
    struct dirent *e;
    unsigned long long n = 0;
    char path[384], slot[16];

    while (d && (e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, "dev-", 4) != 0) continue;
        snprintf(path, sizeof(path), "%s/%s/slot", dir, e->d_name);
        if (procutil_read_file(path, slot, sizeof(slot)) <= 0 ||
            strcmp(slot, "none\n") != 0)
            n++;
    }
    if (d) closedir(d);
    return n;
}

static long md_number(const char *dir, const char *file)
{
    char path[128];

    snprintf(path, sizeof(path), "%s/%s", dir, file);
    return procutil_read_long(path);
}

/* How much of what was read from a device, or written to it, is in the lines
 * of its n disks, all together. What a thread of the kernel does for a device
 * is in no line. */
static unsigned long long bytes_below(const struct dev *c, int n, bool written)
{
    char path[128], dir[64], text[64];

    /* bcache writes to both of its disks in this mode only. The mirrors
     * of LVM stand on volumes, not on parts. */
    snprintf(path, sizeof(path), "/sys/dev/block/%s/bcache/cache_mode",
             c->name);
    if (written && procutil_read_file(path, text, sizeof(text)) > 0 &&
        strstr(text, "[writethrough]"))
        return c->moved * (unsigned long long)n;
    snprintf(dir, sizeof(dir), "/sys/dev/block/%s/md", c->name);
    snprintf(path, sizeof(path), "%s/level", dir);
    if (procutil_read_file(path, text, sizeof(text)) <= 0) return c->moved;
    if (strcmp(text, "raid4\n") == 0 || strcmp(text, "raid5\n") == 0 ||
        strcmp(text, "raid6\n") == 0)
        return written || md_number(dir, "degraded") > 0 ||
                       md_number(dir, "reshape_position") >= 0
                   ? 0
                   : c->moved;
    if (!written) return c->moved;

    unsigned long long disks = md_members(dir);

    if (strcmp(text, "raid1\n") == 0) return c->moved * disks;
    if (strcmp(text, "raid10\n") == 0) {
        long layout = md_number(dir, "layout"); /* near, far copies */
        long all = md_number(dir, "raid_disks");
        unsigned long long copies =
            layout < 0
                ? 2
                : (unsigned long long)((layout & 255) * (layout >> 8 & 255));

        /* A missing disk leaves out its part of the copies. */
        return all > 0 ? c->moved * copies * disks / (unsigned long long)all
                       : c->moved * copies;
    }
    return c->moved;
}

/* A loop device, or one that stands on it. */
static bool is_on_loop(const char *dev, int depth)
{
    struct devs below = {0};
    bool found = strncmp(dev, "7:", 2) == 0;

    if (!found && depth < 8) (void)devs_below(dev, &below);
    for (int i = 0; i < below.n && !found; i++)
        found = is_on_loop(below.v[i].name, depth + 1);
    devs_free(&below);
    return found;
}

static bool is_memory(const char *dev)
{
    char path[64];

    snprintf(path, sizeof(path), "/sys/dev/block/%s/mm_stat", dev);
    return strncmp(dev, "1:", 2) == 0 || /* ram0, zram0 */
           procutil_access(path, F_OK) == 0;
}

/* The bytes read, or written, since prev was read; cur then takes its place.
 * All that a new device has counted is from this time. Returns
 * METRIC_REBASED when part of it is not known, since a device went away or
 * its count started over. */
static int blk_cgroup_advance(struct devs *prev, struct devs *cur, bool written,
                              unsigned long long *bytes)
{
    unsigned long long disks = 0, loops = 0, spread = 0;
    int rc = 0, stayed = 0;

    for (int i = 0; i < cur->n; i++) {
        struct dev *c = &cur->v[i];
        const struct dev *p = devs_find(prev, c->name, i);

        stayed += p != NULL;
        if (p && c->count < p->count)
            rc = METRIC_REBASED;
        else
            c->moved = c->count - (p ? p->count : 0);
    }
    if (stayed < prev->n) rc = METRIC_REBASED;
    /* The bytes of a device are in the lines of those below it too. With
     * partitions of several disks nobody knows how many are in which line,
     * and these also have what is done on other partitions. */
    for (int i = 0; i < cur->n && rc == 0; i++) {
        const struct dev *c = &cur->v[i];
        struct devs below = {0};
        bool parts = c->moved > 0 && devs_below(c->name, &below);
        unsigned long long there = below.n > 0
                                       ? bytes_below(c, below.n, written)
                                       : 0;

        if (parts) spread += there;
        for (int k = 0; k < below.n && there > 0; k++)
            for (int m = 0; m < cur->n; m++) {
                if (strcmp(cur->v[m].name, below.v[k].name) != 0) continue;
                if (parts)
                    cur->v[m].part = true;
                else
                    cur->v[m].above += c->moved;
            }
        devs_free(&below);
    }
    for (int i = 0; i < cur->n && rc == 0; i++) {
        struct dev *c = &cur->v[i];

        if (c->part && c->moved > c->above) {
            unsigned long long rest = c->moved - c->above;

            rest = rest < spread ? rest : spread;
            c->above += rest;
            spread -= rest;
        }
        if (c->moved <= c->above || is_memory(c->name)) continue;
        if (is_on_loop(c->name, 0))
            loops += c->moved - c->above;
        else
            disks += c->moved - c->above;
    }
    /* The disk that holds the file of a loop device has in its line all
     * that is read from it, but not always what is written. */
    *bytes = loops > disks ? loops : disks;
    devs_keep(prev, cur);
    return rc;
}

static long blk_resolve_bw(const char *disk, int *ok, const char **note)
{
    const intp_target_t *t = intp_target_get();

    if (t && t->disk_bw_max_bps_override > 0) {
        *ok = 1;
        *note = NULL;
        return t->disk_bw_max_bps_override;
    }

    long d = detect_disk_max_bps(disk); /* host class estimate (nvme/ssd/hdd) */

    if (d > 0) {
        *ok = 1;
        *note = "detected_disk_bw";
        return d;
    }
    *ok = 0;
    *note = "assumed_500mbps";
    return BLK_DEFAULT_BW_BPS;
}

static int blk_cgroup_probe(void)
{
    const intp_target_t *t = intp_target_get();

    if (!t || !t->cgroup_path) return -1;

    char path[PROCUTIL_CGROUP_FILE_LEN];

    /* The io.stat of the root is made of the counters of the disks, for
     * which there is a backend. */
    if (procutil_cgroup_is_root(t->cgroup_path)) return -1;
    snprintf(path, sizeof(path), "%s/io.stat", t->cgroup_path);
    return (procutil_access(path, R_OK) == 0) ? 0 : -1;
}

static int blk_cgroup_init(void)
{
    const intp_target_t *t = intp_target_get();

    devs_free(&cg.prev[0]);
    devs_free(&cg.prev[1]);
    if (blk_cgroup_bytes(t->cgroup_path, cg.prev) != 0) return -1;

    const char *disk = (t->disk && t->disk[0]) ? t->disk : NULL;

    cg.bw_bps = blk_resolve_bw(disk, &cg.bw_ok, &cg.bw_note);
    cg.valid = 1;
    return 0;
}

static int blk_cgroup_read(metric_sample_t *out, double interval_sec)
{
    if (!cg.valid || interval_sec <= 0) return -1;

    const intp_target_t *t = intp_target_get();
    struct devs cur[2] = {0};
    unsigned long long r, w;

    if (blk_cgroup_bytes(t->cgroup_path, cur) != 0) return -1;

    int rc = blk_cgroup_advance(&cg.prev[0], &cur[0], false, &r);

    if (blk_cgroup_advance(&cg.prev[1], &cur[1], true, &w) != 0 || rc != 0)
        return METRIC_REBASED;

    double bps = (double)(r + w) / interval_sec;
    double v = (cg.bw_bps > 0) ? (bps / (double)cg.bw_bps) * 100.0 : 0.0;

    if (v < 0.0) v = 0.0;
    if (v > 99.0) v = 99.0;
    out->value = v;
    out->backend_id = "cgroup";
    out->status = cg.bw_ok ? METRIC_STATUS_OK : METRIC_STATUS_DEGRADED;
    out->note = cg.bw_note;
    return 0;
}

static void blk_cgroup_cleanup(void)
{
    devs_free(&cg.prev[0]);
    devs_free(&cg.prev[1]);
    cg.valid = 0;
}

static backend_t b_cgroup = {
    .backend_id  = "cgroup",
    .description = "native per-cgroup I/O throughput via cgroup v2 io.stat",
    .scope       = "cgroup",
    .probe = blk_cgroup_probe, .init = blk_cgroup_init,
    .read  = blk_cgroup_read, .cleanup = blk_cgroup_cleanup,
};

/* ---- the busy time of disks: /proc/diskstats and /sys/block ------------- */

/* A file or directory of a disk in /sys/class/block. */
static bool disk_has(const char *disk, const char *file)
{
    char path[128];

    return detect_disk_path(path, sizeof(path), disk, file) == 0 &&
           procutil_access(path, F_OK) == 0;
}

/* A number in a file of a disk in /sys/class/block, or -1. */
static long disk_number(const char *disk, const char *file)
{
    char path[128];

    return detect_disk_path(path, sizeof(path), disk, file) == 0
               ? procutil_read_long(path)
               : -1;
}

/* Whether the kernel leaves the I/O of a disk out of its counters. */
static bool iostats_off(const char *disk)
{
    static const char *const free_drivers[] = {"zram", "bcache", "drbd"};

    /* These count it whatever the flag says, and so did the device mapper
     * before Linux 6.5. */
    for (size_t i = 0; i < 3; i++)
        if (strncmp(disk, free_drivers[i], strlen(free_drivers[i])) == 0)
            return false;
    if (strncmp(disk, "dm-", 3) == 0 && detect_kernel_before(6, 5))
        return false;

    long v = disk_number(disk, "queue/iostats");

    if (v < 0) v = disk_number(disk, "../queue/iostats"); /* a partition */
    return v == 0;
}

/* What is made of files, of memory or of other disks, and the drives for
 * optical discs and floppies. */
static bool is_left_out(const char *name)
{
    static const char *const kinds[] = {
        "loop", "ram", "zram", "dm-", "md", "zd" /* ZFS volumes */, "sr", "fd",
    };

    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
        if (strncmp(name, kinds[i], strlen(kinds[i])) == 0) return true;
    return false;
}

/* Made of other disks, as bcache0, whose I/O theirs shows. */
static bool is_stacked(const char *name)
{
    char path[128];
    DIR *d = detect_disk_path(path, sizeof(path), name, "slaves") == 0
                 ? procutil_opendir(path)
                 : NULL;
    struct dirent *e;
    bool any = false;

    while (d && !any && (e = readdir(d)) != NULL) any = e->d_name[0] != '.';
    if (d) closedir(d);
    return any;
}

/* Neither a partition nor made of other disks. */
static bool is_whole(const char *name)
{
    size_t len = strlen(name);

    if (is_left_out(name)) return false;
    if (len == 0 || name[len - 1] < '0' || name[len - 1] > '9') return true;
    if (strncmp(name, "nvme", 4) == 0 || strncmp(name, "mmcblk", 6) == 0) {
        const char *p = strrchr(name, 'p');

        return !p || p == name || p[-1] < '0' || p[-1] > '9';
    }
    /* The name does not tell rbd0 and nbd0 from sda1 and bcache0. */
    return disk_has(name, "") && !disk_has(name, "partition") &&
           !is_stacked(name);
}

/* nvme0c1n1 is a path to the disk nvme0n1, which is written to disk. */
static bool is_path(const char *name, char *disk, size_t size)
{
    int subsys, ctrl, ns, end = 0;

    if (sscanf(name, "nvme%dc%dn%d%n", &subsys, &ctrl, &ns, &end) != 3 ||
        name[end] != '\0')
        return false;
    snprintf(disk, size, "nvme%dn%d", subsys, ns);
    return true;
}

/* nvme0n1p1 of a disk that has paths. The kernel does not count its I/O. */
static bool is_part_of_paths(const char *name)
{
    int subsys, ns, part;
    char disk[32], other[32];
    struct dirent *e;
    bool any = false;

    if (sscanf(name, "nvme%dn%dp%d", &subsys, &ns, &part) != 3) return false;
    snprintf(disk, sizeof(disk), "nvme%dn%d", subsys, ns);

    DIR *d = procutil_opendir("/sys/class/block");

    while (d && !any && (e = readdir(d)) != NULL)
        any = is_path(e->d_name, other, sizeof(other)) &&
              strcmp(other, disk) == 0;
    if (d) closedir(d);
    return any;
}

/* sda1 is a partition of sda, and nvme0n1p1 one of nvme0n1. */
static bool is_part_of(const char *name, const char *disk)
{
    size_t len = strlen(disk);

    if (len == 0 || strncmp(name, disk, len) != 0) return false;

    const char *end = name + len;

    if (disk[len - 1] >= '0' && disk[len - 1] <= '9' && *end++ != 'p')
        return false;
    if (*end == '\0' || end[strspn(end, "0123456789")] != '\0') return false;
    /* The names of arrays are free: md_data1 can be one of its own. */
    return strncmp(name, "md_", 3) != 0 || disk_has(name, "partition");
}

/* What the kernel shows of a disk or of a partition. */
static struct dev *add_time(struct devs *l, const diskstats_entry_t *e)
{
    struct dev *d = devs_add(l, e->name, e->io_ticks);

    if (!d) return NULL;
    d->done = e->reads_completed + e->writes_completed + e->discards_completed;
    /* time_in_queue is in whole ticks before Linux 5.7, which is 0 for a
     * short request, and later it has the flushes as well, the time of
     * which is also in that of their requests. */
    d->took = (unsigned int)(e->read_ms + e->write_ms + e->discard_ms);
    d->waits = d->own = (unsigned int)e->in_flight;
    return d;
}

/* What comes after the disk at position i of the list are its partitions.
 * Returns 1 when it leaves out requests of theirs, as Linux does before 5.11
 * and from 6.10 on. */
static int take_parts(struct devs *l, int i)
{
    struct dev *d = &l->v[i];
    unsigned int waits = 0;

    d->parts = l->n - 1 - i;
    for (int k = i + 1; k < l->n; k++) waits += l->v[k].waits;
    if (waits <= d->waits) return 0;
    d->waits = waits;
    return 1;
}

/* The disk `only`, or every whole one when it is empty, with its paths, and
 * after each its partitions. The list is empty when there is none. Returns -1
 * when the disks cannot be read, else as take_parts(). */
static int list_disks(const char *only, struct devs *l)
{
    diskstats_entry_t *e;
    int n = procutil_read_all_diskstats(&e);
    int rc = 0;

    if (n < 0) return -1;
    for (int i = 0, next; i < n; i = next) {
        const char *name = e[i].name;
        char disk[32] = "";
        int at = l->n;

        next = i + 1;
        (void)is_path(name, disk, sizeof(disk));
        if (only[0] ? strcmp(name, only) != 0 && strcmp(disk, only) != 0
                    : !is_whole(name))
            continue;

        struct dev *d = add_time(l, &e[i]);

        if (d) snprintf(d->path_to, sizeof(d->path_to), "%s", disk);
        /* The partitions of a disk come right after it. */
        while (d && next < n && is_part_of(e[next].name, name))
            d = add_time(l, &e[next++]);
        if (!d) {
            devs_free(l);
            free(e);
            return -1;
        }
        rc |= take_parts(l, at);
    }
    free(e);
    return rc;
}

/* A list of disks. As long as a request of a partition has not ended, Linux
 * from 6.10 on adds the time to its disk when somebody reads the counters of
 * the partition, which come after those of the disk: that has it when IntP
 * reads both again. */
static int read_disks(int (*list)(const char *, struct devs *),
                      const char *disk, struct devs *l)
{
    int rc = list(disk, l);

    if (rc > 0 && !detect_disk_time_late()) {
        devs_free(l);
        rc = list(disk, l);
    }
    return rc < 0 ? -1 : 0;
}

/* Whether a disk has a queue of its own, which a volume or an array has not. A
 * partition has that of its disk. */
static bool has_queue(const char *name)
{
    return disk_has(name, "mq") || disk_has(name, "../mq");
}

/* Whether `done` has a request when it starts, as before Linux 6.3 for what has
 * no queue. */
static bool counts_starts(const char *name)
{
    return disk_has(name, "") && !has_queue(name);
}

/* Whether the kernel can have a request for a disk without showing it: one that
 * waits in the I/O scheduler until others have left the disk, and one for which
 * the disk first writes its cache. Linux 6.10 shows these, and so do the
 * kernels of Red Hat that count like it. */
static bool hides_requests(void)
{
    return detect_disk_time_late() ||
           (!detect_kernel_before(5, 18) && detect_kernel_before(6, 10));
}

/* The longest timer tick, what is lost when the times of the reads and of the
 * writes are cut to whole ones, and for how long a disk is taken to be busy
 * with a request of which the kernel shows nothing, in milliseconds. */
#define TICK_MS 10.0
#define CUT_MS 2.0
#define PATIENT_MS 30000.0

/* What a disk counted since p, or NULL when it was not there, in
 * milliseconds. Returns 0 when it did not count this time: *ms is then what was
 * left of the last sample, if it has requests. Returns -1 when its count is not
 * all of this time, of which there are `all` ms: it started over, or has more
 * of it than a disk can have that is new or had no requests. */
static int counted_ms(struct dev *c, const struct dev *p, double all,
                      double *ms)
{
    static const struct dev none;
    const struct dev *b = p ? p : &none;
    unsigned long long done = c->done - b->done;
    unsigned int took = c->took - b->took;
    bool counted = c->count != b->count || done > 0, full = false;
    double grew = (double)(c->count - b->count), most = all;

    *ms = 0.0;
    /* The time of a request that lasted for longer comes at its end. */
    if (c->count < b->count || c->done < b->done || (!p && grew > all))
        return -1;

    /* Nothing counts while a request takes its time, nor when one starts
     * within the tick of the last one. But a disk of which the kernel does
     * not count anything has requests as well. */
    c->quiet = counted ? 0.0 : b->quiet + all;
    c->on = counted || (b->on && c->quiet <= (b->waits ? PATIENT_MS : TICK_MS));
    /* A time without requests: nothing is left from before, but of a tick
     * that is longer than the sample. */
    if (!counted && !c->waits && (all >= TICK_MS || detect_disk_time_late()))
        return 0;

    /* Linux 5.0 to 5.17 counts a tick when a request starts, however short
     * it is, and from 5.7 on the rest at its end, unless another one has
     * started meanwhile. */
    if (detect_disk_time_late()) {
        double ended = (double)done;

        counted = c->on;
        if (counts_starts(c->name)) {
            ended += (double)b->waits - c->waits;
            ended = ended > 0.0 ? ended : 0.0;
        }
        /* When fewer have ended than there were at the start, one of
         * them was there all the time. */
        full = c->on && b->waits > ended && b->waits <= c->waits + ended;
        /* Else a disk is busy for no longer than its requests take, the
         * time of which comes at their end. While none ends, it is busy
         * in each tick that counts, but a single one is of the next
         * sample: the request can be a short one. */
        if (!full && (ended > 0.0 || grew <= TICK_MS))
            most = took < all ? took : all;

        /* The time of one that is left is not there yet, but some
         * kernels count it when IntP reads: what counted, without a
         * tick for the start of each and one for its end, is
         * certain. */
        double began = ended + c->waits - b->waits;
        double sure = grew - TICK_MS * (began + ended);

        if (c->waits > 0 && began >= c->waits && sure > most)
            most = sure < all ? sure : all;
    } else if (!detect_disk_time_old() && !hides_requests()) {
        /* When several requests start at the same moment, the kernel
         * can take the time before them, back to the last one, for
         * busy. Here it reaches back to before the last reading, and
         * nobody knows how far. */
        if (!b->waits && grew > all + TICK_MS + 1.0) return -1;
        /* When none is left, the disk was busy for no longer than they
         * took, which is not known of a volume: it has whole ticks. */
        if (!c->waits && has_queue(c->name))
            most = took + CUT_MS < all ? took + CUT_MS : all;
    }
    /* The kernel counts whole timer ticks, and a short sample can get more
     * than it lasts: the next one gets the rest. What is more than a tick
     * is of a long request, the time of which was in the samples before.
     * A sample can last for a little less than its ticks. */
    *ms = grew + b->left;
    if (*ms > most) {
        if (grew <= all + TICK_MS + 1.0)
            c->left = *ms - most < TICK_MS ? *ms - most : TICK_MS;
        *ms = most;
    }
    if (full) *ms = all;
    return counted;
}

/* The same with the partitions of the disk at position i, of which itself
 * counted_ms() said `got` and *ms. It is busy for at least as long as each of
 * them, but from Linux 6.10 on the kernel can count less: not the time up to
 * the start of a request while the partitions have others. */
static int counted_in_parts(const struct devs *prev, struct devs *cur, int i,
                            double all, int got, double *ms)
{
    const struct dev *d = &cur->v[i], *p;
    unsigned long long done = 0;
    unsigned int waited = 0, took = 0;
    double most = 0.0, sum = 0.0;

    if (d->parts == 0) return got;
    p = devs_find(prev, d->name, i);
    for (int k = i + 1; k <= i + d->parts; k++) {
        const struct dev *b = devs_find(prev, cur->v[k].name, k);

        waited += b ? b->waits : 0;
    }

    bool hides = hides_requests(), known = p;

    for (int k = i + 1; k <= i + d->parts; k++) {
        struct dev *c = &cur->v[k];
        const struct dev *b = devs_find(prev, c->name, k);
        double one = 0.0;
        int rc = counted_ms(c, b, all, &one);

        /* At the end of a request that it did not show, the kernel
         * counts the time before the last reading as well. It can have
         * waited for those of another partition. */
        if (hides && waited && b && !b->waits) continue;
        known &= rc >= 0 && b;
        if (rc < 0) continue;
        done += b ? c->done - b->done : 0;
        took += b ? c->took - b->took : 0;
        sum += one;
        if (one > most) most = one;
        if (got == 0) got = rc;
    }
    /* Linux 4.17 to 4.20 can count for the disk the time without requests
     * that comes before one of a partition. It is busy for no longer than
     * they are, and with requests of its own. */
    if (detect_disk_time_old() && !detect_kernel_before(4, 17) && known &&
        !d->own) {
        double own = (double)(d->took - p->took) - took;

        /* Each of these can have taken up to a tick more. */
        if (detect_kernel_before(4, 19))
            own += TICK_MS * ((double)(d->done - p->done) - done);
        sum += own > 0.0 ? own : 0.0;
        if (*ms > sum) *ms = sum;
    }
    if (*ms < most) *ms = most;
    return got;
}

/* The same for a disk that is not counted itself, but on its paths. */
static int counted_on_paths(const struct devs *prev, struct devs *cur,
                            const struct dev *disk, double all, double *ms)
{
    int rc = 0;

    *ms = 0.0;
    for (int i = 0; i < cur->n; i++) {
        struct dev *c = &cur->v[i];
        double one = 0.0;

        if (strcmp(c->path_to, disk->name) != 0) continue;

        int got = counted_ms(c, devs_find(prev, c->name, i), all, &one);

        if (got < 0) return -1;
        if (got > 0) rc = 1;
        *ms += one;
    }
    return rc;
}

/* Whether the kernel leaves out the I/O of a disk and of its paths. */
static bool is_off(const struct devs *l, const struct dev *d)
{
    bool off = iostats_off(d->name);

    for (int i = 0; i < l->n && off; i++)
        if (strcmp(l->v[i].path_to, d->name) == 0)
            off = iostats_off(l->v[i].name);
    return off;
}

static enum why find_why(const struct devs *cur, const struct dev *c,
                         const struct dev *p)
{
    bool waits = c->waits > 0;

    if (p ? p->why == PART : is_part_of_paths(c->name)) return PART;
    if (strncmp(c->name, "ram", 3) == 0) return RAM;
    for (int i = 0; i < cur->n; i++)
        waits |= cur->v[i].waits > 0 && strcmp(cur->v[i].path_to, c->name) == 0;
    /* To read a file of queue/ now could take until the request ends.
     * Linux 5.15 counts the time of a request only then, and shows also
     * those that it does not count. From 5.18 on it brings the time up to
     * date when IntP reads it: of a disk that it counted before, and now
     * not, it will count the time since then at its next timer tick. */
    if (!waits) return is_off(cur, c) ? OFF : IDLE;
    if (p && (p->why == OFF || (p->why == IDLE && !detect_disk_time_late())))
        return p->why;
    return WAITS;
}

/* Say once of each disk why it is not measured. */
static void tell(struct devs *cur, enum why why)
{
    static const char *const text[REASONS] = {
        [WAITS] = "it has requests, but the kernel shows no busy time "
                  "(queue/iostats is 0, or the disk does not answer)",
        [OFF] = "the kernel does not count the I/O of a disk while its "
                "queue/iostats is 0",
        [PART] = "the kernel counts only the whole disk when it has "
                 "several paths",
        [RAM] = "the kernel does not count the I/O of a RAM disk",
    };
    int n = 0;

    for (int i = 0; i < cur->n; i++) {
        struct dev *c = &cur->v[i];

        if (c->why != why || (c->told & (1U << why)) ||
            (why == WAITS && c->silent < 2.0) ||
            disk_number(c->name, "size") == 0)
            continue;
        if (n < 4)
            fprintf(stderr, "%s%s", n ? ", " : "warning: blk cannot measure ",
                    c->name);
        c->told |= 1U << why;
        n++;
    }
    if (n > 4) fprintf(stderr, " and %d more", n - 4);
    if (n > 0) fprintf(stderr, ": %s\n", text[why]);
}

/* The first reading of the disks. */
static void disks_start(struct devs *l)
{
    for (int i = 0; i < l->n; i += 1 + l->v[i].parts)
        l->v[i].why = find_why(l, &l->v[i], NULL);
}

/* The busy time of the disks since prev, in percent. */
static int disks_sample(struct devs *prev, struct devs *cur,
                        double interval_sec, metric_sample_t *out)
{
    double all = interval_sec * 1000.0, sum = 0.0;
    int counted = 0, gone = 0, rc = 0;

    for (int i = 0; i < prev->n; i += 1 + prev->v[i].parts)
        gone += !devs_find(cur, prev->v[i].name, i);
    for (int i = 0; i < cur->n; i += 1 + cur->v[i].parts) {
        struct dev *c = &cur->v[i];
        const struct dev *p = devs_find(prev, c->name, i);
        double ms = 0.0;

        if (c->path_to[0] && devs_find(cur, c->path_to, 0)) continue;

        int got = counted_ms(c, p, all, &ms);

        got = counted_in_parts(prev, cur, i, all, got, &ms);
        if (got == 0 && ms == 0.0 && strncmp(c->name, "nvme", 4) == 0)
            got = counted_on_paths(prev, cur, c, all, &ms);
        if (got == 0) c->why = find_why(cur, c, p);
        c->on &= c->why != OFF;
        if (c->why == WAITS) c->silent = (p ? p->silent : 0.0) + interval_sec;
        c->told = p ? p->told : 0;
        /* When the flag has changed, a part of the time was not
         * counted. Some drivers count although it is 0. */
        if (p && (p->why == OFF) != (c->why == OFF) &&
            (got == 0 || c->waits || !is_off(cur, c)))
            got = -1;
        if (got < 0) rc = METRIC_REBASED;
        counted += got != 0 || c->why == IDLE;
        sum += ms;
    }
    if (gone > 0 || counted == 0) rc = METRIC_REBASED;
    for (enum why why = WAITS; why < REASONS; why++) tell(cur, why);
    devs_keep(prev, cur);
    if (rc != 0) return rc;

    double v = sum / all * 100.0;

    out->value = v > 99.0 ? 99.0 : v;
    out->status = METRIC_STATUS_OK;
    return 0;
}

static struct {
    int valid;
    char target[32]; /* "" = aggregate all whole devices */
    struct devs prev;
} ds;

static int diskstats_probe(void)
{
    diskstats_entry_t e[1];

    return procutil_read_diskstats(e, 1) >= 1 ? 0 : -1;
}

static int diskstats_init(void)
{
    const intp_target_t *t = intp_target_get();

    if (t && t->disk && t->disk[0])
        snprintf(ds.target, sizeof(ds.target), "%s", t->disk);
    else
        ds.target[0] = '\0'; /* aggregate */
    devs_free(&ds.prev);
    if (read_disks(list_disks, ds.target, &ds.prev) != 0) return -1;
    disks_start(&ds.prev);
    ds.valid = 1;
    return 0;
}

static int diskstats_read(metric_sample_t *out, double interval_sec)
{
    if (!ds.valid || interval_sec <= 0) return -1;

    struct devs cur = {0};

    if (read_disks(list_disks, ds.target, &cur) != 0) return -1;

    out->backend_id = "diskstats";
    out->note = ds.target[0] ? ds.target : "all-whole-devices";
    return disks_sample(&ds.prev, &cur, interval_sec, out);
}

static void diskstats_cleanup(void)
{
    devs_free(&ds.prev);
    ds.valid = 0;
}

/* sysfs fallback: reads /sys/block/<dev>/stat for a single device. */

static struct {
    int valid;
    char disk[64];
    struct devs prev;
} sb;

static int sysfs_disk(char *disk, size_t size)
{
    const intp_target_t *t = intp_target_get();

    if (!t || !t->disk || !t->disk[0]) return detect_default_disk(disk, size);
    snprintf(disk, size, "%s", t->disk);
    return 0;
}

static int sysfs_probe(void)
{
    char disk[64];

    return sysfs_disk(disk, sizeof(disk)) == 0 && disk_has(disk, "stat") ? 0
                                                                         : -1;
}

/* Add a disk or a partition by its file. Returns 1 when it is gone. */
static int add_stat(struct devs *l, const char *name)
{
    diskstats_entry_t e = {0};
    char path[128];

    if (detect_disk_path(path, sizeof(path), name, "stat") < 0) return -1;
    errno = 0;

    FILE *f = procutil_open(path);

    if (!f) return procutil_gone() ? 1 : -1;

    /* Four each of the reads and of the writes, how many wait, io_ticks,
     * time_in_queue, and four of the discards. */
    unsigned long v[15] = {0};
    int n = 0;

    while (n < 15 && fscanf(f, "%lu", &v[n]) == 1) n++;
    fclose(f);
    if (n < 11) return 1;
    snprintf(e.name, sizeof(e.name), "%s", name);
    e.reads_completed = v[0];
    e.read_ms = v[3];
    e.writes_completed = v[4];
    e.write_ms = v[7];
    e.in_flight = v[8];
    e.io_ticks = v[9];
    e.discards_completed = v[11];
    e.discard_ms = v[14];
    return add_time(l, &e) ? 0 : -1;
}

/* A disk with its partitions. The list is empty when it is gone. Returns as
 * list_disks(). */
static int list_sysfs_disk(const char *disk, struct devs *l)
{
    int rc = add_stat(l, disk);
    char path[128], name[64];

    if (rc != 0) return rc < 0 ? -1 : 0;

    DIR *d = detect_disk_path(path, sizeof(path), disk, "") == 0
                 ? procutil_opendir(path)
                 : NULL;
    struct dirent *e;

    /* A slash in a name is a '!' in /sys. */
    snprintf(name, sizeof(name), "%s", disk);
    for (char *p = name; (p = strchr(p, '/')) != NULL;) *p = '!';
    while (d && rc >= 0 && (e = readdir(d)) != NULL)
        if (is_part_of(e->d_name, name)) rc = add_stat(l, e->d_name);
    if (d) closedir(d);
    if (!d || rc < 0) {
        devs_free(l);
        return -1;
    }
    return take_parts(l, 0);
}

static int sysfs_init(void)
{
    devs_free(&sb.prev);
    if (sysfs_disk(sb.disk, sizeof(sb.disk)) != 0 ||
        read_disks(list_sysfs_disk, sb.disk, &sb.prev) != 0)
        return -1;
    disks_start(&sb.prev);
    sb.valid = 1;
    return 0;
}

static int sysfs_read(metric_sample_t *out, double interval_sec)
{
    if (!sb.valid || interval_sec <= 0) return -1;

    struct devs cur = {0};

    if (read_disks(list_sysfs_disk, sb.disk, &cur) != 0) return -1;

    out->backend_id = "sysfs";
    out->note = NULL;
    return disks_sample(&sb.prev, &cur, interval_sec, out);
}

static void sysfs_cleanup(void)
{
    devs_free(&sb.prev);
    sb.valid = 0;
}

static backend_t b_diskstats = {
    .backend_id  = "diskstats",
    .description = "/proc/diskstats io_ticks aggregated",
    .scope       = "system",
    .probe = diskstats_probe, .init = diskstats_init,
    .read  = diskstats_read, .cleanup = diskstats_cleanup,
};

static backend_t b_sysfs = {
    .backend_id  = "sysfs",
    .description = "/sys/block/<dev>/stat io_ticks",
    .scope       = "system",
    .probe = sysfs_probe, .init = sysfs_init,
    .read  = sysfs_read, .cleanup = sysfs_cleanup,
};

static metric_t m = {
    .metric_name = "blk",
    .backends    = { &b_cgroup, &b_diskstats, &b_sysfs },
    .n_backends  = 3,
};

metric_t *metric_blk(void) { return &m; }
