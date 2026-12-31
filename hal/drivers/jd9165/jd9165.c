// SPDX-License-Identifier: MIT
#include "jd9165.h"
#include "xiaotai/port/os.h"
#include <string.h>

enum {
    DCS_SWRESET = 0x01U,
    DCS_SLPIN = 0x10U,
    DCS_SLPOUT = 0x11U,
    DCS_INVOFF = 0x20U,
    DCS_INVON = 0x21U,
    DCS_DISPOFF = 0x28U,
    DCS_DISPON = 0x29U,
    DCS_PAGE_SELECT = 0x30U,
    DCS_MADCTL = 0x36U,
    DCS_COLMOD = 0x3AU,
    COLMOD_RGB565 = 0x55U,
    PAGE1_DSI_LANES_REG = 0x0BU,
    PWM_FULL_PPM = 1000000U
};

typedef struct {
    jd9165_t *d;
    uint32_t ms;
    int64_t start;
} jd9165_tx_t;

typedef struct {
    uint8_t cmd;
    uint8_t len;
    uint8_t params[JD9165_DEFAULT_DSI_LIMIT];
} jd9165_dcs_t;

/* Default JD9165BA 1024x600 IPS panel initialization table (Page 0/1/2/6/A/D
 * back to User Page 0). Page 1 reg 0x0B lane count is patched dynamically from
 * cfg->lanes (2/3/4 lanes). SLPOUT and DISPON are driven explicitly afterwards. */
static const jd9165_dcs_t s_default_init[] = {
    {0x30U, 1U, {0x00U}}, {0xF7U, 4U, {0x49U, 0x61U, 0x02U, 0x00U}},
    {0x30U, 1U, {0x01U}}, {0x04U, 1U, {0x0CU}}, {0x05U, 1U, {0x08U}},
    {PAGE1_DSI_LANES_REG, 1U, {0x11U}}, {0x20U, 1U, {0x04U}}, {0x1FU, 1U, {0x00U}},
    {0x23U, 1U, {0x38U}}, {0x28U, 1U, {0x18U}}, {0x29U, 1U, {0x29U}},
    {0x2AU, 1U, {0x01U}}, {0x2BU, 1U, {0x29U}}, {0x2CU, 1U, {0x01U}},
    {0x30U, 1U, {0x02U}}, {0x00U, 1U, {0x05U}}, {0x01U, 1U, {0x22U}},
    {0x02U, 1U, {0x08U}}, {0x03U, 1U, {0x12U}}, {0x04U, 1U, {0x16U}},
    {0x05U, 1U, {0x64U}}, {0x06U, 1U, {0x00U}}, {0x07U, 1U, {0x00U}},
    {0x08U, 1U, {0x78U}}, {0x09U, 1U, {0x00U}}, {0x0AU, 1U, {0x04U}},
    {0x0BU, 11U, {0x16U, 0x17U, 0x0BU, 0x0DU, 0x0DU, 0x0DU, 0x11U, 0x10U, 0x07U, 0x07U, 0x09U}},
    {0x0CU, 11U, {0x09U, 0x1EU, 0x1EU, 0x1CU, 0x1CU, 0x0DU, 0x0DU, 0x0DU, 0x0DU, 0x0DU, 0x0DU}},
    {0x0DU, 11U, {0x0AU, 0x05U, 0x0BU, 0x0DU, 0x0DU, 0x0DU, 0x11U, 0x10U, 0x06U, 0x06U, 0x08U}},
    {0x0EU, 11U, {0x08U, 0x1FU, 0x1FU, 0x1DU, 0x1DU, 0x0DU, 0x0DU, 0x0DU, 0x0DU, 0x0DU, 0x0DU}},
    {0x0FU, 11U, {0x0AU, 0x05U, 0x0DU, 0x0BU, 0x0DU, 0x0DU, 0x11U, 0x10U, 0x1DU, 0x1DU, 0x1FU}},
    {0x10U, 11U, {0x1FU, 0x08U, 0x08U, 0x06U, 0x06U, 0x0DU, 0x0DU, 0x0DU, 0x0DU, 0x0DU, 0x0DU}},
    {0x11U, 11U, {0x16U, 0x17U, 0x0DU, 0x0BU, 0x0DU, 0x0DU, 0x11U, 0x10U, 0x1CU, 0x1CU, 0x1EU}},
    {0x12U, 11U, {0x1EU, 0x09U, 0x09U, 0x07U, 0x07U, 0x0DU, 0x0DU, 0x0DU, 0x0DU, 0x0DU, 0x0DU}},
    {0x13U, 4U, {0x00U, 0x00U, 0x00U, 0x00U}}, {0x14U, 4U, {0x00U, 0x00U, 0x41U, 0x41U}},
    {0x15U, 4U, {0x00U, 0x00U, 0x00U, 0x00U}}, {0x17U, 1U, {0x00U}}, {0x18U, 1U, {0x85U}},
    {0x19U, 2U, {0x06U, 0x09U}}, {0x1AU, 2U, {0x05U, 0x08U}}, {0x1BU, 2U, {0x0AU, 0x04U}},
    {0x26U, 1U, {0x00U}}, {0x27U, 1U, {0x00U}},
    {0x30U, 1U, {0x06U}},
    {0x12U, 14U, {0x3FU, 0x26U, 0x27U, 0x35U, 0x2DU, 0x34U, 0x3FU,
                  0x3FU, 0x3FU, 0x35U, 0x2AU, 0x20U, 0x16U, 0x08U}},
    {0x13U, 14U, {0x3FU, 0x26U, 0x28U, 0x35U, 0x27U, 0x29U, 0x29U,
                  0x2FU, 0x35U, 0x2FU, 0x26U, 0x20U, 0x16U, 0x08U}},
    {0x30U, 1U, {0x0AU}}, {0x02U, 1U, {0x4FU}}, {0x0BU, 1U, {0x40U}},
    {0x30U, 1U, {0x0DU}}, {0x0DU, 1U, {0x04U}}, {0x10U, 1U, {0x0CU}},
    {0x11U, 1U, {0x0CU}}, {0x12U, 1U, {0x0CU}}, {0x13U, 1U, {0x0CU}},
    {0x30U, 1U, {JD9165_PAGE_USER}},
};

static uint32_t left_ms(jd9165_tx_t t)
{
    if (t.ms == 0U || t.ms == XIAOTAI_WAIT_FOREVER) return t.ms;
    int64_t now = xiaotai_time_us();
    if (now <= t.start) return t.ms;
    uint64_t elapsed = (uint64_t)(now - t.start) / 1000ULL;
    return elapsed >= t.ms ? 0U : (uint32_t)(t.ms - elapsed);
}

static bool expired(jd9165_tx_t t)
{
    return t.ms != 0U && left_ms(t) == 0U;
}

static xiaotai_err_t delay_ms(jd9165_tx_t t, uint32_t ms)
{
    if (ms == 0U) return expired(t) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
    int64_t end = xiaotai_time_us() + 1000LL * (int64_t)ms;
    for (;;) {
        int64_t us = end - xiaotai_time_us();
        if (us <= 0) return expired(t) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
        uint32_t rem = (uint32_t)((us + 999LL) / 1000LL);
        if (left_ms(t) <= rem) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(rem);
    }
}

static xiaotai_err_t write_dcs(jd9165_tx_t t, uint8_t cmd, const uint8_t *params, uint32_t len)
{
    uint32_t ms = left_ms(t);
    if (t.ms != 0U && ms == 0U) return XIAOTAI_ERR_TIMEOUT;
    xiaotai_err_t err = t.d->dsi_ops->write_dcs(t.d->dsi, cmd, len != 0U ? params : NULL, len, ms);
    return (err == XIAOTAI_OK && expired(t)) ? XIAOTAI_ERR_TIMEOUT : err;
}

static uint8_t build_madctl(bool bgr, bool mirror_x, bool mirror_y)
{
    return (uint8_t)((bgr ? JD9165_MADCTL_BGR : 0U) |
                     (mirror_x ? JD9165_MADCTL_SS : 0U) |
                     (mirror_y ? JD9165_MADCTL_GS : 0U));
}

static uint8_t lane_reg_value(uint8_t lanes)
{
    return lanes == 3U ? 0x12U : (lanes == 4U ? 0x13U : 0x11U);
}

static bool has_any_handle(const jd9165_t *d)
{
    return d->dsi != NULL || d->reset_gpio != NULL || d->bl_gpio != NULL || d->bl_pwm != NULL;
}

static bool valid_cap(const xiaotai_chip_cap_t *cap, uint32_t id, size_t ops_size,
                      uint32_t min_limit)
{
    return cap != NULL && cap->struct_size >= sizeof(*cap) && cap->id == id && cap->major == 1U &&
           cap->ops != NULL && cap->ops_size >= ops_size && cap->limit >= min_limit;
}

static bool valid_rotation(uint16_t rot)
{
    return rot == 0U || rot == 90U || rot == 180U || rot == 270U;
}

static xiaotai_err_t enter(jd9165_t *d, jd9165_state_t *prev_out)
{
    if (d == NULL) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state == JD9165_BUSY) return XIAOTAI_ERR_BUSY;
    *prev_out = d->state;
    d->state = JD9165_BUSY;
    return XIAOTAI_OK;
}

static xiaotai_err_t leave(jd9165_t *d, jd9165_state_t next, xiaotai_err_t err)
{
    d->state = next;
    return err;
}

/* PWM 1.0 fallback only (when L7 lacks XIAOTAI_PWM_CONFIG): switch an
 * active-low backlight from GPIO-HIGH (idle OFF) into PWM mode only once
 * brightness > 0% is requested after frame_ready, so v1.0 pwm_ops->open()
 * (initial LOW) never flashes an active-low backlight during bring-up. Note
 * that v1.0 ports park pins physically LOW on pwm_ops->close(). */
static xiaotai_err_t ensure_pwm_mode(jd9165_tx_t t)
{
    jd9165_t *d = t.d;
    const jd9165_config_t *c = &d->cfg;
    if (d->bl_pwm != NULL || c->backlight_pin < 0 || c->backlight_hz == 0U) return XIAOTAI_OK;
    if (d->bl_gpio != NULL) {
        xiaotai_err_t cerr = d->gpio_ops->close(d->bl_gpio);
        if (cerr != XIAOTAI_OK) return cerr;
        d->bl_gpio = NULL;
    }
    xiaotai_err_t err = d->pwm_ops->open((uint32_t)c->backlight_pin, &d->bl_pwm);
    if (err == XIAOTAI_OK) {
        d->bl_pwm_closing = false;
    } else if (c->backlight_active_low && d->gpio_ops != NULL) {
        (void)d->gpio_ops->open((uint32_t)c->backlight_pin, XIAOTAI_GPIO_OUTPUT, 1U,
                                left_ms(t), &d->bl_gpio);
    }
    return err;
}

static xiaotai_err_t apply_backlight(jd9165_tx_t t, uint8_t percent)
{
    jd9165_t *d = t.d;
    const jd9165_config_t *c = &d->cfg;
    if (expired(t)) return XIAOTAI_ERR_TIMEOUT;
    if (c->backlight_pin < 0) return XIAOTAI_OK;

    if (c->backlight_hz > 0U) {
        /* Per pwm.h, once close/close_at fails, only retry close/close_at; never call set(). */
        if (d->bl_pwm != NULL && d->bl_pwm_closing) {
            return XIAOTAI_OK;
        }
        if (percent == 0U && d->bl_pwm == NULL && d->bl_gpio != NULL) {
            uint32_t ms = left_ms(t);
            if (t.ms != 0U && ms == 0U) return XIAOTAI_ERR_TIMEOUT;
            return d->gpio_ops->write(d->bl_gpio, c->backlight_active_low ? 1U : 0U, ms);
        }
        if (percent > 0U && d->bl_pwm == NULL) {
            xiaotai_err_t err = ensure_pwm_mode(t);
            if (err != XIAOTAI_OK) return err;
        }
        if (d->bl_pwm != NULL) {
            uint32_t on_ppm = (uint32_t)percent * 10000U;
            /* PWM 1.1 handles active_low polarity natively (set takes logical active duty);
             * PWM 1.0 fallback is always active-high so active-low duty is inverted here. */
            uint32_t duty = (d->pwm_cfg_ops != NULL || !c->backlight_active_low)
                                ? on_ppm
                                : (PWM_FULL_PPM - on_ppm);
            uint32_t ahz = 0U, appm = 0U;
            xiaotai_err_t err = d->pwm_ops->set(d->bl_pwm, c->backlight_hz, duty, &ahz, &appm);
            if (err != XIAOTAI_OK) return err;
            if (ahz == 0U || appm > PWM_FULL_PPM || (percent == 0U && appm != duty)) {
                return XIAOTAI_ERR_INVALID_RESPONSE;
            }
            return XIAOTAI_OK;
        }
    }

    if (d->bl_gpio != NULL) {
        uint32_t ms = left_ms(t);
        if (t.ms != 0U && ms == 0U) return XIAOTAI_ERR_TIMEOUT;
        return d->gpio_ops->write(d->bl_gpio,
                                  ((percent > 0U) != c->backlight_active_low) ? 1U : 0U, ms);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t fault_off(jd9165_t *d, xiaotai_err_t err)
{
    jd9165_tx_t off_tx = {d, 0U, xiaotai_time_us()};
    (void)apply_backlight(off_tx, 0U);
    return leave(d, JD9165_FAULT, err);
}

static xiaotai_err_t write_reset_level(jd9165_tx_t t, uint32_t level)
{
    uint32_t ms = left_ms(t);
    if (t.ms != 0U && ms == 0U) return XIAOTAI_ERR_TIMEOUT;
    return t.d->gpio_ops->write(t.d->reset_gpio, level, ms);
}

static xiaotai_err_t reset_panel(jd9165_tx_t t)
{
    jd9165_t *d = t.d;
    if (d->reset_gpio != NULL) {
        uint32_t active_lvl = d->cfg.reset_active_high ? 1U : 0U;
        uint32_t idle_lvl = d->cfg.reset_active_high ? 0U : 1U;
        xiaotai_err_t err = write_reset_level(t, idle_lvl);
        if (err == XIAOTAI_OK) err = delay_ms(t, JD9165_RESET_PRE_MS);
        if (err == XIAOTAI_OK) err = write_reset_level(t, active_lvl);
        if (err == XIAOTAI_OK) err = delay_ms(t, JD9165_RESET_HOLD_MS);
        if (err == XIAOTAI_OK) err = write_reset_level(t, idle_lvl);
        if (err == XIAOTAI_OK) err = delay_ms(t, JD9165_HW_RESET_SETTLE_MS);
        return err;
    }

    xiaotai_err_t err = write_dcs(t, DCS_SWRESET, NULL, 0U);
    return err == XIAOTAI_OK ? delay_ms(t, JD9165_SW_RESET_SETTLE_MS) : err;
}

static xiaotai_err_t apply_user_registers(jd9165_tx_t t)
{
    jd9165_t *d = t.d;
    const uint8_t page0 = JD9165_PAGE_USER;
    const uint8_t colmod = COLMOD_RGB565;
    const uint8_t madctl = d->madctl;
    xiaotai_err_t err = write_dcs(t, DCS_PAGE_SELECT, &page0, 1U);
    if (err == XIAOTAI_OK) err = write_dcs(t, DCS_COLMOD, &colmod, 1U);
    if (err == XIAOTAI_OK) err = write_dcs(t, DCS_MADCTL, &madctl, 1U);
    if (err == XIAOTAI_OK) err = write_dcs(t, d->inverted ? DCS_INVON : DCS_INVOFF, NULL, 0U);
    return err;
}

static xiaotai_err_t send_init_sequence(jd9165_tx_t t, const jd9165_init_cmd_t *custom_cmds,
                                        size_t custom_count)
{
    jd9165_t *d = t.d;
    if (custom_cmds != NULL) {
        for (size_t i = 0U; i < custom_count; ++i) {
            xiaotai_err_t err = write_dcs(t, custom_cmds[i].cmd, custom_cmds[i].params,
                                          custom_cmds[i].len);
            if (err != XIAOTAI_OK) return err;
            if (custom_cmds[i].delay_ms != 0U) {
                err = delay_ms(t, custom_cmds[i].delay_ms);
                if (err != XIAOTAI_OK) return err;
            }
        }
    } else {
        uint8_t current_page = JD9165_PAGE_USER;
        const uint8_t lane_val = lane_reg_value(d->cfg.lanes);
        for (size_t i = 0U; i < sizeof(s_default_init) / sizeof(s_default_init[0]); ++i) {
            const jd9165_dcs_t *entry = &s_default_init[i];
            const uint8_t *params = entry->params;
            if (entry->cmd == DCS_PAGE_SELECT && entry->len == 1U) {
                current_page = entry->params[0];
            } else if (current_page == 0x01U && entry->cmd == PAGE1_DSI_LANES_REG &&
                       entry->len == 1U) {
                params = &lane_val;
            }
            xiaotai_err_t err = write_dcs(t, entry->cmd, params, entry->len);
            if (err != XIAOTAI_OK) return err;
        }
    }

    xiaotai_err_t err = apply_user_registers(t);
    if (err == XIAOTAI_OK) err = write_dcs(t, DCS_SLPOUT, NULL, 0U);
    if (err == XIAOTAI_OK) err = delay_ms(t, JD9165_SLEEP_SETTLE_MS);
    if (err == XIAOTAI_OK) err = write_dcs(t, DCS_DISPON, NULL, 0U);
    if (err == XIAOTAI_OK) err = delay_ms(t, JD9165_DISPON_SETTLE_MS);
    return err;
}

static xiaotai_err_t release_handles(jd9165_t *d)
{
    xiaotai_err_t first = XIAOTAI_OK;
    if (d->dsi != NULL) {
        xiaotai_err_t e = d->dsi_ops->close(d->dsi);
        if (e == XIAOTAI_OK) d->dsi = NULL;
        else if (first == XIAOTAI_OK) first = e;
    }
    if (d->reset_gpio != NULL) {
        xiaotai_err_t e = d->gpio_ops->close(d->reset_gpio);
        if (e == XIAOTAI_OK) d->reset_gpio = NULL;
        else if (first == XIAOTAI_OK) first = e;
    }
    if (d->bl_pwm != NULL) {
        d->bl_pwm_closing = true;
        xiaotai_err_t e;
        if (d->pwm_cfg_ops != NULL) {
            e = d->pwm_cfg_ops->close_at(d->bl_pwm, d->cfg.backlight_active_low ? 1U : 0U);
        } else {
            e = d->pwm_ops->close(d->bl_pwm);
        }
        if (e == XIAOTAI_OK) {
            d->bl_pwm = NULL;
            d->bl_pwm_closing = false;
        } else if (first == XIAOTAI_OK) {
            first = e;
        }
    }
    if (d->bl_gpio != NULL) {
        xiaotai_err_t e = d->gpio_ops->close(d->bl_gpio);
        if (e == XIAOTAI_OK) d->bl_gpio = NULL;
        else if (first == XIAOTAI_OK) first = e;
    }
    if (!has_any_handle(d)) {
        memset(&d->cfg, 0, sizeof(d->cfg));
        d->dsi_ops = NULL;
        d->gpio_ops = NULL;
        d->pwm_ops = NULL;
        d->pwm_cfg_ops = NULL;
        d->madctl = 0U;
        d->brightness_percent = 0U;
        d->display_on = false;
        d->inverted = false;
        d->frame_ready = false;
        d->bl_pwm_closing = false;
    }
    return first;
}

static xiaotai_err_t validate_config(const jd9165_config_t *c, uint32_t *required_dsi_limit)
{
    if (c == NULL || c->native_width == 0U || c->native_height == 0U ||
        !valid_rotation(c->rotation) ||
        (c->lanes != 0U && (c->lanes < JD9165_MIN_LANES || c->lanes > JD9165_MAX_LANES)) ||
        c->reset_pin < -1 || c->backlight_pin < -1 ||
        (c->reset_pin >= 0 && c->reset_pin == c->backlight_pin) ||
        (c->backlight_pin < 0 && c->backlight_hz != 0U) ||
        (c->init_cmds == NULL && c->init_cmds_count != 0U) ||
        (c->init_cmds != NULL &&
         (c->init_cmds_count == 0U || c->init_cmds_count > JD9165_MAX_INIT_CMDS))) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    uint32_t limit = JD9165_DEFAULT_DSI_LIMIT;
    if (c->init_cmds != NULL) {
        limit = JD9165_MIN_DSI_LIMIT;
        for (size_t i = 0U; i < c->init_cmds_count; ++i) {
            if (c->init_cmds[i].len > 0U && c->init_cmds[i].params == NULL) {
                return XIAOTAI_ERR_INVALID_ARG;
            }
            if ((uint32_t)c->init_cmds[i].len > limit) limit = (uint32_t)c->init_cmds[i].len;
        }
    }
    *required_dsi_limit = limit;
    return XIAOTAI_OK;
}

static xiaotai_err_t jd9165_open(jd9165_t *d, xiaotai_chip_query_t query,
                                 const jd9165_config_t *c, uint32_t timeout_ms)
{
    jd9165_state_t prev = JD9165_CLOSED;
    xiaotai_err_t err = enter(d, &prev);
    if (err != XIAOTAI_OK) return err;
    if (prev != JD9165_CLOSED || has_any_handle(d)) return leave(d, prev, XIAOTAI_ERR_INVALID_STATE);

    uint32_t required_dsi_limit = 0U;
    if (query == NULL || validate_config(c, &required_dsi_limit) != XIAOTAI_OK) {
        return leave(d, prev, XIAOTAI_ERR_INVALID_ARG);
    }

    const bool use_pwm = c->backlight_pin >= 0 && c->backlight_hz > 0U;
    const bool use_bl_gpio = c->backlight_pin >= 0 && c->backlight_hz == 0U;

    const xiaotai_chip_cap_t *dsi_cap = query(XIAOTAI_CHIP_DSI);
    const xiaotai_chip_cap_t *pwm_cap = use_pwm ? query(XIAOTAI_CHIP_PWM) : NULL;

    if (!valid_cap(dsi_cap, XIAOTAI_CHIP_DSI, sizeof(*d->dsi_ops), required_dsi_limit) ||
        (use_pwm && !valid_cap(pwm_cap, XIAOTAI_CHIP_PWM, sizeof(*d->pwm_ops), c->backlight_hz))) {
        return leave(d, prev, XIAOTAI_ERR_NOT_SUPPORTED);
    }

    const xiaotai_pwm_ops_t *pwm_ops = pwm_cap ? (const xiaotai_pwm_ops_t *)pwm_cap->ops : NULL;
    const xiaotai_pwm_config_ops_t *pwm_cfg_ops = NULL;
    if (use_pwm && pwm_cap->minor >= 1U &&
        (pwm_cap->features & XIAOTAI_PWM_CONFIG) != 0U &&
        pwm_cap->ops_size >= sizeof(*pwm_cfg_ops)) {
        const xiaotai_pwm_config_ops_t *cand = (const xiaotai_pwm_config_ops_t *)pwm_cap->ops;
        if (cand->open_config != NULL && cand->close_at != NULL) {
            pwm_cfg_ops = cand;
        }
    }

    const bool need_gpio = c->reset_pin >= 0 || use_bl_gpio ||
                           (use_pwm && c->backlight_active_low && pwm_cfg_ops == NULL);
    const xiaotai_chip_cap_t *gpio_cap = need_gpio ? query(XIAOTAI_CHIP_GPIO) : NULL;
    if (need_gpio && !valid_cap(gpio_cap, XIAOTAI_CHIP_GPIO, sizeof(*d->gpio_ops), 0U)) {
        return leave(d, prev, XIAOTAI_ERR_NOT_SUPPORTED);
    }

    const xiaotai_dsi_ops_t *dsi_ops = (const xiaotai_dsi_ops_t *)dsi_cap->ops;
    const xiaotai_gpio_ops_t *gpio_ops = gpio_cap ? (const xiaotai_gpio_ops_t *)gpio_cap->ops : NULL;

    if (dsi_ops->open == NULL || dsi_ops->write_dcs == NULL || dsi_ops->close == NULL ||
        (need_gpio && (gpio_ops->open == NULL || gpio_ops->write == NULL || gpio_ops->close == NULL)) ||
        (use_pwm && (pwm_ops->set == NULL ||
                     (pwm_cfg_ops == NULL && (pwm_ops->open == NULL || pwm_ops->close == NULL))))) {
        return leave(d, prev, XIAOTAI_ERR_NOT_SUPPORTED);
    }

    const jd9165_init_cmd_t *custom_cmds = c->init_cmds;
    const size_t custom_count = c->init_cmds_count;
    d->cfg = *c;
    if (d->cfg.lanes == 0U) d->cfg.lanes = JD9165_MIN_LANES;
    d->cfg.init_cmds = NULL;
    d->cfg.init_cmds_count = 0U;
    d->dsi_ops = dsi_ops;
    d->gpio_ops = gpio_ops;
    d->pwm_ops = pwm_ops;
    d->pwm_cfg_ops = pwm_cfg_ops;
    d->madctl = build_madctl(c->bgr, c->mirror_x, c->mirror_y);
    d->brightness_percent = 0U;
    d->display_on = false;
    d->inverted = c->invert;
    d->frame_ready = false;
    d->bl_pwm_closing = false;

    jd9165_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    if (expired(t)) err = XIAOTAI_ERR_TIMEOUT;
    if (err == XIAOTAI_OK) {
        if (use_pwm && pwm_cfg_ops != NULL) {
            xiaotai_pwm_config_t pcfg;
            memset(&pcfg, 0, sizeof(pcfg));
            pcfg.active_low = c->backlight_active_low ? 1U : 0U;
            err = pwm_cfg_ops->open_config((uint32_t)c->backlight_pin, &pcfg, &d->bl_pwm);
        } else if (use_pwm && !c->backlight_active_low) {
            err = pwm_ops->open((uint32_t)c->backlight_pin, &d->bl_pwm);
            if (err == XIAOTAI_OK) err = apply_backlight(t, 0U);
        } else if (c->backlight_pin >= 0) {
            err = gpio_ops->open((uint32_t)c->backlight_pin, XIAOTAI_GPIO_OUTPUT,
                                 c->backlight_active_low ? 1U : 0U, left_ms(t), &d->bl_gpio);
        }
    }
    if (err == XIAOTAI_OK && expired(t)) err = XIAOTAI_ERR_TIMEOUT;
    if (err == XIAOTAI_OK && c->reset_pin >= 0) {
        err = gpio_ops->open((uint32_t)c->reset_pin, XIAOTAI_GPIO_OUTPUT,
                             c->reset_active_high ? 0U : 1U, left_ms(t), &d->reset_gpio);
    }
    if (err == XIAOTAI_OK && expired(t)) err = XIAOTAI_ERR_TIMEOUT;
    if (err == XIAOTAI_OK) err = dsi_ops->open(c->endpoint, &d->dsi);
    if (err == XIAOTAI_OK && expired(t)) err = XIAOTAI_ERR_TIMEOUT;
    if (err == XIAOTAI_OK) err = reset_panel(t);
    if (err == XIAOTAI_OK) err = send_init_sequence(t, custom_cmds, custom_count);
    if (err == XIAOTAI_OK && expired(t)) err = XIAOTAI_ERR_TIMEOUT;

    if (err != XIAOTAI_OK) {
        if (d->pwm_cfg_ops == NULL) {
            jd9165_tx_t off_tx = {d, 0U, xiaotai_time_us()};
            (void)apply_backlight(off_tx, 0U);
        }
        xiaotai_err_t rel = release_handles(d);
        return leave(d, (rel == XIAOTAI_OK && !has_any_handle(d)) ? JD9165_CLOSED : JD9165_FAULT,
                     err);
    }

    d->display_on = true;
    return leave(d, JD9165_ACTIVE, XIAOTAI_OK);
}

const jd9165_driver_t jd9165_driver = {"JD9165", jd9165_open};

xiaotai_err_t jd9165_logical_size(const jd9165_t *d, uint16_t *width, uint16_t *height)
{
    if (d == NULL || width == NULL || height == NULL) return XIAOTAI_ERR_INVALID_ARG;
    if (d->state == JD9165_BUSY) return XIAOTAI_ERR_BUSY;
    if (d->state != JD9165_ACTIVE && d->state != JD9165_SLEEP) return XIAOTAI_ERR_INVALID_STATE;
    const bool swapped = (d->cfg.rotation == 90U || d->cfg.rotation == 270U);
    *width = swapped ? d->cfg.native_height : d->cfg.native_width;
    *height = swapped ? d->cfg.native_width : d->cfg.native_height;
    return XIAOTAI_OK;
}

xiaotai_err_t jd9165_frame_ready(jd9165_t *d, uint8_t initial_percent, uint32_t timeout_ms)
{
    if (d == NULL || initial_percent > JD9165_MAX_BACKLIGHT_PERCENT) return XIAOTAI_ERR_INVALID_ARG;
    jd9165_state_t prev = JD9165_CLOSED;
    xiaotai_err_t err = enter(d, &prev);
    if (err != XIAOTAI_OK) return err;
    if (prev != JD9165_ACTIVE) return leave(d, prev, XIAOTAI_ERR_INVALID_STATE);

    jd9165_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    err = apply_backlight(t, d->display_on ? initial_percent : 0U);
    if (err != XIAOTAI_OK) return fault_off(d, err);

    d->frame_ready = true;
    d->brightness_percent = initial_percent;
    return leave(d, JD9165_ACTIVE, XIAOTAI_OK);
}

xiaotai_err_t jd9165_set_backlight_percent(jd9165_t *d, uint8_t percent, uint32_t timeout_ms)
{
    if (d == NULL || percent > JD9165_MAX_BACKLIGHT_PERCENT) return XIAOTAI_ERR_INVALID_ARG;
    jd9165_state_t prev = JD9165_CLOSED;
    xiaotai_err_t err = enter(d, &prev);
    if (err != XIAOTAI_OK) return err;
    if (prev != JD9165_ACTIVE || (!d->frame_ready && percent > 0U)) {
        return leave(d, prev, XIAOTAI_ERR_INVALID_STATE);
    }

    if (d->display_on) {
        jd9165_tx_t t = {d, timeout_ms, xiaotai_time_us()};
        err = apply_backlight(t, percent);
        if (err != XIAOTAI_OK) return fault_off(d, err);
    }

    d->brightness_percent = percent;
    return leave(d, JD9165_ACTIVE, XIAOTAI_OK);
}

xiaotai_err_t jd9165_display(jd9165_t *d, bool on, uint32_t timeout_ms)
{
    jd9165_state_t prev = JD9165_CLOSED;
    xiaotai_err_t err = enter(d, &prev);
    if (err != XIAOTAI_OK) return err;
    if (prev != JD9165_ACTIVE) return leave(d, prev, XIAOTAI_ERR_INVALID_STATE);
    if (d->display_on == on) return leave(d, JD9165_ACTIVE, XIAOTAI_OK);

    jd9165_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    if (!on) {
        err = apply_backlight(t, 0U);
        if (err == XIAOTAI_OK) err = write_dcs(t, DCS_DISPOFF, NULL, 0U);
    } else {
        err = write_dcs(t, DCS_DISPON, NULL, 0U);
        if (err == XIAOTAI_OK) err = delay_ms(t, JD9165_DISPON_SETTLE_MS);
        if (err == XIAOTAI_OK && d->frame_ready && d->brightness_percent > 0U) {
            err = apply_backlight(t, d->brightness_percent);
        }
    }
    if (err == XIAOTAI_OK && expired(t)) err = XIAOTAI_ERR_TIMEOUT;
    if (err != XIAOTAI_OK) return fault_off(d, err);

    d->display_on = on;
    return leave(d, JD9165_ACTIVE, XIAOTAI_OK);
}

xiaotai_err_t jd9165_set_mirror(jd9165_t *d, bool mirror_x, bool mirror_y, uint32_t timeout_ms)
{
    jd9165_state_t prev = JD9165_CLOSED;
    xiaotai_err_t err = enter(d, &prev);
    if (err != XIAOTAI_OK) return err;
    if (prev != JD9165_ACTIVE) return leave(d, prev, XIAOTAI_ERR_INVALID_STATE);

    const uint8_t madctl = build_madctl(d->cfg.bgr, mirror_x, mirror_y);
    jd9165_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    err = write_dcs(t, DCS_MADCTL, &madctl, 1U);
    if (err != XIAOTAI_OK) return fault_off(d, err);

    d->madctl = madctl;
    d->cfg.mirror_x = mirror_x;
    d->cfg.mirror_y = mirror_y;
    return leave(d, JD9165_ACTIVE, XIAOTAI_OK);
}

xiaotai_err_t jd9165_invert(jd9165_t *d, bool invert, uint32_t timeout_ms)
{
    jd9165_state_t prev = JD9165_CLOSED;
    xiaotai_err_t err = enter(d, &prev);
    if (err != XIAOTAI_OK) return err;
    if (prev != JD9165_ACTIVE) return leave(d, prev, XIAOTAI_ERR_INVALID_STATE);

    jd9165_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    err = write_dcs(t, invert ? DCS_INVON : DCS_INVOFF, NULL, 0U);
    if (err != XIAOTAI_OK) return fault_off(d, err);

    d->inverted = invert;
    return leave(d, JD9165_ACTIVE, XIAOTAI_OK);
}

xiaotai_err_t jd9165_power(jd9165_t *d, bool awake, uint32_t timeout_ms)
{
    jd9165_state_t prev = JD9165_CLOSED;
    xiaotai_err_t err = enter(d, &prev);
    if (err != XIAOTAI_OK) return err;
    if (prev != JD9165_ACTIVE && prev != JD9165_SLEEP) return leave(d, prev, XIAOTAI_ERR_INVALID_STATE);
    if ((prev == JD9165_ACTIVE && awake) || (prev == JD9165_SLEEP && !awake)) {
        return leave(d, prev, XIAOTAI_OK);
    }

    jd9165_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    if (!awake) {
        err = apply_backlight(t, 0U);
        if (err == XIAOTAI_OK && d->display_on) err = write_dcs(t, DCS_DISPOFF, NULL, 0U);
        if (err == XIAOTAI_OK) err = write_dcs(t, DCS_SLPIN, NULL, 0U);
        if (err == XIAOTAI_OK) err = delay_ms(t, JD9165_SLEEP_SETTLE_MS);
    } else {
        const uint8_t page0 = JD9165_PAGE_USER;
        err = write_dcs(t, DCS_PAGE_SELECT, &page0, 1U);
        if (err == XIAOTAI_OK) err = write_dcs(t, DCS_SLPOUT, NULL, 0U);
        if (err == XIAOTAI_OK) err = delay_ms(t, JD9165_SLEEP_SETTLE_MS);
        if (err == XIAOTAI_OK) err = apply_user_registers(t);
        if (err == XIAOTAI_OK && d->display_on) {
            err = write_dcs(t, DCS_DISPON, NULL, 0U);
            if (err == XIAOTAI_OK) err = delay_ms(t, JD9165_DISPON_SETTLE_MS);
        }
        if (err == XIAOTAI_OK && d->display_on && d->frame_ready && d->brightness_percent > 0U) {
            err = apply_backlight(t, d->brightness_percent);
        }
    }
    if (err == XIAOTAI_OK && expired(t)) err = XIAOTAI_ERR_TIMEOUT;
    if (err != XIAOTAI_OK) return fault_off(d, err);

    return leave(d, awake ? JD9165_ACTIVE : JD9165_SLEEP, XIAOTAI_OK);
}

xiaotai_err_t jd9165_close(jd9165_t *d, uint32_t timeout_ms)
{
    jd9165_state_t prev = JD9165_CLOSED;
    xiaotai_err_t err = enter(d, &prev);
    if (err != XIAOTAI_OK) return err;
    if (prev == JD9165_CLOSED && !has_any_handle(d)) return leave(d, JD9165_CLOSED, XIAOTAI_OK);

    jd9165_tx_t t = {d, timeout_ms, xiaotai_time_us()};
    xiaotai_err_t shutdown_err = apply_backlight(t, 0U);
    if (d->dsi != NULL && prev == JD9165_ACTIVE) {
        if (shutdown_err == XIAOTAI_OK && d->display_on) {
            shutdown_err = write_dcs(t, DCS_DISPOFF, NULL, 0U);
        }
        if (shutdown_err == XIAOTAI_OK) shutdown_err = write_dcs(t, DCS_SLPIN, NULL, 0U);
        if (shutdown_err == XIAOTAI_OK) shutdown_err = delay_ms(t, JD9165_SLEEP_SETTLE_MS);
    }

    xiaotai_err_t rel_err = release_handles(d);
    jd9165_state_t next = !has_any_handle(d) ? JD9165_CLOSED : JD9165_FAULT;
    return leave(d, next, rel_err != XIAOTAI_OK ? rel_err : shutdown_err);
}
