// SPDX-License-Identifier: MIT
#include "co5300.h"
#include "xiaotai/port/os.h"

/* Chipone CO5300 MIPI-DCS & vendor command codes (verified against
 * CO5300 datasheet and esp_lcd_co5300 2.2.0 QSPI/SPI register map). */
enum {
    CMD_SWRESET = 0x01U,
    CMD_SLPIN = 0x10U,
    CMD_SLPOUT = 0x11U,
    CMD_INVOFF = 0x20U,
    CMD_INVON = 0x21U,
    CMD_DISPOFF = 0x28U,
    CMD_DISPON = 0x29U,
    CMD_CASET = 0x2AU,
    CMD_RASET = 0x2BU,
    CMD_RAMWR = 0x2CU,
    CMD_TEOFF = 0x34U,
    CMD_TEON = 0x35U,
    CMD_MADCTL = 0x36U,
    CMD_COLMOD = 0x3AU,
    CMD_RAMWRC = 0x3CU,
    CMD_WRDISBV = 0x51U,
    CMD_WRCTRLD = 0x53U,
    CMD_WRHBMDISBV = 0x63U,
    CMD_SETSPIMODE = 0xC4U,
    CMD_SETCMD = 0xFEU,

    COLMOD_RGB565 = 0x55U,
    SETSPIMODE_SRAM_WRITE = 0x80U,
    WRCTRLD_BCTRL_EN = 0x20U,
    TEON_VBLANK_MODE = 0x00U,
    HBM_BRIGHTNESS_MAX = 0xFFU,

    MADCTL_MY = 0x80U,
    MADCTL_MX = 0x40U,
    MADCTL_MV = 0x20U,
    MADCTL_BGR = 0x08U,

    CLEANUP_TIMEOUT_MS = 10U
};

typedef struct {
    co5300_t *dev;
    uint32_t ms;
    int64_t start_us;
} co5300_tx_t;

static uint32_t left_ms(co5300_tx_t t)
{
    if (t.ms == 0U || t.ms == XIAOTAI_WAIT_FOREVER)
        return t.ms;
    const int64_t delta_us = xiaotai_time_us() - t.start_us;
    if (delta_us <= 0)
        return t.ms;
    const uint64_t elapsed_ms = (uint64_t)delta_us / 1000ULL;
    return elapsed_ms >= (uint64_t)t.ms ? 0U : (uint32_t)((uint64_t)t.ms - elapsed_ms);
}

static bool expired(co5300_tx_t t)
{
    return t.ms != 0U && left_ms(t) == 0U;
}

static int delay_ms(co5300_tx_t t, uint32_t ms)
{
    if (ms == 0U)
        return expired(t) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
    const int64_t start_us = xiaotai_time_us();
    const int64_t target_us = 1000LL * (int64_t)ms;
    for (;;) {
        const int64_t rem_us = target_us - (xiaotai_time_us() - start_us);
        if (rem_us <= 0)
            return expired(t) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
        const uint32_t rem = (uint32_t)((rem_us + 999LL) / 1000LL);
        /* Poll-only (t.ms == 0) yields left_ms(t) == 0 <= rem and returns
         * XIAOTAI_ERR_TIMEOUT immediately without blocking. */
        if (left_ms(t) <= rem)
            return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(rem);
    }
}

static bool rotation_valid(uint32_t rotation)
{
    return rotation == 0U || rotation == 90U || rotation == 180U || rotation == 270U;
}

static void logical_dims(uint32_t width, uint32_t height, uint32_t rotation,
                         uint32_t *out_w, uint32_t *out_h)
{
    const bool swapped = (rotation == 90U || rotation == 270U);
    *out_w = swapped ? height : width;
    *out_h = swapped ? width : height;
}

static uint8_t encode_madctl(uint32_t rotation, bool mirror_x, bool mirror_y, bool bgr)
{
    static const uint8_t rot_table[4] = {
        0x00U,
        (uint8_t)(MADCTL_MX | MADCTL_MV),
        (uint8_t)(MADCTL_MY | MADCTL_MX),
        (uint8_t)(MADCTL_MY | MADCTL_MV)
    };
    uint8_t v = rot_table[rotation / 90U];
    if (mirror_y)
        v = (uint8_t)(v ^ MADCTL_MY);
    if (mirror_x)
        v = (uint8_t)(v ^ MADCTL_MX);
    if (bgr)
        v = (uint8_t)(v ^ MADCTL_BGR);
    return v;
}

static uint8_t encode_brightness(uint8_t percent)
{
    return (uint8_t)(((uint32_t)percent * 255U + 50U) / 100U);
}

static bool geometry_valid(uint32_t width, uint32_t height, uint32_t rotation,
                           uint32_t col_offset, uint32_t row_offset)
{
    if (!rotation_valid(rotation))
        return false;
    if (width == 0U || height == 0U || width > CO5300_MAX_COORD || height > CO5300_MAX_COORD)
        return false;
    if (((width | height | col_offset | row_offset) & 1U) != 0U)
        return false;
    uint32_t lw = 0U;
    uint32_t lh = 0U;
    logical_dims(width, height, rotation, &lw, &lh);
    return col_offset <= CO5300_MAX_COORD - lw && row_offset <= CO5300_MAX_COORD - lh;
}

static int write_reset(co5300_tx_t t, bool high, bool *written)
{
    const uint32_t ms = left_ms(t);
    if (t.ms != 0U && ms == 0U)
        return XIAOTAI_ERR_TIMEOUT;
    const int err = t.dev->gpio->write(t.dev->cfg.reset, high ? 1U : 0U, ms);
    if (err == XIAOTAI_OK) {
        if (written != NULL)
            *written = true;
        if (expired(t))
            return XIAOTAI_ERR_TIMEOUT;
    }
    return err;
}

static int send_frame(co5300_tx_t t, uint8_t cmd, const uint8_t *params, uint32_t len)
{
    const uint32_t ms = left_ms(t);
    if (t.ms != 0U && ms == 0U)
        return XIAOTAI_ERR_TIMEOUT;
    const uint8_t hdr[CO5300_QSPI_HEADER_BYTES] = {
        CO5300_QSPI_OPCODE_WRITE_CMD, 0x00U, cmd, 0x00U
    };
    const xiaotai_spi_segment_t segs[2] = {
        { .tx = hdr, .rx = NULL, .bytes = CO5300_QSPI_HEADER_BYTES, .pulse_cs = 0U },
        { .tx = params, .rx = NULL, .bytes = len, .pulse_cs = 0U }
    };
    const uint32_t count = len > 0U ? 2U : 1U;
    const int err = t.dev->spi->transfer(t.dev->bus, segs, count, ms);
    if (err == XIAOTAI_OK && expired(t))
        return XIAOTAI_ERR_TIMEOUT;
    return err;
}

static int select_user_page(co5300_tx_t t, bool force)
{
    if (!force && t.dev->page == CO5300_PAGE_USER)
        return XIAOTAI_OK;
    const uint8_t page0 = CO5300_PAGE_USER;
    const int err = send_frame(t, CMD_SETCMD, &page0, 1U);
    if (err == XIAOTAI_OK)
        t.dev->page = CO5300_PAGE_USER;
    return err;
}

static int set_range(co5300_tx_t t, uint8_t cmd, uint32_t start, uint32_t count)
{
    const uint32_t end = start + count - 1U;
    const uint8_t payload[4] = {
        (uint8_t)((start >> 8) & 0xFFU),
        (uint8_t)(start & 0xFFU),
        (uint8_t)((end >> 8) & 0xFFU),
        (uint8_t)(end & 0xFFU)
    };
    return send_frame(t, cmd, payload, 4U);
}

static int panel_reset(co5300_tx_t t)
{
    int err = XIAOTAI_OK;
    if (t.dev->cfg.reset != NULL) {
        bool pulled_low = false;
        bool released = false;
        err = write_reset(t, false, &pulled_low);
        if (err == XIAOTAI_OK)
            err = delay_ms(t, CO5300_RESET_HOLD_MS);
        if (err == XIAOTAI_OK)
            err = write_reset(t, true, &released);
        if (err == XIAOTAI_OK)
            err = delay_ms(t, CO5300_HW_RESET_SETTLE_MS);
        if (err != XIAOTAI_OK && pulled_low && !released) {
            /* Never leave a borrowed active-low RESX pin stuck low on mid-reset
             * timeout/error; attempt a bounded release and preserve err. */
            const co5300_tx_t cleanup = { t.dev, CLEANUP_TIMEOUT_MS, xiaotai_time_us() };
            (void)write_reset(cleanup, true, NULL);
        }
    } else {
        err = select_user_page(t, true);
        if (err == XIAOTAI_OK)
            err = send_frame(t, CMD_SWRESET, NULL, 0U);
        if (err == XIAOTAI_OK)
            err = delay_ms(t, CO5300_SW_RESET_SETTLE_MS);
    }
    if (err == XIAOTAI_OK)
        t.dev->page = CO5300_PAGE_USER;
    return err;
}

static int apply_dcs_registers(co5300_tx_t t, bool initial)
{
    const co5300_t *d = t.dev;
    const uint8_t colmod = COLMOD_RGB565;
    const uint8_t te_mode = TEON_VBLANK_MODE;
    const uint8_t wrctrld = WRCTRLD_BCTRL_EN;
    const uint8_t brightness = encode_brightness(d->brightness_percent);
    const uint8_t hbm_max = HBM_BRIGHTNESS_MAX;

    int err = send_frame(t, CMD_MADCTL, &d->madctl, 1U);
    if (err == XIAOTAI_OK)
        err = send_frame(t, CMD_COLMOD, &colmod, 1U);
    if (err == XIAOTAI_OK && initial) {
        err = d->cfg.tearing_effect
                  ? send_frame(t, CMD_TEON, &te_mode, 1U)
                  : send_frame(t, CMD_TEOFF, NULL, 0U);
    }
    if (err == XIAOTAI_OK)
        err = send_frame(t, CMD_WRCTRLD, &wrctrld, 1U);
    if (err == XIAOTAI_OK)
        err = send_frame(t, CMD_WRDISBV, &brightness, 1U);
    if (err == XIAOTAI_OK && initial)
        err = send_frame(t, CMD_WRHBMDISBV, &hbm_max, 1U);
    if (err == XIAOTAI_OK)
        err = send_frame(t, d->cfg.invert ? CMD_INVON : CMD_INVOFF, NULL, 0U);
    return err;
}

static int run_custom_init(co5300_tx_t t, const co5300_init_cmd_t *cmds, size_t count)
{
    uint8_t cur_page = CO5300_PAGE_USER;
    for (size_t i = 0U; i < count; ++i) {
        int err = send_frame(t, cmds[i].cmd, cmds[i].params, cmds[i].len);
        if (err != XIAOTAI_OK)
            return err;
        if (cmds[i].cmd == CMD_SETCMD && cmds[i].len >= 1U)
            cur_page = cmds[i].params[0];
        if (cmds[i].delay_ms > 0U) {
            err = delay_ms(t, cmds[i].delay_ms);
            if (err != XIAOTAI_OK)
                return err;
        }
    }
    t.dev->page = cur_page;
    return select_user_page(t, false);
}

static int begin_active(co5300_t *dev)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == CO5300_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state != CO5300_ACTIVE || !dev->bus || !dev->spi)
        return XIAOTAI_ERR_INVALID_STATE;
    dev->state = CO5300_BUSY;
    return XIAOTAI_OK;
}

static int finish_op(co5300_tx_t t, int err, co5300_state_t ok_state)
{
    if (err == XIAOTAI_OK && expired(t))
        err = XIAOTAI_ERR_TIMEOUT;
    t.dev->state = err == XIAOTAI_OK ? ok_state : CO5300_FAULT;
    return err;
}

static int validate_open_cfg(const co5300_config_t *cfg)
{
    if (!cfg || cfg->brightness_percent > CO5300_MAX_BRIGHTNESS_PERCENT)
        return XIAOTAI_ERR_INVALID_ARG;
    if (!geometry_valid(cfg->width, cfg->height, cfg->rotation, cfg->col_offset, cfg->row_offset))
        return XIAOTAI_ERR_INVALID_ARG;
    if ((cfg->init_cmds != NULL) != (cfg->init_cmds_count != 0U) ||
        cfg->init_cmds_count > CO5300_MAX_INIT_CMDS)
        return XIAOTAI_ERR_INVALID_ARG;
    for (size_t i = 0U; i < cfg->init_cmds_count; ++i) {
        if (cfg->init_cmds[i].len > 0U && cfg->init_cmds[i].params == NULL)
            return XIAOTAI_ERR_INVALID_ARG;
    }
    return XIAOTAI_OK;
}

static bool valid_cap(const xiaotai_chip_cap_t *cap, uint32_t id, uint32_t major,
                      size_t ops_size, uint32_t min_limit)
{
    return cap && cap->struct_size >= sizeof(*cap) && cap->id == id && cap->major == major &&
           cap->ops && cap->ops_size >= ops_size && cap->limit >= min_limit;
}

static int query_ops(xiaotai_chip_query_t query, bool need_gpio, const xiaotai_spi_ops_t **out_spi,
                     const xiaotai_gpio_ops_t **out_gpio, uint32_t *out_limit)
{
    const xiaotai_chip_cap_t *scap = query(XIAOTAI_CHIP_SPI);
    if (!valid_cap(scap, XIAOTAI_CHIP_SPI, XIAOTAI_SPI_API_VERSION_MAJOR,
                   sizeof(xiaotai_spi_ops_t), CO5300_MIN_SPI_LIMIT))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_spi_ops_t *spi = (const xiaotai_spi_ops_t *)scap->ops;
    if (!spi->open || !spi->transfer || !spi->close)
        return XIAOTAI_ERR_NOT_SUPPORTED;

    const xiaotai_gpio_ops_t *gpio = NULL;
    if (need_gpio) {
        const xiaotai_chip_cap_t *gcap = query(XIAOTAI_CHIP_GPIO);
        if (!valid_cap(gcap, XIAOTAI_CHIP_GPIO, XIAOTAI_GPIO_API_VERSION_MAJOR,
                       sizeof(xiaotai_gpio_ops_t), 0U))
            return XIAOTAI_ERR_NOT_SUPPORTED;
        gpio = (const xiaotai_gpio_ops_t *)gcap->ops;
        if (!gpio->write)
            return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    *out_spi = spi;
    *out_gpio = gpio;
    *out_limit = scap->limit;
    return XIAOTAI_OK;
}

static uint64_t required_open_waits_ms(const co5300_config_t *cfg)
{
    uint64_t waits = cfg->reset != NULL
                         ? ((uint64_t)CO5300_RESET_HOLD_MS + (uint64_t)CO5300_HW_RESET_SETTLE_MS)
                         : (uint64_t)CO5300_SW_RESET_SETTLE_MS;
    waits += (uint64_t)CO5300_SLEEP_SETTLE_MS;
    for (size_t i = 0U; i < cfg->init_cmds_count; ++i)
        waits += (uint64_t)cfg->init_cmds[i].delay_ms;
    return waits;
}

static int open_panel(co5300_t *dev, xiaotai_chip_query_t query, xiaotai_spi_t *bus,
                      const co5300_config_t *cfg, uint32_t timeout_ms)
{
    if (!dev || !query || !bus || !cfg)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == CO5300_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state != CO5300_CLOSED || dev->bus != NULL)
        return XIAOTAI_ERR_INVALID_STATE;

    int err = validate_open_cfg(cfg);
    if (err != XIAOTAI_OK)
        return err;

    const xiaotai_spi_ops_t *spi = NULL;
    const xiaotai_gpio_ops_t *gpio = NULL;
    uint32_t spi_limit = 0U;
    err = query_ops(query, cfg->reset != NULL, &spi, &gpio, &spi_limit);
    if (err != XIAOTAI_OK)
        return err;

    for (size_t i = 0U; i < cfg->init_cmds_count; ++i) {
        if ((uint32_t)cfg->init_cmds[i].len > spi_limit - CO5300_QSPI_HEADER_BYTES)
            return XIAOTAI_ERR_INVALID_SIZE;
    }

    co5300_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    if ((uint64_t)left_ms(t) <= required_open_waits_ms(cfg))
        return XIAOTAI_ERR_TIMEOUT;

    const co5300_init_cmd_t *init_cmds = cfg->init_cmds;
    const size_t init_count = cfg->init_cmds_count;

    *dev = (co5300_t){ 0 };
    dev->state = CO5300_BUSY;
    dev->bus = bus;
    dev->spi = spi;
    dev->gpio = gpio;
    dev->cfg = *cfg;
    dev->cfg.init_cmds = NULL;
    dev->cfg.init_cmds_count = 0U;
    dev->spi_limit = spi_limit;
    dev->pixel_chunk = (spi_limit - CO5300_QSPI_HEADER_BYTES) & ~1U;
    dev->madctl = encode_madctl(cfg->rotation, cfg->mirror_x, cfg->mirror_y, cfg->bgr);
    dev->brightness_percent = cfg->brightness_percent;
    dev->page = CO5300_PAGE_USER;
    dev->display_on = !cfg->start_blank;

    uint32_t lw = 0U;
    uint32_t lh = 0U;
    logical_dims(cfg->width, cfg->height, cfg->rotation, &lw, &lh);
    const uint8_t spi_mode = SETSPIMODE_SRAM_WRITE;

    bool dispon_attempted = false;
    err = panel_reset(t);
    if (err == XIAOTAI_OK)
        err = select_user_page(t, true);
    if (err == XIAOTAI_OK)
        err = send_frame(t, CMD_SETSPIMODE, &spi_mode, 1U);
    if (err == XIAOTAI_OK && init_count > 0U)
        err = run_custom_init(t, init_cmds, init_count);
    if (err == XIAOTAI_OK)
        err = apply_dcs_registers(t, true);
    if (err == XIAOTAI_OK)
        err = set_range(t, CMD_CASET, cfg->col_offset, lw);
    if (err == XIAOTAI_OK)
        err = set_range(t, CMD_RASET, cfg->row_offset, lh);
    if (err == XIAOTAI_OK)
        err = send_frame(t, CMD_SLPOUT, NULL, 0U);
    if (err == XIAOTAI_OK)
        err = delay_ms(t, CO5300_SLEEP_SETTLE_MS);
    if (err == XIAOTAI_OK && !cfg->start_blank) {
        dispon_attempted = true;
        err = send_frame(t, CMD_DISPON, NULL, 0U);
    }
    if (err == XIAOTAI_OK && expired(t))
        err = XIAOTAI_ERR_TIMEOUT;

    if (err != XIAOTAI_OK) {
        if (dispon_attempted) {
            /* A zero-time poll short-circuits on real SPI ports. Give best-effort
             * blanking a short bounded budget in case DISPON reached the panel
             * just before timeout/error; preserve the original error code. */
            const co5300_tx_t cleanup = { dev, CLEANUP_TIMEOUT_MS, xiaotai_time_us() };
            (void)send_frame(cleanup, CMD_DISPOFF, NULL, 0U);
        }
        *dev = (co5300_t){ 0 };
        return err;
    }

    dev->state = CO5300_ACTIVE;
    return XIAOTAI_OK;
}

const co5300_driver_t co5300_driver = { "CO5300", open_panel };

int co5300_logical_size(const co5300_t *dev, uint32_t *width, uint32_t *height)
{
    if (!dev || !width || !height)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == CO5300_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state != CO5300_ACTIVE && dev->state != CO5300_SLEEP)
        return XIAOTAI_ERR_INVALID_STATE;
    logical_dims(dev->cfg.width, dev->cfg.height, dev->cfg.rotation, width, height);
    return XIAOTAI_OK;
}

int co5300_display(co5300_t *dev, bool on, uint32_t timeout_ms)
{
    int err = begin_active(dev);
    if (err != XIAOTAI_OK)
        return err;
    if (dev->display_on == on) {
        dev->state = CO5300_ACTIVE;
        return XIAOTAI_OK;
    }
    co5300_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    err = select_user_page(t, false);
    if (err == XIAOTAI_OK)
        err = send_frame(t, on ? CMD_DISPON : CMD_DISPOFF, NULL, 0U);
    if (err == XIAOTAI_OK && !expired(t))
        dev->display_on = on;
    return finish_op(t, err, CO5300_ACTIVE);
}

int co5300_set_brightness(co5300_t *dev, uint8_t percent, uint32_t timeout_ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == CO5300_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (percent > CO5300_MAX_BRIGHTNESS_PERCENT)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state != CO5300_ACTIVE || !dev->bus || !dev->spi)
        return XIAOTAI_ERR_INVALID_STATE;
    dev->state = CO5300_BUSY;
    co5300_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    const uint8_t hw = encode_brightness(percent);
    int err = select_user_page(t, false);
    if (err == XIAOTAI_OK)
        err = send_frame(t, CMD_WRDISBV, &hw, 1U);
    if (err == XIAOTAI_OK && !expired(t))
        dev->brightness_percent = percent;
    return finish_op(t, err, CO5300_ACTIVE);
}

int co5300_invert(co5300_t *dev, bool invert, uint32_t timeout_ms)
{
    int err = begin_active(dev);
    if (err != XIAOTAI_OK)
        return err;
    co5300_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    err = select_user_page(t, false);
    if (err == XIAOTAI_OK)
        err = send_frame(t, invert ? CMD_INVON : CMD_INVOFF, NULL, 0U);
    if (err == XIAOTAI_OK && !expired(t))
        dev->cfg.invert = invert;
    return finish_op(t, err, CO5300_ACTIVE);
}

int co5300_set_rotation(co5300_t *dev, uint32_t rotation, uint32_t col_offset,
                        uint32_t row_offset, bool mirror_x, bool mirror_y, uint32_t timeout_ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == CO5300_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state != CO5300_ACTIVE || !dev->bus || !dev->spi)
        return XIAOTAI_ERR_INVALID_STATE;
    if (!geometry_valid(dev->cfg.width, dev->cfg.height, rotation, col_offset, row_offset))
        return XIAOTAI_ERR_INVALID_ARG;

    dev->state = CO5300_BUSY;
    co5300_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    const uint8_t madctl = encode_madctl(rotation, mirror_x, mirror_y, dev->cfg.bgr);
    int err = select_user_page(t, false);
    if (err == XIAOTAI_OK)
        err = send_frame(t, CMD_MADCTL, &madctl, 1U);
    if (err == XIAOTAI_OK && !expired(t)) {
        dev->cfg.rotation = rotation;
        dev->cfg.col_offset = col_offset;
        dev->cfg.row_offset = row_offset;
        dev->cfg.mirror_x = mirror_x;
        dev->cfg.mirror_y = mirror_y;
        dev->madctl = madctl;
    }
    return finish_op(t, err, CO5300_ACTIVE);
}

int co5300_select_page(co5300_t *dev, uint8_t page, uint32_t timeout_ms)
{
    int err = begin_active(dev);
    if (err != XIAOTAI_OK)
        return err;
    co5300_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    err = send_frame(t, CMD_SETCMD, &page, 1U);
    if (err == XIAOTAI_OK && !expired(t))
        dev->page = page;
    return finish_op(t, err, CO5300_ACTIVE);
}

int co5300_power(co5300_t *dev, bool awake, uint32_t timeout_ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == CO5300_BUSY)
        return XIAOTAI_ERR_BUSY;
    if ((dev->state != CO5300_ACTIVE && dev->state != CO5300_SLEEP) || !dev->bus || !dev->spi)
        return XIAOTAI_ERR_INVALID_STATE;

    const co5300_state_t target = awake ? CO5300_ACTIVE : CO5300_SLEEP;
    if (dev->state == target)
        return XIAOTAI_OK;

    co5300_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    if (left_ms(t) <= CO5300_SLEEP_SETTLE_MS)
        return XIAOTAI_ERR_TIMEOUT;

    dev->state = CO5300_BUSY;
    int err = XIAOTAI_OK;
    if (!awake) {
        err = select_user_page(t, false);
        if (err == XIAOTAI_OK)
            err = send_frame(t, CMD_DISPOFF, NULL, 0U);
        if (err == XIAOTAI_OK)
            err = send_frame(t, CMD_SLPIN, NULL, 0U);
        if (err == XIAOTAI_OK)
            err = delay_ms(t, CO5300_SLEEP_SETTLE_MS);
    } else {
        err = select_user_page(t, true);
        if (err == XIAOTAI_OK)
            err = send_frame(t, CMD_SLPOUT, NULL, 0U);
        if (err == XIAOTAI_OK)
            err = delay_ms(t, CO5300_SLEEP_SETTLE_MS);
        if (err == XIAOTAI_OK)
            err = apply_dcs_registers(t, false);
        if (err == XIAOTAI_OK && dev->display_on)
            err = send_frame(t, CMD_DISPON, NULL, 0U);
    }
    return finish_op(t, err, target);
}

int co5300_write(co5300_t *dev, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                 const uint8_t *be565, size_t bytes, uint32_t timeout_ms)
{
    if (!dev || !be565)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == CO5300_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state != CO5300_ACTIVE || !dev->bus || !dev->spi)
        return XIAOTAI_ERR_INVALID_STATE;

    uint32_t lw = 0U;
    uint32_t lh = 0U;
    logical_dims(dev->cfg.width, dev->cfg.height, dev->cfg.rotation, &lw, &lh);
    if (w == 0U || h == 0U || ((x | y | w | h) & 1U) != 0U ||
        x >= lw || w > lw - x || y >= lh || h > lh - y)
        return XIAOTAI_ERR_INVALID_ARG;
    const uint64_t expected = 2ULL * (uint64_t)w * (uint64_t)h;
    if ((uint64_t)bytes != expected)
        return XIAOTAI_ERR_INVALID_ARG;

    dev->state = CO5300_BUSY;
    co5300_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
    int err = select_user_page(t, false);
    if (err == XIAOTAI_OK)
        err = set_range(t, CMD_CASET, x + dev->cfg.col_offset, w);
    if (err == XIAOTAI_OK)
        err = set_range(t, CMD_RASET, y + dev->cfg.row_offset, h);

    const uint8_t *cursor = be565;
    size_t remaining = bytes;
    bool first = true;
    while (err == XIAOTAI_OK && remaining > 0U) {
        const uint32_t chunk = remaining < (size_t)dev->pixel_chunk
                                   ? (uint32_t)remaining
                                   : dev->pixel_chunk;
        err = send_frame(t, first ? CMD_RAMWR : CMD_RAMWRC, cursor, chunk);
        cursor += chunk;
        remaining -= chunk;
        first = false;
    }
    return finish_op(t, err, CO5300_ACTIVE);
}

int co5300_close(co5300_t *dev, uint32_t timeout_ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == CO5300_BUSY)
        return XIAOTAI_ERR_BUSY;
    if (dev->state == CO5300_CLOSED)
        return XIAOTAI_OK;

    const co5300_state_t prev = dev->state;
    dev->state = CO5300_BUSY;

    int err = XIAOTAI_OK;
    if (prev == CO5300_ACTIVE && dev->bus && dev->spi) {
        co5300_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
        err = select_user_page(t, false);
        if (err == XIAOTAI_OK)
            err = send_frame(t, CMD_DISPOFF, NULL, 0U);
        if (err == XIAOTAI_OK)
            err = send_frame(t, CMD_SLPIN, NULL, 0U);
        if (err == XIAOTAI_OK)
            err = delay_ms(t, CO5300_SLEEP_SETTLE_MS);
        if (err == XIAOTAI_OK && expired(t))
            err = XIAOTAI_ERR_TIMEOUT;
    } else if (prev == CO5300_FAULT && dev->bus && dev->spi) {
        co5300_tx_t t = { dev, timeout_ms, xiaotai_time_us() };
        const uint32_t required =
            CO5300_SLEEP_SETTLE_MS +
            (dev->cfg.reset != NULL
                 ? (CO5300_RESET_HOLD_MS + CO5300_HW_RESET_SETTLE_MS)
                 : CO5300_SW_RESET_SETTLE_MS);
        if (left_ms(t) <= required) {
            err = XIAOTAI_ERR_TIMEOUT;
        } else {
            err = delay_ms(t, CO5300_SLEEP_SETTLE_MS);
            if (err == XIAOTAI_OK)
                err = panel_reset(t);
            if (err == XIAOTAI_OK && expired(t))
                err = XIAOTAI_ERR_TIMEOUT;
        }
    }

    *dev = (co5300_t){ 0 };
    return err;
}
