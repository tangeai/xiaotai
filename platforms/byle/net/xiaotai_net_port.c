#include "xiaotai_start209.h"
#ifdef XIAOTAI_204D2
/* The SDK global Makefile defines LWIP_USE_BT for application objects.
 * Its header selects two DNS slots and a no-op core lock, but the linked
 * Wi-Fi lwIP has five slots and lock_tcpip_core (SDK port/lwipopts.h).
 * Match just those options here, before tcpip.h emits the lock macros. */
#include "lwip/opt.h"
#if defined(LWIP_USE_BT) && DNS_MAX_SERVERS == 2 && !LWIP_TCPIP_CORE_LOCKING
#undef LWIP_TCPIP_CORE_LOCKING
#define LWIP_TCPIP_CORE_LOCKING 1
#undef DNS_MAX_SERVERS
#define DNS_MAX_SERVERS 5
#endif
#if NO_SYS || !LWIP_TCPIP_CORE_LOCKING || DNS_MAX_SERVERS != 5
#error Unexpected BR28 Wi-Fi lwIP configuration
#endif
#endif
#include "xiaotai_net_port.h"

#include "byle_compat.h"
#include "byle_osal.h"
#include "xiaotai_audio.h"
#include "xiaotai_audio_blackbox.h"
#include "xiaotai_log.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "lwip/dns.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "wifi_connect.h"
#include "wifi_liangniu.h"
#include "xiaotai_storage.h"

#define TAG "xiaotai_net_port"

extern void lnWIFI_masterSendCmd(unsigned char cmd, const unsigned char *payload, unsigned length);
extern size_t GetFreeHeapSize(void);
/* The vendor's GetFreeHeapSize() is NOT free heap: byle_Interface.c:1802 returns
 * xPortGetFreeHeapSize() - 650000, i.e. only the slack above a reserved
 * watermark. Gating RX on it paused reception through every AI session even with
 * 651 KB free (logged as sdk_heap_bytes=1632..6932). Guard on the real heap. */
extern unsigned int xPortGetFreeHeapSize(void);
static atomic_uint s_dhcp_generation;

/* The Liangniu RX task uses this weak SDK hook to hold packets at the module
 * and calls it again before reopening RX. The SDK's bool ABI is uint8_t. */
uint8_t is_sys_ram_less(void)
{
    static bool was_paused;
    static uint32_t last_report_ms;
    static uint32_t min_physical = UINT32_MAX;
    const uint32_t physical = byle_get_free_physical_bytes();
    /* Real free heap, not the vendor's watermark offset (see xPortGetFreeHeapSize
     * comment above); keep the vendor value in the log for comparison. */
    const size_t heap_free = (size_t)xPortGetFreeHeapSize();
    /* The floor is session aware: an active media session settles far below the
     * idle reserve, and applying the idle number pauses RX for its whole run
     * (build 67: one 10.5 s pause inside a single AI answer). */
    const uint32_t floor_bytes = xiaotai_audio_media_physical_floor();
    const size_t heap_floor_bytes = xiaotai_audio_media_sdk_heap_floor();
    const bool low_physical = physical < floor_bytes;
    const bool low_heap = heap_free < heap_floor_bytes;
    const bool paused = low_physical || low_heap;
#if XIAOTAI_AUDIO_BLACKBOX
    if (paused) xbb6_gate(1);
#endif
    if (physical < min_physical) min_physical = physical;
    const uint32_t now = rtos_get_time();
    if (paused != was_paused ||
        (min_physical < 2U * floor_bytes &&
         now - last_report_ms >= 500U)) {
        BK_LOGI(TAG, "Wi-Fi RX gate paused=%d low_physical=%d low_heap=%d physical_bytes=%u min_physical_bytes=%u heap_free_bytes=%u vendor_heap_bytes=%u heap_floor_bytes=%u floor_bytes=%u elapsed_ms=%u\n",
                paused, low_physical, low_heap, (unsigned)physical,
                (unsigned)min_physical, (unsigned)heap_free, (unsigned)GetFreeHeapSize(),
                (unsigned)heap_floor_bytes, (unsigned)floor_bytes,
                (unsigned)(now - last_report_ms));
        was_paused = paused;
        last_report_ms = now;
        min_physical = physical;
    }
    return paused;
}

void xiaotai_net_join_wifi(const char *ssid, const char *password)
{
    /* The SDK's wifi_enter_sta_mode wrapper logs both strings and returns
     * zero even if its allocation fails. Use its SDK transport directly. */
    unsigned char payload[XIAOTAI_WIFI_SSID_MAX + XIAOTAI_WIFI_PASSWORD_MAX + 2U];
    size_t ssid_bytes = strlen(ssid) + 1U;
    size_t password_bytes = strlen(password) + 1U;
    memcpy(payload, ssid, ssid_bytes);
    memcpy(payload + ssid_bytes, password, password_bytes);
    lnWIFI_masterSendCmd(PKT_SET_WIFICFG, payload, ssid_bytes + password_bytes);
    volatile unsigned char *bytes = payload;
    for (size_t i = 0; i < ssid_bytes + password_bytes; ++i) bytes[i] = 0;
    BK_LOGI(TAG, "STA join requested sdk_associated=%d dhcp_generation=%u\n",
            wifi_get_sta_connect_state() == WIFI_STA_CONNECT_SUCC,
            xiaotai_net_dhcp_generation());
}

unsigned xiaotai_net_dhcp_generation(void)
{
    return atomic_load(&s_dhcp_generation);
}

void xiaotai_net_on_dhcp(void)
{
    atomic_fetch_add(&s_dhcp_generation, 1U);
}

static int set_timeout(int fd, int option, unsigned timeout_ms)
{
    int value = (int)timeout_ms;
    return lwip_setsockopt(fd, SOL_SOCKET, option, &value, sizeof(value));
}

int xiaotai_net_set_recv_timeout(int fd, unsigned timeout_ms)
{
    return set_timeout(fd, SO_RCVTIMEO, timeout_ms);
}

int xiaotai_net_set_send_timeout(int fd, unsigned timeout_ms)
{
    return set_timeout(fd, SO_SNDTIMEO, timeout_ms);
}

static int socket_error(int fd)
{
    int error = 0;
    socklen_t length = sizeof(error);
    if (lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) != 0) {
        return errno;
    }
    return error;
}

int xiaotai_net_connect_timeout(int fd, const struct sockaddr *address,
                                socklen_t address_length, unsigned timeout_ms)
{
    if (fd < 0 || address == NULL) return -1;
    int flags = lwip_fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    if (lwip_fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return -1;

    unsigned waited = 0;
    int error = 0;
    int initial_error = 0;
    for (;;) {
        int rc = lwip_connect(fd, address, address_length);
        error = rc == 0 ? 0 : (errno != 0 ? errno : EIO);
        if (waited == 0U) initial_error = error;
        if (error == 0 || (waited != 0U && error == EISCONN)) {
            error = 0;
            break;
        }
        if (error != EINPROGRESS && error != EALREADY && error != EWOULDBLOCK) break;
        if (waited >= timeout_ms) {
            error = ETIMEDOUT;
            break;
        }
        os_time_dly(1);
        waited += 10U;
        /* This SDK reports EALREADY while connecting and EISCONN after
         * completion. SO_ERROR only exposes pending asynchronous errors. */
        error = socket_error(fd);
        if (error != 0 && error != EINPROGRESS && error != EALREADY &&
            error != EWOULDBLOCK) break;
    }
    if (lwip_fcntl(fd, F_SETFL, flags) < 0 && error == 0) error = errno;
    if (error != 0) {
        BK_LOGW(TAG, "TCP connect failed fd=%d initial_errno=%d errno=%d waited_ms=%u\n",
                fd, initial_error, error, waited);
        errno = error;
        return -1;
    }
    BK_LOGD(TAG, "TCP connect complete fd=%d initial_errno=%d waited_ms=%u\n",
            fd, initial_error, waited);
    return 0;
}

int xiaotai_net_wait_readable(int fd, unsigned timeout_ms)
{
    if (fd < 0) return -1;
    unsigned waited = 0;
    for (;;) {
        uint8_t probe = 0;
        int rc = lwip_recv(fd, &probe, 1, MSG_PEEK | MSG_DONTWAIT);
        if (rc > 0 || rc == 0) return 1;
        int error = errno;
        if (error != EWOULDBLOCK && error != EAGAIN && error != EINPROGRESS) {
            return 1;
        }
        if (waited >= timeout_ms) return 0;
        os_time_dly(1);
        waited += 10U;
    }
}

int xiaotai_net_wait_writable(int fd, unsigned timeout_ms)
{
    if (fd < 0) return -1;
    unsigned waited = 0;
    for (;;) {
        int error = socket_error(fd);
        if (error == 0) return 1;
        if (error != EINPROGRESS && error != EALREADY && error != EWOULDBLOCK) {
            return 1;
        }
        if (waited >= timeout_ms) return 0;
        os_time_dly(1);
        waited += 10U;
    }
}

#ifdef XIAOTAI_204D2
#include "lwip/tcpip.h"
#include "xiaotai_handoff202.h"
#include "xiaotai_dns204.inc"

int xiaotai_net_open_tcp(const char *host, uint16_t port, unsigned stage)
{
    struct sockaddr_in addr;
    x209_http(X9_DNS);
    if (xiaotai_net_resolve(host, port, &addr, stage, 4800U)) return -1;
    x209_http(X9_RES);
    int fd = lwip_socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (xiaotai_net_connect_timeout(fd, (const struct sockaddr *)&addr, sizeof(addr), 5000U)) {
        lwip_close(fd);
        return -1;
    }
    x209_http(X9_CONN);
    return fd;
}
#else
void xiaotai_net_setup_dns(void)
{
    ip_addr_t server;
    IP_ADDR4(&server, 114, 114, 114, 114);
    dns_setserver(0, &server);
    IP_ADDR4(&server, 223, 5, 5, 5);
    dns_setserver(1, &server);
    IP_ADDR4(&server, 8, 8, 8, 8);
    dns_setserver(2, &server);
}

#endif

bool xiaotai_net_link_ready(void)
{
    struct netif *netif = netif_default;
    if (netif == NULL || !netif_is_up(netif)) return false;
    const ip4_addr_t *address = netif_ip4_addr(netif);
    return address != NULL && !ip4_addr_isany_val(*address);
}

int xiaotai_net_get_ip(char *output, size_t capacity)
{
    if (output == NULL || capacity == 0U) return -1;
    output[0] = '\0';
    struct netif *netif = netif_default;
    if (netif == NULL) return -1;
    const ip4_addr_t *address = netif_ip4_addr(netif);
    if (address == NULL) return -1;
    const char *text = ip4addr_ntoa(address);
    if (text == NULL) return -1;
    size_t length = strlen(text);
    if (length + 1U > capacity) return -1;
    memcpy(output, text, length + 1U);
    return 0;
}
