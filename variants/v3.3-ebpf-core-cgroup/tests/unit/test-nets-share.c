/*
 * test-nets-share.c -- the share of a cgroup in the network traffic of the
 * host (D42). Needs neither root nor BPF.
 */

#include "nets_share.h"

#include <stdio.h>

static int fails;

static void expect(const char *what, struct intp_counters host, double share)
{
    double got = nets_share(&host);
    if (got > share - 1e-9 && got < share + 1e-9) return;
    fprintf(stderr, "FAIL test-nets-share: %s: %g instead of %g\n", what, got, share);
    fails++;
}

#define HOST(...) ((struct intp_counters){ __VA_ARGS__ })

int main(void)
{
    expect("no traffic at all", HOST(.netp_tx_bytes = 0), 0.0);
    expect("traffic of others",
           HOST(.netp_dev_tx_bytes = 500, .netp_dev_rx_bytes = 500), 0.0);
    expect("a quarter of the traffic",
           HOST(.netp_tx_bytes = 100, .netp_rx_bytes = 150,
                .netp_dev_tx_bytes = 400, .netp_dev_rx_bytes = 600), 0.25);

    /* A loopback connection within the target used to read 0 or, with a packet
     * of anybody at a device, 1; and one with another cgroup too. */
    expect("both ends of a loopback connection",
           HOST(.netp_tx_bytes = 1000, .netp_rx_bytes = 1000,
                .netp_lo_tx_bytes = 1000, .netp_lo_rx_bytes = 1000), 1.0);
    expect("one end of it",
           HOST(.netp_tx_bytes = 1000,
                .netp_lo_tx_bytes = 1000, .netp_lo_rx_bytes = 1000), 0.5);
    expect("one end of it, next to traffic at a device",
           HOST(.netp_rx_bytes = 1000, .netp_dev_rx_bytes = 2000,
                .netp_lo_tx_bytes = 1000, .netp_lo_rx_bytes = 1000), 0.25);

    /* The sockets have sent what a device sends in the next sample. */
    expect("more than the devices", HOST(.netp_tx_bytes = 1500, .netp_dev_tx_bytes = 1000), 1.0);
    expect("no device yet", HOST(.netp_tx_bytes = 1500), 1.0);

    if (fails) return 1;
    printf("test-nets-share: OK\n");
    return 0;
}
