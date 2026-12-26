// SPDX-License-Identifier: MIT
/* The existing Linux station service owns association, saved profiles and
 * DHCP. A driver join opens a subscription to that managed interface. The
 * portable engine owns tokens, link generations, deadlines and event routing.
 * There is no second supplicant or credential store. */
#include "managed_station.h"
#include "xiaotai/net_driver.h"
#include "net_platform.h"
#include <arpa/inet.h>
#include <pthread.h>
#include <string.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    xiaotai_net_driver_emit_fn_t emit;
    void *ctx;
    uint32_t token, ip;
    uint8_t mac[6];
    char ssid[XIAOTAI_NET_SSID_MAX + 1];
    bool attached, configured;
} station;

static int nibble(char c)
{
    if (c >= '0' && c <= '9') return c-'0';
    if (c >= 'a' && c <= 'f') return 10 + c-'a';
    if (c >= 'A' && c <= 'F') return 10 + c-'A';
    return -1;
}

xiaotai_err_t xt_managed_station_configure(const char *mac)
{
    uint8_t bytes[6];
    if (!mac || strnlen(mac, 18) != 17) return XIAOTAI_ERR_INVALID_ARG;
    unsigned any = 0;
    for (int i = 0; i < 6; ++i) {
        int a = nibble(mac[3*i]), b = nibble(mac[3*i+1]);
        if (a < 0 || b < 0 || (i && mac[3*i-1] != ':')) return XIAOTAI_ERR_INVALID_ARG;
        bytes[i] = (uint8_t)(a*16 + b);
        any |= bytes[i];
    }
    if (!any || (bytes[0] & 1)) return XIAOTAI_ERR_INVALID_ARG;
    pthread_mutex_lock(&lock);
    xiaotai_err_t rc = XIAOTAI_ERR_INVALID_STATE;
    if (!station.attached) {
        memcpy(station.mac, bytes, sizeof(bytes));
        station.configured = true;
        rc = XIAOTAI_OK;
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

static xiaotai_err_t start(void *self, const xiaotai_network_t *part,
                           const xiaotai_net_driver_start_t *args)
{
    (void)self;
    if (!part || part->desc.kind != XIAOTAI_NETWORK_WIFI || !args || !args->emit)
        return XIAOTAI_ERR_INVALID_ARG;
    pthread_mutex_lock(&lock);
    xiaotai_err_t rc = XIAOTAI_ERR_INVALID_STATE;
    if (station.configured && !station.attached) {
        station.emit = args->emit;
        station.ctx = args->emit_ctx;
        station.attached = true;
        rc = XIAOTAI_OK;
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

static xiaotai_err_t join(void *self, uint32_t token, const xiaotai_net_credentials_t *credentials,
                          uint32_t flags)
{
    (void)self;
    (void)flags;
    if (!token || credentials) return XIAOTAI_ERR_INVALID_ARG;
    pthread_mutex_lock(&lock);
    xiaotai_err_t rc = XIAOTAI_ERR_INVALID_STATE;
    if (station.attached && !station.token) {
        station.token = token;
        rc = XIAOTAI_OK;
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

/* emit only copies into the engine's bounded queue. Serialize the last event
 * with leave and detach, so a completed token cannot regain an address. */
static void lost(xiaotai_net_loss_t reason)
{
    const xiaotai_net_driver_event_t event = {.kind = XIAOTAI_NET_DRIVER_LOST,
        .token = station.token, .loss = reason};
    station.token = station.ip = 0;
    station.ssid[0] = 0;
    station.emit(station.ctx, &event);
}

static xiaotai_err_t leave(void *self)
{
    (void)self;
    pthread_mutex_lock(&lock);
    bool active = station.attached && station.token;
    if (active) lost(XIAOTAI_NET_LOSS_REQUESTED);
    pthread_mutex_unlock(&lock);
    return active ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

static xiaotai_err_t mac_address(void *self, uint8_t out[6])
{
    (void)self;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    pthread_mutex_lock(&lock);
    bool attached = station.attached;
    if (attached) memcpy(out, station.mac, 6);
    pthread_mutex_unlock(&lock);
    return attached ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

void xt_managed_station_update(const char *ssid, const char *ipv4)
{
    if (!ssid) ssid = "";
    struct in_addr ip = {0};
    if (!ipv4 || inet_pton(AF_INET, ipv4, &ip) != 1 ||
        ip.s_addr == htonl(INADDR_BROADCAST) || strnlen(ssid, XIAOTAI_NET_SSID_MAX + 1) > XIAOTAI_NET_SSID_MAX) ip.s_addr = 0;
    if (pthread_mutex_trylock(&lock)) return; /* repeated by the producer */
    if (station.attached && station.token) {
        if (station.ip && (!ip.s_addr || strcmp(ssid, station.ssid))) {
            lost(XIAOTAI_NET_LOSS_ADDRESS);
        } else if (ip.s_addr && station.ip != ip.s_addr) {
            if (!station.ip) {
                xiaotai_net_driver_event_t up = {.kind = XIAOTAI_NET_DRIVER_JOINED,
                    .token = station.token};
                memcpy(station.ssid, ssid, strlen(ssid)+1);
                memcpy(up.ssid, ssid, strlen(ssid)+1);
                station.emit(station.ctx, &up);
            }
            station.ip = ip.s_addr;
            const xiaotai_net_driver_event_t address = {.kind = XIAOTAI_NET_DRIVER_ADDRESS,
                .token = station.token, .ipv4 = ip.s_addr};
            station.emit(station.ctx, &address);
        }
    }
    pthread_mutex_unlock(&lock);
}

void xt_managed_station_detach(void)
{
    pthread_mutex_lock(&lock);
    /* A successful join owns one terminal LOST, even while waiting for
     * DHCP. Retire the token while the engine callback is still attached. */
    if (station.attached && station.token) lost(XIAOTAI_NET_LOSS_REQUESTED);
    memset(&station, 0, sizeof(station));
    pthread_mutex_unlock(&lock);
}

void net_platform_register_drivers(void)
{
    static const xiaotai_net_driver_t driver = {
        .kind = XIAOTAI_NETWORK_WIFI, .name = "managed_wifi",
        .start = start, .join = join, .leave = leave, .mac = mac_address
    };
    (void)xiaotai_net_driver_register(&driver);
}
