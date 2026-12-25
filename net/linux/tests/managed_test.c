// SPDX-License-Identifier: MIT
#include "xiaotai/at.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/framework.h"
#include "xiaotai/net.h"
#include "managed_station.h"
#include "xiaotai/port/os.h"
#include "net_platform.h"
#include "trace_internal.h"
#include <arpa/inet.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

static const xiaotai_network_t *radio(void *ctx, size_t n)
{
    (void)ctx;
    static const xiaotai_network_t wifi = {.desc = {.kind = XIAOTAI_NETWORK_WIFI}};
    return n ? NULL : &wifi;
}
const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.network = radio};
    return &board;
}

static uint32_t address(const char *ip, uint32_t previous)
{
    for (int i = 0; i < 650; ++i) {
        xt_managed_station_update("fixture", ip);
        xiaotai_net_status_t state = {0};
        xiaotai_net_status(&state);
        if (!ip && !state.generation && !state.ipv4) return 0;
        if (ip && state.state == XIAOTAI_NET_UP && state.ipv4 == inet_addr(ip) &&
            state.generation && state.generation != previous) {
            assert(state.mac_valid && state.mac[0] == 2 && state.mac[5] == 5);
            return state.generation;
        }
        xiaotai_delay_ms(5);
    }
    assert(0 && "the real engine must report the address transition");
    return 0;
}

static uint16_t bound_port(int fd)
{
    struct sockaddr_in addr;
    socklen_t length = sizeof(addr);
    assert(!getsockname(fd, (struct sockaddr *)&addr, &length));
    return ntohs(addr.sin_port);
}

static void loopback(void)
{
    const uint32_t ip = htonl(INADDR_LOOPBACK);
    int a = -1, b = -1;
    assert(net_platform_udp_open(ip, 0, 0, &a) == XIAOTAI_ERR_INVALID_ARG);
    assert(net_platform_udp_open(ip, 0, 80, &a) == XIAOTAI_OK);
    assert(net_platform_udp_open(ip, 0, 80, &b) == XIAOTAI_OK);
    uint8_t bytes[10] = {0};
    net_peer_t peer = {.ipv4 = ip, .port = bound_port(b)};
    assert(net_platform_udp_send(a, &peer, (const uint8_t *)"abcd", 4) == XIAOTAI_OK);
    assert(net_platform_udp_receive(b, bytes, sizeof(bytes), &peer) == 4);
    assert(!memcmp(bytes, "abcd", 4) && peer.ipv4 == ip && peer.port == bound_port(a));
    assert(net_platform_udp_send(b, &peer, bytes, 4) == XIAOTAI_OK);
    assert(net_platform_udp_receive(a, bytes, 2, &peer) == 0); /* discard truncated */
    assert(net_platform_udp_receive(a, bytes, 4, &peer) == 0);
    net_platform_udp_close(b);
    net_platform_udp_close(a);
    assert(net_probe_platform_start(ip, NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
}

int main(void)
{
    loopback();
    assert(xt_managed_station_configure(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xt_managed_station_configure("01:01:02:03:04:05") == XIAOTAI_ERR_INVALID_ARG);
    assert(xt_managed_station_configure("00:00:00:00:00:00") == XIAOTAI_ERR_INVALID_ARG);
    assert(xt_managed_station_configure("02:01:02:03:04:gg") == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_init() == XIAOTAI_OK);
    static const xiaotai_module_t net = {.name = "net", .needs = XIAOTAI_NEED_NETWORK,
        .init = xiaotai_engine_net_init, .start = xiaotai_engine_net_start};
    static const xiaotai_module_t *const modules[] = {&net};
    assert(xt_managed_station_configure("02:01:02:03:04:05") == XIAOTAI_OK);
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){.modules = modules, .module_count = 1,
        .available_needs = xiaotai_hal_needs(), .owner_stack_bytes = 262144}) == XIAOTAI_OK);
    uint32_t first = address("192.0.2.3", 0);
    assert(xt_managed_station_configure("02:01:02:03:04:06") == XIAOTAI_ERR_INVALID_STATE);
    for (int i = 0; i < 50; ++i) xt_managed_station_update("fixture", "192.0.2.3");
    xiaotai_net_status_t state;
    xiaotai_net_status(&state);
    assert(state.generation == first);
    uint32_t second = address("192.0.2.4", first);
    address(NULL, second);
    assert(address("192.0.2.5", second) != first);
    xt_managed_station_detach();
    /* A detached driver owes one final LOST to the current join. Updates
     * racing shutdown must never restore that generation. */
    for (unsigned i = 0; i < 200; ++i) {
        xt_managed_station_update("late", "192.0.2.8");
        xiaotai_net_status(&state);
        if (!state.ipv4 && !state.generation) break;
        xiaotai_delay_ms(5);
    }
    assert(!state.ipv4 && !state.generation);
    xt_managed_station_detach();
    xiaotai_net_reset();
    xiaotai_framework_reset();
    xiaotai_at_reset();
    puts("managed network: stock 3.0 net engine, address epochs, loss, recovery and UDP passed");
}
