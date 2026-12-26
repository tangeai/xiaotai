// SPDX-License-Identifier: MIT
#include "xiaotai/at.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/framework.h"
#include "xiaotai/net.h"
#include "managed_station.h"
#include "managed_wifi.h"
#include "../station_gate.h"
#include "xiaotai/port/os.h"
#include "net_platform.h"
#include "trace_internal.h"
#include <arpa/inet.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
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

static uint32_t address(const char *ssid, const char *ip, uint32_t previous)
{
    for (int i = 0; i < 650; ++i) {
        xt_managed_station_update(ssid, ip);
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

static void unexpected_probe(xiaotai_err_t error, const net_probe_result_t *result)
{
    (void)error;
    (void)result;
    assert(0 && "invalid diagnostic request accepted");
}

static void loopback(void)
{
    const uint32_t ip = htonl(INADDR_LOOPBACK);
    int a = -1, b = -1;
    assert(net_platform_udp_open(ip, 0, 0, &a) == XIAOTAI_ERR_INVALID_ARG);
    assert(net_platform_udp_open(ip, 0, 80, &a) == XIAOTAI_OK);
    assert(net_platform_udp_open(ip, 0, 80, &b) == XIAOTAI_OK);
    uint8_t bytes[10] = {0};
    net_peer_t peer = {.port = bound_port(b)};
    assert(net_platform_udp_send(a, &peer, bytes, 1) == XIAOTAI_ERR_INVALID_ARG);
    peer.ipv4 = ip;
    assert(net_platform_udp_send(a, &peer, (const uint8_t *)"abcd", 4) == XIAOTAI_OK);
    assert(net_platform_udp_receive(b, bytes, sizeof(bytes), &peer) == 4);
    assert(!memcmp(bytes, "abcd", 4) && peer.ipv4 == ip && peer.port == bound_port(a));
    assert(net_platform_udp_send(b, &peer, bytes, 4) == XIAOTAI_OK);
    assert(net_platform_udp_receive(a, bytes, 2, &peer) == 0); /* discard truncated */
    assert(net_platform_udp_receive(a, bytes, 4, &peer) == 0);
    net_platform_udp_close(b);
    net_platform_udp_close(a);
    assert(net_probe_platform_start(ip, NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(net_probe_platform_start(inet_addr("192.0.2.1"), NULL, unexpected_probe)
           == XIAOTAI_ERR_INVALID_ARG);
#if XIAOTAI_NET_PATTERN_PROBE
    assert(net_probe_v2_platform_start(ip, ip, 1, NULL, NULL, NULL) == XIAOTAI_ERR_NOT_SUPPORTED);
#endif
}

/* Keep the real driver, owner queue and maintenance exclusion. Only the
 * native station and one refused notification are simulated. */
static unsigned policy, polls, notices;
static uint64_t revision = 1;
static bool station_started;
static int start_error;
static xiaotai_signal_t delivered;

int xt_wifi_start(const XtWifiOptions *o)
{
    assert(!station_started && !strcmp(o->interface, "mock"));
    assert(!strcmp(o->state_dir, "state") && !strcmp(o->run_dir, "run"));
    if (start_error) return start_error;
    station_started = true;
    return 0;
}

void xt_wifi_stop(void)
{
    assert(station_started);
    station_started = false;
}

void xt_wifi_set_link_policy(unsigned flags) { policy = flags; }

int xt_wifi_snapshot(XtNetworkSnapshot *out)
{
    assert(station_started);
    *out = (XtNetworkSnapshot){.generation = revision};
    ++polls;
    return 0;
}

xiaotai_err_t __real_xiaotai_event_emit(const char *, const xiaotai_args_t *, const void *, size_t);
xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    if (!strcmp(name, XIAOTAI_EVENT_NET_PROFILES)) {
        assert(!args && !data && !size);
        if (!notices++) return XIAOTAI_ERR_NO_MEM;
    }
    return __real_xiaotai_event_emit(name, args, data, size);
}

static void on_profiles(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    assert(!event->size);
    xiaotai_signal_give(&delivered);
}

static xiaotai_err_t init_network(void)
{
    assert(!xiaotai_event_subscribe(XIAOTAI_EVENT_NET_PROFILES, on_profiles, NULL));
    return xiaotai_engine_net_init();
}

static void station_gate(void)
{
    uint32_t ticket = 0;
    assert(xt_station_change_begin() == XIAOTAI_OK);
    assert(xiaotai_net_maintenance_begin(&ticket) == XIAOTAI_ERR_INVALID_STATE && !ticket);
    xt_station_change_end();
    assert(xiaotai_net_maintenance_begin(&ticket) == XIAOTAI_OK && ticket);
    assert(xt_station_change_begin() == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_net_maintenance_end(ticket);

    xt_station_tick(true, false);
    assert(policy == XT_WIFI_PATH_CONFIRMED && notices == 1);
    xt_station_tick(true, true);
    assert(policy == (XT_WIFI_PATH_CONFIRMED | XT_WIFI_HOLD_LINK));
    assert(notices == 2 && xiaotai_signal_take(&delivered, 3000));
    xt_station_tick(false, false);
    assert(!policy && notices == 2);
    revision += 3;
    xt_station_tick(false, true);
    assert(policy == XT_WIFI_HOLD_LINK);
    assert(notices == 3 && polls == 4 && xiaotai_signal_take(&delivered, 3000));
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
        .init = init_network, .start = xiaotai_engine_net_start};
    static const xiaotai_module_t *const modules[] = {&net};
    assert(!xiaotai_signal_init(&delivered));
    xt_station_close();
    static const struct { int rc; xiaotai_err_t expected; } errors[] = {
        {-ENOMEM, XIAOTAI_ERR_NO_MEM}, {-EAGAIN, XIAOTAI_ERR_BUSY},
        {-EALREADY, XIAOTAI_ERR_INVALID_STATE}, {-EINVAL, XIAOTAI_ERR_INVALID_ARG}, {-EIO, XIAOTAI_FAIL}
    };
    for (size_t i = 0; i < sizeof errors / sizeof errors[0]; ++i) {
        start_error = errors[i].rc;
        assert(xt_station_open("02:01:02:03:04:05", "mock", "state", "run") == errors[i].expected);
        assert(!station_started);
        xt_station_close();
    }
    start_error = 0;
    assert(!xt_station_open("02:01:02:03:04:05", "mock", "state", "run"));
    assert(station_started);
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){.modules = modules, .module_count = 1,
        .available_needs = xiaotai_hal_needs(), .owner_stack_bytes = 262144}) == XIAOTAI_OK);
    station_gate();
    uint32_t first = address("fixture", "192.0.2.3", 0);
    assert(xt_managed_station_configure("02:01:02:03:04:06") == XIAOTAI_ERR_INVALID_STATE);
    for (int i = 0; i < 50; ++i) xt_managed_station_update("fixture", "192.0.2.3");
    xiaotai_net_status_t state;
    xiaotai_net_status(&state);
    assert(state.generation == first);
    uint32_t second = address("fixture", "192.0.2.4", first);
    uint32_t roam = address("other", "192.0.2.4", second);
    address("other", NULL, roam);
    assert(address("fixture", "192.0.2.5", roam) != first);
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
    xt_station_close();
    assert(!station_started);
    xt_station_tick(false, false);
    assert(polls == 4 && notices == 3);
    xiaotai_net_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&delivered);
    xiaotai_at_reset();
    puts("managed network: stock 3.0 net engine, address epochs, loss, recovery and UDP passed");
}
