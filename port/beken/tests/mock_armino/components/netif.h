// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>

typedef enum {
    NETIF_IF_STA = 0,
    NETIF_IF_AP = 1,
} netif_if_t;

typedef struct {
    char ip[16];
    char mask[16];
    char gateway[16];
    char dns[16];
} netif_ip4_config_t;

bk_err_t bk_netif_get_ip4_config(netif_if_t ifx, netif_ip4_config_t *config);
