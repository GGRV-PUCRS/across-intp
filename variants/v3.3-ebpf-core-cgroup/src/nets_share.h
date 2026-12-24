/*
 * nets_share.h -- the share of a cgroup in the network traffic of the host.
 */

#ifndef INTP_NETS_SHARE_H
#define INTP_NETS_SHARE_H

#include "intp_agg.bpf.h"

/* The bytes of the target's sockets (netp_*, from cgroup_skb) over those of all
 * network devices, from the host-wide counters. 'lo' is one of the devices: both
 * ends of a loopback connection are in netp_* when both are the target's, and
 * its two directions are in netp_lo_*. Until D42 it was left out, and a target
 * that only uses loopback had no share, or all of it when some other packet
 * passed a device. A packet that passes several devices, as that of a container
 * behind a bridge, counts at each of them, so the share is too low there. */
static inline double nets_share(const struct intp_counters *host)
{
    double cgroup  = (double)(host->netp_tx_bytes + host->netp_rx_bytes);
    double devices = (double)(host->netp_dev_tx_bytes + host->netp_dev_rx_bytes +
                              host->netp_lo_tx_bytes + host->netp_lo_rx_bytes);
    return cgroup < devices ? cgroup / devices : cgroup > 0.0 ? 1.0 : 0.0;
}

#endif /* INTP_NETS_SHARE_H */
