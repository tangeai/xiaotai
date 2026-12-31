// SPDX-License-Identifier: MIT
#include "pcf85063.h"

/* NXP PCF85063A Rev. 7 / PCF85063TP Rev. 4 register map (0x00..0x0A). */
enum {
    REG_CONTROL_1 = 0x00U,
    REG_CONTROL_2 = 0x01U,
    REG_OFFSET = 0x02U,
    REG_RAM_BYTE = 0x03U,
    REG_SECONDS = 0x04U,
    CALENDAR_BYTES = 7U,

    CTRL1_CAP_SEL = 0x01U,
    CTRL1_MODE_12_24 = 0x02U,
    CTRL1_STOP = 0x20U,
    CTRL1_EXT_TEST = 0x80U,
    /* Bits 6, 4 (SR), and 3 always read as 0 on PCF85063A/TP/ATL (Table 4). */
    CTRL1_RESERVED_MASK = 0x58U,
    /* Software reset command value for Control_1 (section 7.2.1.3, Table 5). */
    CTRL1_SOFT_RESET = 0x58U,
    /* Prior modes that invalidate running 24-hour calendar interpretation. */
    CTRL1_ABNORMAL_MASK = CTRL1_EXT_TEST | CTRL1_STOP | CTRL1_MODE_12_24,

    OFFSET_MODE_COARSE = 0x80U,
    OFFSET_VALUE_MASK = 0x7FU,
    SECONDS_OS_BIT = 0x80U
};

static int read_regs(const pcf85063_t *d, uint8_t reg, uint8_t *rx, uint32_t len, uint32_t ms)
{
    return d->ops->transfer(d->bus, PCF85063_I2C_ADDR, &reg, 1U, rx, len, ms);
}

static int write_bytes(const pcf85063_t *d, const uint8_t *tx, uint32_t len, uint32_t ms)
{
    return d->ops->transfer(d->bus, PCF85063_I2C_ADDR, tx, len, NULL, 0U, ms);
}

static int begin(pcf85063_t *d, pcf85063_state_t *saved)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state == PCF85063_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (d->state == PCF85063_CLOSED || !d->bus || !d->ops)
        return XIAOTAI_ERR_INVALID_STATE;
    *saved = d->state;
    d->state = PCF85063_BUSY;
    return XIAOTAI_OK;
}

static int finish(pcf85063_t *d, pcf85063_state_t next, int err)
{
    d->state = next;
    return err;
}

static uint8_t encode_clkout(pcf85063_clkout_t clkout)
{
    if (clkout == PCF85063_CLKOUT_OFF)
        return 0x07U;
    return (uint8_t)((unsigned)clkout - 1U);
}

static int apply_reset_and_config(const pcf85063_t *d, bool do_reset, uint32_t ms)
{
    if (do_reset) {
        const uint8_t reset_cmd[] = { REG_CONTROL_1, CTRL1_SOFT_RESET };
        int err = write_bytes(d, reset_cmd, (uint32_t)sizeof(reset_cmd), ms);
        if (err)
            return err;
        uint8_t ctrl1 = 0U;
        err = read_regs(d, REG_CONTROL_1, &ctrl1, 1U, ms);
        if (err)
            return err;
        if ((ctrl1 & CTRL1_RESERVED_MASK) != 0U)
            return XIAOTAI_ERR_INVALID_RESPONSE;
    }
    const uint8_t setup[] = { REG_CONTROL_1, d->ctrl1_run, d->ctrl2_cfg };
    return write_bytes(d, setup, (uint32_t)sizeof(setup), ms);
}

static bool time_valid(const pcf85063_time_t *t)
{
    static const uint8_t mdays[12] = { 31U, 28U, 31U, 30U, 31U, 30U, 31U, 31U, 30U, 31U, 30U, 31U };
    if (t->year < 2000U || t->year > 2099U || t->month < 1U || t->month > 12U ||
        t->weekday > 6U || t->hour > 23U || t->minute > 59U || t->second > 59U)
        return false;
    uint8_t max_day = mdays[t->month - 1U];
    if (t->month == 2U && (t->year % 4U) == 0U)
        max_day = 29U;
    return t->day >= 1U && t->day <= max_day;
}

static bool bcd_decode(uint8_t raw, uint8_t mask, uint8_t *out)
{
    const uint8_t v = (uint8_t)(raw & mask);
    const uint8_t hi = (uint8_t)(v >> 4);
    const uint8_t lo = (uint8_t)(v & 0x0FU);
    if (hi > 9U || lo > 9U)
        return false;
    *out = (uint8_t)(hi * 10U + lo);
    return true;
}

static uint8_t bcd_encode(uint8_t value)
{
    return (uint8_t)(((value / 10U) << 4) | (value % 10U));
}

static int validate_open_args(const pcf85063_t *d, xiaotai_chip_query_t query,
                              const xiaotai_i2c_t *bus, const pcf85063_config_t *cfg)
{
    if (!d || !query || !bus || !cfg)
        return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->address != 0U && cfg->address != PCF85063_I2C_ADDR)
        return XIAOTAI_ERR_INVALID_ARG;
    if ((unsigned)cfg->cap_sel > (unsigned)PCF85063_CAP_12_5PF ||
        (unsigned)cfg->clkout > (unsigned)PCF85063_CLKOUT_1HZ)
        return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_OK;
}

static const xiaotai_i2c_ops_t *query_i2c_ops(xiaotai_chip_query_t query)
{
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || !cap->ops ||
        cap->ops_size < sizeof(xiaotai_i2c_ops_t) || cap->limit < 1U + CALENDAR_BYTES)
        return NULL;
    const xiaotai_i2c_ops_t *ops = (const xiaotai_i2c_ops_t *)cap->ops;
    if (!ops->open || !ops->transfer || !ops->close)
        return NULL;
    return ops;
}

static int open_rtc(pcf85063_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                    const pcf85063_config_t *cfg, uint32_t transfer_ms)
{
    int err = validate_open_args(d, query, bus, cfg);
    if (err)
        return err;
    if (d->state == PCF85063_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (d->state != PCF85063_CLOSED || d->bus != NULL)
        return XIAOTAI_ERR_INVALID_STATE;

    const xiaotai_i2c_ops_t *ops = query_i2c_ops(query);
    if (!ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;

    d->state = PCF85063_BUSY;
    d->bus = bus;
    d->ops = ops;
    d->ctrl1_run = (cfg->cap_sel == PCF85063_CAP_12_5PF) ? CTRL1_CAP_SEL : 0U;
    d->ctrl2_cfg = encode_clkout(cfg->clkout);

    uint8_t ctrl1 = 0U;
    err = read_regs(d, REG_CONTROL_1, &ctrl1, 1U, transfer_ms);
    if (!err && (ctrl1 & CTRL1_RESERVED_MASK) != 0U)
        err = XIAOTAI_ERR_INVALID_RESPONSE;
    if (!err) {
        const bool need_reset = cfg->soft_reset || ((ctrl1 & CTRL1_ABNORMAL_MASK) != 0U);
        err = apply_reset_and_config(d, need_reset, transfer_ms);
    }
    if (err) {
        *d = (pcf85063_t){ 0 };
        return err;
    }
    return finish(d, PCF85063_READY, XIAOTAI_OK);
}

const pcf85063_driver_t pcf85063_driver = { "PCF85063", open_rtc };

int pcf85063_oscillator_stopped(pcf85063_t *dev, bool *stopped, uint32_t transfer_ms)
{
    if (!stopped)
        return XIAOTAI_ERR_INVALID_ARG;
    pcf85063_state_t saved = PCF85063_CLOSED;
    int err = begin(dev, &saved);
    if (err)
        return err;
    uint8_t sec = 0U;
    err = read_regs(dev, REG_SECONDS, &sec, 1U, transfer_ms);
    if (!err)
        *stopped = (sec & SECONDS_OS_BIT) != 0U;
    return finish(dev, saved, err);
}

int pcf85063_read(pcf85063_t *dev, pcf85063_time_t *out, uint32_t transfer_ms)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    pcf85063_state_t saved = PCF85063_CLOSED;
    int err = begin(dev, &saved);
    if (err)
        return err;
    if (saved != PCF85063_READY)
        return finish(dev, saved, XIAOTAI_ERR_INVALID_STATE);

    uint8_t raw[CALENDAR_BYTES] = { 0 };
    err = read_regs(dev, REG_SECONDS, raw, CALENDAR_BYTES, transfer_ms);
    if (err)
        return finish(dev, saved, err);
    if ((raw[0] & SECONDS_OS_BIT) != 0U)
        return finish(dev, saved, XIAOTAI_ERR_INVALID_STATE);

    uint8_t sec = 0U, min = 0U, hour = 0U, day = 0U, month = 0U, year = 0U;
    if (!bcd_decode(raw[0], 0x7FU, &sec) || !bcd_decode(raw[1], 0x7FU, &min) ||
        !bcd_decode(raw[2], 0x3FU, &hour) || !bcd_decode(raw[3], 0x3FU, &day) ||
        !bcd_decode(raw[5], 0x1FU, &month) || !bcd_decode(raw[6], 0xFFU, &year))
        return finish(dev, saved, XIAOTAI_ERR_INVALID_RESPONSE);

    const pcf85063_time_t t = {
        .year = (uint16_t)(2000U + (uint16_t)year),
        .month = month,
        .day = day,
        .weekday = (uint8_t)(raw[4] & 0x07U),
        .hour = hour,
        .minute = min,
        .second = sec
    };
    if (!time_valid(&t))
        return finish(dev, saved, XIAOTAI_ERR_INVALID_RESPONSE);
    *out = t;
    return finish(dev, saved, XIAOTAI_OK);
}

int pcf85063_write(pcf85063_t *dev, const pcf85063_time_t *time, uint32_t transfer_ms)
{
    if (!time || !time_valid(time))
        return XIAOTAI_ERR_INVALID_ARG;
    pcf85063_state_t saved = PCF85063_CLOSED;
    int err = begin(dev, &saved);
    if (err)
        return err;

    /* Datasheet section 7.2.1.1: stop clock, write calendar with OS=0, restart. */
    const uint8_t stop_cmd[] = { REG_CONTROL_1, (uint8_t)(dev->ctrl1_run | CTRL1_STOP) };
    const uint8_t cal[] = {
        REG_SECONDS,
        bcd_encode(time->second),
        bcd_encode(time->minute),
        bcd_encode(time->hour),
        bcd_encode(time->day),
        time->weekday,
        bcd_encode(time->month),
        bcd_encode((uint8_t)(time->year - 2000U))
    };
    const uint8_t run_cmd[] = { REG_CONTROL_1, dev->ctrl1_run };

    err = write_bytes(dev, stop_cmd, (uint32_t)sizeof(stop_cmd), transfer_ms);
    if (!err)
        err = write_bytes(dev, cal, (uint32_t)sizeof(cal), transfer_ms);
    if (!err)
        err = write_bytes(dev, run_cmd, (uint32_t)sizeof(run_cmd), transfer_ms);
    return finish(dev, err ? PCF85063_WRITE_INCOMPLETE : PCF85063_READY, err);
}

int pcf85063_set_offset(pcf85063_t *dev, int8_t offset, bool coarse_mode, uint32_t transfer_ms)
{
    if (offset < PCF85063_OFFSET_MIN || offset > PCF85063_OFFSET_MAX)
        return XIAOTAI_ERR_INVALID_ARG;
    pcf85063_state_t saved = PCF85063_CLOSED;
    int err = begin(dev, &saved);
    if (err)
        return err;
    const uint8_t encoded = (uint8_t)((coarse_mode ? OFFSET_MODE_COARSE : 0U) |
                                      ((uint8_t)offset & OFFSET_VALUE_MASK));
    const uint8_t tx[] = { REG_OFFSET, encoded };
    err = write_bytes(dev, tx, (uint32_t)sizeof(tx), transfer_ms);
    return finish(dev, saved, err);
}

int pcf85063_get_offset(pcf85063_t *dev, int8_t *offset, bool *coarse_mode, uint32_t transfer_ms)
{
    if (!offset && !coarse_mode)
        return XIAOTAI_ERR_INVALID_ARG;
    pcf85063_state_t saved = PCF85063_CLOSED;
    int err = begin(dev, &saved);
    if (err)
        return err;
    uint8_t raw = 0U;
    err = read_regs(dev, REG_OFFSET, &raw, 1U, transfer_ms);
    if (!err) {
        if (offset) {
            const int mag = (int)(raw & OFFSET_VALUE_MASK);
            *offset = (raw & 0x40U) ? (int8_t)(mag - 128) : (int8_t)mag;
        }
        if (coarse_mode)
            *coarse_mode = (raw & OFFSET_MODE_COARSE) != 0U;
    }
    return finish(dev, saved, err);
}

int pcf85063_ram_read(pcf85063_t *dev, uint8_t *value, uint32_t transfer_ms)
{
    if (!value)
        return XIAOTAI_ERR_INVALID_ARG;
    pcf85063_state_t saved = PCF85063_CLOSED;
    int err = begin(dev, &saved);
    if (err)
        return err;
    uint8_t raw = 0U;
    err = read_regs(dev, REG_RAM_BYTE, &raw, 1U, transfer_ms);
    if (!err)
        *value = raw;
    return finish(dev, saved, err);
}

int pcf85063_ram_write(pcf85063_t *dev, uint8_t value, uint32_t transfer_ms)
{
    pcf85063_state_t saved = PCF85063_CLOSED;
    int err = begin(dev, &saved);
    if (err)
        return err;
    const uint8_t tx[] = { REG_RAM_BYTE, value };
    err = write_bytes(dev, tx, (uint32_t)sizeof(tx), transfer_ms);
    return finish(dev, saved, err);
}

int pcf85063_soft_reset(pcf85063_t *dev, uint32_t transfer_ms)
{
    pcf85063_state_t saved = PCF85063_CLOSED;
    int err = begin(dev, &saved);
    if (err)
        return err;
    err = apply_reset_and_config(dev, true, transfer_ms);
    return finish(dev, err ? PCF85063_WRITE_INCOMPLETE : PCF85063_READY, err);
}

int pcf85063_close(pcf85063_t *dev)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == PCF85063_BUSY)
        return XIAOTAI_ERR_BUSY;
    *dev = (pcf85063_t){ 0 };
    return XIAOTAI_OK;
}
