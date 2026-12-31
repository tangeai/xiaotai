// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../jd9165.h"
#include "xiaotai/port/os.h"

#define CHECK(call, expected)            \
    do {                                 \
        xiaotai_err_t rc_ = (call);      \
        assert(rc_ == (expected));       \
    } while (0)

enum {
    MAX_LOG = 256U,
    MAX_PARAMS = 16U,
    PIN_RESET = 23,
    PIN_BL = 20,
    BL_HZ = 5000U
};

typedef enum {
    EV_GPIO_OPEN = 1,
    EV_GPIO_WRITE,
    EV_GPIO_CLOSE,
    EV_PWM_OPEN,
    EV_PWM_SET,
    EV_PWM_CLOSE,
    EV_DSI_OPEN,
    EV_DSI_DCS,
    EV_DSI_CLOSE
} ev_kind_t;

typedef struct {
    ev_kind_t kind;
    uint32_t a;
    uint32_t b;
    uint8_t data[MAX_PARAMS];
    int64_t ts_us;
} ev_t;

static jd9165_t s_dev;
static int s_dsi_tok, s_rst_tok, s_bl_gpio_tok, s_pwm_tok;
static int64_t s_now_us;

static struct {
    ev_t log[MAX_LOG];
    unsigned count;
    unsigned calls;
    unsigned fail_at;
    xiaotai_err_t fail_err;
    unsigned delay_calls;
    uint32_t delay_total_ms;
    int dsi_live;
    int rst_live;
    int bl_gpio_live;
    int pwm_live;
    int bl_pin_level; /* -1=hi-z, 0=LOW, 1=HIGH, 2=PWM active */
    uint32_t last_pwm_ppm;
    bool bl_ever_lit;
    bool allow_light_on;
    bool active_low;
    bool check_reentry;
    uint32_t dsi_limit;
    uint32_t pwm_limit;
    bool hide_dsi;
    bool hide_gpio;
    bool hide_pwm;
    bool pwm_v10_only;
    bool pwm_no_feature;
    bool pwm_short_ops;
    bool bad_dsi_cap_size;
    bool bad_dsi_major;
    bool bad_dsi_ops_size;
    bool null_dsi_write;
    bool null_gpio_write;
    bool null_pwm_open;
    bool null_pwm_set;
    bool null_pwm_close;
    bool null_pwm_open_config;
    bool null_pwm_close_at;
    bool pwm_handle_active_low;
    bool pwm_closing;
    xiaotai_err_t dsi_close_err;
    xiaotai_err_t pwm_set_err;
    xiaotai_err_t pwm_close_err;
    uint32_t pwm_corrupt_mode; /* 0=normal, 1=hz=0, 2=ppm>1e6, 3=ppm!=duty */
    unsigned pwm_open_calls;
    unsigned pwm_open_config_calls;
    unsigned pwm_set_calls;
    unsigned pwm_close_calls;
    unsigned pwm_close_at_calls;
    uint32_t last_close_at_level;
    unsigned advance_at_call;
    int64_t advance_us;
} m;

int64_t xiaotai_time_us(void)
{
    return s_now_us;
}

void xiaotai_delay_ms(uint32_t ms)
{
    ++m.delay_calls;
    m.delay_total_ms += ms;
    s_now_us += 1000LL * (int64_t)ms;
}

static void check_backlight_level(int level)
{
    m.bl_pin_level = level;
    bool lit = (level == 2) || (m.active_low ? (level == 0) : (level == 1));
    if (lit) {
        m.bl_ever_lit = true;
        assert(m.allow_light_on);
    }
}

static void assert_reentry_busy(void)
{
    uint16_t w = 77U;
    uint16_t h = 88U;
    jd9165_config_t dummy = JD9165_CONFIG_DEFAULT(0U, 1024U, 600U);
    CHECK(jd9165_driver.open(&s_dev, NULL, &dummy, 1000U), XIAOTAI_ERR_BUSY);
    CHECK(jd9165_logical_size(&s_dev, &w, &h), XIAOTAI_ERR_BUSY);
    assert(w == 77U && h == 88U);
    CHECK(jd9165_frame_ready(&s_dev, 50U, 1000U), XIAOTAI_ERR_BUSY);
    CHECK(jd9165_set_backlight_percent(&s_dev, 50U, 1000U), XIAOTAI_ERR_BUSY);
    CHECK(jd9165_display(&s_dev, false, 1000U), XIAOTAI_ERR_BUSY);
    CHECK(jd9165_set_mirror(&s_dev, true, false, 1000U), XIAOTAI_ERR_BUSY);
    CHECK(jd9165_invert(&s_dev, true, 1000U), XIAOTAI_ERR_BUSY);
    CHECK(jd9165_power(&s_dev, false, 1000U), XIAOTAI_ERR_BUSY);
    CHECK(jd9165_close(&s_dev, 0U), XIAOTAI_ERR_BUSY);
}

static xiaotai_err_t record(ev_kind_t kind, uint32_t a, uint32_t b, const uint8_t *data,
                            uint32_t len)
{
    if (m.count < MAX_LOG) {
        ev_t *ev = &m.log[m.count++];
        memset(ev, 0, sizeof(*ev));
        ev->kind = kind;
        ev->a = a;
        ev->b = b;
        ev->ts_us = xiaotai_time_us();
        if (data != NULL && len > 0U) {
            uint32_t copy = len < MAX_PARAMS ? len : MAX_PARAMS;
            memcpy(ev->data, data, copy);
        }
    }
    if (m.check_reentry) {
        assert_reentry_busy();
    }
    ++m.calls;
    if (m.advance_at_call != 0U && m.calls == m.advance_at_call) {
        s_now_us += m.advance_us;
    }
    if (m.fail_at != 0U && m.calls == m.fail_at) {
        return m.fail_err != XIAOTAI_OK ? m.fail_err : XIAOTAI_FAIL;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_dsi_open(uint32_t ep, xiaotai_dsi_t **out)
{
    xiaotai_err_t e = record(EV_DSI_OPEN, ep, 0U, NULL, 0U);
    if (e != XIAOTAI_OK) {
        return e;
    }
    ++m.dsi_live;
    *out = (xiaotai_dsi_t *)&s_dsi_tok;
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_dsi_write(xiaotai_dsi_t *bus, uint8_t cmd, const uint8_t *params,
                                    uint32_t bytes, uint32_t timeout_ms)
{
    (void)timeout_ms;
    assert(bus == (xiaotai_dsi_t *)&s_dsi_tok && m.dsi_live == 1);
    assert(bytes == 0U || params != NULL);
    assert(bytes <= m.dsi_limit);
    return record(EV_DSI_DCS, cmd, bytes, params, bytes);
}

static xiaotai_err_t mock_dsi_close(xiaotai_dsi_t *bus)
{
    assert(bus == (xiaotai_dsi_t *)&s_dsi_tok && m.dsi_live > 0);
    if (m.dsi_close_err != XIAOTAI_OK) {
        (void)record(EV_DSI_CLOSE, 0U, 1U, NULL, 0U);
        return m.dsi_close_err;
    }
    xiaotai_err_t e = record(EV_DSI_CLOSE, 0U, 0U, NULL, 0U);
    if (e == XIAOTAI_OK) {
        --m.dsi_live;
    }
    return e;
}

static xiaotai_err_t mock_gpio_open(uint32_t pin, uint32_t dir, uint32_t initial,
                                    uint32_t timeout_ms, xiaotai_gpio_t **out)
{
    (void)timeout_ms;
    assert(dir == XIAOTAI_GPIO_OUTPUT && initial <= 1U);
    xiaotai_err_t e = record(EV_GPIO_OPEN, pin, initial, NULL, 0U);
    if (e != XIAOTAI_OK) {
        return e;
    }
    if (pin == (uint32_t)PIN_RESET) {
        assert(m.rst_live == 0);
        ++m.rst_live;
        *out = (xiaotai_gpio_t *)&s_rst_tok;
    } else if (pin == (uint32_t)PIN_BL) {
        assert(m.bl_gpio_live == 0 && m.pwm_live == 0);
        ++m.bl_gpio_live;
        check_backlight_level((int)initial);
        *out = (xiaotai_gpio_t *)&s_bl_gpio_tok;
    } else {
        assert(false);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_gpio_write(xiaotai_gpio_t *pin, uint32_t level, uint32_t timeout_ms)
{
    (void)timeout_ms;
    assert(level <= 1U);
    uint32_t which = 0U;
    if (pin == (xiaotai_gpio_t *)&s_rst_tok) {
        assert(m.rst_live == 1);
        which = (uint32_t)PIN_RESET;
    } else if (pin == (xiaotai_gpio_t *)&s_bl_gpio_tok) {
        assert(m.bl_gpio_live == 1);
        which = (uint32_t)PIN_BL;
    } else {
        assert(false);
    }
    xiaotai_err_t e = record(EV_GPIO_WRITE, which, level, NULL, 0U);
    if (e == XIAOTAI_OK && which == (uint32_t)PIN_BL) {
        check_backlight_level((int)level);
    }
    return e;
}

static xiaotai_err_t mock_gpio_close(xiaotai_gpio_t *pin)
{
    uint32_t which = 0U;
    if (pin == (xiaotai_gpio_t *)&s_rst_tok) {
        assert(m.rst_live > 0);
        which = (uint32_t)PIN_RESET;
    } else if (pin == (xiaotai_gpio_t *)&s_bl_gpio_tok) {
        assert(m.bl_gpio_live > 0);
        which = (uint32_t)PIN_BL;
    } else {
        assert(false);
    }
    xiaotai_err_t e = record(EV_GPIO_CLOSE, which, 0U, NULL, 0U);
    if (e == XIAOTAI_OK) {
        if (which == (uint32_t)PIN_RESET) {
            --m.rst_live;
        } else {
            --m.bl_gpio_live;
        }
    }
    return e;
}

static xiaotai_err_t mock_pwm_open(uint32_t pin, xiaotai_pwm_t **out)
{
    assert(pin == (uint32_t)PIN_BL);
    ++m.pwm_open_calls;
    xiaotai_err_t e = record(EV_PWM_OPEN, pin, 0U, NULL, 0U);
    if (e != XIAOTAI_OK) {
        return e;
    }
    assert(m.pwm_live == 0 && m.bl_gpio_live == 0);
    ++m.pwm_live;
    m.pwm_handle_active_low = false;
    m.pwm_closing = false;
    /* Port contract (port/common/bus.c): pwm_open configures active_low=0 (LOW). */
    check_backlight_level(0);
    *out = (xiaotai_pwm_t *)&s_pwm_tok;
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_pwm_open_config(uint32_t pin, const xiaotai_pwm_config_t *cfg,
                                          xiaotai_pwm_t **out)
{
    assert(pin == (uint32_t)PIN_BL && cfg != NULL);
    assert(cfg->active_low <= 1U && cfg->explicit_route == 0U &&
           cfg->timer == 0U && cfg->channel == 0U && cfg->resolution_bits == 0U);
    ++m.pwm_open_config_calls;
    xiaotai_err_t e = record(EV_PWM_OPEN, pin, cfg->active_low, NULL, 0U);
    if (e != XIAOTAI_OK) {
        return e;
    }
    assert(m.pwm_live == 0 && m.bl_gpio_live == 0);
    ++m.pwm_live;
    m.pwm_handle_active_low = (cfg->active_low != 0U);
    m.pwm_closing = false;
    /* Port contract (pwm.h): open_config drives inactive before first set. */
    check_backlight_level(m.pwm_handle_active_low ? 1 : 0);
    *out = (xiaotai_pwm_t *)&s_pwm_tok;
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_pwm_set(xiaotai_pwm_t *pwm, uint32_t hz, uint32_t duty_ppm,
                                  uint32_t *actual_hz, uint32_t *actual_ppm)
{
    assert(pwm == (xiaotai_pwm_t *)&s_pwm_tok && m.pwm_live == 1);
    assert(hz > 0U && hz <= m.pwm_limit && duty_ppm <= 1000000U);
    ++m.pwm_set_calls;
    xiaotai_err_t e = record(EV_PWM_SET, hz, duty_ppm, NULL, 0U);
    if (e != XIAOTAI_OK) {
        return e;
    }
    /* Port contract (port/common/bus.c): set() on a closing handle returns INVALID_STATE. */
    if (m.pwm_closing) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (m.pwm_set_err != XIAOTAI_OK) {
        return m.pwm_set_err;
    }
    m.last_pwm_ppm = duty_ppm;
    if (duty_ppm == 0U) {
        check_backlight_level(m.pwm_handle_active_low ? 1 : 0);
    } else if (duty_ppm == 1000000U) {
        check_backlight_level(m.pwm_handle_active_low ? 0 : 1);
    } else {
        check_backlight_level(2);
    }
    if (actual_hz != NULL) {
        *actual_hz = (m.pwm_corrupt_mode == 1U) ? 0U : hz;
    }
    if (actual_ppm != NULL) {
        if (m.pwm_corrupt_mode == 2U) {
            *actual_ppm = 1000001U;
        } else if (m.pwm_corrupt_mode == 3U) {
            *actual_ppm = (duty_ppm == 0U) ? 100U : (duty_ppm - 100U);
        } else {
            *actual_ppm = duty_ppm;
        }
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_pwm_close_impl(xiaotai_pwm_t *pwm, uint32_t level, bool via_close_at)
{
    assert(pwm == (xiaotai_pwm_t *)&s_pwm_tok && m.pwm_live > 0 && level <= 1U);
    ++m.pwm_close_calls;
    if (via_close_at) {
        ++m.pwm_close_at_calls;
        m.last_close_at_level = level;
    }
    /* Port contract (port/common/bus.c): closing is latched before hardware teardown. */
    m.pwm_closing = true;
    if (m.pwm_close_err != XIAOTAI_OK) {
        (void)record(EV_PWM_CLOSE, level, 1U, NULL, 0U);
        return m.pwm_close_err;
    }
    xiaotai_err_t e = record(EV_PWM_CLOSE, level, 0U, NULL, 0U);
    if (e == XIAOTAI_OK) {
        --m.pwm_live;
        m.pwm_closing = false;
        /* Port contract (port/common/bus.c): close hands off to GPIO at target level. */
        check_backlight_level((int)level);
    }
    return e;
}

static xiaotai_err_t mock_pwm_close_at(xiaotai_pwm_t *pwm, uint32_t level)
{
    return mock_pwm_close_impl(pwm, level, true);
}

static xiaotai_err_t mock_pwm_close(xiaotai_pwm_t *pwm)
{
    /* Port contract (port/common/bus.c): base.close calls close_at(d, d->active_low). */
    return mock_pwm_close_impl(pwm, m.pwm_handle_active_low ? 1U : 0U, false);
}

static xiaotai_dsi_ops_t s_dsi_ops;
static xiaotai_gpio_ops_t s_gpio_ops;
static xiaotai_pwm_config_ops_t s_pwm_ops;
static xiaotai_chip_cap_t s_dsi_cap;
static xiaotai_chip_cap_t s_gpio_cap;
static xiaotai_chip_cap_t s_pwm_cap;

static const xiaotai_chip_cap_t *mock_query(uint32_t id)
{
    if (id == XIAOTAI_CHIP_DSI) {
        if (m.hide_dsi) {
            return NULL;
        }
        s_dsi_ops = (xiaotai_dsi_ops_t){
            mock_dsi_open,
            m.null_dsi_write ? NULL : mock_dsi_write,
            mock_dsi_close
        };
        s_dsi_cap = (xiaotai_chip_cap_t){
            m.bad_dsi_cap_size ? (uint32_t)(sizeof(s_dsi_cap) - 4U) : (uint32_t)sizeof(s_dsi_cap),
            XIAOTAI_CHIP_DSI,
            m.bad_dsi_major ? 2U : 1U,
            0U,
            0U,
            0U,
            m.dsi_limit,
            m.bad_dsi_ops_size ? (uint32_t)(sizeof(s_dsi_ops) - 1U) : (uint32_t)sizeof(s_dsi_ops),
            &s_dsi_ops
        };
        return &s_dsi_cap;
    }
    if (id == XIAOTAI_CHIP_GPIO) {
        if (m.hide_gpio) {
            return NULL;
        }
        memset(&s_gpio_ops, 0, sizeof(s_gpio_ops));
        s_gpio_ops.open = mock_gpio_open;
        s_gpio_ops.write = m.null_gpio_write ? NULL : mock_gpio_write;
        s_gpio_ops.close = mock_gpio_close;
        s_gpio_cap = (xiaotai_chip_cap_t){
            (uint32_t)sizeof(s_gpio_cap),
            XIAOTAI_CHIP_GPIO,
            1U,
            0U,
            0U,
            0U,
            0U,
            (uint32_t)sizeof(s_gpio_ops),
            &s_gpio_ops
        };
        return &s_gpio_cap;
    }
    if (id == XIAOTAI_CHIP_PWM) {
        if (m.hide_pwm) {
            return NULL;
        }
        s_pwm_ops = (xiaotai_pwm_config_ops_t){
            {
                m.null_pwm_open ? NULL : mock_pwm_open,
                m.null_pwm_set ? NULL : mock_pwm_set,
                m.null_pwm_close ? NULL : mock_pwm_close
            },
            m.null_pwm_open_config ? NULL : mock_pwm_open_config,
            m.null_pwm_close_at ? NULL : mock_pwm_close_at
        };
        const bool v11 = !m.pwm_v10_only;
        s_pwm_cap = (xiaotai_chip_cap_t){
            (uint32_t)sizeof(s_pwm_cap),
            XIAOTAI_CHIP_PWM,
            1U,
            v11 ? 1U : 0U,
            0U,
            (v11 && !m.pwm_no_feature) ? XIAOTAI_PWM_CONFIG : 0U,
            m.pwm_limit,
            (v11 && !m.pwm_short_ops) ? (uint32_t)sizeof(xiaotai_pwm_config_ops_t)
                                      : (uint32_t)sizeof(xiaotai_pwm_ops_t),
            &s_pwm_ops
        };
        return &s_pwm_cap;
    }
    return NULL;
}

static void reset_env(void)
{
    memset(&s_dev, 0, sizeof(s_dev));
    memset(&m, 0, sizeof(m));
    s_now_us = 1000000LL;
    m.bl_pin_level = -1;
    m.dsi_limit = 32U;
    m.pwm_limit = 40000U;
}

static jd9165_config_t default_cfg(void)
{
    jd9165_config_t cfg = JD9165_CONFIG_DEFAULT(0U, 1024U, 600U);
    cfg.reset_pin = PIN_RESET;
    cfg.backlight_pin = PIN_BL;
    cfg.backlight_hz = BL_HZ;
    cfg.backlight_active_low = false;
    return cfg;
}

static int find_dcs(unsigned start, uint8_t cmd)
{
    for (unsigned i = start; i < m.count; ++i) {
        if (m.log[i].kind == EV_DSI_DCS && m.log[i].a == cmd) {
            return (int)i;
        }
    }
    return -1;
}

static void assert_zero_leaks(void)
{
    assert(m.dsi_live == 0);
    assert(m.rst_live == 0);
    assert(m.bl_gpio_live == 0);
    assert(m.pwm_live == 0);
}

static void test_validation_and_caps(void)
{
    reset_env();
    jd9165_config_t cfg = default_cfg();
    uint16_t w = 11U, h = 22U;

    assert(strcmp(jd9165_driver.model, "JD9165") == 0);

    /* Null & state guards when closed */
    CHECK(jd9165_driver.open(NULL, mock_query, &cfg, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_driver.open(&s_dev, NULL, &cfg, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_driver.open(&s_dev, mock_query, NULL, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_logical_size(NULL, &w, &h), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_logical_size(&s_dev, NULL, &h), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_logical_size(&s_dev, &w, NULL), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_logical_size(&s_dev, &w, &h), XIAOTAI_ERR_INVALID_STATE);
    assert(w == 11U && h == 22U);

    CHECK(jd9165_frame_ready(NULL, 50U, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_frame_ready(&s_dev, 101U, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_frame_ready(&s_dev, 50U, 1000U), XIAOTAI_ERR_INVALID_STATE);
    CHECK(jd9165_set_backlight_percent(NULL, 50U, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_set_backlight_percent(&s_dev, 101U, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_set_backlight_percent(&s_dev, 50U, 1000U), XIAOTAI_ERR_INVALID_STATE);
    CHECK(jd9165_display(NULL, true, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_display(&s_dev, true, 1000U), XIAOTAI_ERR_INVALID_STATE);
    CHECK(jd9165_set_mirror(NULL, true, false, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_set_mirror(&s_dev, true, false, 1000U), XIAOTAI_ERR_INVALID_STATE);
    CHECK(jd9165_invert(NULL, true, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_invert(&s_dev, true, 1000U), XIAOTAI_ERR_INVALID_STATE);
    CHECK(jd9165_power(NULL, true, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_power(&s_dev, true, 1000U), XIAOTAI_ERR_INVALID_STATE);
    CHECK(jd9165_close(NULL, 1000U), XIAOTAI_ERR_INVALID_ARG);
    CHECK(jd9165_close(&s_dev, 1000U), XIAOTAI_OK); /* Idempotent when already closed */

    /* Invalid geometry, lanes, pin conflicts, custom init bounds */
    jd9165_config_t bad = cfg;
    bad.native_width = 0U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    bad = cfg;
    bad.native_height = 0U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    bad = cfg;
    bad.rotation = 45U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    bad = cfg;
    bad.lanes = 1U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    bad = cfg;
    bad.lanes = 5U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    bad = cfg;
    bad.reset_pin = -2;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    bad = cfg;
    bad.backlight_pin = -2;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    bad = cfg;
    bad.backlight_pin = PIN_RESET;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    bad = cfg;
    bad.backlight_pin = -1;
    bad.backlight_hz = 1000U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    bad = cfg;
    bad.init_cmds = NULL;
    bad.init_cmds_count = 1U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    static const jd9165_init_cmd_t null_param_cmd = {0xF7U, 2U, 0U, NULL};
    bad = cfg;
    bad.init_cmds = &null_param_cmd;
    bad.init_cmds_count = 0U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    bad = cfg;
    bad.init_cmds = &null_param_cmd;
    bad.init_cmds_count = 1U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    static const uint8_t p1 = 0x00U;
    static const jd9165_init_cmd_t valid_cmd = {0x30U, 1U, 0U, &p1};
    bad = cfg;
    bad.init_cmds = &valid_cmd;
    bad.init_cmds_count = JD9165_MAX_INIT_CMDS + 1U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &bad, 1000U), XIAOTAI_ERR_INVALID_ARG);

    /* Capability validation */
    m.hide_dsi = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 1000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.hide_dsi = false;

    m.bad_dsi_cap_size = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 1000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.bad_dsi_cap_size = false;

    m.bad_dsi_major = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 1000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.bad_dsi_major = false;

    m.bad_dsi_ops_size = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 1000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.bad_dsi_ops_size = false;

    m.null_dsi_write = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 1000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.null_dsi_write = false;

    m.dsi_limit = JD9165_DEFAULT_DSI_LIMIT - 1U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 1000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.dsi_limit = 32U;

    m.hide_gpio = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 1000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.hide_gpio = false;

    m.null_gpio_write = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 1000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.null_gpio_write = false;

    m.hide_pwm = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 1000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.hide_pwm = false;

    m.null_pwm_set = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 1000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.null_pwm_set = false;

    m.pwm_limit = BL_HZ - 1U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 1000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.pwm_limit = 40000U;

    assert(m.calls == 0U);
    assert_zero_leaks();
}

static void test_default_init_lanes_reset_and_geometry(void)
{
    const uint8_t lane_inputs[] = {0U, 2U, 3U, 4U};
    const uint8_t lane_regs[] = {0x11U, 0x11U, 0x12U, 0x13U};
    const uint16_t rots[] = {0U, 90U, 180U, 270U};

    for (size_t i = 0U; i < 4U; ++i) {
        reset_env();
        jd9165_config_t cfg = default_cfg();
        cfg.lanes = lane_inputs[i];
        cfg.rotation = rots[i];
        cfg.reset_active_high = (i % 2U == 1U);
        cfg.bgr = (i % 2U == 1U);
        cfg.mirror_x = (i >= 2U);
        cfg.mirror_y = (i == 1U || i == 3U);
        cfg.invert = (i % 2U == 1U);

        CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
        assert(s_dev.state == JD9165_ACTIVE);
        assert(!m.bl_ever_lit);

        /* Verify double-open rejected */
        CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_ERR_INVALID_STATE);

        /* Verify HW reset pulse polarity and timing (>=5ms pre, >=10ms hold, >=120ms settle) */
        int rst_idx[3] = {-1, -1, -1};
        unsigned rfound = 0U;
        for (unsigned k = 0U; k < m.count && rfound < 3U; ++k) {
            if (m.log[k].kind == EV_GPIO_WRITE && m.log[k].a == (uint32_t)PIN_RESET) {
                rst_idx[rfound++] = (int)k;
            }
        }
        assert(rfound == 3U);
        uint32_t idle = cfg.reset_active_high ? 0U : 1U;
        uint32_t active = cfg.reset_active_high ? 1U : 0U;
        assert(m.log[rst_idx[0]].b == idle);
        assert(m.log[rst_idx[1]].b == active);
        assert(m.log[rst_idx[2]].b == idle);
        assert(m.log[rst_idx[1]].ts_us - m.log[rst_idx[0]].ts_us >= 5000LL);
        assert(m.log[rst_idx[2]].ts_us - m.log[rst_idx[1]].ts_us >= 10000LL);

        int first_dcs = -1;
        for (unsigned k = (unsigned)rst_idx[2] + 1U; k < m.count; ++k) {
            if (m.log[k].kind == EV_DSI_DCS) {
                first_dcs = (int)k;
                break;
            }
        }
        assert(first_dcs >= 0);
        assert(m.log[first_dcs].ts_us - m.log[rst_idx[2]].ts_us >= 120000LL);

        /* Verify Page 1 lane register 0x0B matches configured lane count */
        uint8_t page = 0xFFU;
        unsigned last_page0_idx = 0U;
        bool saw_lane_reg = false;
        bool saw_gamma_14 = false;
        for (unsigned k = 0U; k < m.count; ++k) {
            if (m.log[k].kind != EV_DSI_DCS) {
                continue;
            }
            if (m.log[k].a == 0x30U && m.log[k].b == 1U) {
                page = m.log[k].data[0];
                if (page == 0x00U) {
                    last_page0_idx = k;
                }
            } else if (page == 0x01U && m.log[k].a == 0x0BU && m.log[k].b == 1U) {
                assert(m.log[k].data[0] == lane_regs[i]);
                saw_lane_reg = true;
            } else if (page == 0x06U && m.log[k].a == 0x12U && m.log[k].b == 14U) {
                saw_gamma_14 = true;
            }
        }
        assert(saw_lane_reg && saw_gamma_14);
        assert(page == 0x00U); /* Returned to User Page 0 */

        /* Verify User Page 0 tail: COLMOD, MADCTL, INV, SLPOUT (+120ms), DISPON (+20ms) */
        int colmod_i = find_dcs(last_page0_idx + 1U, 0x3AU);
        int madctl_i = find_dcs((unsigned)colmod_i + 1U, 0x36U);
        int inv_i = find_dcs((unsigned)madctl_i + 1U, cfg.invert ? 0x21U : 0x20U);
        int slpout_i = find_dcs((unsigned)inv_i + 1U, 0x11U);
        int dispon_i = find_dcs((unsigned)slpout_i + 1U, 0x29U);
        assert(colmod_i > (int)last_page0_idx && m.log[colmod_i].b == 1U &&
               m.log[colmod_i].data[0] == 0x55U);
        uint8_t expected_madctl = (uint8_t)((cfg.bgr ? JD9165_MADCTL_BGR : 0U) |
                                            (cfg.mirror_x ? JD9165_MADCTL_SS : 0U) |
                                            (cfg.mirror_y ? JD9165_MADCTL_GS : 0U));
        assert(madctl_i > colmod_i && m.log[madctl_i].b == 1U &&
               m.log[madctl_i].data[0] == expected_madctl);
        assert(inv_i > madctl_i && m.log[inv_i].b == 0U);
        assert(slpout_i > inv_i && m.log[slpout_i].b == 0U);
        assert(dispon_i > slpout_i && m.log[dispon_i].b == 0U);
        assert(m.log[dispon_i].ts_us - m.log[slpout_i].ts_us >= 120000LL);
        assert(s_now_us - m.log[dispon_i].ts_us >= 20000LL);

        /* Verify logical dimensions */
        uint16_t lw = 0U, lh = 0U;
        CHECK(jd9165_logical_size(&s_dev, &lw, &lh), XIAOTAI_OK);
        if (rots[i] == 90U || rots[i] == 270U) {
            assert(lw == 600U && lh == 1024U);
        } else {
            assert(lw == 1024U && lh == 600U);
        }

        CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
        assert(s_dev.state == JD9165_CLOSED);
        assert_zero_leaks();
    }
}

static void test_swreset_custom_init_and_no_gpio_pwm(void)
{
    reset_env();
    m.hide_gpio = true;
    m.hide_pwm = true;
    m.dsi_limit = 4U;

    uint8_t p_page1[] = {0x01U};
    uint8_t p_vendor[] = {0x49U, 0x61U, 0x02U, 0x00U};
    jd9165_init_cmd_t custom[2] = {
        {0x30U, 1U, 5U, p_page1},
        {0xF7U, 4U, 0U, p_vendor}
    };

    jd9165_config_t cfg = JD9165_CONFIG_DEFAULT(3U, 800U, 480U);
    cfg.init_cmds = custom;
    cfg.init_cmds_count = 2U;

    /* Reject when a custom entry exceeds dsi_limit */
    m.dsi_limit = 3U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_ERR_NOT_SUPPORTED);
    assert_zero_leaks();

    m.dsi_limit = 4U;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    assert(s_dev.state == JD9165_ACTIVE);
    assert(s_dev.cfg.init_cmds == NULL && s_dev.cfg.init_cmds_count == 0U);

    /* Clobber caller stack buffer to prove driver did not retain borrowed pointers */
    memset(custom, 0xAA, sizeof(custom));
    memset(p_vendor, 0x55, sizeof(p_vendor));

    /* Verify SWRESET (0x01) + 120 ms settle, then custom cmds + custom 5ms delay, then Page 0 */
    int swr_i = find_dcs(0U, 0x01U);
    int p1_i = find_dcs((unsigned)swr_i + 1U, 0x30U);
    int f7_i = find_dcs((unsigned)p1_i + 1U, 0xF7U);
    int p0_i = find_dcs((unsigned)f7_i + 1U, 0x30U);
    assert(swr_i >= 0 && p1_i > swr_i && f7_i > p1_i && p0_i > f7_i);
    assert(m.log[p1_i].ts_us - m.log[swr_i].ts_us >= 120000LL);
    assert(m.log[f7_i].ts_us - m.log[p1_i].ts_us >= 5000LL);
    assert(m.log[f7_i].b == 4U && m.log[f7_i].data[0] == 0x49U && m.log[f7_i].data[3] == 0x00U);
    assert(m.log[p0_i].data[0] == 0x00U);

    /* Backlight APIs are safe no-ops when backlight_pin == -1 */
    CHECK(jd9165_frame_ready(&s_dev, 80U, 1000U), XIAOTAI_OK);
    CHECK(jd9165_set_backlight_percent(&s_dev, 40U, 1000U), XIAOTAI_OK);
    CHECK(jd9165_power(&s_dev, false, 1000U), XIAOTAI_OK);
    CHECK(jd9165_power(&s_dev, true, 1000U), XIAOTAI_OK);
    CHECK(jd9165_close(&s_dev, 1000U), XIAOTAI_OK);
    assert_zero_leaks();
}

static void test_backlight_modes_and_first_frame_gate(void)
{
    /* 1a. PWM 1.1 (XIAOTAI_PWM_CONFIG) active-low: glitch-free open_config -> logical duty -> close_at(HIGH) */
    reset_env();
    m.active_low = true;
    m.hide_gpio = true; /* PWM 1.1 active-low needs no GPIO cap when reset_pin == -1 */
    jd9165_config_t cfg = default_cfg();
    cfg.reset_pin = -1;
    cfg.backlight_active_low = true;

    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    assert(!m.bl_ever_lit);
    assert(m.pwm_open_config_calls == 1U && m.pwm_open_calls == 0U);
    assert(m.bl_gpio_live == 0 && m.pwm_live == 1 && m.bl_pin_level == 1);

    /* Setting >0% before frame_ready is forbidden; 0% keeps pin HIGH (OFF) and retains handle */
    CHECK(jd9165_set_backlight_percent(&s_dev, 50U, 1000U), XIAOTAI_ERR_INVALID_STATE);
    CHECK(jd9165_set_backlight_percent(&s_dev, 0U, 1000U), XIAOTAI_OK);
    assert(!m.bl_ever_lit && m.pwm_live == 1 && m.last_pwm_ppm == 0U && m.bl_pin_level == 1);

    /* Unlock via frame_ready(75%): logical active duty 750000 ppm (no double inversion) */
    m.allow_light_on = true;
    CHECK(jd9165_frame_ready(&s_dev, 75U, 1000U), XIAOTAI_OK);
    assert(m.pwm_live == 1 && m.last_pwm_ppm == 750000U && m.bl_pin_level == 2);

    /* Runtime 0% parks logical 0 ppm (physical HIGH = OFF) while retaining PWM handle */
    m.allow_light_on = false;
    CHECK(jd9165_set_backlight_percent(&s_dev, 0U, 1000U), XIAOTAI_OK);
    assert(m.pwm_live == 1 && m.pwm_close_calls == 0U && m.last_pwm_ppm == 0U && m.bl_pin_level == 1);

    /* Restore brightness to 100% -> logical 1000000 ppm (physical LOW = full ON for active-low) */
    m.allow_light_on = true;
    CHECK(jd9165_set_backlight_percent(&s_dev, 100U, 1000U), XIAOTAI_OK);
    assert(m.pwm_open_config_calls == 1U && m.last_pwm_ppm == 1000000U && m.bl_pin_level == 0);

    /* Close hands off via close_at(1) -> physical HIGH (OFF), zero flash */
    m.allow_light_on = false;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
    assert(m.pwm_close_at_calls == 1U && m.last_close_at_level == 1U && m.bl_pin_level == 1);
    assert_zero_leaks();

    /* 1b. PWM 1.1 active-high: holds PWM handle across open..close (no release/reopen at 0%) */
    reset_env();
    m.active_low = false;
    m.null_pwm_open = true;  /* Verify v1.1 path does not require v1.0 base.open/base.close */
    m.null_pwm_close = true;
    cfg = default_cfg();
    cfg.backlight_active_low = false;

    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    assert(!m.bl_ever_lit && m.pwm_open_config_calls == 1U && m.pwm_live == 1 &&
           m.pwm_close_calls == 0U && m.bl_pin_level == 0);

    m.allow_light_on = true;
    CHECK(jd9165_frame_ready(&s_dev, 60U, 1000U), XIAOTAI_OK);
    assert(m.pwm_live == 1 && m.last_pwm_ppm == 600000U);

    m.allow_light_on = false;
    CHECK(jd9165_set_backlight_percent(&s_dev, 0U, 1000U), XIAOTAI_OK);
    assert(m.pwm_live == 1 && m.pwm_close_calls == 0U && m.last_pwm_ppm == 0U && m.bl_pin_level == 0);

    m.allow_light_on = true;
    CHECK(jd9165_set_backlight_percent(&s_dev, 40U, 1000U), XIAOTAI_OK);
    assert(m.pwm_live == 1 && m.pwm_open_config_calls == 1U && m.last_pwm_ppm == 400000U);

    m.allow_light_on = false;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
    assert(m.pwm_close_at_calls == 1U && m.last_close_at_level == 0U && m.bl_pin_level == 0);
    assert_zero_leaks();

    /* 2a. PWM 1.0 fallback active-low (also covers every v1.1 probe downgrade condition) */
    for (unsigned mode = 0U; mode < 5U; ++mode) {
        reset_env();
        m.active_low = true;
        if (mode == 0U) m.pwm_v10_only = true;
        else if (mode == 1U) m.pwm_no_feature = true;
        else if (mode == 2U) m.pwm_short_ops = true;
        else if (mode == 3U) m.null_pwm_open_config = true;
        else m.null_pwm_close_at = true;

        cfg = default_cfg();
        cfg.backlight_active_low = true;

        /* v1.0 active-low needs GPIO for boot anti-flash; reject when GPIO is absent */
        m.hide_gpio = true;
        cfg.reset_pin = -1;
        CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_ERR_NOT_SUPPORTED);
        m.hide_gpio = false;
        cfg.reset_pin = PIN_RESET;

        CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
        assert(!m.bl_ever_lit);
        assert(m.pwm_open_config_calls == 0U && m.bl_gpio_live == 1 && m.pwm_live == 0 &&
               m.bl_pin_level == 1);

        CHECK(jd9165_set_backlight_percent(&s_dev, 50U, 1000U), XIAOTAI_ERR_INVALID_STATE);
        CHECK(jd9165_set_backlight_percent(&s_dev, 0U, 1000U), XIAOTAI_OK);
        assert(!m.bl_ever_lit && m.bl_gpio_live == 1 && m.pwm_live == 0);

        /* Unlock via frame_ready(75%): switches GPIO->v1.0 PWM at inverted 250000 ppm */
        m.allow_light_on = true;
        CHECK(jd9165_frame_ready(&s_dev, 75U, 1000U), XIAOTAI_OK);
        assert(m.pwm_open_calls == 1U && m.pwm_open_config_calls == 0U);
        assert(m.bl_gpio_live == 0 && m.pwm_live == 1 && m.last_pwm_ppm == 250000U);

        /* Runtime 0% parks v1.0 PWM at 1000000 ppm (physical HIGH = OFF) without closing */
        m.allow_light_on = false;
        CHECK(jd9165_set_backlight_percent(&s_dev, 0U, 1000U), XIAOTAI_OK);
        assert(m.pwm_live == 1 && m.last_pwm_ppm == 1000000U && m.bl_pin_level == 1);

        m.allow_light_on = true;
        CHECK(jd9165_set_backlight_percent(&s_dev, 100U, 1000U), XIAOTAI_OK);
        assert(m.last_pwm_ppm == 0U && m.bl_pin_level == 0);

        /* v1.0 port contract: base.close parks physical LOW (known v1.0 active-low limitation) */
        m.allow_light_on = true;
        CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
        assert(m.pwm_close_at_calls == 0U && m.pwm_close_calls == 1U);
        assert(m.last_pwm_ppm == 1000000U && m.bl_pin_level == 0);
        assert_zero_leaks();
    }

    /* 2b. PWM 1.0 fallback active-high: holds PWM handle across open..close (no release at 0%) */
    reset_env();
    m.pwm_v10_only = true;
    m.active_low = false;
    cfg = default_cfg();
    cfg.backlight_active_low = false;

    /* Missing base.open or base.close must be rejected on v1.0 fallback */
    m.null_pwm_open = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.null_pwm_open = false;
    m.null_pwm_close = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_ERR_NOT_SUPPORTED);
    m.null_pwm_close = false;

    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    assert(!m.bl_ever_lit && m.pwm_open_calls == 1U && m.pwm_live == 1 && m.pwm_close_calls == 0U);

    m.allow_light_on = true;
    CHECK(jd9165_frame_ready(&s_dev, 60U, 1000U), XIAOTAI_OK);
    assert(m.pwm_live == 1 && m.last_pwm_ppm == 600000U);

    m.allow_light_on = false;
    CHECK(jd9165_set_backlight_percent(&s_dev, 0U, 1000U), XIAOTAI_OK);
    assert(m.pwm_live == 1 && m.last_pwm_ppm == 0U && m.pwm_close_calls == 0U && m.bl_pin_level == 0);

    m.allow_light_on = true;
    CHECK(jd9165_set_backlight_percent(&s_dev, 40U, 1000U), XIAOTAI_OK);
    assert(m.pwm_live == 1 && m.pwm_open_calls == 1U && m.last_pwm_ppm == 400000U);

    m.allow_light_on = false;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
    assert(m.pwm_close_calls == 1U && m.pwm_close_at_calls == 0U && m.bl_pin_level == 0);
    assert_zero_leaks();

    /* 3. GPIO-only backlight (active-high and active-low) */
    for (int al = 0; al <= 1; ++al) {
        reset_env();
        m.active_low = (al != 0);
        cfg = default_cfg();
        cfg.backlight_hz = 0U;
        cfg.backlight_active_low = m.active_low;

        CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
        assert(!m.bl_ever_lit && m.bl_gpio_live == 1 && m.pwm_live == 0);
        assert(m.bl_pin_level == (m.active_low ? 1 : 0));

        m.allow_light_on = true;
        CHECK(jd9165_frame_ready(&s_dev, 1U, 1000U), XIAOTAI_OK);
        assert(m.bl_pin_level == (m.active_low ? 0 : 1));

        m.allow_light_on = false;
        CHECK(jd9165_set_backlight_percent(&s_dev, 0U, 1000U), XIAOTAI_OK);
        assert(m.bl_pin_level == (m.active_low ? 1 : 0));

        CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
        assert_zero_leaks();
    }

    /* 4. Corrupted PWM response codes latch FAULT */
    for (uint32_t mode = 1U; mode <= 3U; ++mode) {
        reset_env();
        cfg = default_cfg();
        CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
        m.allow_light_on = true;
        m.pwm_corrupt_mode = mode;
        /* mode 3 triggers on percent == 0 */
        if (mode == 3U) {
            m.pwm_corrupt_mode = 0U;
            CHECK(jd9165_frame_ready(&s_dev, 50U, 1000U), XIAOTAI_OK);
            m.pwm_corrupt_mode = 3U;
            CHECK(jd9165_set_backlight_percent(&s_dev, 0U, 1000U), XIAOTAI_ERR_INVALID_RESPONSE);
        } else {
            CHECK(jd9165_frame_ready(&s_dev, 50U, 1000U), XIAOTAI_ERR_INVALID_RESPONSE);
        }
        assert(s_dev.state == JD9165_FAULT);
        m.pwm_corrupt_mode = 0U;
        CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
        assert_zero_leaks();
    }
}

static void test_display_mirror_invert_and_power(void)
{
    reset_env();
    jd9165_config_t cfg = default_cfg();
    cfg.bgr = true;

    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);

    /* Blank display BEFORE frame_ready: frame_ready and set_backlight must keep backlight OFF */
    CHECK(jd9165_display(&s_dev, false, 1000U), XIAOTAI_OK);
    unsigned after_blank = m.count;
    CHECK(jd9165_display(&s_dev, false, 1000U), XIAOTAI_OK); /* Idempotent */
    assert(m.count == after_blank);

    CHECK(jd9165_frame_ready(&s_dev, 80U, 1000U), XIAOTAI_OK);
    CHECK(jd9165_set_backlight_percent(&s_dev, 55U, 1000U), XIAOTAI_OK);
    assert(!m.bl_ever_lit);

    /* Unblanking sends DISPON + 20ms and restores saved 55% brightness */
    m.allow_light_on = true;
    unsigned before_unblank = m.count;
    CHECK(jd9165_display(&s_dev, true, 1000U), XIAOTAI_OK);
    int dispon_i = find_dcs(before_unblank, 0x29U);
    assert(dispon_i >= 0);
    assert(m.last_pwm_ppm == 550000U);

    /* Mirror preserves BGR bit (0x08) and maps mirror_x -> SS (0x02), mirror_y -> GS (0x01) */
    unsigned before_mirror = m.count;
    CHECK(jd9165_set_mirror(&s_dev, true, false, 1000U), XIAOTAI_OK);
    int m1 = find_dcs(before_mirror, 0x36U);
    assert(m1 >= 0 && m.log[m1].data[0] == (JD9165_MADCTL_BGR | JD9165_MADCTL_SS));

    before_mirror = m.count;
    CHECK(jd9165_set_mirror(&s_dev, false, true, 1000U), XIAOTAI_OK);
    int m2 = find_dcs(before_mirror, 0x36U);
    assert(m2 >= 0 && m.log[m2].data[0] == (JD9165_MADCTL_BGR | JD9165_MADCTL_GS));

    before_mirror = m.count;
    CHECK(jd9165_set_mirror(&s_dev, false, false, 1000U), XIAOTAI_OK);
    int m3 = find_dcs(before_mirror, 0x36U);
    assert(m3 >= 0 && m.log[m3].data[0] == JD9165_MADCTL_BGR);

    before_mirror = m.count;
    CHECK(jd9165_set_mirror(&s_dev, true, true, 1000U), XIAOTAI_OK);
    int m4 = find_dcs(before_mirror, 0x36U);
    assert(m4 >= 0 && m.log[m4].data[0] == (JD9165_MADCTL_BGR | JD9165_MADCTL_SS | JD9165_MADCTL_GS));

    /* Inversion sends INVON (0x21) / INVOFF (0x20) */
    unsigned before_inv = m.count;
    CHECK(jd9165_invert(&s_dev, true, 1000U), XIAOTAI_OK);
    assert(find_dcs(before_inv, 0x21U) >= 0);

    before_inv = m.count;
    CHECK(jd9165_invert(&s_dev, false, 1000U), XIAOTAI_OK);
    assert(find_dcs(before_inv, 0x20U) >= 0);

    before_inv = m.count;
    CHECK(jd9165_invert(&s_dev, true, 1000U), XIAOTAI_OK);
    assert(find_dcs(before_inv, 0x21U) >= 0);

    /* Sleep (ACTIVE -> SLEEP): backlight OFF -> DISPOFF -> SLPIN + 120ms */
    m.allow_light_on = false;
    unsigned before_sleep = m.count;
    CHECK(jd9165_power(&s_dev, false, 1000U), XIAOTAI_OK);
    assert(s_dev.state == JD9165_SLEEP);
    int off_i = find_dcs(before_sleep, 0x28U);
    int slpin_i = find_dcs(before_sleep, 0x10U);
    assert(off_i >= 0 && slpin_i > off_i);
    assert(s_now_us - m.log[slpin_i].ts_us >= 120000LL);

    /* Idempotent sleep sends no extra events */
    unsigned after_sleep = m.count;
    CHECK(jd9165_power(&s_dev, false, 1000U), XIAOTAI_OK);
    assert(m.count == after_sleep);

    /* Runtime controls rejected while asleep, but logical_size still works */
    uint16_t lw = 0U, lh = 0U;
    CHECK(jd9165_logical_size(&s_dev, &lw, &lh), XIAOTAI_OK);
    assert(lw == 1024U && lh == 600U);
    CHECK(jd9165_display(&s_dev, true, 1000U), XIAOTAI_ERR_INVALID_STATE);
    CHECK(jd9165_set_mirror(&s_dev, false, false, 1000U), XIAOTAI_ERR_INVALID_STATE);
    CHECK(jd9165_invert(&s_dev, false, 1000U), XIAOTAI_ERR_INVALID_STATE);
    CHECK(jd9165_set_backlight_percent(&s_dev, 20U, 1000U), XIAOTAI_ERR_INVALID_STATE);

    /* Wake (SLEEP -> ACTIVE): Page 0 -> SLPOUT + 120ms -> restore COLMOD/MADCTL/INVON -> DISPON + 20ms -> BL 55% */
    m.allow_light_on = true;
    unsigned before_wake = m.count;
    CHECK(jd9165_power(&s_dev, true, 1000U), XIAOTAI_OK);
    assert(s_dev.state == JD9165_ACTIVE);
    int slpout_i = find_dcs(before_wake, 0x11U);
    int col_i = find_dcs((unsigned)slpout_i + 1U, 0x3AU);
    int mad_i = find_dcs((unsigned)col_i + 1U, 0x36U);
    int inv_i = find_dcs((unsigned)mad_i + 1U, 0x21U);
    int on_i = find_dcs((unsigned)inv_i + 1U, 0x29U);
    assert(slpout_i >= 0 && col_i > slpout_i && mad_i > col_i && inv_i > mad_i && on_i > inv_i);
    assert(m.log[col_i].ts_us - m.log[slpout_i].ts_us >= 120000LL);
    assert(m.log[mad_i].data[0] == (JD9165_MADCTL_BGR | JD9165_MADCTL_SS | JD9165_MADCTL_GS));
    assert(m.last_pwm_ppm == 550000U);

    /* Idempotent wake sends no extra events */
    unsigned after_wake = m.count;
    CHECK(jd9165_power(&s_dev, true, 1000U), XIAOTAI_OK);
    assert(m.count == after_wake);

    /* Sleep while blanked: skips DISPOFF on sleep and skips DISPON/backlight on wake */
    m.allow_light_on = false;
    CHECK(jd9165_display(&s_dev, false, 1000U), XIAOTAI_OK);
    before_sleep = m.count;
    CHECK(jd9165_power(&s_dev, false, 1000U), XIAOTAI_OK);
    assert(find_dcs(before_sleep, 0x28U) == -1);
    assert(find_dcs(before_sleep, 0x10U) >= 0);

    before_wake = m.count;
    CHECK(jd9165_power(&s_dev, true, 1000U), XIAOTAI_OK);
    assert(find_dcs(before_wake, 0x11U) >= 0);
    assert(find_dcs(before_wake, 0x29U) == -1);

    /* Closing from SLEEP skips redundant SLPIN */
    CHECK(jd9165_power(&s_dev, false, 1000U), XIAOTAI_OK);
    unsigned before_close = m.count;
    CHECK(jd9165_close(&s_dev, 1000U), XIAOTAI_OK);
    assert(find_dcs(before_close, 0x10U) == -1);
    assert_zero_leaks();

    /* Explicit MADCTL raw value matrix with BGR=false:
     * (true,false)->0x02, (false,true)->0x01, (true,true)->0x03, (false,false)->0x00 */
    reset_env();
    cfg = default_cfg();
    cfg.bgr = false;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    const struct {
        bool mx;
        bool my;
        uint8_t expect;
    } mirror_cases[4] = {
        {true, false, 0x02U},
        {false, true, 0x01U},
        {true, true, 0x03U},
        {false, false, 0x00U}
    };
    for (size_t i = 0U; i < 4U; ++i) {
        unsigned mark = m.count;
        CHECK(jd9165_set_mirror(&s_dev, mirror_cases[i].mx, mirror_cases[i].my, 1000U),
              XIAOTAI_OK);
        int idx = find_dcs(mark, 0x36U);
        assert(idx >= 0 && m.log[idx].b == 1U && m.log[idx].data[0] == mirror_cases[i].expect);
    }
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
    assert_zero_leaks();
}

static void test_timeout_contract(void)
{
    /* 1. open(..., 0) with HW reset: 0 blocking delays, XIAOTAI_ERR_TIMEOUT, 0 leaks */
    reset_env();
    jd9165_config_t cfg = default_cfg();
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 0U), XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0U && m.delay_total_ms == 0U);
    assert(s_dev.state == JD9165_CLOSED);
    assert_zero_leaks();

    /* 2. open(..., 0) without HW reset (SWRESET): 0 blocking delays, 0 leaks */
    reset_env();
    cfg = default_cfg();
    cfg.reset_pin = -1;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 0U), XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0U && m.delay_total_ms == 0U);
    assert(s_dev.state == JD9165_CLOSED);
    assert_zero_leaks();

    /* 3. Insufficient positive timeout (50 ms < 120 ms settle) */
    reset_env();
    cfg = default_cfg();
    cfg.reset_pin = -1;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 50U), XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0U && m.delay_total_ms == 0U);
    assert(s_dev.state == JD9165_CLOSED);
    assert_zero_leaks();

    /* 4. XIAOTAI_WAIT_FOREVER succeeds cleanly */
    reset_env();
    cfg = default_cfg();
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, XIAOTAI_WAIT_FOREVER), XIAOTAI_OK);
    assert(m.delay_total_ms >= 275U); /* 5 + 10 + 120 + 120 + 20 */

    /* 5. display(true, 0) fails without blocking due to 20ms DISPON settle */
    CHECK(jd9165_display(&s_dev, false, 0U), XIAOTAI_OK);
    m.delay_calls = 0U;
    CHECK(jd9165_display(&s_dev, true, 0U), XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0U && s_dev.state == JD9165_FAULT);
    CHECK(jd9165_close(&s_dev, 0U), XIAOTAI_OK);
    assert_zero_leaks();

    /* 6. power(false, 0) fails without blocking and latches FAULT */
    reset_env();
    cfg = default_cfg();
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    m.delay_calls = 0U;
    CHECK(jd9165_power(&s_dev, false, 0U), XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0U && s_dev.state == JD9165_FAULT);
    CHECK(jd9165_close(&s_dev, 0U), XIAOTAI_OK);
    assert_zero_leaks();

    /* 7. power(true, 0) from SLEEP fails without blocking */
    reset_env();
    cfg = default_cfg();
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    CHECK(jd9165_power(&s_dev, false, 2000U), XIAOTAI_OK);
    m.delay_calls = 0U;
    CHECK(jd9165_power(&s_dev, true, 0U), XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0U && s_dev.state == JD9165_FAULT);
    CHECK(jd9165_close(&s_dev, 0U), XIAOTAI_OK);
    assert_zero_leaks();

    /* 8. close(..., 0) while ACTIVE returns TIMEOUT with 0 delays AND releases all handles */
    reset_env();
    cfg = default_cfg();
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    m.delay_calls = 0U;
    CHECK(jd9165_close(&s_dev, 0U), XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0U && s_dev.state == JD9165_CLOSED);
    assert_zero_leaks();

    /* 9. open() short-circuits before opening reset_gpio / dsi once timeout budget expires */
    reset_env();
    cfg = default_cfg();
    m.advance_at_call = 1U; /* Exhaust budget during backlight open */
    m.advance_us = 60000LL;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 50U), XIAOTAI_ERR_TIMEOUT);
    assert(s_dev.state == JD9165_CLOSED);
    for (unsigned k = 0U; k < m.count; ++k) {
        assert(m.log[k].kind != EV_GPIO_OPEN && m.log[k].kind != EV_DSI_OPEN);
    }
    assert_zero_leaks();

    reset_env();
    cfg = default_cfg();
    m.advance_at_call = 2U; /* Exhaust budget during reset_gpio open */
    m.advance_us = 60000LL;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 50U), XIAOTAI_ERR_TIMEOUT);
    assert(s_dev.state == JD9165_CLOSED);
    for (unsigned k = 0U; k < m.count; ++k) {
        assert(m.log[k].kind != EV_DSI_OPEN);
    }
    assert_zero_leaks();
}

static void test_open_fault_injection_and_rollback(void)
{
    /* Sweep BOTH PWM 1.1 and PWM 1.0 fallback active-low open() paths */
    for (int v10 = 0; v10 <= 1; ++v10) {
        reset_env();
        m.pwm_v10_only = (v10 != 0);
        m.active_low = true;
        jd9165_config_t cfg = default_cfg();
        cfg.backlight_active_low = true;
        CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
        unsigned total_open_calls = m.calls;
        CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
        assert_zero_leaks();

        /* Inject failure at EVERY call site of open(): verify 0 leaks, no flash, clean reopen */
        for (unsigned step = 1U; step <= total_open_calls; ++step) {
            reset_env();
            m.pwm_v10_only = (v10 != 0);
            m.active_low = true;
            m.fail_at = step;
            m.fail_err = XIAOTAI_FAIL;
            CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_FAIL);
            assert(!m.bl_ever_lit);
            assert(s_dev.state == JD9165_CLOSED);
            assert_zero_leaks();

            /* Immediate reopen after rollback succeeds */
            m.fail_at = 0U;
            CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
            CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
            assert_zero_leaks();
        }
    }
}

static void test_runtime_fault_close_retry_and_reentry(void)
{
    /* 1. Reentry guard during open, frame_ready, mirror, invert, display, power, close */
    reset_env();
    jd9165_config_t cfg = default_cfg();
    m.check_reentry = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    m.allow_light_on = true;
    CHECK(jd9165_frame_ready(&s_dev, 50U, 1000U), XIAOTAI_OK);
    CHECK(jd9165_set_mirror(&s_dev, true, true, 1000U), XIAOTAI_OK);
    CHECK(jd9165_invert(&s_dev, true, 1000U), XIAOTAI_OK);
    m.allow_light_on = false;
    CHECK(jd9165_display(&s_dev, false, 1000U), XIAOTAI_OK);
    m.allow_light_on = true;
    CHECK(jd9165_display(&s_dev, true, 1000U), XIAOTAI_OK);
    m.allow_light_on = false;
    CHECK(jd9165_power(&s_dev, false, 1000U), XIAOTAI_OK);
    m.allow_light_on = true;
    CHECK(jd9165_power(&s_dev, true, 1000U), XIAOTAI_OK);
    m.allow_light_on = false;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
    assert_zero_leaks();

    /* 2. Runtime I/O error latches FAULT and forces backlight OFF (PWM handle stays owned until close) */
    reset_env();
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    m.allow_light_on = true;
    CHECK(jd9165_frame_ready(&s_dev, 70U, 1000U), XIAOTAI_OK);
    m.fail_at = m.calls + 1U;
    m.fail_err = XIAOTAI_ERR_TIMEOUT;
    m.allow_light_on = false;
    CHECK(jd9165_set_mirror(&s_dev, true, false, 1000U), XIAOTAI_ERR_TIMEOUT);
    assert(s_dev.state == JD9165_FAULT);
    assert(m.pwm_live == 1 && m.last_pwm_ppm == 0U && m.bl_pin_level == 0);

    /* All runtime calls rejected while FAULT */
    uint16_t lw = 3U, lh = 4U;
    CHECK(jd9165_logical_size(&s_dev, &lw, &lh), XIAOTAI_ERR_INVALID_STATE);
    assert(lw == 3U && lh == 4U);
    CHECK(jd9165_invert(&s_dev, true, 1000U), XIAOTAI_ERR_INVALID_STATE);
    CHECK(jd9165_power(&s_dev, false, 1000U), XIAOTAI_ERR_INVALID_STATE);

    /* 3. Close retry when dsi->close() initially returns BUSY (scanout active) */
    m.fail_at = 0U;
    m.dsi_close_err = XIAOTAI_ERR_BUSY;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_ERR_BUSY);
    assert(s_dev.state == JD9165_FAULT && m.dsi_live == 1 && m.rst_live == 0 && m.pwm_live == 0);

    /* Cannot reopen until retained DSI handle is closed */
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_ERR_INVALID_STATE);

    m.dsi_close_err = XIAOTAI_OK;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
    assert(s_dev.state == JD9165_CLOSED);
    assert_zero_leaks();

    /* 4a. PWM 1.1 close retry obeys pwm.h closing contract: NEVER calls pwm_ops->set() on retry */
    reset_env();
    m.active_low = true;
    cfg = default_cfg();
    cfg.backlight_active_low = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    m.allow_light_on = true;
    CHECK(jd9165_frame_ready(&s_dev, 50U, 1000U), XIAOTAI_OK);
    m.allow_light_on = false;
    m.pwm_close_err = XIAOTAI_ERR_BUSY;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_ERR_BUSY);
    assert(s_dev.state == JD9165_FAULT && m.pwm_live == 1 && m.pwm_closing && m.dsi_live == 0);

    unsigned set_calls_before_retry = m.pwm_set_calls;
    m.pwm_close_err = XIAOTAI_OK;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
    assert(m.pwm_set_calls == set_calls_before_retry);
    assert(s_dev.state == JD9165_CLOSED && m.bl_pin_level == 1 && m.last_close_at_level == 1U);
    assert_zero_leaks();

    /* 4b. PWM 1.0 fallback close retry also obeys closing contract without calling set() */
    reset_env();
    m.pwm_v10_only = true;
    m.active_low = false;
    cfg = default_cfg();
    cfg.backlight_active_low = false;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    m.allow_light_on = true;
    CHECK(jd9165_frame_ready(&s_dev, 50U, 1000U), XIAOTAI_OK);
    m.allow_light_on = false;
    m.pwm_close_err = XIAOTAI_ERR_BUSY;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_ERR_BUSY);
    assert(s_dev.state == JD9165_FAULT && m.pwm_live == 1 && m.pwm_closing && m.dsi_live == 0);

    set_calls_before_retry = m.pwm_set_calls;
    m.pwm_close_err = XIAOTAI_OK;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
    assert(m.pwm_set_calls == set_calls_before_retry);
    assert(s_dev.state == JD9165_CLOSED && m.bl_pin_level == 0);
    assert_zero_leaks();

    /* 4c. pwm_ops->set() failure during close() reports shutdown_err AND still converges to CLOSED */
    reset_env();
    m.active_low = true;
    cfg = default_cfg();
    cfg.backlight_active_low = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    m.allow_light_on = true;
    CHECK(jd9165_frame_ready(&s_dev, 60U, 1000U), XIAOTAI_OK);
    m.allow_light_on = false;
    m.pwm_set_err = XIAOTAI_FAIL;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_FAIL);
    assert(s_dev.state == JD9165_CLOSED && m.bl_pin_level == 1);
    assert_zero_leaks();
    /* Reopen immediately succeeds because 0 handles remain and struct was cleared */
    m.pwm_set_err = XIAOTAI_OK;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
    assert_zero_leaks();

    /* 5. PWM 1.0 active-low ensure_pwm_mode failure restores GPIO-HIGH (OFF) and latches FAULT */
    reset_env();
    m.pwm_v10_only = true;
    m.active_low = true;
    cfg = default_cfg();
    cfg.backlight_active_low = true;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
    assert(m.bl_gpio_live == 1 && m.pwm_live == 0 && m.bl_pin_level == 1);
    /* Call 1 in frame_ready is bl_gpio->close, call 2 is pwm->open (fail it) */
    m.fail_at = m.calls + 2U;
    m.fail_err = XIAOTAI_ERR_BUSY;
    m.allow_light_on = false;
    CHECK(jd9165_frame_ready(&s_dev, 50U, 1000U), XIAOTAI_ERR_BUSY);
    assert(s_dev.state == JD9165_FAULT && !m.bl_ever_lit);
    assert(m.bl_gpio_live == 1 && m.pwm_live == 0 && m.bl_pin_level == 1);
    m.fail_at = 0U;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
    assert(s_dev.state == JD9165_CLOSED);
    assert_zero_leaks();

    /* 6. Open failure with stuck dsi->close retains handle in FAULT until close retry */
    reset_env();
    cfg = default_cfg();
    m.fail_at = 4U; /* Call 1: open_config, 2: reset_gpio open, 3: dsi_open, 4: reset write */
    m.fail_err = XIAOTAI_FAIL;
    m.dsi_close_err = XIAOTAI_ERR_BUSY;
    CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_FAIL);
    assert(s_dev.state == JD9165_FAULT && m.dsi_live == 1 && m.rst_live == 0 && m.pwm_live == 0);
    m.fail_at = 0U;
    m.dsi_close_err = XIAOTAI_OK;
    CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
    assert(s_dev.state == JD9165_CLOSED);
    assert_zero_leaks();
}

static void test_100_cycle_stress(void)
{
    jd9165_config_t cfg = default_cfg();
    for (unsigned cycle = 0U; cycle < 100U; ++cycle) {
        reset_env();
        cfg.lanes = (uint8_t)(2U + (cycle % 3U));
        cfg.rotation = (uint16_t)((cycle % 4U) * 90U);
        cfg.backlight_active_low = (cycle % 2U == 1U);
        m.active_low = cfg.backlight_active_low;
        m.pwm_v10_only = (!cfg.backlight_active_low && (cycle % 4U == 2U));

        CHECK(jd9165_driver.open(&s_dev, mock_query, &cfg, 2000U), XIAOTAI_OK);
        m.allow_light_on = true;
        CHECK(jd9165_frame_ready(&s_dev, (uint8_t)(10U + (cycle % 90U)), 1000U), XIAOTAI_OK);
        CHECK(jd9165_set_mirror(&s_dev, (cycle & 1U) != 0U, (cycle & 2U) != 0U, 1000U), XIAOTAI_OK);
        CHECK(jd9165_invert(&s_dev, (cycle & 4U) != 0U, 1000U), XIAOTAI_OK);
        m.allow_light_on = false;
        CHECK(jd9165_power(&s_dev, false, 1000U), XIAOTAI_OK);
        m.allow_light_on = true;
        CHECK(jd9165_power(&s_dev, true, 1000U), XIAOTAI_OK);
        m.allow_light_on = false;
        CHECK(jd9165_close(&s_dev, 2000U), XIAOTAI_OK);
        assert(s_dev.state == JD9165_CLOSED);
        assert_zero_leaks();
    }
}

int main(void)
{
    test_validation_and_caps();
    test_default_init_lanes_reset_and_geometry();
    test_swreset_custom_init_and_no_gpio_pwm();
    test_backlight_modes_and_first_frame_gate();
    test_display_mirror_invert_and_power();
    test_timeout_contract();
    test_open_fault_injection_and_rollback();
    test_runtime_fault_close_retry_and_reentry();
    test_100_cycle_stress();
    puts("hal_jd9165: ok");
    return 0;
}
