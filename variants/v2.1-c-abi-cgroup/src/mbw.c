/*
 * mbw.c -- memory bandwidth utilization, four-backend hierarchy.
 *
 *   1. mbw_perf_imc      Intel uncore IMC CAS_COUNT.RD/WR (CAP_PERFMON),
 *                        encoded from the kernel's sysfs cas_count aliases
 *   2. mbw_perf_amd_df   AMD Data Fabric DRAM data beats of every memory
 *                        channel, Zen to Zen 3 (CAP_PERFMON)
 *   3. mbw_perf_arm_cmn  ARM CMN HN-F requests to the memory controllers
 *                        (CAP_PERFMON)
 *   4. mbw_resctrl_mbm   resctrl mbm_total_bytes fallback (when uncore PMU unavailable)
 *
 * Normalization: detected mem_bw_max_bps unless overridden by --mem-bw-max-bps.
 * Each backend reports its source via metric_sample_t.backend_id.
 */

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "backend.h"
#include "detect.h"
#include "perfev.h"
#include "resctrl.h"

static long resolve_mem_bw_bps(void)
{
    const intp_target_t *t = intp_target_get();

    if (t && t->mem_bw_max_bps_override > 0) return t->mem_bw_max_bps_override;
    return detect_memory_bandwidth_max_bps();
}

/* Per-sample note: flag a guessed ceiling (C34) unless the operator supplied
 * --mem-bw-max-bps. */
static const char *ceiling_note(void)
{
    const intp_target_t *t = intp_target_get();

    if (t && t->mem_bw_max_bps_override > 0) return NULL;
    return detect_memory_bandwidth_is_fallback() ? "ceiling_fallback" : NULL;
}

/* ---- backend 1: resctrl MBM -------------------------------------------- */

#define MBM_TOTAL "mbm_total_bytes"

static struct {
    int valid;
    struct resctrl_event mbm;
    long max_bps;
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
    /* Share the per-target mon_groups with the llcocc backend: a
     * cgroup/PID target's tasks can be in only one RMID, so a private
     * group here would steal them from llcocc (or vice versa). The
     * uncore-PMU backends own the system-wide case; for a cgroup/PID
     * target the shared groups scope mbm_total_bytes to those tasks. */
    const intp_target_t *t = intp_target_get();
    unsigned long long held;
    double bps;

    if (resctrl_target_group_acquire(t ? t->pids : NULL,
                                     t ? (size_t)t->n_pids : 0, 0,
                                     t ? t->cgroup_path : NULL) != 0)
        return -1;
    if (resctrl_read_event(MBM_TOTAL, &mb.mbm, intp_now(), 0, &held, &bps) <
        0) {
        resctrl_target_group_release();
        return -1;
    }
    mb.max_bps = resolve_mem_bw_bps();
    mb.valid = 1;
    return 0;
}

static int resctrl_read_(metric_sample_t *out, double interval_sec)
{
    if (!mb.valid || interval_sec <= 0) return -1;
    /* Keep the shared mon_groups current with the target's live members
     * (late-spawned workers, migrations): cheap, and a no-op when
     * system-wide. */
    double began = intp_now(), bps;
    int held = resctrl_target_group_rescan(&mb.mbm);
    unsigned long long now;
    int rc = resctrl_read_event(MBM_TOTAL, &mb.mbm, began, interval_sec, &now,
                                &bps);

    /* What a thread outside the group moved is in no sample. */
    if (rc == 0 && held != 0) rc = METRIC_REBASED;
    if (rc != 0) return rc;

    double v = bps / (double)mb.max_bps * 100.0;

    if (v < 0.0) v = 0.0;
    if (v > 99.0) v = 99.0;
    out->value = v;
    out->status = METRIC_STATUS_OK;
    out->backend_id = "resctrl_mbm";
    out->note = ceiling_note();
    return 0;
}

static void resctrl_cleanup_(void)
{
    if (mb.valid) {
        resctrl_event_free(&mb.mbm);
        resctrl_target_group_release();
        mb.valid = 0;
    }
}

/* ---- shared perf-uncore helper ------------------------------------------ */

typedef int (*open_pmu_fn)(int **fds_out);

static struct {
    int valid;
    struct perfev_set set;
    long max_bps;
    const char *backend_id;
    double beat_bytes;
    /* Per-sample note when no ceiling note applies, or NULL. */
    const char *encoding_note;
} pu;

static int pu_adopt(int *fds, int n, const char *id, double beat_bytes)
{
    int rc = perfev_set_alloc(&pu.set, n);

    for (int i = 0; i < n; i++) {
        if (rc == 0)
            pu.set.v[i].fd = fds[i];
        else
            perfev_close(fds[i]);
    }
    free(fds);
    if (rc != 0 || perfev_set_start(&pu.set) != 0) {
        perfev_set_free(&pu.set);
        return -1;
    }
    pu.beat_bytes = beat_bytes;
    pu.backend_id = id;
    pu.max_bps = resolve_mem_bw_bps();
    pu.encoding_note = NULL;
    pu.valid = 1;
    perfev_set_watch_cpus(&pu.set, true);
    pu.set.stops_count = detect_cgroup_stops_uncore();
    return 0;
}

static int pu_init_with(open_pmu_fn fn, const char *id, double beat_bytes)
{
    int *fds = NULL;
    int n = fn(&fds);

    if (n <= 0) return -1;
    return pu_adopt(fds, n, id, beat_bytes);
}

static int pu_read(metric_sample_t *out, double interval_sec)
{
    double count;

    if (!pu.valid || interval_sec <= 0) return -1;

    int rc = perfev_set_read(&pu.set, interval_sec, &count);

    if (perfev_set_outdated(&pu.set)) return METRIC_REOPEN;
    if (rc != 0) return -1;
    perfev_set_advance(&pu.set);

    double bytes_per_sec = count * pu.beat_bytes / interval_sec;
    double v = bytes_per_sec / (double)pu.max_bps * 100.0;

    if (v < 0.0) v = 0.0;
    if (v > 99.0) v = 99.0;
    out->value = v;
    out->status = METRIC_STATUS_OK;
    out->backend_id = pu.backend_id;
    out->note = ceiling_note();
    if (!out->note) out->note = pu.encoding_note;
    return 0;
}

static void pu_cleanup(void)
{
    if (!pu.valid) return;
    perfev_set_free(&pu.set);
    pu.encoding_note = NULL;
    pu.valid = 0;
}

/* The uncore memory-controller PMUs (Intel IMC, AMD Data Fabric, ARM CMN)
 * count TOTAL socket DRAM traffic -- they cannot attribute bandwidth to a
 * cgroup or a PID set. Reject them for any sub-system target so the resctrl
 * mbm backend (per-RMID, isolatable) is selected instead. Before D12 the
 * chain preferred IMC unconditionally, and an idle cgroup read the bandwidth of
 * the host. On a host without RDT the mbw of a cgroup has no value. */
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
    if (c->vendor != VENDOR_INTEL) return -1;
    if (!c->perf_uncore_imc) return -1;
    if (c->perf_paranoid > -1 && !perfev_privileged()) return -1;
    return 0;
}

/* CAS_COUNT encoding from the kernel's cas_count_{read,write} aliases,
 * or their per-sub-channel _sch0/_sch1 split (Granite Rapids, Sierra
 * Forest), and their scale. The fixed Skylake-SP encoding is
 * used only when the kernel has no cas_count alias at all; it matches
 * the kernel on SNB-EP through Skylake-SP only, so it is announced once
 * and marks the samples. Aliases that exist but cannot be used reject
 * the backend, leaving mbw to resctrl_mbm, rather than guess an
 * encoding. */
static int imc_init(void)
{
    struct perfev_imc_encoding enc;
    int *fds = NULL;
    int n = perfev_open_uncore_imc_intel(&fds, &enc);

    if (n <= 0) {
        if (errno == EINVAL && enc.bad_pmu[0])
            fprintf(stderr,
                    "warning: mbw: %s: unusable or unknown "
                    "cas_count aliases; perf_uncore_imc not "
                    "used\n",
                    enc.bad_pmu);
        return -1;
    }
    if (pu_adopt(fds, n, "perf_uncore_imc", enc.bytes_per_count) != 0)
        return -1;
    if (enc.source == PERFEV_IMC_FIXED_SKX) {
        fprintf(stderr, "warning: mbw: uncore_imc has no cas_count aliases; "
                        "using the fixed Skylake-SP CAS_COUNT encoding "
                        "(event 0x04, umask 0x03/0x0c), which is right "
                        "only on Skylake-SP and older servers\n");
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
    if (!c->perf_amd_df) return -1;
    if (c->perf_paranoid > -1 && !perfev_privileged()) return -1;
    return 0;
}

static int amd_df_init(void)
{
    return pu_init_with(perfev_open_amd_df, "perf_amd_df", 64.0);
}

/* ---- backend 4: ARM CMN ------------------------------------------------ */

static int arm_cmn_probe(void)
{
    const system_capabilities_t *c = detect_cached();

    if (!uncore_target_is_system_wide()) return -1;
    if (c->vendor != VENDOR_ARM) return -1;
    if (!c->perf_arm_cmn) return -1;
    if (c->perf_paranoid > -1 && !perfev_privileged()) return -1;
    return 0;
}

static int arm_cmn_init(void)
{
    return pu_init_with(perfev_open_arm_cmn, "perf_arm_cmn", 64.0);
}

/* ---- registration ------------------------------------------------------ */

static backend_t b_resctrl = {
    .backend_id  = "resctrl_mbm",
    .description = "resctrl mbm_total_bytes summed across L3 domains",
    .probe = resctrl_probe, .init = resctrl_init_,
    .read  = resctrl_read_, .cleanup = resctrl_cleanup_,
};
static backend_t b_imc = {
    .backend_id  = "perf_uncore_imc",
    .description = "Intel uncore IMC CAS_COUNT.RD+WR (CAP_PERFMON)",
    .scope       = "system",
    .probe = imc_probe, .init = imc_init,
    .read  = pu_read, .cleanup = pu_cleanup,
};
static backend_t b_amd_df = {
    .backend_id  = "perf_amd_df",
    .description = "AMD Data Fabric DRAM data beats (CAP_PERFMON)",
    .scope       = "system",
    .probe = amd_df_probe, .init = amd_df_init,
    .read  = pu_read, .cleanup = pu_cleanup,
};
static backend_t b_arm_cmn = {
    .backend_id  = "perf_arm_cmn",
    .description = "ARM CMN HN-F requests to the memory (CAP_PERFMON)",
    .scope       = "system",
    .probe = arm_cmn_probe, .init = arm_cmn_init,
    .read  = pu_read, .cleanup = pu_cleanup,
};

static metric_t m = {
    .metric_name = "mbw",
    .backends    = { &b_imc, &b_amd_df, &b_arm_cmn, &b_resctrl },
    .n_backends  = 4,
};

metric_t *metric_mbw(void) { return &m; }
