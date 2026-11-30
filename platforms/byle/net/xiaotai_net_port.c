#include "xiaotai_net_port.h"

#include "byle_compat.h"

#include <errno.h>
#include <string.h>

#include "lwip/dns.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"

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

    int rc = lwip_connect(fd, address, address_length);
    if (rc == 0) {
        (void)lwip_fcntl(fd, F_SETFL, flags);
        return 0;
    }

    unsigned waited = 0;
    for (;;) {
        int error = socket_error(fd);
        if (error == 0) {
            (void)lwip_fcntl(fd, F_SETFL, flags);
            return 0;
        }
        if (error != EINPROGRESS && error != EALREADY && error != EWOULDBLOCK) {
            (void)lwip_fcntl(fd, F_SETFL, flags);
            return -1;
        }
        if (waited >= timeout_ms) {
            (void)lwip_fcntl(fd, F_SETFL, flags);
            return -1;
        }
        os_time_dly(1);
        waited += 10U;
    }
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
