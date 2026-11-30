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
bool xiaotai_net_link_ready(void);
int xiaotai_net_get_ip(char *output, size_t capacity);

#endif

/* Any new code that waits on more than one socket must use tasks, not these
 * primitives. Keep the forbidden tokens out of the Byle platform build. */
#pragma GCC poison select poll lwip_select lwip_poll
