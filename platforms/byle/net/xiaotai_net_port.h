#ifndef XIAOTAI_NET_PORT_H
#define XIAOTAI_NET_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <lwip/sockets.h>

/* JieLi lwIP semantic adapter.
 *
 * The fork's SO_RCVTIMEO/SO_SNDTIMEO take an int in milliseconds (not a
 * timeval), select/poll are unsafe, and connect() has no SO_CONTIMEO. Every
 * socket timeout in the Byle platform goes through these helpers. */

int xiaotai_net_set_recv_timeout(int fd, unsigned timeout_ms);
int xiaotai_net_set_send_timeout(int fd, unsigned timeout_ms);
int xiaotai_net_connect_timeout(int fd, const struct sockaddr *address,
                                socklen_t address_length, unsigned timeout_ms);
int xiaotai_net_wait_readable(int fd, unsigned timeout_ms);
int xiaotai_net_wait_writable(int fd, unsigned timeout_ms);

/* Program the DNS servers used by lwip_getaddrinfo(). */
void xiaotai_net_setup_dns(void);
#ifdef XIAOTAI_204D2
bool xiaotai_net_ip_current(void);
void xiaotai_net_lost(void);
int xiaotai_net_open_tcp(const char *host, uint16_t port, unsigned stage);
int xiaotai_net_resolve(const char *host, uint16_t port, struct sockaddr_in *result,
                        unsigned stage, unsigned timeout_ms);
#endif
bool xiaotai_net_link_ready(void);
int xiaotai_net_get_ip(char *output, size_t capacity);

/* The SDK queues the connection request. DHCP completion is asynchronous. */
void xiaotai_net_join_wifi(const char *ssid, const char *password);
unsigned xiaotai_net_dhcp_generation(void);
void xiaotai_net_on_dhcp(void);

#endif

/* Any new code that waits on more than one socket must use tasks, not these
 * primitives. Keep the forbidden tokens out of the Byle platform build. */
#pragma GCC poison select poll lwip_select lwip_poll
