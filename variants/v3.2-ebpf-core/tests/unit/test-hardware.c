/*
 * test-hardware.c -- which value each hardware metric has, and when it has
 * none (D45). The functions of perfev.c and resctrl.c are stand-ins here: their
 * own tests are those of V2.1, which has the same files.
 */

#include "check.h"
#include "count.h"
#include "detect.h"
#include "hardware.h"

#include <string.h>

/* ---- the stand-ins ------------------------------------------------------- */

static double now = 1000.0;
static system_capabilities_t caps;
static struct hw h;

static struct {
    bool refuse, no_clock, unreadable, outdated;
    int family, opened, closed;
    int clocks, by_clock;           /* opened, and read */
    double loads, misses;           /* since the start */
    double base_loads, base_misses;
} pmu;

static struct {
    bool refuse, no_mbm, unreadable;
    int groups, rebased, moved;     /* the last two for one sample each */
    double bytes, base, occupancy;
    int counting;
} rdt;

double intp_now(void) { return now; }
const system_capabilities_t *detect_cached(void) { return &caps; }

int perfev_open_llc_cache(pid_t pid, int cpu, int *l, int *m)
{
    (void)pid, (void)cpu, (void)l, (void)m;
    abort();
}

int perfev_open_llc_cache_cgroup(int fd, int cpu, int *l, int *m)
{
    (void)fd, (void)cpu, (void)l, (void)m;
    abort();
}

int perfev_open_llc_misses_cgroup(int fd, int cpu, int *clock, int *m)
{
    (void)fd, (void)cpu, (void)clock, (void)m;
    abort();
}

int perfev_open_cpus(pid_t pid, perfev_open_fn open_pair, struct perfev_set *l,
                     struct perfev_set *m)
{
    CHECK(pid >= 0);
    if (open_pair == perfev_open_llc_misses_cgroup) {
        CHECK(l == &h.clocks && m == &h.timed_misses);
        if (pmu.no_clock) return -1;
        pmu.clocks++;
        return pmu.family;
    }
    CHECK(open_pair == perfev_open_llc_cache_cgroup);
    CHECK(l == &h.loads && m == &h.misses);
    if (pmu.refuse) return -1;
    pmu.opened++;
    return pmu.family;
}

int perfev_open_target(const pid_t *pids, int n, const char *cgroup,
                       perfev_open_fn open_pair, struct perfev_set *l,
                       struct perfev_set *m)
{
    (void)pids, (void)n, (void)l, (void)m;
    CHECK(open_pair == perfev_open_llc_cache && !cgroup);
    if (pmu.refuse) return -1;
    pmu.opened++;
    return pmu.family;
}

int perfev_pair_start(struct perfev_set *l, struct perfev_set *m)
{
    (void)l, (void)m;
    pmu.base_loads  = pmu.loads;
    pmu.base_misses = pmu.misses;
    return 0;
}

int perfev_pair_read(struct perfev_set *l, struct perfev_set *m, double *n_loads,
                     double *n_misses)
{
    (void)l, (void)m;
    *n_loads  = pmu.loads - pmu.base_loads;
    *n_misses = pmu.misses - pmu.base_misses;
    return pmu.unreadable ? -1 : 0;
}

/* Not for a cgroup: the time of its counters can go on without it (D59). */
int perfev_set_read(struct perfev_set *s, double interval, double *events)
{
    CHECK(interval > 0.0 && s == &h.misses && !h.target.cgroup_path);
    *events = pmu.misses - pmu.base_misses;
    return pmu.unreadable ? -1 : 0;
}

int perfev_clocked_read(struct perfev_set *clocks, struct perfev_set *s,
                        double interval, double *events)
{
    CHECK(interval > 0.0 && clocks == &h.clocks && s == &h.timed_misses);
    pmu.by_clock++;
    *events = pmu.misses - pmu.base_misses;
    return pmu.unreadable ? -1 : 0;
}

void perfev_set_advance(struct perfev_set *s)
{
    (void)s;
    pmu.base_loads  = pmu.loads;
    pmu.base_misses = pmu.misses;
}

bool perfev_set_outdated(const struct perfev_set *s) { (void)s; return pmu.outdated; }
void perfev_set_free(struct perfev_set *s) { (void)s; pmu.closed++; }

int resctrl_target_group_acquire(const pid_t *pids, size_t n,
                                 unsigned long long listed_at, const char *cgroup)
{
    CHECK(pids ? n == 1 && !cgroup && listed_at == 7 : n == 0 && listed_at == 0);
    if (rdt.refuse) return -1;
    rdt.groups++;
    return 0;
}

int resctrl_target_group_rescan(const struct resctrl_event *ev)
{
    (void)ev;
    return rdt.moved ? -1 : 0;
}

void resctrl_target_group_release(void) { rdt.groups--; }
void resctrl_event_free(struct resctrl_event *ev) { ev->counting = 0; }

int resctrl_read_event(const char *file, struct resctrl_event *ev, double began,
                       double sec, unsigned long long *held, double *per_sec)
{
    ev->counting = rdt.counting;
    if (strcmp(file, "llc_occupancy") == 0) {
        *held = (unsigned long long)rdt.occupancy;
        return rdt.unreadable ? -1 : 0;
    }
    CHECK(began == now);
    if (rdt.unreadable || rdt.no_mbm) return -1;
    *per_sec = sec > 0.0 ? (rdt.bytes - rdt.base) / sec : 0.0;
    rdt.base = rdt.bytes;
    return rdt.rebased ? METRIC_REBASED : 0;
}

/* ---- the cases ----------------------------------------------------------- */

#define ALL (HW_CACHE | HW_MISS_TRAFFIC | HW_RESCTRL)

static const struct hw_target a_cgroup = { .cgroup_path = "/" };
static struct hw_sample s;

/* An Intel host with all of it. */
static void start(const struct hw_target *t, int what)
{
    hw_close(&h);
    caps = (system_capabilities_t){
        .vendor = VENDOR_INTEL, .env = ENV_BAREMETAL, .perf_usable = 1,
        .has_rdt_cmt = 1, .has_rdt_mbm = 1, .resctrl_usable = 1,
    };
    memset(&pmu, 0, sizeof(pmu));
    memset(&rdt, 0, sizeof(rdt));
    rdt.counting = 1;
    rdt.occupancy = 3e6;
    hw_open(&h, t, what);
}

/* One second later: 1000 loads with 250 misses, and 5 MB from memory. */
static void second(void)
{
    now += 1.0;
    pmu.loads  += 1000.0;
    pmu.misses += 250.0;
    rdt.bytes  += 5e6;
    hw_read(&h, &s);
}

static void test_all(void)
{
    const pid_t pid = 42;
    const struct hw_target targets[] = {
        a_cgroup, { .pids = &pid, .n_pids = 1, .listed_at = 7 }, { .n_pids = 0 },
    };

    for (size_t i = 0; i < 3; i++) {
        start(&targets[i], ALL);
        second();
        NEAR(s.miss_ratio, 25.0);
        NEAR(s.miss_bps, 16000.0);
        NEAR(s.mbm_bps, 5e6);
        NEAR(s.occupancy, 3e6);
        CHECK(pmu.clocks == (i == 0) && pmu.by_clock == (i == 0));
        hw_close(&h);
        CHECK(rdt.groups == 0);
    }
}

/* Without the clocks there is no traffic, and the ratio goes on. */
static void test_no_clock(void)
{
    start(&a_cgroup, HW_CACHE);
    second();
    NEAR(s.miss_ratio, 25.0);
    NONE(s.miss_bps);
    CHECK(pmu.clocks == 0);

    pmu.no_clock = true;
    hw_open(&h, &a_cgroup, HW_CACHE | HW_MISS_TRAFFIC);
    second();
    NEAR(s.miss_ratio, 25.0);
    NONE(s.miss_bps);
    second();
    NEAR(s.miss_ratio, 25.0);
    NONE(s.miss_bps);
    CHECK(pmu.by_clock == 0);
}

/* What is not wanted is not opened. */
static void test_none(void)
{
    start(&a_cgroup, 0);
    second();
    NONE(s.miss_ratio);
    NONE(s.miss_bps);
    NONE(s.mbm_bps);
    NONE(s.occupancy);
    CHECK(pmu.opened == 0 && rdt.groups == 0);
}

static void test_idle(void)
{
    start(&a_cgroup, ALL);
    now += 1.0;
    hw_read(&h, &s);
    NEAR(s.miss_ratio, 0.0);
    NEAR(s.miss_bps, 0.0);
    NEAR(s.mbm_bps, 0.0);
}

/* After a reading that failed, the next one is over both seconds. */
static void test_unreadable(void)
{
    start(&a_cgroup, ALL);
    second();
    pmu.unreadable = rdt.unreadable = true;
    second();
    NONE(s.miss_ratio);
    NONE(s.miss_bps);
    NONE(s.mbm_bps);
    NONE(s.occupancy);
    pmu.unreadable = rdt.unreadable = false;
    second();
    NEAR(s.miss_ratio, 25.0);
    NEAR(s.miss_bps, 16000.0);
    NEAR(s.mbm_bps, 5e6);
}

/* A CPU came online: other counters, and no value for the second in between. */
static void test_outdated(void)
{
    start(&a_cgroup, HW_CACHE | HW_MISS_TRAFFIC);
    pmu.outdated = true;
    second();
    NONE(s.miss_ratio);
    NONE(s.miss_bps);
    CHECK(pmu.opened == 2);
    pmu.outdated = false;
    second();
    NEAR(s.miss_ratio, 25.0);
    NEAR(s.miss_bps, 16000.0);

    /* They cannot be opened at once. */
    pmu.outdated = pmu.refuse = true;
    second();
    NONE(s.miss_ratio);
    pmu.outdated = false;
    second();
    NONE(s.miss_ratio);
    pmu.refuse = false;
    second();
    NONE(s.miss_ratio);
    second();
    NEAR(s.miss_ratio, 25.0);
    NEAR(s.miss_bps, 16000.0);
}

/* A thread was out of the group: what it did is not in the count. */
static void test_moved(void)
{
    start(&a_cgroup, HW_RESCTRL);
    rdt.moved = 1;
    second();
    NONE(s.mbm_bps);
    NONE(s.occupancy);
    rdt.moved = 0;
    second();
    NEAR(s.mbm_bps, 5e6);
    NEAR(s.occupancy, 3e6);
    rdt.rebased = 1;
    second();
    NONE(s.mbm_bps);
    rdt.rebased = 0;
    second();
    NEAR(s.mbm_bps, 5e6);
    rdt.counting = 0;
    second();
    NONE(s.occupancy);
}

static void test_other_cpus(void)
{
    /* The cores of AMD count the L2 with it: the ratio is one of that. */
    start(&a_cgroup, 0);
    caps.vendor = VENDOR_AMD;
    caps.has_rdt_cmt = caps.has_rdt_mbm = 0;
    caps.has_amd_qos = 1;
    hw_open(&h, &a_cgroup, ALL);
    second();
    CHECK(h.lower_level && !h.generic);
    NEAR(s.miss_ratio, 25.0);
    NONE(s.miss_bps);
    NEAR(s.mbm_bps, 5e6);

    /* On ARM the generic events can be of any level, the others not. */
    caps.vendor = VENDOR_ARM;
    pmu.family  = PERFEV_LLC_ARCH;
    hw_open(&h, &a_cgroup, ALL);
    second();
    CHECK(h.lower_level && h.generic);
    NONE(s.miss_bps);
    pmu.family = PERFEV_LLC_LL;
    hw_open(&h, &a_cgroup, ALL);
    second();
    CHECK(!h.lower_level);
    NEAR(s.miss_bps, 16000.0);

    /* A guest has the generic ones, and without a PMU of its own they may be
     * there and not count. */
    caps.vendor = VENDOR_INTEL;
    caps.env    = ENV_VM;
    caps.pmu_passthrough = 1;
    pmu.family  = PERFEV_LLC_ARCH;
    hw_open(&h, &a_cgroup, ALL);
    second();
    CHECK(h.generic && !h.lower_level);
    NEAR(s.miss_ratio, 25.0);
    NEAR(s.miss_bps, 16000.0);
    caps.pmu_passthrough = 0;
    second();
    NONE(s.miss_ratio);
    NEAR(s.miss_bps, 16000.0);
}

/* A host with one of the two events, or where the kernel refuses the group. */
static void test_part_of_resctrl(void)
{
    start(&a_cgroup, 0);
    rdt.no_mbm = true;
    hw_open(&h, &a_cgroup, HW_RESCTRL);
    second();
    NONE(s.mbm_bps);
    NEAR(s.occupancy, 3e6);

    rdt.no_mbm = false;
    caps.has_rdt_cmt = 0;
    hw_open(&h, &a_cgroup, HW_RESCTRL);
    second();
    NEAR(s.mbm_bps, 5e6);
    NONE(s.occupancy);

    rdt.refuse = true;
    hw_open(&h, &a_cgroup, HW_RESCTRL);
    second();
    NONE(s.mbm_bps);
    hw_close(&h);
    CHECK(rdt.groups == 0);
}

int main(void)
{
    test_all();
    test_none();
    test_no_clock();
    test_idle();
    test_unreadable();
    test_outdated();
    test_moved();
    test_other_cpus();
    test_part_of_resctrl();
    return report("test-hardware");
}
