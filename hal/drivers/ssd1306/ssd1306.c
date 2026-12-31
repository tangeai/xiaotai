// SPDX-License-Identifier: MIT
#include "ssd1306.h"
#include <string.h>

/* Solomon Systech SSD1306 (Rev. 1.1) command and I2C control byte constants. */
enum {
    CTRL_CMD = 0x00U,
    CTRL_DATA = 0x40U,
    MIN_I2C_LIMIT = 4U,

    CMD_SET_MEMORY_MODE = 0x20U,
    CMD_SET_COLUMN_ADDR = 0x21U,
    CMD_SET_PAGE_ADDR = 0x22U,
    CMD_DEACTIVATE_SCROLL = 0x2EU,
    CMD_SET_START_LINE_0 = 0x40U,
    CMD_SET_CONTRAST = 0x81U,
    CMD_CHARGE_PUMP = 0x8DU,
    CMD_SEG_REMAP_OFF = 0xA0U,
    CMD_SEG_REMAP_ON = 0xA1U,
    CMD_DISPLAY_RESUME_RAM = 0xA4U,
    CMD_NORMAL_DISPLAY = 0xA6U,
    CMD_INVERSE_DISPLAY = 0xA7U,
    CMD_SET_MULTIPLEX = 0xA8U,
    CMD_DISPLAY_OFF = 0xAEU,
    CMD_DISPLAY_ON = 0xAFU,
    CMD_COM_SCAN_INC = 0xC0U,
    CMD_COM_SCAN_DEC = 0xC8U,
    CMD_SET_DISPLAY_OFFSET = 0xD3U,
    CMD_SET_DISPLAY_CLOCK = 0xD5U,
    CMD_SET_PRECHARGE = 0xD9U,
    CMD_SET_COM_PINS = 0xDAU,
    CMD_SET_VCOMH_DESELECT = 0xDBU,
    CMD_NOP = 0xE3U,

    CHARGE_PUMP_ON = 0x14U,
    CHARGE_PUMP_OFF = 0x10U,
    PRECHARGE_INTERNAL = 0xF1U,
    PRECHARGE_EXTERNAL = 0x22U,
    VCOMH_DESELECT_DEFAULT = 0x20U, /* ~0.77 * VCC (datasheet section 10.1.20) */
    CLOCK_DIV_DEFAULT = 0x80U
};

static int send_bytes(const ssd1306_t *dev, const uint8_t *tx, uint32_t len, uint32_t ms)
{
    return dev->ops->transfer(dev->bus, dev->address, tx, len, NULL, 0U, ms);
}

static int send_recovery_off(const ssd1306_t *dev, uint32_t ms)
{
    /* Prefix Display OFF with two NOPs so an interrupted 2-byte or 3-byte
     * command (max two parameter bytes, e.g. 0x21/0x22) cannot swallow 0xAE. */
    const uint8_t recover[] = { CTRL_CMD, CMD_NOP, CMD_NOP, CMD_DISPLAY_OFF };
    return send_bytes(dev, recover, (uint32_t)sizeof(recover), ms);
}

static uint8_t resolve_com_pins(const ssd1306_config_t *cfg)
{
    switch (cfg->com_pins) {
    case SSD1306_COM_PINS_SEQ:
        return 0x02U;
    case SSD1306_COM_PINS_ALT:
        return 0x12U;
    case SSD1306_COM_PINS_SEQ_REMAP:
        return 0x22U;
    case SSD1306_COM_PINS_ALT_REMAP:
        return 0x32U;
    case SSD1306_COM_PINS_AUTO:
    default:
        return (cfg->height == SSD1306_HEIGHT_64) ? 0x12U : 0x02U;
    }
}

static bool window_args_valid(uint32_t col, uint32_t page,
                              uint32_t width, uint32_t page_count,
                              uint32_t max_pages)
{
    if (width == 0U || page_count == 0U)
        return false;
    if (col >= SSD1306_WIDTH || width > SSD1306_WIDTH - col)
        return false;
    if (page >= max_pages || page_count > max_pages - page)
        return false;
    return true;
}

static int begin_active(ssd1306_t *dev)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == SSD1306_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state != SSD1306_ACTIVE || !dev->bus || !dev->ops ||
        dev->pages == 0U || dev->max_data == 0U)
        return XIAOTAI_ERR_INVALID_STATE;
    dev->state = SSD1306_BUSY;
    return XIAOTAI_OK;
}

static int set_window(const ssd1306_t *dev, uint32_t col, uint32_t page,
                      uint32_t width, uint32_t page_count, uint32_t ms)
{
    const uint8_t col_cmd[] = {
        CTRL_CMD, CMD_SET_COLUMN_ADDR, (uint8_t)col, (uint8_t)(col + width - 1U)
    };
    const uint8_t page_cmd[] = {
        CTRL_CMD, CMD_SET_PAGE_ADDR, (uint8_t)page, (uint8_t)(page + page_count - 1U)
    };
    int err = send_bytes(dev, col_cmd, (uint32_t)sizeof(col_cmd), ms);
    if (!err)
        err = send_bytes(dev, page_cmd, (uint32_t)sizeof(page_cmd), ms);
    return err;
}

static int stream_buffer(const ssd1306_t *dev, const uint8_t *data, size_t bytes, uint32_t ms)
{
    uint8_t tx[1U + SSD1306_WIDTH];
    tx[0] = CTRL_DATA;
    size_t pos = 0U;
    while (pos < bytes) {
        size_t chunk = bytes - pos;
        if (chunk > dev->max_data)
            chunk = dev->max_data;
        memcpy(tx + 1U, data + pos, chunk);
        int err = send_bytes(dev, tx, (uint32_t)(1U + chunk), ms);
        if (err)
            return err;
        pos += chunk;
    }
    return XIAOTAI_OK;
}

static int stream_pattern(const ssd1306_t *dev, size_t bytes, uint8_t pattern, uint32_t ms)
{
    uint8_t tx[1U + SSD1306_WIDTH];
    size_t fill_len = (bytes < dev->max_data) ? bytes : (size_t)dev->max_data;
    tx[0] = CTRL_DATA;
    memset(tx + 1U, pattern, fill_len);

    size_t remaining = bytes;
    while (remaining > 0U) {
        size_t chunk = (remaining > dev->max_data) ? (size_t)dev->max_data : remaining;
        int err = send_bytes(dev, tx, (uint32_t)(1U + chunk), ms);
        if (err)
            return err;
        remaining -= chunk;
    }
    return XIAOTAI_OK;
}

static int validate_open_args(const ssd1306_t *dev, xiaotai_chip_query_t query,
                              const xiaotai_i2c_t *bus, const ssd1306_config_t *cfg)
{
    if (!dev || !query || !bus || !cfg)
        return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->address != 0U && cfg->address != SSD1306_I2C_ADDR_PRIMARY &&
        cfg->address != SSD1306_I2C_ADDR_SECONDARY)
        return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->width != SSD1306_WIDTH ||
        (cfg->height != SSD1306_HEIGHT_64 && cfg->height != SSD1306_HEIGHT_32))
        return XIAOTAI_ERR_INVALID_ARG;
    if ((unsigned)cfg->charge_pump > (unsigned)SSD1306_CHARGE_PUMP_EXTERNAL ||
        (unsigned)cfg->com_pins > (unsigned)SSD1306_COM_PINS_ALT_REMAP)
        return XIAOTAI_ERR_INVALID_ARG;
    return XIAOTAI_OK;
}

static const xiaotai_i2c_ops_t *query_i2c_ops(xiaotai_chip_query_t query, uint8_t *max_data)
{
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || cap->limit < MIN_I2C_LIMIT ||
        !cap->ops || cap->ops_size < sizeof(xiaotai_i2c_ops_t))
        return NULL;
    const xiaotai_i2c_ops_t *ops = (const xiaotai_i2c_ops_t *)cap->ops;
    if (!ops->open || !ops->transfer || !ops->close)
        return NULL;
    const uint32_t payload = cap->limit - 1U;
    *max_data = (payload > SSD1306_WIDTH) ? (uint8_t)SSD1306_WIDTH : (uint8_t)payload;
    return ops;
}

static int initialize_panel(const ssd1306_t *dev, const ssd1306_config_t *cfg, uint32_t ms)
{
    const bool internal_pump = (cfg->charge_pump == SSD1306_CHARGE_PUMP_INTERNAL);
    const struct {
        uint8_t len;
        uint8_t tx[3];
    } setup[] = {
        { 2U, { CTRL_CMD, CMD_DISPLAY_OFF, 0U } },
        { 2U, { CTRL_CMD, CMD_DEACTIVATE_SCROLL, 0U } },
        { 3U, { CTRL_CMD, CMD_SET_DISPLAY_CLOCK, CLOCK_DIV_DEFAULT } },
        { 3U, { CTRL_CMD, CMD_SET_MULTIPLEX, (uint8_t)(cfg->height - 1U) } },
        { 3U, { CTRL_CMD, CMD_SET_DISPLAY_OFFSET, 0x00U } },
        { 2U, { CTRL_CMD, CMD_SET_START_LINE_0, 0U } },
        { 3U, { CTRL_CMD, CMD_CHARGE_PUMP, internal_pump ? CHARGE_PUMP_ON : CHARGE_PUMP_OFF } },
        { 3U, { CTRL_CMD, CMD_SET_MEMORY_MODE, 0x00U } },
        { 2U, { CTRL_CMD, cfg->mirror_x ? CMD_SEG_REMAP_ON : CMD_SEG_REMAP_OFF, 0U } },
        { 2U, { CTRL_CMD, cfg->mirror_y ? CMD_COM_SCAN_DEC : CMD_COM_SCAN_INC, 0U } },
        { 3U, { CTRL_CMD, CMD_SET_COM_PINS, resolve_com_pins(cfg) } },
        { 3U, { CTRL_CMD, CMD_SET_CONTRAST, cfg->contrast } },
        { 3U, { CTRL_CMD, CMD_SET_PRECHARGE, internal_pump ? PRECHARGE_INTERNAL : PRECHARGE_EXTERNAL } },
        { 3U, { CTRL_CMD, CMD_SET_VCOMH_DESELECT, VCOMH_DESELECT_DEFAULT } },
        { 2U, { CTRL_CMD, CMD_DISPLAY_RESUME_RAM, 0U } },
        { 2U, { CTRL_CMD, cfg->invert ? CMD_INVERSE_DISPLAY : CMD_NORMAL_DISPLAY, 0U } }
    };

    for (size_t i = 0; i < sizeof(setup) / sizeof(*setup); ++i) {
        int err = send_bytes(dev, setup[i].tx, setup[i].len, ms);
        if (err)
            return err;
    }

    int err = set_window(dev, 0U, 0U, dev->width, dev->pages, ms);
    if (err)
        return err;
    err = stream_pattern(dev, (size_t)dev->width * (size_t)dev->pages, 0x00U, ms);
    if (err)
        return err;

    const uint8_t on_cmd[] = { CTRL_CMD, CMD_DISPLAY_ON };
    return send_bytes(dev, on_cmd, (uint32_t)sizeof(on_cmd), ms);
}

static int open_panel(ssd1306_t *dev, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const ssd1306_config_t *cfg, uint32_t transfer_ms)
{
    int err = validate_open_args(dev, query, bus, cfg);
    if (err)
        return err;
    if (dev->state == SSD1306_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state != SSD1306_CLOSED || dev->bus != NULL || dev->ops != NULL)
        return XIAOTAI_ERR_INVALID_STATE;

    uint8_t max_data = 0U;
    const xiaotai_i2c_ops_t *ops = query_i2c_ops(query, &max_data);
    if (!ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;

    dev->state = SSD1306_BUSY;
    dev->bus = bus;
    dev->ops = ops;
    dev->address = cfg->address ? cfg->address : SSD1306_I2C_ADDR_PRIMARY;
    dev->width = cfg->width;
    dev->height = cfg->height;
    dev->pages = (uint8_t)(cfg->height / SSD1306_PAGE_ROWS);
    dev->max_data = max_data;

    err = initialize_panel(dev, cfg, transfer_ms);
    if (err) {
        if (send_recovery_off(dev, transfer_ms) == XIAOTAI_OK)
            *dev = (ssd1306_t){ 0 };
        else
            dev->state = SSD1306_CLOSE_ONLY;
        return err;
    }

    dev->state = SSD1306_ACTIVE;
    return XIAOTAI_OK;
}

const ssd1306_driver_t ssd1306_driver = { "SSD1306", open_panel };

int ssd1306_write_frame(ssd1306_t *dev, const uint8_t *frame, size_t bytes, uint32_t transfer_ms)
{
    if (!dev || !frame)
        return XIAOTAI_ERR_INVALID_ARG;
    int err = begin_active(dev);
    if (err)
        return err;
    const size_t expected = (size_t)dev->width * (size_t)dev->pages;
    if (bytes != expected) {
        dev->state = SSD1306_ACTIVE;
        return XIAOTAI_ERR_INVALID_ARG;
    }
    err = set_window(dev, 0U, 0U, dev->width, dev->pages, transfer_ms);
    if (err) {
        dev->state = SSD1306_CLOSE_ONLY;
        return err;
    }
    err = stream_buffer(dev, frame, expected, transfer_ms);
    dev->state = SSD1306_ACTIVE;
    return err;
}

int ssd1306_write_pages(ssd1306_t *dev, uint32_t first_page, const uint8_t *data, size_t bytes,
                        uint32_t transfer_ms)
{
    if (!dev || !data || bytes == 0U || (bytes % SSD1306_WIDTH) != 0U ||
        first_page >= SSD1306_MAX_PAGES ||
        (bytes / SSD1306_WIDTH) > (size_t)(SSD1306_MAX_PAGES - first_page))
        return XIAOTAI_ERR_INVALID_ARG;
    const uint32_t page_count = (uint32_t)(bytes / SSD1306_WIDTH);
    return ssd1306_write_window(dev, 0U, first_page, SSD1306_WIDTH, page_count,
                                data, bytes, transfer_ms);
}

int ssd1306_write_window(ssd1306_t *dev, uint32_t col, uint32_t page,
                         uint32_t width, uint32_t page_count,
                         const uint8_t *data, size_t bytes, uint32_t transfer_ms)
{
    if (!dev || !data || !window_args_valid(col, page, width, page_count, SSD1306_MAX_PAGES) ||
        bytes != (size_t)width * (size_t)page_count)
        return XIAOTAI_ERR_INVALID_ARG;
    int err = begin_active(dev);
    if (err)
        return err;
    if (!window_args_valid(col, page, width, page_count, dev->pages)) {
        dev->state = SSD1306_ACTIVE;
        return XIAOTAI_ERR_INVALID_ARG;
    }
    err = set_window(dev, col, page, width, page_count, transfer_ms);
    if (err) {
        dev->state = SSD1306_CLOSE_ONLY;
        return err;
    }
    err = stream_buffer(dev, data, bytes, transfer_ms);
    dev->state = SSD1306_ACTIVE;
    return err;
}

int ssd1306_fill_window(ssd1306_t *dev, uint32_t col, uint32_t page,
                        uint32_t width, uint32_t page_count,
                        uint8_t pattern, uint32_t transfer_ms)
{
    if (!dev || !window_args_valid(col, page, width, page_count, SSD1306_MAX_PAGES))
        return XIAOTAI_ERR_INVALID_ARG;
    int err = begin_active(dev);
    if (err)
        return err;
    if (!window_args_valid(col, page, width, page_count, dev->pages)) {
        dev->state = SSD1306_ACTIVE;
        return XIAOTAI_ERR_INVALID_ARG;
    }
    err = set_window(dev, col, page, width, page_count, transfer_ms);
    if (err) {
        dev->state = SSD1306_CLOSE_ONLY;
        return err;
    }
    err = stream_pattern(dev, (size_t)width * (size_t)page_count, pattern, transfer_ms);
    dev->state = SSD1306_ACTIVE;
    return err;
}

int ssd1306_flush_window(ssd1306_t *dev, uint32_t col, uint32_t page,
                         uint32_t width, uint32_t page_count,
                         ssd1306_fill_fn_t fill, void *ctx, uint32_t transfer_ms)
{
    if (!dev || !fill || !window_args_valid(col, page, width, page_count, SSD1306_MAX_PAGES))
        return XIAOTAI_ERR_INVALID_ARG;
    int err = begin_active(dev);
    if (err)
        return err;
    if (!window_args_valid(col, page, width, page_count, dev->pages)) {
        dev->state = SSD1306_ACTIVE;
        return XIAOTAI_ERR_INVALID_ARG;
    }

    uint8_t tx[1U + SSD1306_WIDTH] = { CTRL_DATA };
    bool window_sent = false;

    for (uint32_t p = 0U; p < page_count; ++p) {
        uint32_t offset = 0U;
        while (offset < width) {
            uint32_t chunk = width - offset;
            if (chunk > dev->max_data)
                chunk = dev->max_data;
            err = fill(ctx, col + offset, page + p, tx + 1U, (size_t)chunk);
            if (err) {
                dev->state = SSD1306_ACTIVE;
                return err;
            }
            if (!window_sent) {
                err = set_window(dev, col, page, width, page_count, transfer_ms);
                if (err) {
                    dev->state = SSD1306_CLOSE_ONLY;
                    return err;
                }
                window_sent = true;
            }
            err = send_bytes(dev, tx, 1U + chunk, transfer_ms);
            if (err) {
                dev->state = SSD1306_ACTIVE;
                return err;
            }
            offset += chunk;
        }
    }

    dev->state = SSD1306_ACTIVE;
    return XIAOTAI_OK;
}

static int send_setting(ssd1306_t *dev, const uint8_t *tx, uint32_t len, uint32_t ms)
{
    int err = begin_active(dev);
    if (err)
        return err;
    err = send_bytes(dev, tx, len, ms);
    dev->state = err ? SSD1306_CLOSE_ONLY : SSD1306_ACTIVE;
    return err;
}

int ssd1306_contrast(ssd1306_t *dev, uint8_t contrast, uint32_t transfer_ms)
{
    const uint8_t tx[] = { CTRL_CMD, CMD_SET_CONTRAST, contrast };
    return send_setting(dev, tx, (uint32_t)sizeof(tx), transfer_ms);
}

int ssd1306_invert(ssd1306_t *dev, bool invert, uint32_t transfer_ms)
{
    const uint8_t tx[] = { CTRL_CMD, invert ? CMD_INVERSE_DISPLAY : CMD_NORMAL_DISPLAY };
    return send_setting(dev, tx, (uint32_t)sizeof(tx), transfer_ms);
}

int ssd1306_mirror(ssd1306_t *dev, bool mirror_x, bool mirror_y, uint32_t transfer_ms)
{
    const uint8_t tx[] = {
        CTRL_CMD,
        mirror_x ? CMD_SEG_REMAP_ON : CMD_SEG_REMAP_OFF,
        mirror_y ? CMD_COM_SCAN_DEC : CMD_COM_SCAN_INC
    };
    return send_setting(dev, tx, (uint32_t)sizeof(tx), transfer_ms);
}

int ssd1306_power(ssd1306_t *dev, bool on, uint32_t transfer_ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == SSD1306_BUSY)
        return XIAOTAI_ERR_BUSY;
    if ((dev->state != SSD1306_ACTIVE && dev->state != SSD1306_SLEEP) ||
        !dev->bus || !dev->ops)
        return XIAOTAI_ERR_INVALID_STATE;

    const ssd1306_state_t target = on ? SSD1306_ACTIVE : SSD1306_SLEEP;
    if (dev->state == target)
        return XIAOTAI_OK;

    dev->state = SSD1306_BUSY;
    const uint8_t tx[] = { CTRL_CMD, on ? CMD_DISPLAY_ON : CMD_DISPLAY_OFF };
    int err = send_bytes(dev, tx, (uint32_t)sizeof(tx), transfer_ms);
    dev->state = err ? SSD1306_CLOSE_ONLY : target;
    return err;
}

int ssd1306_close(ssd1306_t *dev, uint32_t transfer_ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == SSD1306_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state == SSD1306_CLOSED)
        return XIAOTAI_OK;
    if ((dev->state != SSD1306_ACTIVE && dev->state != SSD1306_SLEEP &&
         dev->state != SSD1306_CLOSE_ONLY) || !dev->bus || !dev->ops)
        return XIAOTAI_ERR_INVALID_STATE;

    const ssd1306_state_t prev = dev->state;
    dev->state = SSD1306_BUSY;
    int err = XIAOTAI_OK;
    if (prev == SSD1306_CLOSE_ONLY) {
        err = send_recovery_off(dev, transfer_ms);
    } else if (prev != SSD1306_SLEEP) {
        const uint8_t off_cmd[] = { CTRL_CMD, CMD_DISPLAY_OFF };
        err = send_bytes(dev, off_cmd, (uint32_t)sizeof(off_cmd), transfer_ms);
    }

    if (err) {
        dev->state = SSD1306_CLOSE_ONLY;
        return err;
    }

    *dev = (ssd1306_t){ 0 };
    return XIAOTAI_OK;
}
