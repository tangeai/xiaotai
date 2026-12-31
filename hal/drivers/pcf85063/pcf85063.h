// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/i2c.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NXP PCF85063A (Rev. 7) / PCF85063TP (Rev. 4) / PCF85063ATL I2C RTC.
 *
 * Ownership & concurrency contract:
 * - Private task-context API (never ISR); caller serializes multi-thread calls.
 * - Zero-initialize pcf85063_t once before first open.
 * - Borrowed bus ownership: open borrows an already-open xiaotai_i2c_t handle
 *   (<= 400 kHz, exclusive access to 7-bit address 0x51) until pcf85063_close.
 *   The driver never owns, opens, or closes the external I2C bus handle.
 * - Board/assembly owns power sequencing and crystal oscillator startup
 *   settling (PCF85063_OSC_STARTUP_MS) before calling open.
 * - pcf85063_close detaches the borrowed bus without closing it and leaves
 *   the battery-backed RTC running.
 * - All transfer_ms timeouts apply per individual I2C transaction. */

enum {
    PCF85063_I2C_ADDR = 0x51U,       /* Fixed 7-bit slave address (datasheet section 8.2) */
    PCF85063_MAX_I2C_HZ = 400000U,   /* Fast-mode I2C clock ceiling (section 10) */
    PCF85063_OSC_STARTUP_MS = 2000U, /* Max 32.768 kHz crystal startup time (section 10) */
    PCF85063_OFFSET_MIN = -64,       /* 7-bit signed offset minimum (section 7.2.3) */
    PCF85063_OFFSET_MAX = 63         /* 7-bit signed offset maximum (section 7.2.3) */
};

typedef enum {
    PCF85063_CAP_7PF = 0,
    PCF85063_CAP_12_5PF = 1
} pcf85063_cap_t;

typedef enum {
    PCF85063_CLKOUT_OFF = 0,
    PCF85063_CLKOUT_32768HZ = 1,
    PCF85063_CLKOUT_16384HZ = 2,
    PCF85063_CLKOUT_8192HZ = 3,
    PCF85063_CLKOUT_4096HZ = 4,
    PCF85063_CLKOUT_2048HZ = 5,
    PCF85063_CLKOUT_1024HZ = 6,
    PCF85063_CLKOUT_1HZ = 7
} pcf85063_clkout_t;

typedef struct {
    uint32_t address; /* 0 (default 0x51) or PCF85063_I2C_ADDR (0x51) */
    pcf85063_cap_t cap_sel;
    pcf85063_clkout_t clkout;
    bool soft_reset; /* true forces software reset (0x58, sets OS=1) on open */
} pcf85063_config_t;

#define PCF85063_CONFIG_DEFAULT { PCF85063_I2C_ADDR, PCF85063_CAP_7PF, PCF85063_CLKOUT_OFF, false }

typedef enum {
    PCF85063_CLOSED = 0,
    PCF85063_READY = 1,
    PCF85063_WRITE_INCOMPLETE = 2,
    PCF85063_BUSY = 3
} pcf85063_state_t;

typedef struct {
    pcf85063_state_t state;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *ops;
    uint8_t ctrl1_run;
    uint8_t ctrl2_cfg;
} pcf85063_t;

typedef struct {
    uint16_t year;   /* 2000..2099 */
    uint8_t month;   /* 1..12 */
    uint8_t day;     /* 1..31 (month and leap-year validated) */
    uint8_t weekday; /* 0 = Sunday .. 6 = Saturday */
    uint8_t hour;    /* 0..23 */
    uint8_t minute;  /* 0..59 */
    uint8_t second;  /* 0..59 */
} pcf85063_time_t;

typedef struct {
    const char *model;
    int (*open)(pcf85063_t *, xiaotai_chip_query_t, xiaotai_i2c_t *,
                const pcf85063_config_t *, uint32_t transfer_ms);
} pcf85063_driver_t;

/* Portable calendar core (registers 0x00..0x0A, shared by PCF85063A/TP/ATL).
 * Open verifies Control_1 reserved bits (no WHO_AM_I register exists on silicon)
 * and preserves a running 24-hour clock unless soft_reset or abnormal prior mode
 * (EXT_TEST, STOP, or 12-hour mode) requires a clean software reset. */
extern const pcf85063_driver_t pcf85063_driver;

/* Reads Seconds.OS (bit 7). true means clock integrity was lost. Error preserves *stopped. */
int pcf85063_oscillator_stopped(pcf85063_t *dev, bool *stopped, uint32_t transfer_ms);

/* Atomic 7-byte calendar burst read (0x04..0x0A). Returns INVALID_STATE when OS=1
 * or after an interrupted write, INVALID_RESPONSE on corrupted BCD. Error preserves *out. */
int pcf85063_read(pcf85063_t *dev, pcf85063_time_t *out, uint32_t transfer_ms);

/* Sets calendar using the datasheet STOP procedure (STOP=1 -> burst write with OS=0 -> STOP=0).
 * On I/O failure, state becomes WRITE_INCOMPLETE until a full write succeeds. */
int pcf85063_write(pcf85063_t *dev, const pcf85063_time_t *time, uint32_t transfer_ms);

/* Configures Offset register (0x02): offset in [-64, 63]; coarse_mode selects
 * 4.069 ppm/step every 4 min (true) vs 4.340 ppm/step every 2 h (false). */
int pcf85063_set_offset(pcf85063_t *dev, int8_t offset, bool coarse_mode, uint32_t transfer_ms);
int pcf85063_get_offset(pcf85063_t *dev, int8_t *offset, bool *coarse_mode, uint32_t transfer_ms);

/* Battery-backed 8-bit scratchpad RAM_byte (0x03). Error preserves *value. */
int pcf85063_ram_read(pcf85063_t *dev, uint8_t *value, uint32_t transfer_ms);
int pcf85063_ram_write(pcf85063_t *dev, uint8_t value, uint32_t transfer_ms);

/* Executes software reset (Control_1 = 0x58, sets OS=1) and reapplies configured
 * Control_1/Control_2. Caller must set valid time via pcf85063_write before reading. */
int pcf85063_soft_reset(pcf85063_t *dev, uint32_t transfer_ms);

/* Detaches borrowed bus without closing it or stopping the RTC. Idempotent once closed. */
int pcf85063_close(pcf85063_t *dev);

#ifdef __cplusplus
}
#endif
