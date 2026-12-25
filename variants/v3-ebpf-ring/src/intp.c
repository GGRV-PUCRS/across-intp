/*
 * intp.c -- userspace main for IntP V3 (eBPF / CO-RE / libbpf).
 *
 * The BPF programs send a record of each event through a ring buffer
 * (programs.c), which are added up here as they come (events.c). Every
 * --interval seconds a sample goes out (TSV / JSON / Prometheus) and the sums
 * start again.
 *
 * The target is a set of processes, and what they start from then on (D34,
 * D35): those of --pids with what they had started before, or those that the
 * cgroup of --cgroup has at the start. blk and cpu come from the events of
 * these processes, llcmr from perf counters that count every event, and mbw and
 * llcocc from resctrl, as in V2 (common/hardware.c), all of the same processes
 * (D45). netp and nets are of the whole host.
 *
 * Output format (default TSV) is byte-compatible with V0's intp.stp so
 * downstream consumers (IADA) need no changes.
 */

#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

#include "count.h"
#include "detect.h"
#include "hardware.h"
#include "intp_args.h"
#include "notes.h"
#include "procutil.h"
#include "programs.h"
#include "sample.h"
#include "target.h"

#define VERSION "V3"

static volatile sig_atomic_t g_running = 1;
static void on_signal(int sig) { (void)sig; g_running = 0; }

/* ------------------------------------------------------------------ output */

static void emit_tsv_header(FILE *out,
                            const system_capabilities_t *caps,
                            int no_perf, int no_resctrl,
                            const char *nets_mode)
{
    fprintf(out,
        "# v3 ebpf-core -- netp:tracepoint nets:%s blk:tracepoint"
        " cpu:sched_stat_runtime llcmr:%s mbw:%s llcocc:%s\n",
        nets_mode,
        no_perf     ? "off" : "perf_event",
        no_resctrl  ? "off" : "resctrl",
        no_resctrl  ? "off" : "resctrl");
    fprintf(out, "# kernel %d.%d env=%s\n",
            caps->kernel_major, caps->kernel_minor,
            caps->env == ENV_CONTAINER ? "container" :
            caps->env == ENV_VM        ? "vm" : "bare-metal");
    fprintf(out, "netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu\n");
    fflush(out);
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
    if (!isnan(v)) fprintf(out, "intp_v3{metric=\"%s\"} %.2f\n", name, v);
}

static void emit_tsv(FILE *out, const intp_sample_t *s)
{
    /* %02d formatting mirrors V0 (zero-padded integer percent). */
    char c0[8], c1[8], c2[8], c3[8], c4[8], c5[8], c6[8];
    fprintf(out, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n",
            metric_cell(c0, sizeof c0, s->netp),
            metric_cell(c1, sizeof c1, s->nets),
            metric_cell(c2, sizeof c2, s->blk),
            metric_cell(c3, sizeof c3, s->mbw),
            metric_cell(c4, sizeof c4, s->llcmr),
            metric_cell(c5, sizeof c5, s->llcocc),
            metric_cell(c6, sizeof c6, s->cpu));
    fflush(out);
}

static void emit_json(FILE *out, const intp_sample_t *s, double t_sec)
{
    fprintf(out, "{\"t\":%.3f", t_sec);
    json_metric(out, "netp",   s->netp);
    json_metric(out, "nets",   s->nets);
    json_metric(out, "blk",    s->blk);
    json_metric(out, "mbw",    s->mbw);
    json_metric(out, "llcmr",  s->llcmr);
    json_metric(out, "llcocc", s->llcocc);
    json_metric(out, "cpu",    s->cpu);
    fprintf(out, "}\n");
    fflush(out);
}

static void emit_prometheus(FILE *out, const intp_sample_t *s)
{
    prom_metric(out, "netp",   s->netp);
    prom_metric(out, "nets",   s->nets);
    prom_metric(out, "blk",    s->blk);
    prom_metric(out, "mbw",    s->mbw);
    prom_metric(out, "llcmr",  s->llcmr);
    prom_metric(out, "llcocc", s->llcocc);
    prom_metric(out, "cpu",    s->cpu);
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

    struct sample_basis basis;
    double cores;                   /* at the last sample */
};

/* The CPUs that cpu is a share of, as they are now. */
static void look_at_cpus(struct run *r)
{
    const double cores = procutil_online_cpus();
    r->basis.cores = cores == r->cores ? cores : 0.0;
    r->cores = cores;
}

static void take_sample(struct run *r, intp_sample_t *s)
{
    struct counted c;
    struct hw_sample h;

    sample_clear(s);
    look_at_cpus(r);
    programs_read(&r->programs, &c);
    sample_counted(s, &c, &r->basis);

    hw_read(&r->hw, &h);
    s->llcmr  = h.miss_ratio;
    s->llcocc = r->caps.llc_size_bytes > 0
                    ? safe_pct(h.occupancy, (double)r->caps.llc_size_bytes) : NAN;
    if (r->caps.mem_bw_max_bps > 0) {
        s->mbw = h.mbm_bps / (double)r->caps.mem_bw_max_bps * 100.0;
        if (s->mbw > 99.0) s->mbw = 99.0;   /* as V0 does */
    }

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
    r->programs.trace = a->trace;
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
                (a->no_perf_events ? 0 : HW_CACHE) | (a->no_resctrl ? 0 : HW_RESCTRL));
        const int later = t.n_pids > 0 ? programs_follow(&r->programs, &r->target) : 0;
        if (later <= 0) return later;
    }
    if (r->hw.cache == CACHE_OPEN)
        fprintf(stderr, "warning: the target kept starting processes while IntP "
                        "opened their counters; llcmr can leave some of them out\n");
    return 0;
}

static int open_all(struct run *r)
{
    struct programs *p = &r->programs;
    struct hw_sample h;
    struct counted c;

    if (programs_load(p, r->args.ringbuf_mib, r->args.verbose) != 0 ||
        programs_set_target(p, &r->target) != 0 || programs_attach(p) != 0 ||
        (r->target.n > 0 && programs_follow(p, &r->target) < 0) ||
        open_hardware(r) != 0)
        return -1;

    /* The first interval starts with everything open (D34). The first reading
     * is only what the next one is compared with. */
    hw_read(&r->hw, &h);
    look_at_cpus(r);
    programs_read(p, &c);
    programs_see_end(p, &r->target);
    return 0;
}

static void close_all(struct run *r)
{
    hw_close(&r->hw);
    programs_unload(&r->programs);
    target_free(&r->target);
}

/* Add up the events until then. */
static void wait_until(struct run *r, double end)
{
    double left;
    while (g_running && (left = end - intp_now()) > 0.0)
        programs_wait(&r->programs, left);
}

static void emit(const intp_args_t *a, const intp_sample_t *s, double t)
{
    if (strcmp(a->output_fmt, "tsv") == 0)       emit_tsv(stdout, s);
    else if (strcmp(a->output_fmt, "json") == 0) emit_json(stdout, s, t);
    else                                         emit_prometheus(stdout, s);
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
                        r.programs.nets_source);

    const double start = r.programs.at;
    for (;;) {
        intp_sample_t s;
        wait_until(&r, r.programs.at + a->interval_sec);
        if (!g_running) break;
        take_sample(&r, &s);
        emit(a, &s, r.programs.at - start);
        if (a->duration_sec > 0.0 && r.programs.at - start >= a->duration_sec) break;
    }
    close_all(&r);
    return 0;
}
