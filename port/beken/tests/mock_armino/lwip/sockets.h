// SPDX-License-Identifier: MIT
#pragma once
/* Map lwip_* BSD socket calls to POSIX sockets for host loopback testing. */
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#define lwip_socket socket
#define lwip_connect connect
#define lwip_send send
#define lwip_recv recv
#define lwip_close close
#define lwip_select select
#define lwip_setsockopt setsockopt
#define lwip_getsockopt getsockopt
#ifdef XIAOTAI_BK_MOCK_FCNTL
int bk_mock_fcntl(int fd, int cmd, ...);
#define lwip_fcntl bk_mock_fcntl
#else
#define lwip_fcntl fcntl
#endif
