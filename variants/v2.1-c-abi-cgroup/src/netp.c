/*
 * netp.c -- network physical utilization.
 *
 *   netp_tap     /proc/net/dev of the host tap (VM netp via --target-vm)
 *   netp_cgroup  per-container netns /proc/<pid>/net/dev (host NIC normalized)
 *   netp_procfs  /proc/net/dev (preferred)
 *   netp_sysfs   /sys/class/net/<iface>/statistics/{rx,tx}_bytes (same data)
 *
 * Through v0.2.8 netp_sysfs came before netp_procfs. nsenter -n leaves the old
 * network namespace in /sys, where another interface may have the same name;
 * /proc/net/dev is always that of the reader (D45).
 *
 * Default is multi-interface aggregation: sum tx_bytes+rx_bytes across all
 * non-loopback interfaces. Matches v3's eBPF semantics (which excludes `lo`
 * to avoid double-counting xmit+recv on the same packet) and unblocks the
 * veth-routed workload setup, where traffic flows through `intp-veth-h`
 * rather than the physical NIC. `--iface NAME` pins a single interface
 * (legacy behavior); useful when you want to isolate a specific device.
 *
 * Normalization: (rx+tx)/interval / nic_speed_bps * 100. NIC speed unknown
 * (link down or virtual iface) -> assume 1Gbps and mark DEGRADED.
 *
 * The difference is taken interface by interface (D34). It used to be taken
 * over the sum, so an interface that went away, such as the veth of a
 * container that stopped, wrapped the subtraction and netp read 99 for one
 * sample.
 */

#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "backend.h"
#include "detect.h"
#include "procutil.h"
#include "netp.h"

#define DEFAULT_BPS (1000000000L / 8)

static int iface_skip(const char *name)
{
    return name[0] == '.' || strcmp(name, "lo") == 0;
}

/* What this process leaves out for lack of descriptors or memory would
 * read as less traffic. */
static int out_of_resources(void)
{
    return errno == EMFILE || errno == ENFILE || errno == ENOMEM;
}

int netp_ifaces_add(struct netp_ifaces *l, ino_t netns, unsigned int index,
                    const char *name, unsigned long long count)
{
    if (l->n == l->cap) {
        int cap = l->cap ? 2 * l->cap : 16;
        struct netp_iface *v = realloc(l->v, (size_t)cap * sizeof(*v));

        if (!v) return -1;
        l->v = v;
        l->cap = cap;
    }
    l->v[l->n].netns = netns;
    l->v[l->n].index = index;
    snprintf(l->v[l->n].name, sizeof(l->v[l->n].name), "%s", name);
    l->v[l->n++].count = count;
    return 0;
}

void netp_ifaces_free(struct netp_ifaces *l)
{
    free(l->v);
    memset(l, 0, sizeof(*l));
}

/* An interface can be renamed, and its name can pass to another one. */
static int same_iface(const struct netp_iface *a, const struct netp_iface *b)
{
    if (a->netns != b->netns) return 0;
    if (a->index && b->index) return a->index == b->index;
    return strcmp(a->name, b->name) == 0;
}

long long netp_ifaces_advance(struct netp_ifaces *prev, struct netp_ifaces *cur)
{
    long long d = cur->n > 0 ? -1 : 0;

    for (int i = 0; i < cur->n; i++) {
        const struct netp_iface *c = &cur->v[i];

        /* The order seldom changes: try the same position first. */
        for (int k = 0; k < prev->n; k++) {
            const struct netp_iface *p = &prev->v[(i + k) % prev->n];

            if (!same_iface(p, c)) continue;
            /* The count is lower while the kernel removes a veth,
             * and in a new namespace that got the number of an
             * old one. */
            if (c->count >= p->count)
                d = (d > 0 ? d : 0) + (long long)(c->count - p->count);
            break;
        }
    }
    netp_ifaces_free(prev);
    *prev = *cur;
    memset(cur, 0, sizeof(*cur));
    return d;
}

double netp_link_share(struct netp_ifaces *prev, struct netp_ifaces *cur,
                       long speed_bps)
{
    double sec = cur->at - prev->at;
    long long d = netp_ifaces_advance(prev, cur);

    if (d < 0 || sec <= 0) return -1;

    double v = (double)d / sec / (double)speed_bps * 100.0;

    return v > 99.0 ? 99.0 : v;
}

/* Append the interfaces of a /proc/<pid>/net/dev: `only`, or every one but
 * lo when it is empty. Returns -1 with errno set when the file cannot be
 * read. */
static int netdev_ifaces(const char *path, ino_t netns, const char *only,
                         struct netp_ifaces *l)
{
    netdev_entry_t *e;
    int n = procutil_read_all_netdev(path, &e);

    for (int i = 0; i < n; i++) {
        if (only && only[0] ? strcmp(e[i].iface, only) != 0
                            : iface_skip(e[i].iface))
            continue;
        /* The file has no index. The name gives it in our own
         * namespace only. */
        if (netp_ifaces_add(l, netns, netns ? 0 : if_nametoindex(e[i].iface),
                            e[i].iface, e[i].rx_bytes + e[i].tx_bytes) != 0) {
            errno = ENOMEM;
            n = -1;
            break;
        }
    }

    int err = errno;

    free(e);
    errno = err;
    return n < 0 ? -1 : 0;
}

long netp_resolve_speed(const char *iface, int *assumed_out)
{
    int dummy = 0;
    int *assumed = assumed_out ? assumed_out : &dummy;
    const intp_target_t *t = intp_target_get();

    if (t && t->nic_speed_bps_override > 0) {
        *assumed = 0;
        return t->nic_speed_bps_override;
    }

    long bps = detect_nic_speed_bps(iface);

    if (bps <= 0) {
        *assumed = 1;
        return DEFAULT_BPS;
    }
    *assumed = 0;
    return bps;
}

/* The interface whose speed traffic is a share of: --iface, or the one of
 * the default route. */
static const char *host_iface(const intp_target_t *t)
{
    return t && t->iface && t->iface[0] ? t->iface : detect_default_iface();
}

/* With --target-vm netp is the traffic of the tap. When that cannot be read,
 * the backends that would count the host instead must not serve it. */
static int vm_target(void)
{
    const intp_target_t *t = intp_target_get();

    return t && t->tap_iface && t->tap_iface[0];
}

/* netp_link_share() for the interfaces of the host, where an empty list has
 * no value. Its base goes too: an interface that is away, as in a container,
 * can come back with what it carried there. */
static double host_link_share(struct netp_ifaces *prev, struct netp_ifaces *cur,
                              long speed_bps)
{
    int n = cur->n;
    double v = netp_link_share(prev, cur, speed_bps);

    return n > 0 ? v : -1;
}

/* ---- sysfs fallback (multi-iface aware) --------------------------------- */

static struct {
    int valid;
    char iface_override[64]; /* empty = aggregate non-lo */
    long nic_speed_bps;
    int assumed_speed;
    struct netp_ifaces prev;
} sf;

/* Append one interface from /sys/class/net. Returns -1 with errno set when
 * it does not exist or cannot be read. */
static int sysfs_iface(const char *name, struct netp_ifaces *l)
{
    static const char *const file[] = {"ifindex", "statistics/tx_bytes",
                                       "statistics/rx_bytes"};
    unsigned long long v[3] = {0};

    for (int i = 0; i < 3; i++) {
        char p[128];

        snprintf(p, sizeof(p), "/sys/class/net/%.31s/%s", name, file[i]);

        FILE *f = procutil_open(p);

        if (!f) return -1;

        int ok = fscanf(f, "%llu", &v[i]) == 1;

        fclose(f);
        if (!ok) {
            errno = ENODEV; /* removed while it was open */
            return -1;
        }
    }
    /* Not that of another network namespace (nsenter -n). */
    errno = ENODEV;
    if (if_nametoindex(name) != v[0]) return -1;
    return netp_ifaces_add(l, 0, (unsigned int)v[0], name, v[1] + v[2]);
}

/* The interfaces to count: `only`, or every one but lo when it is empty.
 * The list is empty when there is none. Returns -1 when it would be
 * partial. */
static int sysfs_ifaces(const char *only, struct netp_ifaces *l)
{
    l->at = intp_now();
    if (only && only[0])
        return sysfs_iface(only, l) != 0 && out_of_resources() ? -1 : 0;

    DIR *d = procutil_opendir("/sys/class/net/");

    if (!d) return -1;

    struct dirent *e;
    int rc = 0;

    while (rc == 0 && (e = readdir(d)) != NULL) {
        /* Any other error: the interface went away after readdir(),
         * or the entry is not one (bonding_masters). */
        if (!iface_skip(e->d_name) && sysfs_iface(e->d_name, l) != 0 &&
            out_of_resources())
            rc = -1;
    }
    closedir(d);
    if (rc != 0) netp_ifaces_free(l);
    return rc;
}

/* A backend cannot start with an empty list. */
static int no_iface(const struct netp_ifaces *l)
{
    errno = ENODEV;
    return l->n == 0;
}

static int sysfs_probe(void)
{
    DIR *d = vm_target() ? NULL : procutil_opendir("/sys/class/net/");

    if (!d) return -1;
    closedir(d);
    return 0;
}

static int sysfs_init(void)
{
    const intp_target_t *t = intp_target_get();
    const char *override = (t && t->iface && t->iface[0]) ? t->iface : "";

    snprintf(sf.iface_override, sizeof(sf.iface_override), "%s", override);

    /* Speed denominator: use the explicit interface if pinned, otherwise
     * the host's default-iface speed (matches v3's caps->nic_speed_bps). */
    sf.nic_speed_bps = netp_resolve_speed(host_iface(t), &sf.assumed_speed);

    netp_ifaces_free(&sf.prev);
    if (sysfs_ifaces(sf.iface_override, &sf.prev) != 0 || no_iface(&sf.prev))
        return -1;
    sf.valid = 1;
    return 0;
}

static int sysfs_read(metric_sample_t *out, double interval_sec)
{
    if (!sf.valid || interval_sec <= 0) return -1;

    struct netp_ifaces cur = {0};

    if (sysfs_ifaces(sf.iface_override, &cur) != 0) return -1;

    double v = host_link_share(&sf.prev, &cur, sf.nic_speed_bps);

    if (v < 0) return -1;

    out->value = v;
    out->backend_id = "sysfs";
    if (sf.assumed_speed) {
        out->status = METRIC_STATUS_DEGRADED;
        out->note = "assumed_1gbps";
    } else {
        out->status = METRIC_STATUS_OK;
        out->note = sf.iface_override[0] ? NULL : "aggregate_non_lo";
    }
    return 0;
}

static void sysfs_cleanup(void)
{
    netp_ifaces_free(&sf.prev);
    sf.valid = 0;
}

/* ---- procfs backend (multi-iface aware) --------------------------------- */

static struct {
    int valid;
    char iface_override[64];
    long nic_speed_bps;
    int assumed_speed;
    struct netp_ifaces prev;
} pf;

static int procfs_ifaces(const char *only, struct netp_ifaces *l)
{
    l->at = intp_now();
    if (netdev_ifaces("/proc/net/dev", 0, only, l) == 0) return 0;
    netp_ifaces_free(l);
    return -1;
}

static int procfs_probe(void)
{
    FILE *f = vm_target() ? NULL : procutil_open("/proc/net/dev");

    if (!f) return -1;
    fclose(f);
    return 0;
}

static int procfs_init(void)
{
    const intp_target_t *t = intp_target_get();
    const char *override = (t && t->iface && t->iface[0]) ? t->iface : "";

    snprintf(pf.iface_override, sizeof(pf.iface_override), "%s", override);

    pf.nic_speed_bps = netp_resolve_speed(host_iface(t), &pf.assumed_speed);

    netp_ifaces_free(&pf.prev);
    if (procfs_ifaces(pf.iface_override, &pf.prev) != 0 || no_iface(&pf.prev))
        return -1;
    pf.valid = 1;
    return 0;
}

static int procfs_read(metric_sample_t *out, double interval_sec)
{
    if (!pf.valid || interval_sec <= 0) return -1;

    struct netp_ifaces cur = {0};

    if (procfs_ifaces(pf.iface_override, &cur) != 0) return -1;

    double v = host_link_share(&pf.prev, &cur, pf.nic_speed_bps);

    if (v < 0) return -1;

    out->value = v;
    out->backend_id = "procfs";
    if (pf.assumed_speed) {
        out->status = METRIC_STATUS_DEGRADED;
        out->note = "assumed_1gbps";
    } else {
        out->status = METRIC_STATUS_OK;
        out->note = pf.iface_override[0] ? NULL : "aggregate_non_lo";
    }
    return 0;
}

static void procfs_cleanup(void)
{
    netp_ifaces_free(&pf.prev);
    pf.valid = 0;
}

/* ---- cgroup/netns backend (per-container netp) --------------------------- *
 *
 * A container has its own network namespace, so the host-side profiler can
 * read the container's interface counters through /proc/<pid>/net/dev (the
 * netns of <pid>) for any pid in the target cgroup -- the netns path the
 * design intends. Bytes are normalized by the HOST physical NIC speed, i.e.
 * "this container's share of the physical link", which is the
 * interference-relevant quantity under consolidation. Falls back to the
 * system-wide backends when the target shares the profiler's netns
 * (--net=host containers, bare colocated processes): per-process netp inside a
 * shared netns needs eBPF socket-cgroup attribution (v3.3). */
static struct {
    int valid;
    long nic_speed_bps;
    int assumed_speed;
    struct netp_ifaces prev;
} cg;

/* The network namespace of a process, as the inode of its net/dev file.
 * Unlike /proc/<pid>/ns/net, any user can read it: with that link, a
 * process of another user looked as if it shared our namespace and got the
 * traffic of the host. Returns 0 when the process is gone. */
static ino_t netns_of(const char *pid)
{
    char p[64];
    struct stat sb;

    snprintf(p, sizeof(p), "/proc/%s/net/dev", pid);
    return stat(p, &sb) == 0 ? sb.st_ino : 0;
}

/* The interfaces of every network namespace of the target, looked up at each
 * reading: a process may end while others go on in its namespace, and a
 * container that restarts gets a new one. A namespace may hold nothing but
 * lo; its traffic is then 0. Returns -1 when no process is left, when one
 * shares our namespace (its traffic cannot be told from the host's), or when
 * the list would be partial. */
static int cgroup_ifaces(struct netp_ifaces *l)
{
    const intp_target_t *t = intp_target_get();
    int n_pids = t->n_pids, n = 0;
    pid_t *members = NULL;

    l->at = intp_now();
    if (t->cgroup_path)
        n_pids = procutil_read_all_cgroup_procs(t->cgroup_path, &members);

    const pid_t *pids = t->cgroup_path ? members : t->pids;
    ino_t self = netns_of("self");
    ino_t *seen = n_pids > 0 ? calloc((size_t)n_pids, sizeof(*seen)) : NULL;
    int rc = self && seen ? 0 : -1;

    for (int i = 0; rc == 0 && i < n_pids; i++) {
        char pid[16], path[64];
        int k = 0;

        snprintf(pid, sizeof(pid), "%d", (int)pids[i]);
        snprintf(path, sizeof(path), "/proc/%s/net/dev", pid);

        ino_t ns = netns_of(pid);

        while (k < n && seen[k] != ns) k++;
        if (k < n) continue; /* its namespace is in the list */
        if (ns == self || (!ns && procutil_is_hidden(pids[i])))
            rc = -1;
        else if (ns && netdev_ifaces(path, ns, NULL, l) == 0)
            seen[n++] = ns;
        else if (ns && out_of_resources())
            rc = -1;
        /* Else it ended, and the next process of its namespace is
         * tried. */
    }
    free(seen);
    free(members);
    if (rc != 0 || n == 0) {
        netp_ifaces_free(l);
        return -1;
    }
    return 0;
}

static int cgroup_probe(void)
{
    const intp_target_t *t = intp_target_get();
    struct netp_ifaces l = {0};

    if (!t || t->n_pids <= 0 || vm_target())
        return -1; /* needs a pid (seeded from --cgroup) */

    int rc = cgroup_ifaces(&l);

    netp_ifaces_free(&l);
    return rc; /* shared netns -> system-wide backends */
}

static void cgroup_cleanup(void)
{
    netp_ifaces_free(&cg.prev);
    memset(&cg, 0, sizeof(cg));
}

static int cgroup_init(void)
{
    const intp_target_t *t = intp_target_get();

    if (!t || t->n_pids <= 0) return -1;
    cgroup_cleanup();
    if (cgroup_ifaces(&cg.prev) != 0) return -1;
    /* Normalize by the HOST physical NIC (the shared resource), not the
     * container's veth -- a veth has no meaningful line rate. */
    cg.nic_speed_bps = netp_resolve_speed(host_iface(t), &cg.assumed_speed);
    cg.valid = 1;
    return 0;
}

static int cgroup_read(metric_sample_t *out, double interval_sec)
{
    if (!cg.valid || interval_sec <= 0) return -1;

    struct netp_ifaces cur = {0};

    if (cgroup_ifaces(&cur) != 0) return -1;

    double v = netp_link_share(&cg.prev, &cur, cg.nic_speed_bps);

    if (v < 0) return -1;

    out->value = v;
    out->backend_id = "cgroup";
    out->status = cg.assumed_speed ? METRIC_STATUS_DEGRADED : METRIC_STATUS_OK;
    out->note = cg.assumed_speed ? "assumed_1gbps" : "netns_per_cgroup";
    return 0;
}

/* ---- tap backend (VM netp via host-side tap/vnet iface) ----------------- *
 *
 * A VM's traffic crosses a host tap/vnet iface rather than a cgroup or netns
 * the host can introspect, so per-VM netp is read from the line of
 * /proc/net/dev of the tap named by --target-vm/--tap-iface.
 * Bytes are normalized by the HOST physical NIC speed -- "this VM's share of
 * the physical link", the interference-relevant quantity, matching the cgroup
 * backend's semantics. The tap must be passed explicitly (the bench harness
 * sets it); there is no autodetect, so this backend only binds in VM mode.
 * (The full tc/XDP-on-tap path is the v3.3 deliverable; this is the v2.1
 * stable-ABI stand-in -- see docs/DECISIONS-container.md C1.) */
static struct {
    int valid;
    char tap[64];
    long nic_speed_bps;
    int assumed_speed;
    struct netp_ifaces prev;
} tp;

double netp_tap_share(const char *tap, struct netp_ifaces *prev, long speed_bps)
{
    struct netp_ifaces cur = {0};

    if (procfs_ifaces(tap, &cur) != 0) return -1;
    return host_link_share(prev, &cur, speed_bps);
}

static int tap_probe(void)
{
    const intp_target_t *t = intp_target_get();
    struct netp_ifaces l = {0};

    if (!vm_target() || procfs_ifaces(t->tap_iface, &l) != 0)
        return -1; /* VM mode only */

    int n = l.n;

    netp_ifaces_free(&l);
    return n > 0 ? 0 : -1;
}

static int tap_init(void)
{
    const intp_target_t *t = intp_target_get();

    if (!t || !t->tap_iface || !t->tap_iface[0]) return -1;
    snprintf(tp.tap, sizeof(tp.tap), "%s", t->tap_iface);
    /* Normalize by the host physical NIC (the shared resource), not the
     * tap. */
    tp.nic_speed_bps = netp_resolve_speed(host_iface(t), &tp.assumed_speed);
    netp_ifaces_free(&tp.prev);
    if (procfs_ifaces(tp.tap, &tp.prev) != 0 || no_iface(&tp.prev)) return -1;
    tp.valid = 1;
    return 0;
}

static int tap_read(metric_sample_t *out, double interval_sec)
{
    if (!tp.valid || interval_sec <= 0) return -1;

    double v = netp_tap_share(tp.tap, &tp.prev, tp.nic_speed_bps);

    if (v < 0) return -1;

    out->value = v;
    out->backend_id = "tap";
    out->status = tp.assumed_speed ? METRIC_STATUS_DEGRADED : METRIC_STATUS_OK;
    out->note = tp.assumed_speed ? "assumed_1gbps" : "vm_tap";
    return 0;
}

static void tap_cleanup(void)
{
    netp_ifaces_free(&tp.prev);
    tp.valid = 0;
}

static backend_t netp_tap_backend = {
    .backend_id  = "tap",
    .description = "VM netp via the host tap/vnet in /proc/net/dev (host "
                   "NIC-speed normalized)",
    .scope       = "vm",
    .probe = tap_probe, .init = tap_init,
    .read  = tap_read, .cleanup = tap_cleanup,
};

static backend_t netp_cgroup_backend = {
    .backend_id  = "cgroup",
    .note        = "of all processes in the network namespace of the target",
    .description = "per-container netns /proc/<pid>/net/dev (host "
                   "NIC-speed normalized)",
    .probe = cgroup_probe, .init = cgroup_init,
    .read  = cgroup_read, .cleanup = cgroup_cleanup,
};

static backend_t netp_sysfs_backend = {
    .backend_id  = "sysfs",
    .description = "/sys/class/net/<iface>/statistics/{rx,tx}_bytes",
    .scope       = "system",
    .probe = sysfs_probe, .init = sysfs_init,
    .read  = sysfs_read, .cleanup = sysfs_cleanup,
};

static backend_t netp_procfs_backend = {
    .backend_id  = "procfs",
    .description = "/proc/net/dev",
    .scope       = "system",
    .probe = procfs_probe, .init = procfs_init,
    .read  = procfs_read, .cleanup = procfs_cleanup,
};

static metric_t m = {
    .metric_name = "netp",
    .backends    = { &netp_tap_backend, &netp_cgroup_backend, &netp_procfs_backend, &netp_sysfs_backend },
    .n_backends  = 4,
};

metric_t *metric_netp(void) { return &m; }
