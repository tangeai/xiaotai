// SPDX-License-Identifier: MIT
#include "st7701.h"
#include "xiaotai/port/os.h"

typedef struct {
    st7701_t *d;
    uint32_t ms;
    int64_t start;
} st7701_tx_t;

enum {
    ST7701_CLEANUP_TIMEOUT_MS = 10u,
};

typedef struct {
    uint8_t cmd;
    uint8_t len;
    uint8_t params[16];
} st7701_dcs_t;

/* Waveshare 4.3" 480x800 ST7701 MIPI-DSI vendor initialization sequence
 * (corroborated against hardware BSP v1.0.1), excluding SLPOUT/DISPON which
 * are driven explicitly with enforced timing waits. */
static const st7701_dcs_t s_vendor_init[] = {
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x13}},
    {0xEF, 1, {0x08}},
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x10}},
    {0xC0, 2, {0x63, 0x00}},
    {0xC1, 2, {0x0D, 0x02}},
    {0xC2, 2, {0x17, 0x08}},
    {0xCC, 1, {0x10}},
    {0xB0, 16, {0x40, 0xC9, 0x94, 0x0E, 0x10, 0x05, 0x0B, 0x09,
                0x08, 0x26, 0x04, 0x52, 0x10, 0x69, 0x6B, 0x69}},
    {0xB1, 16, {0x40, 0xD2, 0x98, 0x0C, 0x92, 0x07, 0x09, 0x08,
                0x07, 0x25, 0x02, 0x0E, 0x0C, 0x6E, 0x78, 0x55}},
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x11}},
    {0xB0, 1, {0x5D}},
    {0xB1, 1, {0x4E}},
    {0xB2, 1, {0x87}},
    {0xB3, 1, {0x80}},
    {0xB5, 1, {0x4E}},
    {0xB7, 1, {0x85}},
    {0xB8, 1, {0x21}},
    {0xB9, 2, {0x10, 0x1F}},
    {0xBB, 1, {0x03}},
    {0xBC, 1, {0x00}},
    {0xC1, 1, {0x78}},
    {0xC2, 1, {0x78}},
    {0xD0, 1, {0x88}},
    {0xE0, 3, {0x00, 0x3A, 0x02}},
    {0xE1, 11, {0x04, 0xA0, 0x00, 0xA0, 0x05, 0xA0, 0x00, 0xA0, 0x00, 0x40, 0x40}},
    {0xE2, 13, {0x30, 0x00, 0x40, 0x40, 0x32, 0xA0, 0x00, 0xA0, 0x00, 0xA0, 0x00, 0xA0, 0x00}},
    {0xE3, 4, {0x00, 0x00, 0x33, 0x33}},
    {0xE4, 2, {0x44, 0x44}},
    {0xE5, 16, {0x09, 0x2E, 0xA0, 0xA0, 0x0B, 0x30, 0xA0, 0xA0,
                0x05, 0x2A, 0xA0, 0xA0, 0x07, 0x2C, 0xA0, 0xA0}},
    {0xE6, 4, {0x00, 0x00, 0x33, 0x33}},
    {0xE7, 2, {0x44, 0x44}},
    {0xE8, 16, {0x08, 0x2D, 0xA0, 0xA0, 0x0A, 0x2F, 0xA0, 0xA0,
                0x04, 0x29, 0xA0, 0xA0, 0x06, 0x2B, 0xA0, 0xA0}},
    {0xEB, 7, {0x00, 0x00, 0x4E, 0x4E, 0x00, 0x00, 0x00}},
    {0xEC, 2, {0x08, 0x01}},
    {0xED, 16, {0xB0, 0x2B, 0x98, 0xA4, 0x56, 0x7F, 0xFF, 0xFF,
                0xFF, 0xFF, 0xF7, 0x65, 0x4A, 0x89, 0xB2, 0x0B}},
    {0xEF, 6, {0x08, 0x08, 0x08, 0x45, 0x3F, 0x54}},
    {0xFF, 5, {0x77, 0x01, 0x00, 0x00, 0x00}},
    {0x3A, 1, {0x55}}, /* RGB565 16-bit pixel format */
};

static uint32_t left_ms(st7701_tx_t t)
{
    if (!t.ms || t.ms == UINT32_MAX) return t.ms;
    uint64_t elapsed = (uint64_t)(xiaotai_time_us() - t.start) / 1000ULL;
    return elapsed >= t.ms ? 0u : t.ms - (uint32_t)elapsed;
}

static bool expired(st7701_tx_t t) { return t.ms && !left_ms(t); }

static xiaotai_err_t delay_ms(st7701_tx_t t, uint32_t ms)
{
    int64_t end = xiaotai_time_us() + 1000LL * (int64_t)ms;
    for (;;) {
        int64_t us = end - xiaotai_time_us();
        if (us <= 0) return expired(t) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
        uint32_t rem = (uint32_t)((us + 999LL) / 1000LL);
        if (left_ms(t) <= rem) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(rem);
    }
}

static xiaotai_err_t write_dcs(st7701_tx_t t, uint8_t cmd, const uint8_t *params, uint32_t len)
{
    uint32_t ms = left_ms(t);
    if (t.ms && !ms) return XIAOTAI_ERR_TIMEOUT;
    xiaotai_err_t err = t.d->dsi_ops->write_dcs(t.d->dsi, cmd, len ? params : NULL, len, ms);
    if (err == XIAOTAI_OK && expired(t)) return XIAOTAI_ERR_TIMEOUT;
    return err;
}

/* Switch an active-low backlight from GPIO-HIGH (idle OFF) into PWM mode only
 * once brightness > 0% is actually requested (after first-frame gate), so
 * port PWM open() (which starts the pin LOW per port/common/bus.c) never
 * flashes an active-low backlight during bring-up or failure rollback. */
static xiaotai_err_t ensure_pwm_mode(st7701_tx_t t)
{
    st7701_t *d = t.d;
    const st7701_config_t *c = &d->cfg;
    if (d->bl_pwm) return XIAOTAI_OK;
    if (c->backlight_pin < 0 || c->backlight_hz == 0u) return XIAOTAI_OK;
    if (d->bl_gpio) {
        xiaotai_err_t cerr = d->gpio_ops->close(d->bl_gpio);
        if (cerr != XIAOTAI_OK) return cerr;
        d->bl_gpio = NULL;
    }
    xiaotai_err_t err = d->pwm_ops->open((uint32_t)c->backlight_pin, &d->bl_pwm);
    if (err != XIAOTAI_OK && c->backlight_active_low && d->gpio_ops) {
        /* Restore safe HIGH (OFF) level if PWM open failed. */
        uint32_t restore_ms = left_ms(t);
        if (restore_ms == 0u) restore_ms = ST7701_CLEANUP_TIMEOUT_MS;
        (void)d->gpio_ops->open((uint32_t)c->backlight_pin, XIAOTAI_GPIO_OUTPUT, 1u,
                                restore_ms, &d->bl_gpio);
    }
    return err;
}

static xiaotai_err_t apply_backlight(st7701_tx_t t, uint8_t percent)
{
    st7701_t *d = t.d;
    const st7701_config_t *c = &d->cfg;
    if (expired(t)) return XIAOTAI_ERR_TIMEOUT;
    if (c->backlight_pin < 0) return XIAOTAI_OK;

    if (c->backlight_hz > 0u) {
        /* For active-low PWM before first lit frame, bl_gpio holds HIGH (OFF).
         * Turning OFF while still in GPIO mode keeps it HIGH without touching PWM. */
        if (percent == 0u && !d->bl_pwm && d->bl_gpio) {
            uint32_t ms = left_ms(t);
            if (t.ms && !ms) return XIAOTAI_ERR_TIMEOUT;
            return d->gpio_ops->write(d->bl_gpio, c->backlight_active_low ? 1u : 0u, ms);
        }
        if (percent > 0u && !d->bl_pwm) {
            xiaotai_err_t err = ensure_pwm_mode(t);
            if (err != XIAOTAI_OK) return err;
        }
        if (d->bl_pwm) {
            uint32_t on_ppm = (uint32_t)percent * 10000u;
            uint32_t duty = c->backlight_active_low ? (1000000u - on_ppm) : on_ppm;
            uint32_t ahz = 0, appm = 0;
            xiaotai_err_t err = d->pwm_ops->set(d->bl_pwm, c->backlight_hz, duty, &ahz, &appm);
            if (err != XIAOTAI_OK) return err;
            if (!ahz || appm > 1000000u || (percent == 0u && appm != duty))
                return XIAOTAI_ERR_INVALID_RESPONSE;
            /* Runtime OFF: active-low MUST stay at 100% (idle HIGH) without
             * calling pwm->close() (bus_wave_stop drives LOW per chip-interface
             * contract); active-high stops PWM cleanly via pwm->close(). */
            if (percent == 0u && !c->backlight_active_low) {
                err = d->pwm_ops->close(d->bl_pwm);
                if (err != XIAOTAI_OK) return err;
                d->bl_pwm = NULL;
            }
            return XIAOTAI_OK;
        }
    }

    if (d->bl_gpio) {
        uint32_t ms = left_ms(t);
        if (t.ms && !ms) return XIAOTAI_ERR_TIMEOUT;
        uint32_t level = ((percent > 0u) != c->backlight_active_low) ? 1u : 0u;
        return d->gpio_ops->write(d->bl_gpio, level, ms);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t hw_reset(st7701_tx_t t)
{
    st7701_t *d = t.d;
    if (!d->reset_gpio) return XIAOTAI_OK;
    uint32_t ms = left_ms(t);
    if (ms <= 130u) return XIAOTAI_ERR_TIMEOUT;
    xiaotai_err_t err = d->gpio_ops->write(d->reset_gpio, 0u, ms);
    if (err == XIAOTAI_OK) err = delay_ms(t, 10u);
    bool high_ok = false;
    if (err == XIAOTAI_OK) {
        ms = left_ms(t);
        if (t.ms && !ms) {
            err = XIAOTAI_ERR_TIMEOUT;
        } else {
            err = d->gpio_ops->write(d->reset_gpio, 1u, ms);
            high_ok = (err == XIAOTAI_OK);
        }
    }
    if (!high_ok) {
        (void)d->gpio_ops->write(d->reset_gpio, 1u, ST7701_CLEANUP_TIMEOUT_MS);
        return err;
    }
    return delay_ms(t, 120u);
}

static xiaotai_err_t send_init_sequence(st7701_tx_t t)
{
    if (left_ms(t) <= 120u) return XIAOTAI_ERR_TIMEOUT;
    for (size_t i = 0; i < sizeof(s_vendor_init) / sizeof(s_vendor_init[0]); ++i) {
        xiaotai_err_t err = write_dcs(t, s_vendor_init[i].cmd, s_vendor_init[i].params, s_vendor_init[i].len);
        if (err != XIAOTAI_OK) return err;
    }
    xiaotai_err_t err = write_dcs(t, 0x11u, NULL, 0u); /* SLPOUT */
    if (err == XIAOTAI_OK) err = delay_ms(t, 120u);
    if (err == XIAOTAI_OK) err = write_dcs(t, 0x29u, NULL, 0u); /* DISPON */
    return err;
}

static xiaotai_err_t release_handles(st7701_t *d)
{
    xiaotai_err_t first = XIAOTAI_OK;
    if (d->dsi) {
        xiaotai_err_t e = d->dsi_ops->close(d->dsi);
        if (e == XIAOTAI_OK) d->dsi = NULL;
        else if (first == XIAOTAI_OK) first = e;
    }
    if (d->reset_gpio) {
        /* Release RESX HIGH with a bounded budget before closing the GPIO so
         * teardown never leaves the panel held in reset. */
        xiaotai_err_t re = d->gpio_ops->write(d->reset_gpio, 1u, ST7701_CLEANUP_TIMEOUT_MS);
        if (re != XIAOTAI_OK && first == XIAOTAI_OK) first = re;
        xiaotai_err_t e = d->gpio_ops->close(d->reset_gpio);
        if (e == XIAOTAI_OK) d->reset_gpio = NULL;
        else if (first == XIAOTAI_OK) first = e;
    }
    if (d->bl_pwm) {
        /* Park PWM at the OFF idle level BEFORE closing PWM (active-low: 100%
         * = idle HIGH; active-high: 0% = idle LOW) so teardown never drives
         * an active-low backlight LOW-then-HIGH, and propagate every error
         * without swallowing failures. */
        if (d->cfg.backlight_hz > 0u) {
            uint32_t off_duty = d->cfg.backlight_active_low ? 1000000u : 0u;
            uint32_t ahz = 0u, appm = 0u;
            xiaotai_err_t pe = d->pwm_ops->set(d->bl_pwm, d->cfg.backlight_hz, off_duty, &ahz, &appm);
            if (pe == XIAOTAI_OK && (!ahz || appm != off_duty)) pe = XIAOTAI_ERR_INVALID_RESPONSE;
            if (pe != XIAOTAI_OK && first == XIAOTAI_OK) first = pe;
        }
        xiaotai_err_t e = d->pwm_ops->close(d->bl_pwm);
        if (e == XIAOTAI_OK) {
            d->bl_pwm = NULL;
        } else if (first == XIAOTAI_OK) {
            first = e;
        }
    }
    if (d->bl_gpio) {
        xiaotai_err_t e = d->gpio_ops->close(d->bl_gpio);
        if (e == XIAOTAI_OK) d->bl_gpio = NULL;
        else if (first == XIAOTAI_OK) first = e;
    }
    if (!d->dsi && !d->reset_gpio && !d->bl_gpio && !d->bl_pwm) {
        d->dsi_ops = NULL;
        d->gpio_ops = NULL;
        d->pwm_ops = NULL;
        d->awake = false;
        d->fault = false;
        d->frame_ready = false;
        d->brightness_percent = 0u;
    } else {
        d->fault = true;
    }
    return first;
}

static bool valid_cap(const xiaotai_chip_cap_t *cap, uint32_t id, size_t ops_size, uint32_t min_limit)
{
    return cap && cap->struct_size >= sizeof(*cap) && cap->id == id && cap->major == 1u &&
           cap->ops && cap->ops_size >= ops_size && cap->limit >= min_limit;
}

static bool valid_rotation(uint16_t rot)
{
    return rot == 0u || rot == 90u || rot == 180u || rot == 270u;
}

static xiaotai_err_t enter(st7701_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    return atomic_exchange(&d->busy, true) ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

static xiaotai_err_t leave(st7701_t *d, xiaotai_err_t err)
{
    atomic_store(&d->busy, false);
    return err;
}

static xiaotai_err_t st7701_open(st7701_t *d, xiaotai_chip_query_t query,
                                 const st7701_config_t *c, uint32_t timeout_ms)
{
    xiaotai_err_t err = enter(d);
    if (err != XIAOTAI_OK) return err;

    if (d->dsi || d->reset_gpio || d->bl_gpio || d->bl_pwm || d->fault)
        return leave(d, XIAOTAI_ERR_INVALID_STATE);

    if (!query || !c || !c->native_width || !c->native_height || !valid_rotation(c->rotation) ||
        c->reset_pin < -1 || c->backlight_pin < -1 ||
        (c->reset_pin >= 0 && c->reset_pin == c->backlight_pin) ||
        (c->backlight_pin < 0 && c->backlight_hz != 0u))
        return leave(d, XIAOTAI_ERR_INVALID_ARG);

    const bool use_pwm = c->backlight_pin >= 0 && c->backlight_hz > 0u;
    const bool use_bl_gpio = c->backlight_pin >= 0 && c->backlight_hz == 0u;
    const bool need_gpio = c->reset_pin >= 0 || use_bl_gpio || (use_pwm && c->backlight_active_low);

    const xiaotai_chip_cap_t *dsi_cap = query(XIAOTAI_CHIP_DSI);
    const xiaotai_chip_cap_t *gpio_cap = need_gpio ? query(XIAOTAI_CHIP_GPIO) : NULL;
    const xiaotai_chip_cap_t *pwm_cap = use_pwm ? query(XIAOTAI_CHIP_PWM) : NULL;

    if (!valid_cap(dsi_cap, XIAOTAI_CHIP_DSI, sizeof(*d->dsi_ops), 16u) ||
        (need_gpio && !valid_cap(gpio_cap, XIAOTAI_CHIP_GPIO, sizeof(*d->gpio_ops), 0u)) ||
        (use_pwm && !valid_cap(pwm_cap, XIAOTAI_CHIP_PWM, sizeof(*d->pwm_ops), c->backlight_hz)))
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);

    const xiaotai_dsi_ops_t *dsi_ops = (const xiaotai_dsi_ops_t *)dsi_cap->ops;
    const xiaotai_gpio_ops_t *gpio_ops = gpio_cap ? (const xiaotai_gpio_ops_t *)gpio_cap->ops : NULL;
    const xiaotai_pwm_ops_t *pwm_ops = pwm_cap ? (const xiaotai_pwm_ops_t *)pwm_cap->ops : NULL;

    if (!dsi_ops->open || !dsi_ops->write_dcs || !dsi_ops->close ||
        (need_gpio && (!gpio_ops->open || !gpio_ops->write || !gpio_ops->close)) ||
        (use_pwm && (!pwm_ops->open || !pwm_ops->set || !pwm_ops->close)))
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);

    st7701_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    const uint32_t min_waits = (c->reset_pin >= 0 ? 130u : 0u) + 120u;
    if (left_ms(t) <= min_waits) return leave(d, XIAOTAI_ERR_TIMEOUT);

    d->cfg = *c;
    d->dsi_ops = dsi_ops;
    d->gpio_ops = gpio_ops;
    d->pwm_ops = pwm_ops;
    d->brightness_percent = 0u;
    d->awake = false;
    d->fault = false;
    d->frame_ready = false;

    /* 1. Configure backlight strictly OFF before powering or resetting the panel.
     *    Active-low PWM starts in GPIO-HIGH (OFF) until first frame > 0% so
     *    pwm->open() (initial LOW) never flashes or leaves the LED on on rollback. */
    if (use_pwm && !c->backlight_active_low) {
        err = pwm_ops->open((uint32_t)c->backlight_pin, &d->bl_pwm);
        if (err == XIAOTAI_OK) err = apply_backlight(t, 0u);
    } else if (c->backlight_pin >= 0) {
        uint32_t off_lvl = c->backlight_active_low ? 1u : 0u;
        err = gpio_ops->open((uint32_t)c->backlight_pin, XIAOTAI_GPIO_OUTPUT, off_lvl, left_ms(t), &d->bl_gpio);
    }

    /* 2. Acquire reset pin (released HIGH initially) and MIPI-DSI control bus. */
    if (err == XIAOTAI_OK && c->reset_pin >= 0) {
        err = gpio_ops->open((uint32_t)c->reset_pin, XIAOTAI_GPIO_OUTPUT, 1u, left_ms(t), &d->reset_gpio);
    }
    if (err == XIAOTAI_OK) {
        err = dsi_ops->open(c->endpoint, &d->dsi);
    }

    /* 3. Hardware reset -> vendor DCS init -> SLPOUT (>=120 ms) -> DISPON. */
    if (err == XIAOTAI_OK) err = hw_reset(t);
    if (err == XIAOTAI_OK) err = send_init_sequence(t);
    if (err == XIAOTAI_OK && expired(t)) err = XIAOTAI_ERR_TIMEOUT;

    if (err != XIAOTAI_OK) {
        (void)apply_backlight((st7701_tx_t){d, ST7701_CLEANUP_TIMEOUT_MS, xiaotai_time_us()}, 0u);
        (void)release_handles(d);
        return leave(d, err);
    }

    d->awake = true;
    return leave(d, XIAOTAI_OK);
}

const st7701_driver_t st7701_driver = {"ST7701", st7701_open};

xiaotai_err_t st7701_logical_size(const st7701_t *d, uint16_t *width, uint16_t *height)
{
    if (!d || !width || !height) return XIAOTAI_ERR_INVALID_ARG;
    if (!d->dsi) return XIAOTAI_ERR_INVALID_STATE;
    const bool swapped = (d->cfg.rotation == 90u || d->cfg.rotation == 270u);
    *width = swapped ? d->cfg.native_height : d->cfg.native_width;
    *height = swapped ? d->cfg.native_width : d->cfg.native_height;
    return XIAOTAI_OK;
}

xiaotai_err_t st7701_frame_ready(st7701_t *d, uint8_t initial_percent, uint32_t timeout_ms)
{
    if (initial_percent > 100u) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = enter(d);
    if (err != XIAOTAI_OK) return err;
    if (!d->dsi || d->fault || !d->awake) return leave(d, XIAOTAI_ERR_INVALID_STATE);

    st7701_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    err = apply_backlight(t, initial_percent);
    if (err == XIAOTAI_OK) {
        d->frame_ready = true;
        d->brightness_percent = initial_percent;
    } else {
        d->fault = true;
        (void)apply_backlight((st7701_tx_t){d, ST7701_CLEANUP_TIMEOUT_MS, xiaotai_time_us()}, 0u);
    }
    return leave(d, err);
}

xiaotai_err_t st7701_set_backlight_percent(st7701_t *d, uint8_t percent, uint32_t timeout_ms)
{
    if (percent > 100u) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = enter(d);
    if (err != XIAOTAI_OK) return err;
    if (!d->dsi || d->fault || !d->awake) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    /* Enforce first-frame gate: backlight cannot be turned on before
     * st7701_frame_ready() confirms a valid frame/clear is on the panel. */
    if (!d->frame_ready && percent > 0u) return leave(d, XIAOTAI_ERR_INVALID_STATE);

    st7701_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    err = apply_backlight(t, percent);
    if (err == XIAOTAI_OK) {
        d->brightness_percent = percent;
    } else {
        d->fault = true;
        (void)apply_backlight((st7701_tx_t){d, ST7701_CLEANUP_TIMEOUT_MS, xiaotai_time_us()}, 0u);
    }
    return leave(d, err);
}

xiaotai_err_t st7701_power(st7701_t *d, bool awake, uint32_t timeout_ms)
{
    xiaotai_err_t err = enter(d);
    if (err != XIAOTAI_OK) return err;
    if (!d->dsi || d->fault) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    if (d->awake == awake) return leave(d, XIAOTAI_OK);

    st7701_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    if (!awake) {
        err = apply_backlight(t, 0u);
        if (err == XIAOTAI_OK && left_ms(t) <= 120u) err = XIAOTAI_ERR_TIMEOUT;
        if (err == XIAOTAI_OK) err = write_dcs(t, 0x28u, NULL, 0u); /* DISPOFF */
        if (err == XIAOTAI_OK) err = write_dcs(t, 0x10u, NULL, 0u); /* SLPIN */
        if (err == XIAOTAI_OK) err = delay_ms(t, 120u);
    } else {
        if (left_ms(t) <= 120u) {
            err = XIAOTAI_ERR_TIMEOUT;
        } else {
            err = write_dcs(t, 0x11u, NULL, 0u); /* SLPOUT */
            if (err == XIAOTAI_OK) err = delay_ms(t, 120u);
            if (err == XIAOTAI_OK) err = write_dcs(t, 0x29u, NULL, 0u); /* DISPON */
            if (err == XIAOTAI_OK && d->frame_ready && d->brightness_percent > 0u)
                err = apply_backlight(t, d->brightness_percent);
        }
    }
    if (err == XIAOTAI_OK && expired(t)) err = XIAOTAI_ERR_TIMEOUT;
    if (err != XIAOTAI_OK) {
        d->fault = true;
        (void)apply_backlight((st7701_tx_t){d, ST7701_CLEANUP_TIMEOUT_MS, xiaotai_time_us()}, 0u);
    } else {
        d->awake = awake;
    }
    return leave(d, err);
}

xiaotai_err_t st7701_close(st7701_t *d, uint32_t timeout_ms)
{
    xiaotai_err_t err = enter(d);
    if (err != XIAOTAI_OK) return err;
    if (!d->dsi && !d->reset_gpio && !d->bl_gpio && !d->bl_pwm)
        return leave(d, XIAOTAI_OK);

    st7701_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    xiaotai_err_t shutdown_err = apply_backlight(t, 0u);
    if (shutdown_err != XIAOTAI_OK) {
        (void)apply_backlight((st7701_tx_t){d, ST7701_CLEANUP_TIMEOUT_MS, xiaotai_time_us()}, 0u);
    }
    if (d->dsi && d->awake && !d->fault) {
        if (shutdown_err == XIAOTAI_OK && left_ms(t) <= 120u) {
            shutdown_err = XIAOTAI_ERR_TIMEOUT;
        }
        if (shutdown_err == XIAOTAI_OK) shutdown_err = write_dcs(t, 0x28u, NULL, 0u);
        if (shutdown_err == XIAOTAI_OK) shutdown_err = write_dcs(t, 0x10u, NULL, 0u);
        if (shutdown_err == XIAOTAI_OK) shutdown_err = delay_ms(t, 120u);
    }
    d->awake = false;
    xiaotai_err_t rel_err = release_handles(d);
    return leave(d, rel_err != XIAOTAI_OK ? rel_err : shutdown_err);
}
