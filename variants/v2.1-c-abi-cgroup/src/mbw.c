/*
 * mbw.c -- memory bandwidth utilization, four-backend hierarchy.
 *
 *   1. mbw_perf_imc      Intel uncore IMC CAS_COUNT.RD/WR (CAP_SYS_ADMIN),
 *                        encoded from the kernel's sysfs cas_count aliases
 *   2. mbw_perf_amd_df   AMD Data Fabric DRAM data beats (CAP_SYS_ADMIN)
 *   3. mbw_perf_arm_cmn  ARM CMN HN-F memory traffic (CAP_SYS_ADMIN)
 *   4. mbw_resctrl_mbm   resctrl mbm_total_bytes fallback (when uncore PMU unavailable)
 *
 * Normalization: detected mem_bw_max_bps unless overridden by --mem-bw-max-bps.
 * Each backend reports its source via metric_sample_t.backend_id.
 */

#include "backend.h"
#include "detect.h"
#include "perfev.h"
#include "resctrl.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>


static long resolve_mem_bw_bps(void)
{
    const intp_target_t *t = intp_target_get();
    if (t && t->mem_bw_max_bps_override > 0) return t->mem_bw_max_bps_override;
    long bps = detect_memory_bandwidth_max_bps();
    if (detect_memory_bandwidth_is_guess())
        fprintf(stderr, "warning: mbw: 100 %% is a guess, %s; --mem-bw-max-bps "
                        "sets it\n", detect_memory_bandwidth_source());
    return bps;
}

/* ---- backend 1: resctrl MBM -------------------------------------------- */

static struct {
    int   valid;
    char  group[64];
    long  prev_bytes;
    long  max_bps;
    int   without;                      /* L3 domains with no count, now */
    int   fewest;                       /* and the fewest there were */
} mb;

static int resctrl_probe(void)
{
    const system_capabilities_t *c = detect_cached();
    if (!c->resctrl_usable) return -1;
    if (!c->has_rdt_mbm && !c->has_amd_qos && !c->has_arm_mpam) return -1;
    return 0;
}

static int resctrl_init_(void)
{
    /* With explicit --pid: own mon_group scoped to those tasks.
     * Without --pid: read the resctrl root group (system-wide) so a
     * stress-ng co-runner on neighbouring CPUs is captured. */
    /* Share the per-target mon_group with llcocc.c (D12): a cgroup/PID
     * target's tasks can be in only one RMID, so a private group here
     * would steal them from llcocc (or vice versa) and the loser reads 0. */
    const intp_target_t *t = intp_target_get();
    if (resctrl_target_group_acquire(t ? t->pids : NULL,
                                     t ? (size_t)t->n_pids : 0,
                                     t ? t->cgroup_path : NULL,
                                     mb.group, sizeof(mb.group)) != 0)
        return -1;
    long b = resctrl_read_mbm_total(mb.group, &mb.without);
    /* On AMD the group of a target has no count before its first traffic. */
    int  idle = mb.without > 0 && t && (t->n_pids > 0 || t->cgroup_path);
    if (b < 0 && !idle) { resctrl_target_group_release(); return -1; }
    mb.prev_bytes = b;
    mb.fewest     = mb.without;
    mb.max_bps    = resolve_mem_bw_bps();
    mb.valid      = 1;
    return 0;
}

static int resctrl_read_(metric_sample_t *out, double interval_sec)
{
    if (!mb.valid || interval_sec <= 0) return -1;
    /* Keep the mon_group current with the cgroup's live members (late-spawned
     * workers, migrations); no-op when system-wide or for a PID list. */
    int held = resctrl_target_group_rescan(intp_target_get()->cgroup_path);
    int  without;
    long now = resctrl_read_mbm_total(mb.group, &without);
    if (now < 0) return -1;
    /* A domain that loses its count or gets it back changes the sum by all the
     * bytes that it ever had, and in between its traffic is not known. The
     * default group also loses the bytes of a group that somebody removes. */
    int  same  = without == mb.without && now >= mb.prev_bytes;
    long delta = now - mb.prev_bytes;
    mb.prev_bytes = now;
    mb.without    = without;
    if (without < mb.fewest) mb.fewest = without;
    if (held != 0 || !same || without > mb.fewest) return METRIC_REBASED;
    double bps = (double)delta / interval_sec;
    double v   = bps / (double)mb.max_bps * 100.0;
    if (v < 0.0)  v = 0.0;
    if (v > 99.0) v = 99.0;
    out->value      = v;
    out->status     = METRIC_STATUS_OK;
    out->backend_id = "resctrl_mbm";
    out->note       = NULL;
    return 0;
}

static void resctrl_cleanup_(void)
{
    if (mb.valid) {
        resctrl_target_group_release();
        mb.valid = 0;
    }
}

/* ---- shared perf-uncore helper ------------------------------------------ */

typedef int (*open_pmu_fn)(int **fds_out);

static struct {
    int       valid;
    int      *fds;
    int       n_fds;
    struct perfev_count *prev, *now;
    long      max_bps;
    const char *backend_id;
    double    beat_bytes;
    const char *encoding_note;   /* per-sample note, or NULL */
} pu;

static void pu_cleanup(void);

/* Takes over the array fds. */
static int pu_adopt(int *fds, int n, const char *id, double beat_bytes)
{
    pu.fds        = fds;
    pu.n_fds      = n;
    pu.beat_bytes = beat_bytes;
    pu.backend_id = id;
    pu.max_bps    = resolve_mem_bw_bps();
    pu.prev       = calloc((size_t)n, sizeof(*pu.prev));
    pu.now        = calloc((size_t)n, sizeof(*pu.now));
    pu.encoding_note = NULL;
    pu.valid = 1;
    int rc = pu.prev && pu.now ? 0 : -1;
    for (int i = 0; rc == 0 && i < n; i++)
        rc = perfev_read_count(fds[i], &pu.prev[i]);
    if (rc != 0) pu_cleanup();
    return rc;
}

static int pu_init_with(open_pmu_fn fn, const char *id, double beat_bytes)
{
    int *fds = NULL;
    int  n   = fn(&fds);
    if (n <= 0) return -1;
    return pu_adopt(fds, n, id, beat_bytes);
}

static int pu_read(metric_sample_t *out, double interval_sec)
{
    if (!pu.valid || interval_sec <= 0) return -1;
    double bytes_per_sec = 0.0;
    int    fell = 0;
    /* Without one of them the sum is too low: then there is no value, and the
     * next one covers this time too. The sum used to be that of the events,
     * also when they had to take turns (D39). */
    for (int i = 0; i < pu.n_fds; i++) {
        if (perfev_read_count(pu.fds[i], &pu.now[i]) != 0) return -1;
        fell |= pu.now[i].value < pu.prev[i].value;
    }
    for (int i = 0; !fell && i < pu.n_fds; i++) {
        double rate = perfev_rate(&pu.prev[i], &pu.now[i]);
        if (rate < 0.0) return -1;
        bytes_per_sec += rate * pu.beat_bytes;
    }
    struct perfev_count *done = pu.prev;
    pu.prev = pu.now;
    pu.now  = done;
    /* A count falls when a suspend sets the register of the PMU to 0. The
     * difference used to wrap around, and mbw read 99. */
    if (fell) return METRIC_REBASED;
    double v = bytes_per_sec / (double)pu.max_bps * 100.0;
    if (v < 0.0)  v = 0.0;
    if (v > 99.0) v = 99.0;
    out->value      = v;
    out->status     = METRIC_STATUS_OK;
    out->backend_id = pu.backend_id;
    out->note       = pu.encoding_note;
    return 0;
}

static void pu_cleanup(void)
{
    if (!pu.valid) return;
    for (int i = 0; i < pu.n_fds; i++) perfev_close(pu.fds[i]);
    free(pu.fds);
    free(pu.prev);
    free(pu.now);
    pu.fds   = NULL;
    pu.prev  = pu.now = NULL;
    pu.n_fds = 0;
    pu.encoding_note = NULL;
    pu.valid = 0;
}

/* The uncore memory-controller PMUs (Intel IMC, AMD Data Fabric, ARM CMN)
 * count TOTAL socket DRAM traffic -- they physically cannot attribute
 * bandwidth to a cgroup or a PID set. Reject them for any sub-system
 * target so the resctrl mbm backend (per-RMID, isolatable) is selected
 * instead (D12: before this guard, a cgroup target's mbw was silently
 * the SYSTEM-WIDE figure -- an idle cgroup read ~58% while the kernel's
 * own per-RMID mon_group read 0%). */
static int uncore_target_is_system_wide(void)
{
    const intp_target_t *t = intp_target_get();
    return !t || (!t->cgroup_path && t->n_pids == 0);
}

/* ---- backend 2: Intel uncore IMC --------------------------------------- */

static int imc_probe(void)
{
    const system_capabilities_t *c = detect_cached();
    if (!uncore_target_is_system_wide()) return -1;
    if (c->vendor != VENDOR_INTEL)     return -1;
    if (!c->perf_uncore_imc)           return -1;
    if (c->perf_paranoid > -1 && geteuid() != 0) return -1;
    return 0;
}

/* CAS_COUNT encoding from the kernel's cas_count_{read,write} aliases, or
 * their per-sub-channel _sch0/_sch1 split (Granite Rapids, Sierra Forest),
 * and their scale. The fixed Skylake-SP encoding is used only when the
 * kernel has no cas_count alias at all; it matches the kernel on SNB-EP
 * through Skylake-SP only, so it is announced once and marks the samples.
 * Aliases that exist but cannot be used reject the backend, leaving mbw to
 * the next backend, rather than guess an encoding. */
static int imc_init(void)
{
    struct perfev_imc_encoding enc;
    int *fds = NULL;
    int  n   = perfev_open_uncore_imc_intel(&fds, &enc);
    if (n <= 0) {
        if (errno == EINVAL && enc.bad_pmu[0])
            fprintf(stderr, "warning: mbw: %s: unusable or unknown cas_count "
                            "aliases; perf_uncore_imc not used\n",
                    enc.bad_pmu);
        return -1;
    }
    if (pu_adopt(fds, n, "perf_uncore_imc", enc.bytes_per_count) != 0)
        return -1;
    if (enc.source == PERFEV_IMC_FIXED_SKX) {
        fprintf(stderr, "warning: mbw: uncore_imc has no cas_count aliases; "
                        "using the fixed Skylake-SP CAS_COUNT encoding "
                        "(event 0x04, umask 0x03/0x0c), which is right only "
                        "on Skylake-SP and older servers\n");
        pu.encoding_note = "imc_fixed_encoding";
    }
    return 0;
}

/* ---- backend 3: AMD Data Fabric ---------------------------------------- */

static int amd_df_probe(void)
{
    const system_capabilities_t *c = detect_cached();
    if (!uncore_target_is_system_wide()) return -1;
    if (c->vendor != VENDOR_AMD) return -1;
    if (!c->perf_amd_df)          return -1;
    if (c->perf_paranoid > -1 && geteuid() != 0) return -1;
    return 0;
}

static int amd_df_init(void) { return pu_init_with(perfev_open_amd_df,
                                                    "perf_amd_df", 64.0); }

/* ---- backend 4: ARM CMN ------------------------------------------------ */

static int arm_cmn_probe(void)
{
    const system_capabilities_t *c = detect_cached();
    if (!uncore_target_is_system_wide()) return -1;
    if (c->vendor != VENDOR_ARM) return -1;
    if (!c->perf_arm_cmn)         return -1;
    if (c->perf_paranoid > -1 && geteuid() != 0) return -1;
    return 0;
}

static int arm_cmn_init(void) { return pu_init_with(perfev_open_arm_cmn,
                                                     "perf_arm_cmn", 64.0); }

/* ---- registration ------------------------------------------------------ */

static backend_t b_resctrl = {
    .backend_id  = "resctrl_mbm",
    .description = "resctrl mbm_total_bytes summed across L3 domains",
    .probe = resctrl_probe, .init = resctrl_init_,
    .read  = resctrl_read_, .cleanup = resctrl_cleanup_,
};
static backend_t b_imc = {
    .backend_id  = "perf_uncore_imc",
    .description = "Intel uncore IMC CAS_COUNT.RD+WR (CAP_SYS_ADMIN)",
    .probe = imc_probe, .init = imc_init,
    .read  = pu_read,    .cleanup = pu_cleanup,
};
static backend_t b_amd_df = {
    .backend_id  = "perf_amd_df",
    .description = "AMD Data Fabric DRAM data beats, Zen to Zen 3 (CAP_SYS_ADMIN)",
    .probe = amd_df_probe, .init = amd_df_init,
    .read  = pu_read,       .cleanup = pu_cleanup,
};
static backend_t b_arm_cmn = {
    .backend_id  = "perf_arm_cmn",
    .description = "ARM CMN HN-F memory traffic (CAP_SYS_ADMIN)",
    .probe = arm_cmn_probe, .init = arm_cmn_init,
    .read  = pu_read,        .cleanup = pu_cleanup,
};

static metric_t m = {
    .metric_name = "mbw",
    .backends    = { &b_imc, &b_amd_df, &b_arm_cmn, &b_resctrl },
    .n_backends  = 4,
};

metric_t *metric_mbw(void) { return &m; }
