/*
 * intp.c -- userspace main for IntP V3 (eBPF / CO-RE / libbpf).
 *
 * Responsibilities:
 *   1.  Parse CLI flags (intp_args.c).
 *   2.  Detect hardware/environment capabilities (detect.c).
 *   3.  Open the BPF skeleton, set ring-buffer size, load.
 *   4.  Push the target PID list into the config map.
 *   5.  Attach tracepoints and kprobes.
 *   6.  For llcmr: open PERF_TYPE_HW_CACHE counters per CPU and attach
 *       the perf_event BPF programs to them.
 *   7.  For mbw / llcocc: create a resctrl mon_group and assign PIDs.
 *   8.  Main loop: poll the ring buffer; every --interval seconds, emit
 *       a sample record (TSV / JSON / Prometheus) and reset counters.
 *   9.  On SIGINT/SIGTERM: tear everything down cleanly.
 *
 * Output format (default TSV) is byte-compatible with V0's intp.stp so
 * downstream consumers (IADA) need no changes.
 */

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "intp.bpf.h"
#include "intp.skel.h"
#include "cache_counters.h"
#include "intp_args.h"
#include "target.h"

#include "../detect/detect.h"
#include "../resctrl/resctrl.h"

#define GROUP_NAME "intp-v3"

static volatile sig_atomic_t g_running = 1;
static void on_signal(int sig) { (void)sig; g_running = 0; }

static int kernel_has_symbol(const char *sym)
{
    FILE *f = fopen("/proc/kallsyms", "r");
    if (!f) return 0;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        /* format: <addr> <type> <name> */
        char name[256] = {0};
        if (sscanf(line, "%*s %*c %255s", name) == 1) {
            if (strcmp(name, sym) == 0) {
                fclose(f);
                return 1;
            }
        }
    }

    fclose(f);
    return 0;
}

/* ------------------------------------------------------------------ state */

typedef struct {
    /* netp */
    unsigned long long tx_bytes;
    unsigned long long rx_bytes;
    /* nets */
    unsigned long long tx_lat_ns_sum;
    unsigned long long tx_lat_n;
    unsigned long long rx_lat_ns_sum;
    unsigned long long rx_lat_n;
    /* blk */
    unsigned long long blk_svctm_ns_sum;
    unsigned long long blk_ops;
    unsigned long long blk_bytes;
    /* cpu */
    unsigned long long cpu_on_ns_sum;
    /* llcmr */
    unsigned long long llc_refs;
    unsigned long long llc_misses;
    /* ring buffer loss bookkeeping */
    unsigned long long dropped_events;
} intp_state_t;

typedef struct {
    double netp;
    double nets;
    double blk;
    double mbw;
    double llcmr;
    double llcocc;
    double cpu;
} intp_sample_t;

/* ------------------------------------------------------------------ ring buffer */

static intp_state_t *g_state;    /* pointed to by handle_event ctx */
static int g_trace;

static const char *evt_name(__u32 t)
{
    switch (t) {
    case INTP_EVENT_NET_XMIT:       return "net_xmit";
    case INTP_EVENT_NET_RECV:       return "net_recv";
    case INTP_EVENT_NAPI_TX_LAT:    return "tx_lat";
    case INTP_EVENT_NAPI_RX_LAT:    return "rx_lat";
    case INTP_EVENT_BLOCK_COMPLETE: return "blk_done";
    case INTP_EVENT_SCHED_SWITCH:   return "sched";
    case INTP_EVENT_PERF_SAMPLE:    return "perf";
    default:                        return "?";
    }
}

static int handle_event(void *ctx, void *data, size_t size)
{
    (void)ctx;
    if (size < sizeof(struct intp_event_header)) return 0;
    struct intp_event_header *hdr = data;

    if (g_trace) {
        if (hdr->type == INTP_EVENT_PERF_SAMPLE
            && size >= sizeof(struct intp_perf_event)) {
            struct intp_perf_event *p = data;
            fprintf(stderr,
                    "[trace] %s pid=%u tid=%u cpu=%u ts=%llu value=%llu type=%u\n",
                    evt_name(hdr->type), hdr->pid, hdr->tid, hdr->cpu,
                    (unsigned long long)hdr->ts_ns,
                    (unsigned long long)p->value, p->perf_type);
        } else {
            fprintf(stderr, "[trace] %s pid=%u tid=%u cpu=%u ts=%llu\n",
                    evt_name(hdr->type), hdr->pid, hdr->tid, hdr->cpu,
                    (unsigned long long)hdr->ts_ns);
        }
    }

    switch (hdr->type) {
    case INTP_EVENT_NET_XMIT:
        if (size >= sizeof(struct intp_net_event))
            g_state->tx_bytes += ((struct intp_net_event *)data)->bytes;
        break;
    case INTP_EVENT_NET_RECV:
        if (size >= sizeof(struct intp_net_event))
            g_state->rx_bytes += ((struct intp_net_event *)data)->bytes;
        break;
    case INTP_EVENT_NAPI_TX_LAT:
        if (size >= sizeof(struct intp_netstack_event)) {
            g_state->tx_lat_ns_sum +=
                ((struct intp_netstack_event *)data)->latency_ns;
            g_state->tx_lat_n++;
        }
        break;
    case INTP_EVENT_NAPI_RX_LAT:
        if (size >= sizeof(struct intp_netstack_event)) {
            g_state->rx_lat_ns_sum +=
                ((struct intp_netstack_event *)data)->latency_ns;
            g_state->rx_lat_n++;
        }
        break;
    case INTP_EVENT_BLOCK_COMPLETE:
        if (size >= sizeof(struct intp_block_event)) {
            struct intp_block_event *b = data;
            g_state->blk_ops++;
            g_state->blk_bytes        += b->bytes;
            g_state->blk_svctm_ns_sum += b->svctm_ns;
        }
        break;
    case INTP_EVENT_SCHED_SWITCH:
        if (size >= sizeof(struct intp_sched_event))
            g_state->cpu_on_ns_sum +=
                ((struct intp_sched_event *)data)->on_cpu_ns;
        break;
    case INTP_EVENT_PERF_SAMPLE:
        if (size >= sizeof(struct intp_perf_event)) {
            struct intp_perf_event *p = data;
            if (p->perf_type == 0) g_state->llc_refs   += p->value;
            else                   g_state->llc_misses += p->value;
        }
        break;
    }
    return 0;
}

/* ------------------------------------------------------------------ metric math */

static double safe_pct(double num, double den)
{
    if (den <= 0.0) return 0.0;
    double p = num / den * 100.0;
    if (p < 0.0)   p = 0.0;
    if (p > 100.0) p = 100.0;
    return p;
}

static void compute_sample(const intp_state_t *st,
                           const system_capabilities_t *caps,
                           double interval_sec,
                           int num_cores,
                           intp_sample_t *out)
{
    memset(out, 0, sizeof(*out));

    /* netp: (tx+rx bytes/sec) / max_nic_bps */
    long max_nic = caps->nic_speed_bps > 0 ? caps->nic_speed_bps : 125000000L;
    double bytes_per_sec = (double)(st->tx_bytes + st->rx_bytes) / interval_sec;
    out->netp = safe_pct(bytes_per_sec, (double)max_nic);

    /* nets: time spent in kernel network stack / interval */
    double net_lat_total = (double)(st->tx_lat_ns_sum + st->rx_lat_ns_sum);
    double interval_ns   = interval_sec * 1e9;
    out->nets = safe_pct(net_lat_total, interval_ns);

    /* blk: device-busy time / interval */
    out->blk = safe_pct((double)st->blk_svctm_ns_sum, interval_ns);

    /* cpu: sum(on-cpu-ns) / (interval * ncores) */
    double cpu_ns_available = interval_ns * (num_cores > 0 ? num_cores : 1);
    out->cpu = safe_pct((double)st->cpu_on_ns_sum, cpu_ns_available);

    /* llcmr: misses / refs */
    out->llcmr = safe_pct((double)st->llc_misses, (double)st->llc_refs);

    /* mbw and llcocc are filled in by the caller (need resctrl handle). */
}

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

/* ------------------------------------------------------------------ main */

static int libbpf_quiet(enum libbpf_print_level lvl, const char *fmt, va_list ap)
{
    if (lvl == LIBBPF_WARN) return vfprintf(stderr, fmt, ap);
    return 0;
}

int main(int argc, char **argv)
{
    intp_args_t args;
    int r = intp_args_parse(argc, argv, &args);
    if (r == 1) return 0;
    if (r < 0)  return 1;

    system_capabilities_t caps;
    detect_all(&caps);

    /* Apply hardware overrides from CLI (0 = keep autodetected value). */
    if (args.nic_speed_bps_override > 0)
        caps.nic_speed_bps = args.nic_speed_bps_override;
    if (args.mem_bw_max_bps_override > 0)
        caps.mem_bw_max_bps = args.mem_bw_max_bps_override;
    if (args.llc_size_bytes_override > 0)
        caps.llc_size_bytes = args.llc_size_bytes_override;

    if (args.list_capabilities) {
        print_capabilities(&caps, stdout);
        return 0;
    }

    if (!args.verbose) libbpf_set_print(libbpf_quiet);

    target_t target;
    if (target_set(&target, args.pid_list, args.cgroup) != 0) return 1;

    /* ------- open + load BPF skeleton ------- */
    struct intp_bpf *skel = intp_bpf__open();
    if (!skel) {
        fprintf(stderr, "failed to open BPF skeleton: %s\n", strerror(errno));
        return 1;
    }

    if (args.ringbuf_mib > 0) {
        bpf_map__set_max_entries(skel->maps.events,
                                 (unsigned int)(args.ringbuf_mib * 1024 * 1024));
    }

    if (args.no_perf_events) {
        bpf_program__set_autoload(skel->progs.perf_llc_refs,   false);
        bpf_program__set_autoload(skel->progs.perf_llc_misses, false);
    }

    /* Select exactly one NAPI RX kprobe target symbol when available.
     * Some kernels expose napi_poll, others __napi_poll, and forcing a
     * missing one causes intp_bpf__attach() to fail the whole profiler. */
    bpf_program__set_autoload(skel->progs.kp_napi_poll_enter,      false);
    bpf_program__set_autoload(skel->progs.krp_napi_poll_exit,      false);
    bpf_program__set_autoload(skel->progs.kp_napi_poll_alt_enter,  false);
    bpf_program__set_autoload(skel->progs.krp_napi_poll_alt_exit,  false);

    const char *nets_mode = "degraded(tx-only-no-napi-symbol)";
    int has_napi_poll = kernel_has_symbol("napi_poll");
    int has___napi_poll = kernel_has_symbol("__napi_poll");
    if (has_napi_poll) {
        bpf_program__set_autoload(skel->progs.kp_napi_poll_enter, true);
        bpf_program__set_autoload(skel->progs.krp_napi_poll_exit, true);
        nets_mode = "kprobe:napi_poll";
    } else if (has___napi_poll) {
        bpf_program__set_autoload(skel->progs.kp_napi_poll_alt_enter, true);
        bpf_program__set_autoload(skel->progs.krp_napi_poll_alt_exit, true);
        nets_mode = "kprobe:__napi_poll";
    } else if (args.verbose) {
        fprintf(stderr,
                "warn: neither napi_poll nor __napi_poll found; nets RX latency path disabled\n");
    }

    if (intp_bpf__load(skel)) {
        fprintf(stderr, "failed to load BPF: %s\n", strerror(errno));
        intp_bpf__destroy(skel);
        return 1;
    }

    /* ------- push config into the BPF map ------- */
    struct intp_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.system_wide      = target.n == 0 ? 1 : 0;
    /* The rest of a longer list is in descendant_tgids only. */
    cfg.num_target_pids  = target.n < INTP_MAX_PIDS ? target.n : INTP_MAX_PIDS;
    for (int i = 0; i < (int)cfg.num_target_pids; i++)
        cfg.target_pids[i] = (unsigned int)target.pids[i];

    unsigned int cfg_key = 0;
    if (bpf_map__update_elem(skel->maps.intp_cfg_map, &cfg_key, sizeof(cfg_key),
                             &cfg, sizeof(cfg), BPF_ANY) != 0) {
        fprintf(stderr, "failed to write intp_config: %s\n", strerror(errno));
        intp_bpf__destroy(skel);
        return 1;
    }

    /* ------- attach tracepoints / kprobes ------- */
    if (intp_bpf__attach(skel)) {
        fprintf(stderr, "failed to attach BPF programs: %s\n", strerror(errno));
        intp_bpf__destroy(skel);
        return 1;
    }

    /* ------- the processes of the target, in descendant_tgids ------- */
    if (target.n > 0 &&
        target_track(&target, bpf_map__fd(skel->maps.descendant_tgids)) != 0) {
        intp_bpf__destroy(skel);
        return 1;
    }

    /* ------- perf_event programs for llcmr ------- */
    cache_counters_t llc = {0};
    if (!args.no_perf_events
        && cache_counters_open(&llc, skel->progs.perf_llc_refs,
                               skel->progs.perf_llc_misses, -1,
                               CACHE_COUNTERS_WAKEUP
                               | (args.verbose ? CACHE_COUNTERS_VERBOSE : 0)) != 0
        && args.verbose)
        fprintf(stderr, "warn: no cache counters; llcmr will read '--'\n");

    /* ------- resctrl for mbw / llcocc -------
     * With explicit --pid (or --cgroup): create our own mon_group and assign
     * those tasks. Counters reflect only the targeted workload.
     * Without targets (system-wide mode): point at the resctrl root group.
     * The root group already contains every task on the box by default, so
     * its mon_data measures aggregate bandwidth/occupancy across the whole
     * system — including any co-runner injecting interference. */
    resctrl_group_t *rg = NULL;
    if (!args.no_resctrl && caps.resctrl_usable) {
        if (target.n > 0) {
            rg = resctrl_target_group(GROUP_NAME, target.cgroup, target.pids,
                                      (size_t)target.n);
        } else {
            rg = resctrl_use_root_group();
            if (!rg && args.verbose)
                fprintf(stderr, "warn: resctrl root group not readable; "
                                "mbw/llcocc will read '--'\n");
        }
    }

    /* ------- ring buffer ------- */
    intp_state_t state;
    memset(&state, 0, sizeof(state));
    g_state = &state;
    g_trace = args.trace;

    struct ring_buffer *rb =
        ring_buffer__new(bpf_map__fd(skel->maps.events),
                         handle_event, NULL, NULL);
    if (!rb) {
        fprintf(stderr, "failed to create ring_buffer: %s\n", strerror(errno));
        cache_counters_close(&llc);
        resctrl_destroy_group(rg);
        intp_bpf__destroy(skel);
        return 1;
    }

    /* ------- output header + main loop ------- */
    int is_tsv  = strcmp(args.output_fmt, "tsv") == 0;
    int is_json = strcmp(args.output_fmt, "json") == 0;
    int is_prom = strcmp(args.output_fmt, "prometheus") == 0;
    if (is_tsv && args.want_header)
        emit_tsv_header(stdout, &caps, args.no_perf_events, args.no_resctrl,
                        nets_mode);

    signal(SIGINT,  on_signal);
    signal(SIGTERM, on_signal);
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* The first interval starts with everything open (D34): the events since
     * the programs were attached are not part of it, and its bandwidth is the
     * difference to this first reading. */
    struct timespec start, tick;
    ring_buffer__consume(rb);
    memset(&state, 0, sizeof(state));
    clock_gettime(CLOCK_MONOTONIC, &start);
    tick = start;
    if (rg) (void)resctrl_read_mbm_delta(rg, &caps, args.interval_sec);

    const long interval_ms = (long)(args.interval_sec * 1000.0);
    const int  poll_ms     = interval_ms < 200 ? (int)interval_ms : 200;
    int        full_warned = 0;

    while (g_running) {
        ring_buffer__poll(rb, poll_ms);

        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double tick_elapsed = (double)(now.tv_sec  - tick.tv_sec)
                            + (double)(now.tv_nsec - tick.tv_nsec) / 1e9;
        if (tick_elapsed < args.interval_sec) continue;

        intp_sample_t sample;
        compute_sample(&state, &caps, tick_elapsed, caps.num_cores, &sample);
        if (llc.n == 0) sample.llcmr = NAN;     /* not a ratio of 0 (D34) */

        if (rg) {
            sample.mbw    = resctrl_read_mbm_delta(rg, &caps, tick_elapsed);
            sample.llcocc = resctrl_read_llcocc(rg, &caps);
        } else {
            sample.mbw = sample.llcocc = NAN;
        }

        if (is_tsv)  emit_tsv(stdout, &sample);
        if (is_json) {
            double t = (double)(now.tv_sec  - start.tv_sec)
                     + (double)(now.tv_nsec - start.tv_nsec) / 1e9;
            emit_json(stdout, &sample, t);
        }
        if (is_prom) emit_prometheus(stdout, &sample);

        if (skel->bss->untracked > 0 && !full_warned) {
            fprintf(stderr, "warning: the target has more than %u processes; "
                            "some of them do not count\n",
                    bpf_map__max_entries(skel->maps.descendant_tgids));
            full_warned = 1;
        }

        memset(&state, 0, sizeof(state));
        tick = now;

        if (args.duration_sec > 0.0) {
            double run = (double)(now.tv_sec  - start.tv_sec)
                       + (double)(now.tv_nsec - start.tv_nsec) / 1e9;
            if (run >= args.duration_sec) break;
        }
    }

    /* ------- cleanup ------- */
    ring_buffer__free(rb);
    cache_counters_close(&llc);
    resctrl_destroy_group(rg);
    intp_bpf__destroy(skel);
    target_free(&target);
    return 0;
}
