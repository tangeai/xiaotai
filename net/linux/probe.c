// SPDX-License-Identifier: MIT
/* Explicit diagnostic only. Private IPv4, fixed port, bounded receive time,
 * no peer discovery and no replies. Packet accounting is shared with net. */
#include "trace_internal.h"
#include "net_platform.h"
#include "xiaotai/port/os.h"
#include <stdatomic.h>

static atomic_bool active;
static struct {
    uint32_t addr;
    net_probe_ready_fn_t ready;
    net_probe_done_fn_t done;
} run;

static void receive(void *arg)
{
    (void)arg;
    int fd = -1;
    net_probe_rx_t rx = {0};
    net_probe_done_fn_t done = run.done;
    xiaotai_err_t err = net_platform_udp_open(run.addr, NET_PROBE_PORT, 50, &fd);
    if (err == XIAOTAI_OK) {
        net_probe_rx_begin(&rx, (uint64_t)xiaotai_time_us());
        if (run.ready) run.ready();
        uint8_t packet[1536];
        while (net_probe_rx_remaining_ms(&rx, (uint64_t)xiaotai_time_us())) {
            net_peer_t from;
            int n = net_platform_udp_receive(fd, packet, sizeof(packet), &from);
            if (n < 0) { err = XIAOTAI_FAIL; break; }
            if (n) net_probe_rx_packet(&rx, (uint64_t)xiaotai_time_us(),
                                       (const uint8_t *)&from.ipv4, packet, (size_t)n);
        }
        net_platform_udp_close(fd);
    }
    atomic_store(&active, false);
    done(err, &rx.result);
    xiaotai_task_exit();
}

xiaotai_err_t net_probe_platform_start(uint32_t ipv4, net_probe_ready_fn_t ready,
                                      net_probe_done_fn_t done)
{
    if (!done || !ipv4 || !net_diag_private_ipv4((const uint8_t *)&ipv4))
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&active, true)) return XIAOTAI_ERR_BUSY;
    run.addr = ipv4;
    run.ready = ready;
    run.done = done;
    /* Request scratch space for the datagram, counters and callbacks.
     * The Linux port applies the larger pthread/TLS minimum itself. */
    const xiaotai_task_config_t task = {.name = "xiaotai_probe", .entry = receive,
        .stack_bytes = 8192, .stack = XIAOTAI_MEM_INTERNAL, .priority = 8, .core = XIAOTAI_CORE_ANY};
    xiaotai_task_t worker;
    xiaotai_err_t rc = xiaotai_task_create(&task, &worker);
    if (rc != XIAOTAI_OK) atomic_store(&active, false);
    return rc;
}

#if XIAOTAI_NET_PATTERN_PROBE
xiaotai_err_t net_probe_v2_platform_start(uint32_t ipv4, uint32_t peer_ipv4, uint16_t peer_port,
                                         const net_probe_v2_plan_t *plan, net_probe_v2_ready_fn_t ready,
                                         net_probe_v2_done_fn_t done)
{
    (void)ipv4;
    (void)peer_ipv4;
    (void)peer_port;
    (void)plan;
    (void)ready;
    (void)done;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
#endif
