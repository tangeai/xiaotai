// SPDX-License-Identifier: MIT
#pragma once
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <netdb.h>

#ifdef XIAOTAI_BK_MOCK_SOCK_IO
int bk_mock_getaddrinfo(const char *node, const char *service,
                        const struct addrinfo *hints, struct addrinfo **res);
#define lwip_getaddrinfo bk_mock_getaddrinfo
#else
#define lwip_getaddrinfo getaddrinfo
#endif
#define lwip_freeaddrinfo freeaddrinfo
