// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "esp_err.h"

typedef void *dw_gdma_channel_handle_t;

typedef enum {
    DW_GDMA_BLOCK_TRANSFER_CONTIGUOUS = 0,
} dw_gdma_block_transfer_type_t;

typedef enum {
    DW_GDMA_ROLE_MEM = 0,
} dw_gdma_role_t;

typedef enum {
    DW_GDMA_HANDSHAKE_SW = 0,
} dw_gdma_handshake_type_t;

typedef enum {
    DW_GDMA_FLOW_CTRL_SELF = 0,
} dw_gdma_flow_controller_t;

typedef struct {
    dw_gdma_block_transfer_type_t block_transfer_type;
    dw_gdma_role_t role;
    dw_gdma_handshake_type_t handshake_type;
    uint32_t num_outstanding_requests;
} dw_gdma_channel_endpoint_config_t;

typedef struct {
    dw_gdma_channel_endpoint_config_t src;
    dw_gdma_channel_endpoint_config_t dst;
    dw_gdma_flow_controller_t flow_controller;
} dw_gdma_channel_alloc_config_t;

esp_err_t dw_gdma_new_channel(const dw_gdma_channel_alloc_config_t *config, dw_gdma_channel_handle_t *ret_chan);
esp_err_t dw_gdma_del_channel(dw_gdma_channel_handle_t chan);
