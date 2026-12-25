// SPDX-License-Identifier: MIT
#pragma once
#include "mock_time.h"

typedef int8_t err_t;
enum { ERR_OK = 0, ERR_MEM = -1, ERR_INPROGRESS = -5 };
typedef struct { uint32_t addr; } ip_addr_t;
typedef void (*dns_found_callback)(const char *, const ip_addr_t *, void *);
typedef void (*tcpip_callback_fn)(void *);
err_t tcpip_try_callback(tcpip_callback_fn fn, void *arg);
err_t dns_gethostbyname(const char *name, ip_addr_t *addr, dns_found_callback cb, void *arg);
