// SPDX-License-Identifier: MIT
#pragma once
/* Map lwip_* BSD socket calls to POSIX sockets for host loopback testing.
 * Matches Armino lwIP 2.1.2 <lwip/sockets.h> (no <fcntl.h>, O_NONBLOCK == 1)
 * so any <fcntl.h> inclusion in port/beken/ reproduces the real-board mismatch
 * and fails both compile-time _Static_assert and bk_mock_fcntl() checks. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef F_GETFL
#define F_GETFL 3
#endif
#ifndef F_SETFL
#define F_SETFL 4
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 1
#endif
#ifndef O_NDELAY
#define O_NDELAY O_NONBLOCK
#endif

#define lwip_connect connect
#define lwip_send send
#define lwip_recv recv
#define lwip_select select
#define lwip_setsockopt setsockopt
#define lwip_getsockopt getsockopt
#ifdef XIAOTAI_BK_MOCK_FCNTL
int bk_mock_socket(int domain, int type, int protocol);
int bk_mock_close(int fd);
int bk_mock_fcntl(int fd, int cmd, ...);
#define lwip_socket bk_mock_socket
#define lwip_close bk_mock_close
#define lwip_fcntl bk_mock_fcntl
#else
#define lwip_socket socket
#define lwip_close close
#define lwip_fcntl fcntl
#endif
