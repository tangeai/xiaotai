// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

typedef enum { BK_PARTITION_USR_CONFIG = 0 } bk_partition_t;
typedef struct {
    uint32_t partition_start_addr;
    uint32_t partition_length;
} bk_logic_partition_t;

const bk_logic_partition_t *bk_flash_partition_get_info(bk_partition_t part);
bk_err_t bk_flash_partition_erase(bk_partition_t part, uint32_t offset, uint32_t size);
bk_err_t bk_flash_partition_write(bk_partition_t part, const uint8_t *buf, uint32_t offset, uint32_t size);
bk_err_t bk_flash_partition_read(bk_partition_t part, uint8_t *buf, uint32_t offset, uint32_t size);
