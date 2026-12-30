// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/atomic.h"
#include "xiaotai/port/i2c.h"
#include <stdbool.h>

typedef enum {
    QMI8658_2G, QMI8658_4G, QMI8658_8G, QMI8658_16G
} qmi8658_accel_t;

typedef enum {
    QMI8658_16DPS, QMI8658_32DPS, QMI8658_64DPS, QMI8658_128DPS,
    QMI8658_256DPS, QMI8658_512DPS, QMI8658_1024DPS, QMI8658_2048DPS
} qmi8658_gyro_t;

typedef struct {
    uint32_t address;
    qmi8658_accel_t accel;
    qmi8658_gyro_t gyro;
    uint32_t odr; // Common six-axis CTRL2/3 code, 0..7.
    bool check_revision;
    uint8_t expected_revision;
    bool fast_boot_a; // Only for confirmed A parts; otherwise allow C startup time.
    void (*delay_ms)(uint32_t);
} qmi8658_config_t;

typedef struct {
    int16_t accel[3], gyro[3]; // Raw X, Y, Z.
} qmi8658_sample_t;

typedef struct {
    atomic_bool busy;
    const xiaotai_i2c_ops_t *ops;
    xiaotai_i2c_t *bus;
    void (*delay_ms)(uint32_t);
    uint32_t address;
    uint8_t revision;
    bool active;
} qmi8658_t;

// Zero-initialize. Exclusive device, borrowed bus, timeout per transfer.
// Open resets the part. On any open error call close before discarding
// the instance (failed shutdown retains the bus for close retry only).
typedef struct {
    const char *model;
    int (*open)(qmi8658_t *, xiaotai_chip_query_t, xiaotai_i2c_t *,
                const qmi8658_config_t *, uint32_t ms);
} qmi8658_driver_t;

extern const qmi8658_driver_t qmi8658_driver;

// Caller schedules reads after settling and within the data-ready window.
// A single burst minimizes skew but does not lock the sensor registers.
int qmi8658_read(qmi8658_t *, qmi8658_sample_t *, uint32_t ms);
int qmi8658_temperature(qmi8658_t *, int16_t *raw_q8, uint32_t ms);
int qmi8658_close(qmi8658_t *, uint32_t ms);
