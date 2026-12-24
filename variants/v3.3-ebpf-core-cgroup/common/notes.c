/*
 * notes.c -- see notes.h.
 */

#include "notes.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>

#include "procutil.h"

/* Persistent memory has no request queue, and so no block_rq_* events. */
static bool has_pmem(void)
{
    DIR *d = procutil_opendir("/sys/block");
    struct dirent *e;
    bool found = false;

    if (!d) return false;
    while (!found && (e = readdir(d)) != NULL)
        found = strncmp(e->d_name, "pmem", 4) == 0;
    closedir(d);
    return found;
}

void print_notes(const system_capabilities_t *caps, const struct hw *hw,
                 bool mem_bw_given)
{
    const bool processes = hw->target.n_pids > 0;
    const bool target = processes || hw->target.cgroup_path;

    if (hw->target.listed_at)
        fprintf(stderr, "note: only the processes that the cgroup has now, and "
                        "what they start, are the target (v3.3 follows the "
                        "cgroup)\n");
    if (processes)
        fprintf(stderr, "note: netp, nets%s: of the whole host, not only of the "
                        "target\n"
                        "note: blk: without what the kernel writes back later\n",
                hw->what & HW_MISS_TRAFFIC
                    ? ", schedlat, psi_mem, psi_io, steal" : "");
    if (caps->nic_speed_bps <= 0)
        fprintf(stderr,
                "note: netp: 100 %% is a guess, 1 Gbit/s: the speed of %s is not "
                "known (--nic-speed-bps sets it)\n",
                caps->default_iface[0] ? caps->default_iface : "the network");
    if (has_pmem())
        fprintf(stderr, "note: blk: without the pmem disks, whose I/O the BPF "
                        "programs do not see\n");
    if (hw->has_mbm && !mem_bw_given && detect_memory_bandwidth_is_fallback())
        fprintf(stderr,
                "note: mbw: 100 %% is a guess, %s (--mem-bw-max-bps sets it)\n",
                detect_memory_bandwidth_source());
    if (hw->cache == CACHE_OPEN && hw->lower_level)
        fprintf(stderr, "note: llcmr: not of the last-level cache, which the "
                        "cores of this CPU do not count\n");
    else if (hw->cache == CACHE_OPEN && hw->generic)
        fprintf(stderr, "note: llcmr: from the generic cache events, not "
                        "comparable with other hosts\n");
    /* While a CPU has counters of a cgroup or of a process, the kernel does
     * extra work at each change to or from it there (D40). */
    if (hw->cache == CACHE_OPEN && target)
        fprintf(stderr, "note: llcmr%s: the counters can change a network load, "
                        "and then read too low\n",
                hw->what & HW_MISS_TRAFFIC ? ", membw_est" : "");
    if (detect_kernel_before(5, 16))
        fprintf(stderr, "note: cpu: without real-time tasks, which Linux reports "
                        "from 5.16 on\n");
    if (detect_nohz_full())
        fprintf(stderr, "note: cpu: brought up to date only about once a second "
                        "on the CPUs with nohz_full\n");
}
