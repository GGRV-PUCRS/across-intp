/*
 * intp-hybrid.c -- IntP V2 main: argument parsing, backend selection,
 * polling loop, output formatters.
 *
 * Output formats:
 *   tsv         (default)  IntP-compatible 7-column TSV: netp nets blk mbw
 *                          llcmr llcocc cpu. A leading "#" header line
 *                          documents which backend was used per metric so
 *                          consumers can distinguish OK/DEGRADED/PROXY.
 *   json        line-delimited JSON, one record per sample.
 *   prometheus  exposition format suitable for /metrics scraping.
 *
 * Lifecycle:
 *   parse args -> detect_all -> per-metric probe+init -> main loop
 *   On SIGINT/SIGTERM the loop exits and metric_cleanup() removes any
 *   created resctrl mon_groups and closes perf fds.
 */

#include "backend.h"
#include "detect.h"
#include "intp.h"
#include "procutil.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <getopt.h>
#include <math.h>
#include <net/if.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_running = 1;

static void on_signal(int sig) { (void)sig; g_running = 0; }

/* The counters take several descriptors per CPU, or per thread of a process
 * target. The usual soft limit of 1024 is too low for a host with a few
 * hundred CPUs or a server with as many threads (D34). */
static void raise_fd_limit(void)
{
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur < rl.rlim_max) {
        rl.rlim_cur = rl.rlim_max;
        (void)setrlimit(RLIMIT_NOFILE, &rl);
    }
}

static const char *status_str(metric_status_t s)
{
    switch (s) {
    case METRIC_STATUS_OK:           return "ok";
    case METRIC_STATUS_DEGRADED:     return "degraded";
    case METRIC_STATUS_PROXY:        return "proxy";
    case METRIC_STATUS_UNAVAILABLE:  /* fall through */
    default:                         return "unavailable";
    }
}

static void usage(const char *p)
{
    fprintf(stderr,
        "Usage: %s [options]\n"
        "\n"
        "Target selection:\n"
        "  --pids PID[,PID...]     monitor specific PIDs (default: system-wide)\n"
        "  --comm NAME             monitor processes by command name\n"
        "  --cgroup PATH           monitor a cgroup v2 path\n"
        "  --target-container PATH cgroup path of a container tenant (alias of --cgroup)\n"
        "  --target-vm IFACE       VM target: host tap/vnet iface for netp; scope the\n"
        "                          other 6 metrics via --cgroup <qemu scope>\n"
        "  --tap-iface NAME        explicit host tap/vnet iface for VM netp\n"
        "\n"
        "Sampling:\n"
        "  --interval SECONDS      sampling interval (default 1.0)\n"
        "  --duration SECONDS      total run time (default infinite)\n"
        "  --output FORMAT         tsv (default), json, prometheus\n"
        "  --header                emit column header (tsv default on)\n"
        "  --no-header             suppress header\n"
        "\n"
        "Backend control:\n"
        "  --force-backend M:ID    force a backend, e.g. mbw:perf_uncore_imc\n"
        "  --disable-metric M      skip metric M entirely\n"
        "  --list-backends         print capabilities and exit\n"
        "  --portable-metrics      append the 8 portable and regime columns\n"
        "                          (schedlat psi_mem membw_est psi_io schedthr steal\n"
        "                          psp idle_preempt; idle_preempt is eBPF-only, '--'\n"
        "                          here) -- a SEPARATE benchmark; canonical 7\n"
        "                          untouched (C26)\n"
        "\n"
        "Hardware overrides:\n"
        "  --nic-speed-bps N\n"
        "  --mem-bw-max-bps N\n"
        "  --llc-size-bytes N\n"
        "  --disk-bw-max-bps N     device max bandwidth for cgroup blk (else assumed)\n"
        "  --cpu-norm MODE         cpu normalization basis for a --cgroup target:\n"
        "                          online (default: share of all online CPUs) or\n"
        "                          cgroup (share of the CPUs the cgroup may use:\n"
        "                          cpuset.cpus.effective capped by cpu.max)\n"
        "  --iface NAME            network interface (default: autodetect)\n"
        "  --disk NAME             block device (default: autodetect)\n"
        "\n"
        "  -h, --help              show this help\n",
        p);
}

/* Replace what the target options name by what it is: the processes, and the
 * names that the kernel uses. Says what does not exist and returns -1. */
static int bind_target(intp_target_t *t, const char *pids, const char *comm)
{
    static pid_t ids[INTP_MAX_PIDS + 1];            /* 1 more: too many */
    static char  iface[IF_NAMESIZE], tap[IF_NAMESIZE];
    const char  *arg;
    int n = 0, rc = 0;

    /* Which processes are in a cgroup, and what each of them does, is in the
     * /proc of this PID namespace. */
    if ((t->cgroup_path || pids || comm) && procutil_is_foreign()) {
        fprintf(stderr, "/proc is of another PID namespace; mount the one of "
                        "this one, or measure without a target\n");
        return -1;
    }
    if ((arg = t->cgroup_path) != NULL) rc = intp_target_set_cgroup(t, arg);
    if (rc == 0 && pids) {
        n = intp_parse_pid_list(pids, ids, INTP_MAX_PIDS + 1);
        if (n == 0) {
            fprintf(stderr, "bad --pids list: %s\n", pids);
            return -1;
        }
    } else if (rc == 0 && comm) {
        n = intp_find_pids_by_comm(comm, ids, INTP_MAX_PIDS + 1);
        if (n == 0) {
            fprintf(stderr, "no process has the comm name '%s'%s\n", comm,
                    strlen(comm) > 15 ? " (the kernel keeps 15 characters)" : "");
            return -1;
        }
    }
    if (n > INTP_MAX_PIDS) rc = -E2BIG;
    else if (n > 0)        rc = intp_target_set_processes(t, ids, n);
    switch (rc) {
    case 0:
        break;
    case -ENOENT:
        fprintf(stderr, "no such cgroup: %s\n", arg);
        return -1;
    case -ESRCH:
        fprintf(stderr, "no process left to measure\n");
        return -1;
    case -EACCES:
        fprintf(stderr, "/proc does not show a process of the target to this "
                        "user\n");
        return -1;
    case -E2BIG:
        fprintf(stderr, "the target has more than %d processes; put "
                        "them in a cgroup and use --cgroup\n",
                INTP_MAX_PIDS);
        return -1;
    default:
        fprintf(stderr, "cannot read the cgroup %s: %s\n", arg, strerror(-rc));
        return -1;
    }
    if (((arg = t->iface) != NULL && procutil_iface_name(arg, iface) != 0) ||
        ((arg = t->tap_iface) != NULL && procutil_iface_name(arg, tap) != 0)) {
        fprintf(stderr, "no such network interface: %s\n", arg);
        return -1;
    }
    if (t->iface)     t->iface     = iface;
    if (t->tap_iface) t->tap_iface = tap;
    if ((arg = t->disk) != NULL && !(t->disk = intp_disk_name(arg))) {
        fprintf(stderr, "no such block device: %s\n", arg);
        return -1;
    }
    return 0;
}

typedef struct {
    char metric[16];
    char backend[64];
} force_spec_t;

static int parse_force(const char *spec, force_spec_t *out)
{
    const char *colon = strchr(spec, ':');
    if (!colon) return -1;
    size_t mlen = (size_t)(colon - spec);
    if (mlen == 0 || mlen >= sizeof(out->metric)) return -1;
    memcpy(out->metric, spec, mlen);
    out->metric[mlen] = '\0';
    snprintf(out->backend, sizeof(out->backend), "%s", colon + 1);
    return 0;
}

#define MAX_CHOICES 16

/* What --force-backend and --disable-metric say. */
typedef struct {
    force_spec_t forces[MAX_CHOICES];
    char         disabled[MAX_CHOICES][16];
    int          n_forces, n_disabled;
} choices_t;

/* Probe and select a backend for each metric. */
static void choose_all(metric_t **all, int n, const choices_t *c)
{
    for (int i = 0; i < n; i++) {
        metric_t   *m      = all[i];
        const char *forced = NULL;
        int is_disabled = 0;

        for (int j = 0; j < c->n_disabled && !is_disabled; j++)
            is_disabled = strcmp(c->disabled[j], m->metric_name) == 0;
        if (is_disabled) { m->active = NULL; continue; }

        for (int j = 0; j < c->n_forces && !forced; j++)
            if (strcmp(c->forces[j].metric, m->metric_name) == 0)
                forced = c->forces[j].backend;
        if (forced && metric_force_backend(m, forced) == 0) continue;
        if (forced)
            fprintf(stderr,
                    "warning: --force-backend %s:%s failed (probe rejected)\n",
                    m->metric_name, forced);
        metric_select_backend(m);
    }
}

static const char *metric_order_names[] = {
    "netp", "nets", "blk", "mbw", "llcmr", "llcocc", "cpu"
};

/* VM-portable trailing columns (--portable-metrics, C26 / DESIGN §10), in the
 * canonical order shared with intp_portable_metrics() and v3.3. A SEPARATE
 * benchmark: the 7 canonical columns above are byte-identical with or without
 * --portable-metrics. */
static const char *portable_order_names[] = {
    "schedlat", "psi_mem", "membw_est", "psi_io", "schedthr", "steal",
    "psp", "idle_preempt"
};

static void format_value(char *buf, size_t bufsz, const metric_sample_t *s)
{
    if (s->status == METRIC_STATUS_UNAVAILABLE || isnan(s->value)) {
        snprintf(buf, bufsz, "--");
    } else {
        snprintf(buf, bufsz, "%.0f", s->value);
    }
}

static void emit_header_tsv(FILE *out, int want_portable)
{
    int n;
    metric_t **all = intp_all_metrics(&n);
    fprintf(out, "# v2 backends:");
    for (size_t i = 0; i < sizeof(metric_order_names)/sizeof(metric_order_names[0]); i++) {
        metric_t *m = NULL;
        for (int j = 0; j < n; j++)
            if (strcmp(all[j]->metric_name, metric_order_names[i]) == 0)
                m = all[j];
        const char *bid = (m && m->active) ? m->active->backend_id : "none";
        fprintf(out, " %s=%s", metric_order_names[i], bid);
    }
    if (want_portable) {
        int np;
        metric_t **port = intp_portable_metrics(&np);
        fprintf(out, " | portable:");
        for (int i = 0; i < np; i++) {
            const char *bid = port[i]->active ? port[i]->active->backend_id : "none";
            fprintf(out, " %s=%s", portable_order_names[i], bid);
        }
    }
    fprintf(out, "\n");
    /* Declare the cpu normalization basis whenever the cgroup backend is the
     * active cpu source (the only backend the basis applies to). */
    const char *cpu_bid = "none";
    for (int j = 0; j < n; j++)
        if (strcmp(all[j]->metric_name, "cpu") == 0 && all[j]->active)
            cpu_bid = all[j]->active->backend_id;
    const intp_target_t *t = intp_target_get();
    if (t && t->cgroup_path && strcmp(cpu_bid, "cgroup") == 0) {
        if (t->cpu_norm_cgroup)
            fprintf(out, "# cpu normalization: cgroup, %.2f CPUs\n",
                    procutil_cgroup_cpu_capacity(t->cgroup_path));
        else
            fprintf(out, "# cpu normalization: online, %d CPUs\n",
                    procutil_online_cpus());
    }
    if (want_portable)
        fprintf(out, "# portable metrics (C26 / DESIGN §10; SEPARATE benchmark): "
                     "schedlat psi_mem psi_io schedthr steal are %% of interval; "
                     "membw_est is MB/s; psp/idle_preempt are events/s "
                     "(scheduling-regime; idle_preempt is eBPF-only -> '--' here); "
                     "'--' = source unavailable on this host\n");
    fprintf(out, "netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu");
    if (want_portable)
        for (size_t i = 0; i < sizeof(portable_order_names)/sizeof(portable_order_names[0]); i++)
            fprintf(out, "\t%s", portable_order_names[i]);
    fprintf(out, "\n");
}

static void emit_tsv(FILE *out, metric_sample_t samples[7],
                     metric_sample_t *port, int n_port)
{
    char b[16];
    for (int i = 0; i < 7; i++) {
        format_value(b, sizeof(b), &samples[i]);
        fprintf(out, i ? "\t%s" : "%s", b);
    }
    for (int i = 0; i < n_port; i++) {
        format_value(b, sizeof(b), &port[i]);
        fprintf(out, "\t%s", b);
    }
    fprintf(out, "\n");
}

static void emit_json_obj(FILE *out, const char *name, const metric_sample_t *s)
{
    fprintf(out, ",\"%s\":{\"v\":", name);
    if (isnan(s->value)) fprintf(out, "null");
    else                 fprintf(out, "%.3f", s->value);
    fprintf(out, ",\"status\":\"%s\",\"backend\":\"%s\"",
            status_str(s->status), s->backend_id ? s->backend_id : "none");
    if (s->note) fprintf(out, ",\"note\":\"%s\"", s->note);
    fprintf(out, "}");
}

static void emit_json(FILE *out, metric_sample_t samples[7], double t_sec,
                      metric_sample_t *port, int n_port)
{
    fprintf(out, "{\"t\":%.3f", t_sec);
    for (int i = 0; i < 7; i++) emit_json_obj(out, metric_order_names[i], &samples[i]);
    for (int i = 0; i < n_port; i++) emit_json_obj(out, portable_order_names[i], &port[i]);
    fprintf(out, "}\n");
}

static void emit_prometheus(FILE *out, metric_sample_t samples[7],
                            metric_sample_t *port, int n_port)
{
    for (int i = 0; i < 7; i++) {
        if (isnan(samples[i].value)) continue;
        fprintf(out,
            "intp_v2{metric=\"%s\",backend=\"%s\",status=\"%s\"} %.3f\n",
            metric_order_names[i],
            samples[i].backend_id ? samples[i].backend_id : "none",
            status_str(samples[i].status),
            samples[i].value);
    }
    for (int i = 0; i < n_port; i++) {
        if (isnan(port[i].value)) continue;
        fprintf(out,
            "intp_v2{metric=\"%s\",backend=\"%s\",status=\"%s\"} %.3f\n",
            portable_order_names[i],
            port[i].backend_id ? port[i].backend_id : "none",
            status_str(port[i].status),
            port[i].value);
    }
}

/* Open the selected backend of each metric, and choose and open one for each
 * of the portable ones. Returns whether there is any. */
static int open_all(metric_t **all, int n, metric_t **port, int n_port)
{
    int any_ok = 0;

    for (int i = 0; i < n; i++)
        if (all[i]->active && metric_init(all[i]) == 0) any_ok = 1;
    for (int i = 0; i < n_port; i++) {
        metric_select_backend(port[i]);
        if (port[i]->active && metric_init(port[i]) == 0) any_ok = 1;
    }
    return any_ok;
}

static void close_all(metric_t **all, int n, metric_t **port, int n_port)
{
    for (int i = 0; i < n; i++)      metric_cleanup(all[i]);
    for (int i = 0; i < n_port; i++) metric_cleanup(port[i]);
}

static void timespec_add_sec(struct timespec *ts, double secs)
{
    long whole = (long)secs;
    long nsec  = (long)((secs - (double)whole) * 1.0e9);
    ts->tv_sec  += whole;
    ts->tv_nsec += nsec;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec  += ts->tv_nsec / 1000000000L;
        ts->tv_nsec %= 1000000000L;
    }
}

/* Move the wake-up time that has just passed to the next one, a whole number
 * of intervals later. Those that the profiler was held up past are left out:
 * samples taken at once to make up for them would cover a few microseconds
 * each. The next one covers half an interval at least (D35). */
static void next_wake(struct timespec *wake, const struct timespec *now,
                      double interval_sec)
{
    double late = (double)(now->tv_sec - wake->tv_sec)
                + (double)(now->tv_nsec - wake->tv_nsec) / 1.0e9;
    timespec_add_sec(wake, (floor(late / interval_sec + 0.5) + 1) * interval_sec);
}

/* A metric that was opened again, or a reading that was held up, has its
 * baseline at the end of this sample, whose readings started at `began`. Leave
 * at least half an interval until the next one: over next to no time a metric
 * reads 0 or its maximum. Readings that always take long are no reason to:
 * those of the next sample come as late (D45). */
static void leave_time(struct timespec *wake, double interval_sec, double began)
{
    static double took;                 /* what the last readings took */
    double now    = intp_now();
    double before = intp_was_reopened() ? 0.0 : took;
    double left   = (double)wake->tv_sec + (double)wake->tv_nsec / 1.0e9 - now;

    took = now - began;
    if (left <= 0.0 || left + before < interval_sec / 2)
        timespec_add_sec(wake, (floor((interval_sec / 2 - left) / interval_sec) + 1)
                               * interval_sec);
}

/* Say once when the cgroup of the target is gone. */
static void look_at_cgroup(void)
{
    static bool told;

    if (told || intp_target_cgroup() != 0) return;
    fprintf(stderr, "warning: the cgroup of the target is gone; what is measured "
                    "of it has no value until it is there again\n");
    told = true;
}

/* See which processes of the target have ended, and say when none is left. From
 * the next sample on there is nothing to measure then (D49). Another program can
 * get the ID of one that is gone, so the backends get one that no process has. */
static void look_at_target(intp_target_t *t)
{
    static int n_ended;
    bool gone = false;

    if (t->cgroup_path) {
        look_at_cgroup();
        return;
    }
    for (int i = 0; i < t->n_pids; i++)
        if (t->pids[i] != INTP_NO_PID && kill(t->pids[i], 0) != 0 &&
            errno == ESRCH) {
            t->pids[i] = INTP_NO_PID;
            gone = true;
        }
    while (n_ended < t->n_pids && procutil_process_has_ended(t->pids[n_ended]))
        n_ended++;
    if (!t->ended && t->n_pids > 0 && n_ended == t->n_pids) {
        t->ended = gone = true;
        fprintf(stderr, "warning: the target has ended; what it started is not "
                        "measured any more (--cgroup measures that, and a "
                        "service that restarts)\n");
    }
    if (gone) intp_target_set(t);
}

/* Read every metric, in the order of the output. metric_read fills UNAVAILABLE
 * ("--") for any without an active backend. */
static void read_all(metric_t **all, int n_metrics, metric_sample_t samples[7],
                     metric_t **port, int n_port, metric_sample_t *port_samples)
{
    for (int i = 0; i < 7; i++) {
        metric_t *m = NULL;
        for (int j = 0; j < n_metrics; j++)
            if (strcmp(all[j]->metric_name, metric_order_names[i]) == 0)
                m = all[j];
        metric_read(m, &samples[i]);
    }
    for (int i = 0; i < n_port; i++)
        metric_read(port[i], &port_samples[i]);
}

int main(int argc, char *argv[])
{
    intp_target_t target;
    memset(&target, 0, sizeof(target));

    double interval_sec    = 1.0;
    double duration_sec    = -1.0;        /* infinite */
    const char *out_fmt    = "tsv";
    int   want_header      = 1;
    int   list_backends    = 0;
    int   want_portable    = 0;           /* --portable-metrics (C26) */
    const char *pids       = NULL;        /* --pids and --comm */
    const char *comm       = NULL;

    choices_t choices;
    memset(&choices, 0, sizeof(choices));

    enum { OPT_PIDS = 1000, OPT_COMM, OPT_CGROUP, OPT_INTERVAL, OPT_DURATION,
           OPT_OUTPUT, OPT_HEADER, OPT_NO_HEADER, OPT_FORCE, OPT_DISABLE,
           OPT_LIST, OPT_NIC_SPEED, OPT_MEM_BW, OPT_LLC, OPT_IFACE, OPT_DISK,
           OPT_DISK_BW, OPT_TARGET_CONTAINER, OPT_TARGET_VM, OPT_TAP_IFACE,
           OPT_PORTABLE, OPT_CPU_NORM };

    static struct option long_opts[] = {
        { "pids",            required_argument, NULL, OPT_PIDS },
        { "comm",            required_argument, NULL, OPT_COMM },
        { "cgroup",          required_argument, NULL, OPT_CGROUP },
        { "target-container",required_argument, NULL, OPT_TARGET_CONTAINER },
        { "target-vm",       required_argument, NULL, OPT_TARGET_VM },
        { "tap-iface",       required_argument, NULL, OPT_TAP_IFACE },
        { "interval",        required_argument, NULL, OPT_INTERVAL },
        { "duration",        required_argument, NULL, OPT_DURATION },
        { "output",          required_argument, NULL, OPT_OUTPUT },
        { "header",          no_argument,       NULL, OPT_HEADER },
        { "no-header",       no_argument,       NULL, OPT_NO_HEADER },
        { "force-backend",   required_argument, NULL, OPT_FORCE },
        { "disable-metric",  required_argument, NULL, OPT_DISABLE },
        { "list-backends",   no_argument,       NULL, OPT_LIST },
        { "nic-speed-bps",   required_argument, NULL, OPT_NIC_SPEED },
        { "mem-bw-max-bps",  required_argument, NULL, OPT_MEM_BW },
        { "llc-size-bytes",  required_argument, NULL, OPT_LLC },
        { "iface",           required_argument, NULL, OPT_IFACE },
        { "disk",            required_argument, NULL, OPT_DISK },
        { "disk-bw-max-bps", required_argument, NULL, OPT_DISK_BW },
        { "portable-metrics",no_argument,       NULL, OPT_PORTABLE },
        { "cpu-norm",        required_argument, NULL, OPT_CPU_NORM },
        { "help",            no_argument,       NULL, 'h' },
        { 0, 0, 0, 0 }
    };

    int c;
    while ((c = getopt_long(argc, argv, "h", long_opts, NULL)) != -1) {
        switch (c) {
        case OPT_PIDS:   pids = optarg; comm = NULL;  break;
        case OPT_COMM:   comm = optarg; pids = NULL;  break;
        case OPT_CGROUP: target.cgroup_path = optarg; break;
        case OPT_TARGET_CONTAINER:
            /* Alias of --cgroup with an explicit container targeting hint. */
            target.cgroup_path = optarg;
            target.kind = INTP_TARGET_CONTAINER;
            break;
        case OPT_TARGET_VM:
            /* VM netp comes from the host-side tap iface; the other 6 metrics
             * are scoped by a separate --cgroup <qemu scope> passed alongside. */
            target.tap_iface = optarg;
            target.kind = INTP_TARGET_VM;
            break;
        case OPT_TAP_IFACE:
            target.tap_iface = optarg;
            break;
        case OPT_INTERVAL: interval_sec = atof(optarg); break;
        case OPT_DURATION: duration_sec = atof(optarg); break;
        case OPT_OUTPUT:   out_fmt      = optarg;       break;
        case OPT_HEADER:    want_header = 1; break;
        case OPT_NO_HEADER: want_header = 0; break;
        case OPT_FORCE:
            if (choices.n_forces < MAX_CHOICES &&
                parse_force(optarg, &choices.forces[choices.n_forces]) == 0) {
                choices.n_forces++;
            } else {
                fprintf(stderr, "bad --force-backend spec: %s\n", optarg);
                return 1;
            }
            break;
        case OPT_DISABLE:
            if (choices.n_disabled < MAX_CHOICES)
                snprintf(choices.disabled[choices.n_disabled++],
                         sizeof(choices.disabled[0]), "%s", optarg);
            break;
        case OPT_LIST:        list_backends = 1; break;
        case OPT_PORTABLE:    want_portable = 1; break;
        case OPT_NIC_SPEED:   target.nic_speed_bps_override  = atol(optarg); break;
        case OPT_MEM_BW:      target.mem_bw_max_bps_override = atol(optarg); break;
        case OPT_LLC:         target.llc_size_bytes_override = atol(optarg); break;
        case OPT_IFACE:       target.iface = optarg; break;
        case OPT_DISK:        target.disk  = optarg; break;
        case OPT_DISK_BW:     target.disk_bw_max_bps_override = atol(optarg); break;
        case OPT_CPU_NORM:
            if (strcmp(optarg, "cgroup") == 0)      target.cpu_norm_cgroup = 1;
            else if (strcmp(optarg, "online") == 0) target.cpu_norm_cgroup = 0;
            else {
                fprintf(stderr, "--cpu-norm: expected 'online' or 'cgroup', got '%s'\n", optarg);
                return 1;
            }
            break;
        case 'h':
        default:
            usage(argv[0]);
            return c == 'h' ? 0 : 1;
        }
    }

    if (interval_sec <= 0.0) {
        fprintf(stderr, "interval must be > 0\n");
        return 1;
    }
    if (target.cpu_norm_cgroup && !target.cgroup_path)
        fprintf(stderr, "warning: --cpu-norm cgroup needs a --cgroup target; "
                        "using online CPUs\n");

    if (bind_target(&target, pids, comm) != 0) return 1;
    intp_target_set(&target);
    ino_t cgroup = intp_target_cgroup();
    setvbuf(stdout, NULL, _IOLBF, 0);

    system_capabilities_t caps;
    detect_all(&caps);

    int n_metrics;
    metric_t **all = intp_all_metrics(&n_metrics);
    choose_all(all, n_metrics, &choices);

    if (list_backends) {
        print_capabilities(&caps, "V2.1 (" INTP_VERSION ")", stdout);
        printf("\n# selected backends:\n");
        for (int i = 0; i < n_metrics; i++) {
            metric_t *m = all[i];
            const char *bid = m->active ? m->active->backend_id : "none";
            const char *desc = m->active ? m->active->description : "no backend probed successfully";
            printf("  %-7s %-22s %s\n", m->metric_name, bid, desc);
        }
        printf("\n# backend candidates (ordered by priority):\n");
        for (int i = 0; i < n_metrics; i++) {
            metric_t *m = all[i];
            printf("%s:\n", m->metric_name);
            for (int j = 0; j < m->n_backends; j++) {
                backend_t *b = m->backends[j];
                if (!b) continue;
                const char *mark = (m->active == b) ? "*" : " ";
                printf("  %s %-22s %s\n",
                       mark, b->backend_id,
                       b->description ? b->description : "");
            }
        }
        return 0;
    }

    /* The 8 portable and regime metrics (--portable-metrics, C26) are a SEPARATE
     * list from the canonical 7, so the fingerprint path is unchanged when the
     * flag is off. A metric that probes/inits to nothing reads "--". */
    int n_port = 0;
    metric_t **port = want_portable ? intp_portable_metrics(&n_port) : NULL;

    raise_fd_limit();
    int any_ok = open_all(all, n_metrics, port, n_port);

    /* To open the counters takes a while, and a service may restart just then.
     * What was opened is of the old cgroup, or was chosen while there was none,
     * for the whole host: start over with the new one. Not without end: one that
     * cannot start may be restarted all the time (D45). */
    for (int i = 0; target.cgroup_path && intp_target_cgroup() != cgroup; i++) {
        close_all(all, n_metrics, port, n_port);
        if (i == 4 || intp_target_set_cgroup(&target, target.cgroup_path) != 0) {
            fprintf(stderr, "the cgroup went away while its counters were "
                            "opened: %s\n", target.cgroup_path);
            return 1;
        }
        intp_target_set(&target);
        cgroup = intp_target_cgroup();
        choose_all(all, n_metrics, &choices);
        any_ok = open_all(all, n_metrics, port, n_port);
    }
    if (!any_ok) {
        fprintf(stderr, "no metric backend could be initialized\n");
        return 1;
    }

    signal(SIGINT,  on_signal);
    signal(SIGTERM, on_signal);

    int is_tsv  = strcmp(out_fmt, "tsv") == 0;
    int is_json = strcmp(out_fmt, "json") == 0;
    int is_prom = strcmp(out_fmt, "prometheus") == 0;
    if (!is_tsv && !is_json && !is_prom) {
        fprintf(stderr, "unknown --output format: %s\n", out_fmt);
        return 1;
    }
    if (is_tsv && want_header) emit_header_tsv(stdout, want_portable);

    intp_print_caveats(stderr, all, n_metrics, port, n_port);

    metric_sample_t samples[7];
    metric_sample_t port_samples[INTP_N_PORTABLE];
    struct timespec start, wake;

    /* Start the first interval now, for every metric at once. A backend takes
     * its baseline when it starts, but opening the counters of a process with
     * many threads takes a while: the first sample covered more than an
     * interval, and read high (D34). The values read here are discarded. The
     * readings can take a while themselves, so the interval starts after them. */
    read_all(all, n_metrics, samples, port, n_port, port_samples);
    look_at_target(&target);
    clock_gettime(CLOCK_MONOTONIC, &start);
    wake = start;
    timespec_add_sec(&wake, interval_sec);

    while (g_running) {
        if (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &wake, NULL) != 0) {
            if (!g_running) break;
        }

        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        next_wake(&wake, &now, interval_sec);
        double t = (double)(now.tv_sec - start.tv_sec)
                 + (double)(now.tv_nsec - start.tv_nsec) / 1.0e9;

        double began = intp_now();
        read_all(all, n_metrics, samples, port, n_port, port_samples);
        look_at_target(&target);
        leave_time(&wake, interval_sec, began);

        if (is_tsv)  emit_tsv(stdout, samples, port_samples, n_port);
        if (is_json) emit_json(stdout, samples, t, port_samples, n_port);
        if (is_prom) emit_prometheus(stdout, samples, port_samples, n_port);

        if (duration_sec > 0 && t >= duration_sec) break;
    }

    close_all(all, n_metrics, port, n_port);
    return 0;
}
