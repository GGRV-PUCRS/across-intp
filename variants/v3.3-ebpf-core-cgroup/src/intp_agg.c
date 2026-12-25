/*
 * intp_agg.c -- userspace main for IntP V3.3 (eBPF/cgroup).
 *
 * V3.3 is the per-CGROUP sibling of V3.2. Like V3.2 there are no per-event
 * records: the kernel side accumulates everything into per-CPU (agg_global)
 * and per-cgroup (agg_per_cgroup) counter maps, and the main loop is just
 * "sleep --interval, read maps, compute deltas, emit one row." No
 * ring_buffer__poll, no event handler dispatch, no consumer-wakeup loop --
 * the structural change that eliminates V3's 194-416x context-switch
 * amplification (SBAC-PAD 2026 §V-B).
 *
 * The change from V3.2 is the ATTRIBUTION KEY (DESIGN §3, DECISIONS C1/C2):
 *   - --cgroup/--target-container PATH is a cgroup v2 directory. Its inode
 *     number is the id that the BPF programs look for above the cgroup of a
 *     task (intp_cfg_map). No PID seed, no /proc descendant walk,
 *     migration-safe. When the cgroup is made again with the same path, as by
 *     a service that restarts, the new one is measured from then on (D45).
 *   - cgroup_skb ingress+egress are attached to the target cgroup fd for the
 *     canonical PER-CGROUP netp (C1) and the bytes(cg) numerator of the nets
 *     cost model (C2).
 *   - llcmr and membw_est come from perf counters in cgroup mode
 *     (PERF_FLAG_PID_CGROUP), which count every event (common/hardware.c).
 *   - mbw and llcocc come from resctrl, as in V2.1.
 *
 * Canonical TSV column order (C5): netp nets blk mbw llcmr llcocc cpu, then
 * the trailing DIAGNOSTIC columns netp_dev, nets_sys, mbw_raw_mbps, blk_MBps
 * -- ALL suppressed by --no-diag-cols.
 *
 * VM mode (DESIGN §8.1, C1): --target-vm/--tap-iface takes canonical netp from
 * the counters of the host tap iface, as V2.1 does, instead of cgroup_skb,
 * which cannot see guest traffic.
 */

#include <errno.h>
#include <linux/magic.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/vfs.h>
#include <time.h>
#include <unistd.h>

#include "count.h"
#include "detect.h"
#include "hardware.h"
#include "intp_agg_args.h"
#include "notes.h"
#include "procutil.h"
#include "programs.h"
#include "sample.h"
#include "stall.h"
#include "tap.h"

#define VERSION "V3.3 (v3.3-0.1)"

static volatile sig_atomic_t g_running = 1;
static void on_signal(int sig) { (void)sig; g_running = 0; }

/* ------------------------------------------------------------------ output */

static void emit_tsv_header(FILE *out,
                            const system_capabilities_t *caps,
                            int no_perf, int no_resctrl,
                            int no_diag_cols, int clip_mbw,
                            int vm_mode, int portable,
                            int cpu_norm_cgroup, double cpu_basis)
{
    /* Per-metric backend map + nets PROXY provenance (C2). */
    fprintf(out,
        "# v3.3 ebpf-core-cgroup -- netp:%s nets:cost-model[skb-share]PROXY"
        " blk:tracepoint[bio-blkcg] cpu:sched_stat_runtime[cgroup]"
        " llcmr:%s mbw:%s llcocc:%s\n",
        vm_mode ? "tap-iface[procfs]" : "cgroup_skb",
        no_perf     ? "off" : "perf_event[cgroup-mode]",
        no_resctrl  ? "off" : "resctrl[mon_group]",
        no_resctrl  ? "off" : "resctrl[mon_group]");
    fprintf(out, "# kernel %d.%d env=%s\n",
            caps->kernel_major, caps->kernel_minor,
            caps->env == ENV_CONTAINER ? "container" :
            caps->env == ENV_VM        ? "vm" : "bare-metal");
    fprintf(out, "# nets = nets_sys * bytes(cgroup)/bytes_total "
                 "(PROXY: byte-share cost model, DESIGN §5; see nets_sys "
                 "diagnostic column for the system-wide softirq value)\n");
    fprintf(out, "# mbw_pct = (mbm_total_bytes_delta / interval) / "
                 "mem_bw_max_bps * 100  (clip_mbw=%s)\n",
            clip_mbw ? "on (legacy V3 cap-at-99)" : "off (raw, may exceed 100)");
    if (cpu_norm_cgroup)
        fprintf(out, "# cpu normalization: cgroup, %.2f CPUs (cpuset.cpus.effective "
                     "capped by cpu.max)\n", cpu_basis);
    else
        fprintf(out, "# cpu normalization: online, %d CPUs\n",
                caps->num_cores > 0 ? caps->num_cores : 1);
    if (!no_diag_cols)
        fprintf(out, "# diagnostic trailing columns: netp_dev (device-level "
                     "host-wide netp %%, v3.2 cross-check), nets_sys "
                     "(system-wide softirq %%, v2.1/v3.2 parity), mbw_raw_mbps "
                     "(raw MB/s), blk_MBps (per-cgroup block I/O throughput "
                     "MB/s, bio-owner / writeback-correct from blk_bytes)\n");
    if (portable)
        fprintf(out, "# portable trailing columns (--portable-metrics, C26 / "
                     "DESIGN §10; SEPARATE benchmark, canonical 7 untouched): "
                     "schedlat (run-queue wait %%, eBPF sched_wakeup->sched_switch), "
                     "psi_mem (memory.pressure some %%), membw_est (DRAM-bandwidth "
                     "estimate MB/s = LLC misses*64B/interval), psi_io (io.pressure "
                     "some %%), schedthr (cpu.stat throttled %%), steal (/proc/stat "
                     "field 8 %%, VM-global), psp (involuntary preemption rate ev/s), "
                     "idle_preempt (idle-CPU takeover rate ev/s) -- '--' where the "
                     "source is unavailable\n");

    /* Column header: 7 canonical [+ 4 diag] [+ 6 portable]. */
    fprintf(out, "netp\tnets\tblk\tmbw\tllcmr\tllcocc\tcpu");
    if (!no_diag_cols)
        fprintf(out, "\tnetp_dev\tnets_sys\tmbw_raw_mbps\tblk_MBps");
    if (portable)
        fprintf(out, "\tschedlat\tpsi_mem\tmembw_est\tpsi_io\tschedthr\tsteal\tpsp\tidle_preempt");
    fprintf(out, "\n");
    fflush(out);
}

/* A metric that is not available is NAN (e.g. resctrl mbw/llcocc inside a stock
 * KVM guest where RDT is host-only): "--" in TSV, null in JSON and no line in
 * Prometheus, never a 0 that was not measured (D34). "--" matches the
 * missing-value token stage_report and the cross-env layer already expect. */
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
    if (!isnan(v)) fprintf(out, "intp_v3_3{metric=\"%s\"} %.2f\n", name, v);
}

/* Portable %-of-interval cell (schedlat/psi_mem/psi_io/schedthr/steal): "--"
 * for NaN (source unavailable, e.g. CONFIG_PSI=n), rounded 0-100 otherwise. */
static void pcell_pct(char *buf, size_t n, double v)
{
    if (isnan(v)) snprintf(buf, n, "--");
    else          snprintf(buf, n, "%d", (int)(v + 0.5));
}

/* Portable rate cell (membw_est, MB/s): "--" for NaN, rounded MB/s otherwise.
 * Not a percent -- the bandwidth dimension psi_mem is blind to (DESIGN §10). */
static void pcell_rate(char *buf, size_t n, double v)
{
    if (isnan(v)) snprintf(buf, n, "--");
    else          snprintf(buf, n, "%.0f", v);
}

/* Emit the 8 VM-portable cells in canonical order (DESIGN §10):
 * schedlat psi_mem membw_est psi_io schedthr steal psp idle_preempt
 * (psp + idle_preempt are the scheduling-regime sub-family, events/s). */
static void emit_portable_tsv_cells(FILE *out, const intp_sample_t *s)
{
    char a[16], b[16], c[16], d[16], e[16], f[16], g[16], h[16];
    pcell_pct (a, sizeof a, s->schedlat);
    pcell_pct (b, sizeof b, s->psi_mem);
    pcell_rate(c, sizeof c, s->membw_est);
    pcell_pct (d, sizeof d, s->psi_io);
    pcell_pct (e, sizeof e, s->schedthr);
    pcell_pct (f, sizeof f, s->steal);
    pcell_rate(g, sizeof g, s->psp);
    pcell_rate(h, sizeof h, s->idle_preempt);
    fprintf(out, "\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s", a, b, c, d, e, f, g, h);
}

static void emit_tsv(FILE *out, const intp_sample_t *s, int no_diag_cols,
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
    if (!no_diag_cols) {
        char raw[16], io[16];
        pcell_rate(raw, sizeof raw, s->mbw_raw_mbps);
        if (isnan(s->blk_MBps)) snprintf(io, sizeof io, "--");
        else                    snprintf(io, sizeof io, "%.2f", s->blk_MBps);
        fprintf(out, "\t%s\t%s\t%s\t%s",
                metric_cell(c0, sizeof c0, s->netp_dev),
                metric_cell(c1, sizeof c1, s->nets_sys),
                raw, io);
    }
    if (portable)
        emit_portable_tsv_cells(out, s);
    fputc('\n', out);
    fflush(out);
}

static void emit_json(FILE *out, const intp_sample_t *s, double t_sec,
                      int no_diag_cols, int portable)
{
    fprintf(out, "{\"t\":%.3f", t_sec);
    json_metric(out, "netp",   s->netp);
    json_metric(out, "nets",   s->nets);
    json_metric(out, "blk",    s->blk);
    json_metric(out, "mbw",    s->mbw);
    json_metric(out, "llcmr",  s->llcmr);
    json_metric(out, "llcocc", s->llcocc);
    json_metric(out, "cpu",    s->cpu);
    if (!no_diag_cols) {
        json_metric(out, "netp_dev",     s->netp_dev);
        json_metric(out, "nets_sys",     s->nets_sys);
        json_metric(out, "mbw_raw_mbps", s->mbw_raw_mbps);
        json_metric(out, "blk_MBps",     s->blk_MBps);
        fprintf(out, ",\"nets_note\":\"PROXY:skb-share\"");
    }
    if (portable) {
        json_metric(out, "schedlat",     s->schedlat);
        json_metric(out, "psi_mem",      s->psi_mem);
        json_metric(out, "membw_est",    s->membw_est);
        json_metric(out, "psi_io",       s->psi_io);
        json_metric(out, "schedthr",     s->schedthr);
        json_metric(out, "steal",        s->steal);
        json_metric(out, "psp",          s->psp);
        json_metric(out, "idle_preempt", s->idle_preempt);
    }
    fprintf(out, "}\n");
    fflush(out);
}

static void emit_prometheus(FILE *out, const intp_sample_t *s, int no_diag_cols,
                            int portable)
{
    prom_metric(out, "netp",   s->netp);
    prom_metric(out, "nets",   s->nets);
    prom_metric(out, "blk",    s->blk);
    prom_metric(out, "mbw",    s->mbw);
    prom_metric(out, "llcmr",  s->llcmr);
    prom_metric(out, "llcocc", s->llcocc);
    prom_metric(out, "cpu",    s->cpu);
    if (!no_diag_cols) {
        prom_metric(out, "netp_dev",     s->netp_dev);
        prom_metric(out, "nets_sys",     s->nets_sys);
        prom_metric(out, "mbw_raw_mbps", s->mbw_raw_mbps);
        prom_metric(out, "blk_MBps",     s->blk_MBps);
    }
    if (portable) {
        prom_metric(out, "schedlat",     s->schedlat);
        prom_metric(out, "psi_mem",      s->psi_mem);
        prom_metric(out, "membw_est",    s->membw_est);
        prom_metric(out, "psi_io",       s->psi_io);
        prom_metric(out, "schedthr",     s->schedthr);
        prom_metric(out, "steal",        s->steal);
        prom_metric(out, "psp",          s->psp);
        prom_metric(out, "idle_preempt", s->idle_preempt);
    }
    fflush(out);
}

/* ------------------------------------------------------------------ the target */

/* A profiler that runs, and what is open for its target. */
struct run {
    intp_args_t args;
    system_capabilities_t caps;     /* with the limits that the user gave */

    __u64 cgroup;                   /* its inode number while everything is
                                     * open for it, or 0 */
    struct programs programs;
    struct hw hw;
    struct stall psi_mem, psi_io, throttled, steal;
    tap_t tap;

    struct sample_basis basis;
    double cores, cpus;             /* at the last sample */
    double start;
};

/* The inode number of the directory of a cgroup, which is its id in the kernel
 * (DESIGN §3), or 0 when there is no cgroup with this path. */
static __u64 cgroup_id(const char *path)
{
    char procs[PATH_MAX];
    struct stat st;
    if ((size_t)snprintf(procs, sizeof(procs), "%s/cgroup.procs", path) >=
            sizeof(procs) || stat(procs, &st) != 0 || stat(path, &st) != 0)
        return 0;
    return (__u64)st.st_ino;
}

/* Whether there is such a target. The whole host is not measured in its place
 * (D34), and neither is a cgroup v1, whose number is that of no task (D45). */
static int check_target(const char *cgroup)
{
    struct statfs fs;
    if (!cgroup) return 0;
    if (cgroup_id(cgroup) == 0) {
        fprintf(stderr, "no such cgroup: %s\n", cgroup);
        return -1;
    }
    if (statfs(cgroup, &fs) != 0 || fs.f_type != CGROUP2_SUPER_MAGIC) {
        fprintf(stderr, "not a directory of cgroup v2: %s\n", cgroup);
        return -1;
    }
    return 0;
}

/* The CPUs that cpu and schedlat are shares of, as they are now. When their
 * number has changed since the last sample, none is right for this one. */
static void look_at_cpus(struct run *r)
{
    const double cores = procutil_online_cpus();
    const double cpus = r->args.cpu_norm_cgroup
                            ? procutil_cgroup_cpu_capacity(r->args.cgroup) : cores;
    r->basis.cores = cores == r->cores ? cores : 0.0;
    r->basis.cpus  = cpus == r->cpus && cpus > 0.0 ? cpus : 0.0;
    r->cores = cores;
    r->cpus  = cpus;
}

/* The first reading of everything, which the next one is compared with. */
static int read_basis(struct run *r)
{
    struct hw_sample h;
    struct counted c;
    hw_read(&r->hw, &h);
    (void)stall_read(&r->psi_mem);
    (void)stall_read(&r->psi_io);
    (void)stall_read(&r->throttled);
    look_at_cpus(r);
    r->basis.cpu_left = 0.0;
    return programs_read(&r->programs, &c);
}

/* Open what counts for the target as it is now. */
static int open_target(struct run *r)
{
    const intp_args_t *a = &r->args;
    const struct hw_target t = { .cgroup_path = a->cgroup };
    const char *psi = a->cgroup ? a->cgroup : "/proc/pressure";

    r->cgroup = a->cgroup ? cgroup_id(a->cgroup) : 0;
    if (a->cgroup && !r->cgroup) return -1;
    if (programs_set_target(&r->programs, a->cgroup, r->cgroup, a->exact_match,
                            !a->tap_iface) != 0) {
        r->cgroup = 0;
        return -1;
    }
    hw_open(&r->hw, &t,
            (a->no_perf_events ? 0 : HW_CACHE) |
            (a->portable_metrics ? HW_MISS_TRAFFIC : 0) |
            (a->no_resctrl ? 0 : HW_RESCTRL));
    stall_open(&r->psi_mem, psi, a->cgroup ? "memory.pressure" : "memory", "some");
    stall_open(&r->psi_io,  psi, a->cgroup ? "io.pressure"     : "io",     "some");
    /* Throttling has no system analogue. */
    stall_open(&r->throttled, a->cgroup ? a->cgroup : "", "cpu.stat",
               "throttled_usec");
    if (read_basis(r) == 0) return 0;
    r->cgroup = 0;
    return -1;
}

#define OPEN_TRIES 5

/* To open the counters takes a while, and a service may restart just then: what
 * was opened is of the old cgroup. Start over with the new one, but not without
 * end: one that cannot start may be restarted all the time (D45). */
static int start_target(struct run *r)
{
    const char *cgroup = r->args.cgroup;
    for (int i = 0; i < OPEN_TRIES; i++) {
        if (open_target(r) != 0) {
            if (cgroup && cgroup_id(cgroup) == 0) break;
            continue;
        }
        if (!cgroup || cgroup_id(cgroup) == r->cgroup) return 0;
    }
    if (cgroup)
        fprintf(stderr, "the cgroup went away while its counters were opened: "
                        "%s\n", cgroup);
    else
        fprintf(stderr, "cannot read what the BPF programs count: %s\n",
                strerror(errno));
    return -1;
}

/* What the values are not (D45). */
static void print_caveats(const struct run *r)
{
    const intp_args_t *a = &r->args;
    if (a->cgroup && !a->tap_iface)
        fprintf(stderr, "note: netp: only of the sockets that were made in the "
                        "cgroup\n"
                        "note: nets: a guess by the bytes of the sockets that "
                        "were made in the cgroup\n");
    else if (a->cgroup)
        fprintf(stderr, "note: nets: no value for a VM, whose traffic goes "
                        "through no socket of the cgroup\n");
    if (a->cgroup && a->exact_match)
        fprintf(stderr, "note: netp, nets, mbw, llcmr, llcocc: also of the cgroups "
                        "below the target, which --exact leaves out of the others\n");
    if (a->cgroup && !r->programs.cfg.target_has_io)
        fprintf(stderr, "note: blk: without what the kernel writes back later, "
                        "since the cgroup has no io controller\n");
    print_notes(&r->caps, &r->hw, a->mem_bw_max_bps_override > 0);
}

/* ------------------------------------------------------------------ sampling */

/* mbw, as the share of the ceiling and in MB/s. */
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

/* Say once that the cgroup of the target is gone (D49). */
static void tell_gone(void)
{
    static bool told;

    if (!told)
        fprintf(stderr, "warning: the cgroup of the target is gone; what is "
                        "measured of it has no value until it is there again\n");
    told = true;
}

/* The metrics of the target. While its cgroup is not there they have no value,
 * and neither in the sample that finds another one with the same path. */
static void sample_target_metrics(struct run *r, const struct counted *c,
                                  intp_sample_t *s)
{
    const char *cgroup = r->args.cgroup;
    const __u64 id = cgroup ? cgroup_id(cgroup) : 0;
    struct hw_sample h;

    if (cgroup && id == 0) {
        tell_gone();
        return;
    }
    if (id != r->cgroup) {
        (void)open_target(r);
        return;
    }
    look_at_cpus(r);
    if (c) sample_target(s, c, cgroup != NULL, &r->basis);

    hw_read(&r->hw, &h);
    s->llcmr     = h.miss_ratio;
    s->membw_est = h.miss_bps / 1e6;
    s->llcocc    = r->caps.llc_size_bytes > 0
                       ? safe_pct(h.occupancy, (double)r->caps.llc_size_bytes) : NAN;
    set_bandwidth(r, h.mbm_bps, s);

    s->psi_mem  = stall_read(&r->psi_mem);
    s->psi_io   = stall_read(&r->psi_io);
    s->schedthr = stall_read(&r->throttled);
}

static void take_sample(struct run *r, intp_sample_t *s)
{
    struct counted c;
    const int counted = programs_read(&r->programs, &c) == 0;

    sample_clear(s);
    if (counted) sample_host(s, &c, &r->basis);
    s->steal = stall_read(&r->steal);
    sample_target_metrics(r, counted ? &c : NULL, s);
    if (r->args.tap_iface) {
        /* As a share of the host's NIC, like the netp of a cgroup. */
        const double bps = tap_rate(&r->tap);
        s->netp = isnan(bps) ? NAN : safe_pct(bps, r->basis.nic_bps);
    }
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
    if (check_target(a->cgroup) != 0) return -1;
    if (a->tap_iface && !a->tap_iface[0]) a->tap_iface = NULL;
    if (a->cpu_norm_cgroup && !a->cgroup) {
        fprintf(stderr, "warning: --cpu-norm cgroup needs a --cgroup target; "
                        "using online CPUs\n");
        a->cpu_norm_cgroup = 0;
    }
    r->basis.nic_bps = r->caps.nic_speed_bps > 0
                           ? (double)r->caps.nic_speed_bps : 125e6;
    return 0;
}

static int open_all(struct run *r)
{
    const intp_args_t *a = &r->args;
    if (programs_load(&r->programs, a->verbose) != 0 ||
        programs_attach(&r->programs) != 0)
        return -1;
    r->tap.name = a->tap_iface;
    /* The first interval starts with everything open (D34). */
    if (start_target(r) != 0) return -1;
    stall_open(&r->steal, "/proc", "stat", "cpu ");
    if (a->tap_iface) {
        (void)tap_rate(&r->tap);
        if (r->tap.index == 0)
            fprintf(stderr, "warn: cannot read the counters of tap iface '%s' "
                            "-- VM netp is unavailable until it can\n",
                    a->tap_iface);
    }
    r->start = intp_now();
    return 0;
}

static void close_all(struct run *r)
{
    hw_close(&r->hw);
    programs_unload(&r->programs);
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

static void emit(const struct run *r, const intp_sample_t *s, double t)
{
    const intp_args_t *a = &r->args;
    if (strcmp(a->output_fmt, "tsv") == 0)
        emit_tsv(stdout, s, a->no_diag_cols, a->portable_metrics);
    else if (strcmp(a->output_fmt, "json") == 0)
        emit_json(stdout, s, t, a->no_diag_cols, a->portable_metrics);
    else
        emit_prometheus(stdout, s, a->no_diag_cols, a->portable_metrics);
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
    print_caveats(&r);
    if (strcmp(a->output_fmt, "tsv") == 0 && a->want_header)
        emit_tsv_header(stdout, &r.caps, a->no_perf_events, a->no_resctrl,
                        a->no_diag_cols, a->clip_mbw, a->tap_iface != NULL,
                        a->portable_metrics, a->cpu_norm_cgroup, r.cpus);

    for (;;) {
        intp_sample_t s;
        wait_for(a->interval_sec);
        if (!g_running) break;
        const double t = intp_now() - r.start;
        take_sample(&r, &s);
        emit(&r, &s, t);
        if (a->duration_sec > 0.0 && t >= a->duration_sec) break;
    }
    close_all(&r);
    return 0;
}
