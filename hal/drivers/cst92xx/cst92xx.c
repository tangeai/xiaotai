// SPDX-License-Identifier: MIT
#include "cst92xx.h"

/* Hynitron CST9217 / CST9220 16-bit big-endian register & command map. */
enum {
    REG_DATA = 0xD000U,       /* Touch report frame & sync ACK write register */
    CMD_ENTER_INFO = 0xD101U, /* Enter command / debug-info mode */
    CMD_SLEEP = 0xD105U,      /* Enter deep sleep mode (issued from command mode) */
    CMD_EXIT_INFO = 0xD109U,  /* Return to normal touch reporting mode */
    REG_RESOLUTION = 0xD1F8U, /* 4 B: LE16 res_x, LE16 res_y */
    REG_CHECKCODE = 0xD1FCU,  /* 4 B: LE32 checkcode; upper 16 bits == 0xCACA */
    REG_CHIP_INFO = 0xD204U,  /* 4 B: LE16 project_id, LE16 chip_id */
    REG_FW_VERSION = 0xD208U, /* 4 B: LE32 firmware version */

    REPORT_POINT_BYTES = 5U,
    REPORT_HEADER_BYTES = 7U, /* Point 0 (0..4), count (5), 0xAB sync marker (6) */
    REPORT_FRAME_BYTES = 12U, /* Header (0..6) + Point 1 (7..11) */
    REPORT_COUNT_OFFSET = 5U,
    REPORT_MARKER_OFFSET = 6U,
    REPORT_COUNT_MASK = 0x7FU,
    REPORT_MAX_HW_POINTS = 5U,
    REPORT_COVER_MASK = 0x80U,  /* Byte 4 bit 7: palm / cover-screen gesture */
    REPORT_SYNC_MARKER = 0xABU, /* Valid frame marker & host ACK value */

    POINT_STATUS_MASK = 0x0FU,
    POINT_STATUS_PRESSED = 0x06U
};

static const uint32_t CHECKCODE_PREFIX_MASK = 0xFFFF0000U;
static const uint32_t CHECKCODE_PREFIX_VALID = 0xCACA0000U;
static const uint32_t FW_VERSION_ERASED = 0xA5A5A5A5U;

static uint16_t decode_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t decode_le32(const uint8_t *p)
{
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int read_reg16(const cst92xx_t *d, uint16_t reg, uint8_t *rx, uint32_t len, uint32_t ms)
{
    const uint8_t tx[2] = { (uint8_t)(reg >> 8), (uint8_t)(reg & 0xFFU) };
    return d->ops->transfer(d->bus, d->address, tx, 2U, rx, len, ms);
}

static int write_cmd16(const cst92xx_t *d, uint16_t cmd, uint32_t ms)
{
    const uint8_t tx[2] = { (uint8_t)(cmd >> 8), (uint8_t)(cmd & 0xFFU) };
    return d->ops->transfer(d->bus, d->address, tx, 2U, NULL, 0U, ms);
}

static int write_ack(const cst92xx_t *d, uint32_t ms)
{
    const uint8_t tx[3] = {
        (uint8_t)(REG_DATA >> 8),
        (uint8_t)(REG_DATA & 0xFFU),
        REPORT_SYNC_MARKER
    };
    return d->ops->transfer(d->bus, d->address, tx, 3U, NULL, 0U, ms);
}

static void mode_settle(const cst92xx_t *d)
{
    if (d->cfg.delay_ms)
        d->cfg.delay_ms(d->cfg.ctx, CST92XX_MODE_SETTLE_MS);
}

static int begin(cst92xx_t *d, cst92xx_state_t *saved)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state == CST92XX_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (d->state == CST92XX_CLOSED || !d->bus || !d->ops)
        return XIAOTAI_ERR_INVALID_STATE;
    *saved = d->state;
    d->state = CST92XX_BUSY;
    return XIAOTAI_OK;
}

static int finish(cst92xx_t *d, cst92xx_state_t next, int err)
{
    d->state = next;
    return err;
}

static int validate_open_args(const cst92xx_t *d, xiaotai_chip_query_t query,
                              const xiaotai_i2c_t *bus, const cst92xx_config_t *cfg)
{
    if (!d || !query || !bus || !cfg)
        return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->address != 0U && cfg->address != CST92XX_I2C_ADDR)
        return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->width > CST92XX_MAX_DIM || cfg->height > CST92XX_MAX_DIM)
        return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->max_points > CST92XX_MAX_POINTS)
        return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_OK;
}

static const xiaotai_i2c_ops_t *query_i2c_ops(xiaotai_chip_query_t query, uint32_t min_limit)
{
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || !cap->ops ||
        cap->ops_size < sizeof(xiaotai_i2c_ops_t) || cap->limit < min_limit)
        return NULL;
    const xiaotai_i2c_ops_t *ops = (const xiaotai_i2c_ops_t *)cap->ops;
    if (!ops->open || !ops->transfer || !ops->close)
        return NULL;
    return ops;
}

static int probe_chip_info(const cst92xx_t *d, cst92xx_info_t *out, uint32_t ms)
{
    int err = write_cmd16(d, CMD_ENTER_INFO, ms);
    if (err)
        return err;
    mode_settle(d);

    uint8_t buf[4] = { 0 };
    cst92xx_info_t info = { 0 };

    err = read_reg16(d, REG_CHECKCODE, buf, 4U, ms);
    if (!err) {
        info.checkcode = decode_le32(buf);
        if ((info.checkcode & CHECKCODE_PREFIX_MASK) != CHECKCODE_PREFIX_VALID)
            err = XIAOTAI_ERR_INVALID_RESPONSE;
    }
    if (!err) {
        err = read_reg16(d, REG_RESOLUTION, buf, 4U, ms);
        if (!err) {
            info.res_x = decode_le16(buf);
            info.res_y = decode_le16(buf + 2);
        }
    }
    if (!err) {
        err = read_reg16(d, REG_CHIP_INFO, buf, 4U, ms);
        if (!err) {
            info.project_id = decode_le16(buf);
            info.chip_id = decode_le16(buf + 2);
            if (info.chip_id != CST92XX_CHIP_ID_9217 && info.chip_id != CST92XX_CHIP_ID_9220)
                err = XIAOTAI_ERR_INVALID_RESPONSE;
        }
    }
    if (!err) {
        err = read_reg16(d, REG_FW_VERSION, buf, 4U, ms);
        if (!err) {
            info.fw_version = decode_le32(buf);
            if (info.fw_version == FW_VERSION_ERASED)
                err = XIAOTAI_ERR_INVALID_RESPONSE;
        }
    }
    if (!err) {
        info.width = d->cfg.width ? d->cfg.width : (uint32_t)info.res_x;
        info.height = d->cfg.height ? d->cfg.height : (uint32_t)info.res_y;
        if (info.width == 0U || info.width > CST92XX_MAX_DIM ||
            info.height == 0U || info.height > CST92XX_MAX_DIM)
            err = XIAOTAI_ERR_INVALID_RESPONSE;
    }

    /* Always attempt to leave command mode so the controller resumes scanning. */
    const int exit_err = write_cmd16(d, CMD_EXIT_INFO, ms);
    if (!err) {
        if (exit_err)
            return exit_err;
        mode_settle(d);
        *out = info;
    }
    return err;
}

static int activate(cst92xx_t *d, uint32_t ms)
{
    if (d->cfg.reset) {
        int err = d->cfg.reset(d->cfg.ctx, ms);
        if (err)
            return err;
    }
    cst92xx_info_t info = { 0 };
    int err = probe_chip_info(d, &info, ms);
    if (!err)
        d->info = info;
    return err;
}

static int open_touch(cst92xx_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const cst92xx_config_t *cfg, uint32_t transfer_ms)
{
    int err = validate_open_args(d, query, bus, cfg);
    if (err)
        return err;
    if (d->state == CST92XX_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (d->state != CST92XX_CLOSED || d->bus != NULL)
        return XIAOTAI_ERR_INVALID_STATE;

    const uint32_t max_points = cfg->max_points ? (uint32_t)cfg->max_points : CST92XX_MAX_POINTS;
    const uint32_t report_len = (max_points == 1U) ? REPORT_HEADER_BYTES : REPORT_FRAME_BYTES;
    const xiaotai_i2c_ops_t *ops = query_i2c_ops(query, 2U + report_len);
    if (!ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;

    d->state = CST92XX_BUSY;
    d->cfg = *cfg;
    d->bus = bus;
    d->ops = ops;
    d->address = cfg->address ? cfg->address : CST92XX_I2C_ADDR;
    d->max_points = max_points;
    d->report_len = report_len;

    err = activate(d, transfer_ms);
    if (err) {
        *d = (cst92xx_t){ 0 };
        return err;
    }
    return finish(d, CST92XX_ACTIVE, XIAOTAI_OK);
}

const cst92xx_driver_t cst92xx_driver = { "CST92XX", open_touch };

static bool is_all_zero(const uint8_t *buf, uint32_t len)
{
    for (uint32_t i = 0U; i < len; ++i) {
        if (buf[i] != 0U)
            return false;
    }
    return true;
}

static int parse_frame(const cst92xx_t *d, const uint8_t *raw, cst92xx_frame_t *frame)
{
    *frame = (cst92xx_frame_t){ 0 };

    /* Echoed ACK in byte 0 or an all-zero buffer indicates no new touch report. */
    if (raw[0] == REPORT_SYNC_MARKER || is_all_zero(raw, d->report_len))
        return XIAOTAI_OK;
    if (raw[REPORT_MARKER_OFFSET] != REPORT_SYNC_MARKER)
        return XIAOTAI_ERR_INVALID_RESPONSE;

    frame->ready = true;
    if ((raw[4] & REPORT_COVER_MASK) != 0U) {
        frame->cover = true;
        return XIAOTAI_OK;
    }

    uint32_t reported = (uint32_t)(raw[REPORT_COUNT_OFFSET] & REPORT_COUNT_MASK);
    if (reported > REPORT_MAX_HW_POINTS)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    if (reported > d->max_points)
        reported = d->max_points;

    uint32_t seen_ids = 0U;
    for (uint32_t i = 0U; i < reported; ++i) {
        const uint32_t offset = (i == 0U) ? 0U : (i * REPORT_POINT_BYTES + 2U);
        const uint8_t *p = raw + offset;
        const uint8_t id = (uint8_t)(p[0] >> 4);
        const uint8_t status = (uint8_t)(p[0] & POINT_STATUS_MASK);
        if (status != POINT_STATUS_PRESSED)
            continue;
        if ((seen_ids & (1U << id)) != 0U)
            continue;

        uint16_t x = (uint16_t)(((uint16_t)p[1] << 4) | ((uint16_t)p[3] >> 4));
        uint16_t y = (uint16_t)(((uint16_t)p[2] << 4) | ((uint16_t)p[3] & 0x0FU));
        if (x >= d->info.width || y >= d->info.height) {
            if (!d->cfg.clamp_bounds)
                continue;
            if (x >= d->info.width)
                x = (uint16_t)(d->info.width - 1U);
            if (y >= d->info.height)
                y = (uint16_t)(d->info.height - 1U);
        }
        if (d->cfg.mirror_x)
            x = (uint16_t)(d->info.width - 1U - x);
        if (d->cfg.mirror_y)
            y = (uint16_t)(d->info.height - 1U - y);
        if (d->cfg.swap_xy) {
            const uint16_t tmp = x;
            x = y;
            y = tmp;
        }

        seen_ids |= (1U << id);
        frame->points[frame->count++] = (cst92xx_point_t){
            .x = x,
            .y = y,
            .id = id,
            .pressure = p[4],
            .event = CST92XX_EVENT_PRESSED
        };
    }
    return XIAOTAI_OK;
}

int cst92xx_read(cst92xx_t *dev, cst92xx_frame_t *out, uint32_t transfer_ms)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    cst92xx_state_t saved = CST92XX_CLOSED;
    int err = begin(dev, &saved);
    if (err)
        return err;
    if (saved != CST92XX_ACTIVE)
        return finish(dev, saved, XIAOTAI_ERR_INVALID_STATE);

    uint8_t raw[REPORT_FRAME_BYTES] = { 0 };
    err = read_reg16(dev, REG_DATA, raw, dev->report_len, transfer_ms);
    if (err)
        return finish(dev, CST92XX_RECOVERY, err);

    /* Acknowledge immediately so the controller clears its latched report buffer. */
    err = write_ack(dev, transfer_ms);
    if (err)
        return finish(dev, CST92XX_RECOVERY, err);

    cst92xx_frame_t frame = { 0 };
    err = parse_frame(dev, raw, &frame);
    if (!err)
        *out = frame;
    return finish(dev, CST92XX_ACTIVE, err);
}

int cst92xx_get_info(const cst92xx_t *dev, cst92xx_info_t *out)
{
    if (!dev || !out)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == CST92XX_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state == CST92XX_CLOSED || !dev->bus)
        return XIAOTAI_ERR_INVALID_STATE;
    *out = dev->info;
    return XIAOTAI_OK;
}

const char *cst92xx_model_name(uint16_t chip_id)
{
    if (chip_id == CST92XX_CHIP_ID_9217)
        return "CST9217";
    if (chip_id == CST92XX_CHIP_ID_9220)
        return "CST9220";
    return "UNKNOWN";
}

bool cst92xx_needs_recovery(const cst92xx_t *dev)
{
    return dev != NULL && dev->state == CST92XX_RECOVERY;
}

int cst92xx_sleep(cst92xx_t *dev, uint32_t transfer_ms)
{
    cst92xx_state_t saved = CST92XX_CLOSED;
    int err = begin(dev, &saved);
    if (err)
        return err;
    if (saved != CST92XX_ACTIVE)
        return finish(dev, saved, XIAOTAI_ERR_INVALID_STATE);

    /* Enter command mode and issue deep sleep. Bus failures leave state uncertain. */
    err = write_cmd16(dev, CMD_ENTER_INFO, transfer_ms);
    if (!err) {
        mode_settle(dev);
        err = write_cmd16(dev, CMD_SLEEP, transfer_ms);
    }
    return finish(dev, err ? CST92XX_RECOVERY : CST92XX_SLEEP, err);
}

int cst92xx_wake(cst92xx_t *dev, uint32_t transfer_ms)
{
    cst92xx_state_t saved = CST92XX_CLOSED;
    int err = begin(dev, &saved);
    if (err)
        return err;
    if (saved != CST92XX_SLEEP && saved != CST92XX_RECOVERY)
        return finish(dev, saved, XIAOTAI_ERR_INVALID_STATE);

    err = activate(dev, transfer_ms);
    return finish(dev, err ? CST92XX_RECOVERY : CST92XX_ACTIVE, err);
}

int cst92xx_close(cst92xx_t *dev)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == CST92XX_BUSY)
        return XIAOTAI_ERR_BUSY;
    *dev = (cst92xx_t){ 0 };
    return XIAOTAI_OK;
}
