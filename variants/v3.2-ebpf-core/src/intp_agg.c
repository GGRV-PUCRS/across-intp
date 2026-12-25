/*
 * intp_agg.c -- userspace main for IntP V3.2.
 *
 * V3.2 has no per-event records. The kernel side accumulates everything
 * into per-CPU and per-PID counter maps; the main loop here is just
 * "sleep --interval, read maps, compute deltas, emit one TSV row." No
 * ring_buffer__poll, no event handler dispatch, no consumer-wakeup loop.
 * That structural change is what is supposed to eliminate the
 * 194-416x context-switch amplification V3 incurs (paper §V-B).
 *
 * The target is a set of processes, and what they start from then on (D34,
 * D35): those of --pids with what they had started before, or those that the
 * cgroup of --cgroup has at the start. Every metric that is of the target is of
 * these (D45). blk and cpu come from the BPF programs (programs.c), llcmr and
 * membw_est from perf counters that count every event, and mbw and llcocc from
 * resctrl, as in V2 (common/hardware.c). netp, nets and the PSI columns are of
 * the whole host.
 *
 * Output format mirrors V3 (TSV column order netp/nets/blk/mbw/llcmr/
 * llcocc/cpu) so downstream consumers (IADA) need no changes, with the
 * trailing mbw_raw_mbps column.
 */

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "count.h"
#include "detect.h"
#include "hardware.h"
#include "intp_agg_args.h"
#include "notes.h"
#include "procutil.h"
#include "programs.h"
#include "sample.h"
#include "stall.h"
#include "target.h"

#define VERSION "V3.2"

static volatile sig_atomic_t g_running = 1;
static void on_signal(int sig) { (void)sig; g_running = 0; }

/* ------------------------------------------------------------------ output */

static void emit_tsv_header(FILE *out,
                            const system_capabilities_t *caps,
                            int no_perf, int no_resctrl,
                            int no_raw_mbw, int clip_mbw, int portable)
{
    fprintf(out,
        "# v3.2 eBPF-COREregate -- netp:tracepoint nets:softirq blk:tracepoint"
        " cpu:sched_stat_runtime llcmr:%s mbw:%s llcocc:%s\n",
        no_perf     ? "off" : "perf_event",
        no_resctrl  ? "off" : "resctrl",
        no_resctrl  ? "off" : "resctrl");
    fprintf(out, "# kernel %d.%d env=%s\n",
            caps->kernel_major, caps->kernel_minor,
            caps->env == ENV_CONTAINER ? "container" :
            caps->env == ENV_VM        ? "vm" : "bare-metal");
    fprintf(out, "# mbw_pct = (mbm_total_bytes_delta / interval) / "
                 "mem_bw_max_bps * 100  (clip_mbw=%s)\n",
            clip_mbw ? "on (legacy V3 cap-at-99)" : "off (raw, may exceed 100)");
    if (!no_raw_mbw)
        fprintf(out, "# mbw_raw_mbps = (mbm_total_bytes_delta / interval) "
                     "/ 1e6  (diagnostic, see docs/V3-OVERHEAD-FINDINGS.md §3)\n");
    if (portable)
        fprintf(out, "# portable trailing columns (--portable-metrics, C26 / "
                     "DESIGN §10; SEPARATE benchmark, canonical 7 untouched, "
                     "SYSTEM-WIDE): schedlat (/proc/pressure/cpu some %%, PSI not "
                     "cored), psi_mem (memory.pressure some %%), membw_est (MB/s = "
                     "LLC misses*64B/interval, of the target), psi_io (io.pressure "
                     "some %%), schedthr ('--', no system CFS-throttle), steal "
                     "(/proc/stat field 8 %%) -- '--' where the source is "
                     "unavailable\n");
    fprintf(out, "netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu");
    if (!no_raw_mbw)
        fprintf(out, "\tmbw_raw_mbps");
    if (portable)
        fprintf(out, "\tschedlat\tpsi_mem\tmembw_est\tpsi_io\tschedthr\tsteal");
    fprintf(out, "\n");
    fflush(out);
}

/* Portable cell: "--" for NaN (source unavailable), else rounded. _pct for the
 * 0-100 %-metrics; _rate for membw_est (MB/s, not a percent). */
static void pcell_pct(char *buf, size_t n, double v)
{
    if (isnan(v)) snprintf(buf, n, "--");
    else          snprintf(buf, n, "%d", (int)(v + 0.5));
}
static void pcell_rate(char *buf, size_t n, double v)
{
    if (isnan(v)) snprintf(buf, n, "--");
    else          snprintf(buf, n, "%.0f", v);
}

/* Emit the 6 VM-portable cells in canonical order (DESIGN §10):
 * schedlat psi_mem membw_est psi_io schedthr steal. */
static void emit_portable_tsv_cells(FILE *out, const intp_sample_t *s)
{
    char a[16], b[16], c[16], d[16], e[16], f[16];
    pcell_pct (a, sizeof a, s->schedlat);
    pcell_pct (b, sizeof b, s->psi_mem);
    pcell_rate(c, sizeof c, s->membw_est);
    pcell_pct (d, sizeof d, s->psi_io);
    pcell_pct (e, sizeof e, s->schedthr);
    pcell_pct (f, sizeof f, s->steal);
    fprintf(out, "\t%s\t%s\t%s\t%s\t%s\t%s", a, b, c, d, e, f);
}

/* A metric that is not available is NAN: "--" in TSV, null in JSON and no line
 * in Prometheus, never a 0 that was not measured (D34). */
static const char *metric_cell(char *buf, size_t n, double v)
{
    if (isnan(v)) snprintf(buf, n, "--");
    else          snprintf(buf, n, "%02d", (int)(v + 0.5));
    return buf;
}

static void json_metric(FILE *out, const char *name, double v)
{
    if (isnan(v)) fprintf(out, ",\"%s\":null", name);
    else          fprintf(out, ",\"%s\":%.2f", name, v);
}

static void prom_metric(FILE *out, const char *name, double v)
{
    if (!isnan(v)) fprintf(out, "intp_v3_2{metric=\"%s\"} %.2f\n", name, v);
}

static void emit_tsv(FILE *out, const intp_sample_t *s, int no_raw_mbw,
                     int portable)
{
    char c0[8], c1[8], c2[8], c3[8], c4[8], c5[8], c6[8];
    fprintf(out, "%s\t%s\t%s\t%s\t%s\t%s\t%s",
            metric_cell(c0, sizeof c0, s->netp),
            metric_cell(c1, sizeof c1, s->nets),
            metric_cell(c2, sizeof c2, s->blk),
            metric_cell(c3, sizeof c3, s->mbw),
            metric_cell(c4, sizeof c4, s->llcmr),
            metric_cell(c5, sizeof c5, s->llcocc),
            metric_cell(c6, sizeof c6, s->cpu));
    if (!no_raw_mbw) {
        char raw[16];
        pcell_rate(raw, sizeof raw, s->mbw_raw_mbps);
        fprintf(out, "\t%s", raw);
    }
    if (portable)
        emit_portable_tsv_cells(out, s);
    fputc('\n', out);
    fflush(out);
}

/* The columns after the canonical 7, in JSON and in Prometheus. */
static void emit_rest(void (*one)(FILE *, const char *, double), FILE *out,
                      const intp_sample_t *s, int no_raw_mbw, int portable)
{
    if (!no_raw_mbw)
        one(out, "mbw_raw_mbps", s->mbw_raw_mbps);
    if (portable) {
        one(out, "schedlat",  s->schedlat);
        one(out, "psi_mem",   s->psi_mem);
        one(out, "membw_est", s->membw_est);
        one(out, "psi_io",    s->psi_io);
        one(out, "schedthr",  s->schedthr);
        one(out, "steal",     s->steal);
    }
}

static void emit_json(FILE *out, const intp_sample_t *s, double t_sec,
                      int no_raw_mbw, int portable)
{
    fprintf(out, "{\"t\":%.3f", t_sec);
    json_metric(out, "netp",   s->netp);
    json_metric(out, "nets",   s->nets);
    json_metric(out, "blk",    s->blk);
    json_metric(out, "mbw",    s->mbw);
    json_metric(out, "llcmr",  s->llcmr);
    json_metric(out, "llcocc", s->llcocc);
    json_metric(out, "cpu",    s->cpu);
    emit_rest(json_metric, out, s, no_raw_mbw, portable);
    fprintf(out, "}\n");
    fflush(out);
}

static void emit_prometheus(FILE *out, const intp_sample_t *s, int no_raw_mbw,
                            int portable)
{
    prom_metric(out, "netp",   s->netp);
    prom_metric(out, "nets",   s->nets);
    prom_metric(out, "blk",    s->blk);
    prom_metric(out, "mbw",    s->mbw);
    prom_metric(out, "llcmr",  s->llcmr);
    prom_metric(out, "llcocc", s->llcocc);
    prom_metric(out, "cpu",    s->cpu);
    emit_rest(prom_metric, out, s, no_raw_mbw, portable);
    fflush(out);
}

/* ------------------------------------------------------------------ sampling */

/* A profiler that runs, and what is open for its target. */
struct run {
    intp_args_t args;
    system_capabilities_t caps;     /* with the limits that the user gave */
    target_t target;

    struct programs programs;
    struct hw hw;
    struct stall psi_cpu, psi_mem, psi_io, steal;

    struct sample_basis basis;
    double cores;                   /* at the last sample */
    double start;
};

/* The CPUs that cpu is a share of, as they are now. */
static void look_at_cpus(struct run *r)
{
    const double cores = procutil_online_cpus();
    r->basis.cores = cores == r->cores ? cores : 0.0;
    r->cores = cores;
}

/* mbw, as the share of the ceiling and in MB/s. More than 100 % means that
 * mem_bw_max_bps is wrong, or that the traffic really is above the ceiling: the
 * value goes out as it is, and the analyst is told to recheck it. */
static void set_bandwidth(struct run *r, double bps, intp_sample_t *s)
{
    static int told;
    const double pct = r->caps.mem_bw_max_bps > 0
                           ? bps / (double)r->caps.mem_bw_max_bps * 100.0 : NAN;
    s->mbw          = r->args.clip_mbw && pct > 99.0 ? 99.0 : pct;
    s->mbw_raw_mbps = bps / 1e6;
    if (r->args.clip_mbw || !(pct > 100.0) || told) return;
    fprintf(stderr, "warn: mbw exceeded ceiling at t=%.2fs (raw=%.0f MB/s, "
                    "ceiling=%ld MB/s) -- recheck --mem-bw-max-bps\n",
            intp_now() - r->start, s->mbw_raw_mbps,
            r->caps.mem_bw_max_bps / 1000000L);
    told = 1;
}

static void take_sample(struct run *r, intp_sample_t *s)
{
    struct counted c;
    struct hw_sample h;

    sample_clear(s);
    look_at_cpus(r);
    if (programs_read(&r->programs, &c) == 0) sample_counted(s, &c, &r->basis);

    hw_read(&r->hw, &h);
    s->llcmr     = h.miss_ratio;
    s->membw_est = h.miss_bps / 1e6;
    s->llcocc    = r->caps.llc_size_bytes > 0
                       ? safe_pct(h.occupancy, (double)r->caps.llc_size_bytes) : NAN;
    set_bandwidth(r, h.mbm_bps, s);

    s->schedlat = stall_read(&r->psi_cpu);
    s->psi_mem  = stall_read(&r->psi_mem);
    s->psi_io   = stall_read(&r->psi_io);
    s->steal    = stall_read(&r->steal);

    /* When the target has ended since the last sample, these are the values of
     * the time up to then. After that there is nothing to measure, and 0 is what
     * a target at rest reads (D49). */
    if (r->target.ended) sample_drop_target(s);
    else                 programs_see_end(&r->programs, &r->target);
}

/* ------------------------------------------------------------------ main */

/* Returns 0 to go on, or 1 when the program has done what it was asked for, and
 * -1 when it cannot. */
static int prepare(struct run *r, int argc, char **argv)
{
    intp_args_t *a = &r->args;
    const int rc = intp_args_parse(argc, argv, a);
    if (rc != 0) return rc;

    detect_all(&r->caps);
    if (a->nic_speed_bps_override > 0)
        r->caps.nic_speed_bps = a->nic_speed_bps_override;
    if (a->mem_bw_max_bps_override > 0)
        r->caps.mem_bw_max_bps = a->mem_bw_max_bps_override;
    if (a->llc_size_bytes_override > 0)
        r->caps.llc_size_bytes = a->llc_size_bytes_override;
    if (a->list_capabilities) {
        print_capabilities(&r->caps, VERSION, stdout);
        return 1;
    }
    r->basis.nic_bps = r->caps.nic_speed_bps > 0
                           ? (double)r->caps.nic_speed_bps : 125e6;
    return target_set(&r->target, a->pid_list, a->cgroup);
}

#define OPEN_TRIES 5

/* A counter of a process counts what it starts from then on. What it started
 * after the list was made, and before its counter was there, has none: then
 * open them again with the new list (D45). */
static int open_hardware(struct run *r)
{
    const intp_args_t *a = &r->args;
    for (int i = 0; i < OPEN_TRIES; i++) {
        const struct hw_target t = {
            .pids = r->target.pids, .n_pids = r->target.n,
            .listed_at = r->target.listed_at,
        };
        hw_open(&r->hw, &t,
                (a->no_perf_events ? 0 : HW_CACHE) |
                (a->portable_metrics ? HW_MISS_TRAFFIC : 0) |
                (a->no_resctrl ? 0 : HW_RESCTRL));
        const int later = t.n_pids > 0 ? programs_follow(&r->programs, &r->target) : 0;
        if (later <= 0) return later;
    }
    if (r->hw.cache == CACHE_OPEN)
        fprintf(stderr, "warning: the target kept starting processes while IntP "
                        "opened their counters; llcmr and membw_est can leave some "
                        "of them out\n");
    return 0;
}

static int open_all(struct run *r)
{
    struct programs *p = &r->programs;
    struct hw_sample h;
    struct counted c;

    if (programs_load(p, r->args.verbose) != 0 ||
        programs_set_target(p, &r->target) != 0 || programs_attach(p) != 0 ||
        (r->target.n > 0 && programs_follow(p, &r->target) < 0) ||
        open_hardware(r) != 0)
        return -1;
    stall_open(&r->psi_cpu, "/proc/pressure", "cpu",    "some");
    stall_open(&r->psi_mem, "/proc/pressure", "memory", "some");
    stall_open(&r->psi_io,  "/proc/pressure", "io",     "some");
    stall_open(&r->steal,   "/proc",          "stat",   "cpu ");

    /* The first interval starts with everything open (D34). The first reading
     * is only what the next one is compared with. */
    hw_read(&r->hw, &h);
    look_at_cpus(r);
    r->start = intp_now();
    if (programs_read(p, &c) != 0) {
        fprintf(stderr, "cannot read what the BPF programs count: %s\n",
                strerror(errno));
        return -1;
    }
    programs_see_end(p, &r->target);
    return 0;
}

static void close_all(struct run *r)
{
    hw_close(&r->hw);
    programs_unload(&r->programs);
    target_free(&r->target);
}

static void wait_for(double sec)
{
    struct timespec left = {
        .tv_sec  = (time_t)sec,
        .tv_nsec = (long)((sec - (double)(time_t)sec) * 1e9),
    };
    if (left.tv_sec == 0 && left.tv_nsec == 0) left.tv_nsec = 1000000;
    while (g_running && nanosleep(&left, &left) < 0 && errno == EINTR) continue;
}

static void emit(const intp_args_t *a, const intp_sample_t *s, double t)
{
    if (strcmp(a->output_fmt, "tsv") == 0)
        emit_tsv(stdout, s, a->no_raw_mbw, a->portable_metrics);
    else if (strcmp(a->output_fmt, "json") == 0)
        emit_json(stdout, s, t, a->no_raw_mbw, a->portable_metrics);
    else
        emit_prometheus(stdout, s, a->no_raw_mbw, a->portable_metrics);
}

int main(int argc, char **argv)
{
    static struct run r;
    const intp_args_t *a = &r.args;
    int rc = prepare(&r, argc, argv);
    if (rc != 0) return rc < 0;

    signal(SIGINT,  on_signal);
    signal(SIGTERM, on_signal);
    setvbuf(stdout, NULL, _IOLBF, 0);

    if (open_all(&r) != 0) {
        close_all(&r);
        return 1;
    }
    print_notes(&r.caps, &r.hw, a->mem_bw_max_bps_override > 0);
    if (strcmp(a->output_fmt, "tsv") == 0 && a->want_header)
        emit_tsv_header(stdout, &r.caps, a->no_perf_events, a->no_resctrl,
                        a->no_raw_mbw, a->clip_mbw, a->portable_metrics);

    for (;;) {
        intp_sample_t s;
        wait_for(a->interval_sec);
        if (!g_running) break;
        const double t = intp_now() - r.start;
        take_sample(&r, &s);
        emit(a, &s, t);
        if (a->duration_sec > 0.0 && t >= a->duration_sec) break;
    }
    close_all(&r);
    return 0;
}
