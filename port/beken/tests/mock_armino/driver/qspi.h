// SPDX-License-Identifier: MIT
#pragma once
#include <driver/spi_types.h>

typedef enum {
    QSPI_READ = 0,
    QSPI_WRITE,
} qspi_op_t;

typedef enum {
    MEMORY_MAPPED_MODE = 0,
    INDIRECT_MODE,
} qspi_work_mode;

typedef enum {
    QSPI_1WIRE = 0,
    QSPI_2WIRE,
    QSPI_4WIRE,
    QSPI_CMD_DISABLE,
} qspi_wire_mode_t;

typedef enum {
    QSPI_PSRAM = 0,
    QSPI_FLASH,
    QSPI_OLED,
} qspi_device_t;

typedef struct {
    qspi_work_mode work_mode;
    qspi_op_t op;
    uint32_t cmd;
    uint32_t addr;
    uint32_t addr_len;
    qspi_wire_mode_t addr_wire_mode;
    uint32_t dummy_cycle;
    uint32_t dummy_mode;
    uint32_t data_len;
    qspi_wire_mode_t data_wire_mode;
    qspi_device_t device;
} qspi_cmd_t;

bk_err_t bk_qspi_driver_init(void);
bk_err_t bk_qspi_init_by_freq(qspi_id_t id, uint32_t clk_hz);
bk_err_t bk_qspi_deinit(qspi_id_t id);
bk_err_t bk_qspi_command(qspi_id_t id, const qspi_cmd_t *cmd);
bk_err_t bk_qspi_write(qspi_id_t id, const void *data, uint32_t size);
