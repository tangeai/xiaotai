// SPDX-License-Identifier: MIT
#pragma once
#include <driver/i2c_types.h>

bk_err_t bk_i2c_init(i2c_id_t id, const i2c_config_t *cfg);
bk_err_t bk_i2c_deinit(i2c_id_t id);
bk_err_t bk_i2c_master_write(i2c_id_t id, uint32_t dev_addr, const uint8_t *data,
                             uint32_t size, uint32_t timeout_ms);
bk_err_t bk_i2c_master_read(i2c_id_t id, uint32_t dev_addr, uint8_t *data,
                            uint32_t size, uint32_t timeout_ms);
bk_err_t bk_i2c_memory_write(i2c_id_t id, const i2c_mem_param_t *param);
bk_err_t bk_i2c_memory_read(i2c_id_t id, const i2c_mem_param_t *param);
