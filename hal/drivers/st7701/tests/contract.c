// SPDX-License-Identifier: MIT
/* Pure C11 L6 contract tests for hal/drivers/st7701/st7701.c:
 * hardware reset & vendor DCS init sequence, SLPOUT >=120 ms, DISPON,
 * 480x800 + 0/90/180/270 deg logical geometry, first-frame backlight gate,
 * active-low & active-high PWM/GPIO polarity without flash/rollback-on/close
 * low-glitch, error propagation on close, off->on recovery, sleep/wake,
 * reentry BUSY, fault rollback at every stage, and 0 bare heap allocations. */
#include "../st7701.h"
#include "xiaotai/port/os.h"
#include "xiaotai_mem_host.h"
#include <string.h>
#undef NDEBUG
#include <assert.h>
#include <stdio.h>

typedef enum {
    EV_GPIO_OPEN = 1,
    EV_GPIO_WRITE,
    EV_GPIO_CLOSE,
    EV_PWM_OPEN,
    EV_PWM_SET,
    EV_PWM_CLOSE,
    EV_DSI_OPEN,
    EV_DSI_DCS,
    EV_DSI_CLOSE,
} ev_kind_t;

typedef struct {
    ev_kind_t kind;
    uint32_t a, b;
    int64_t ts_us;
} ev_t;

static st7701_t s_dev;
static int s_dsi_tok, s_rst_tok, s_bl_gpio_tok, s_pwm_tok;
static int64_t s_now_us;
static struct {
    ev_t log[128];
    unsigned count;
    unsigned calls;
    unsigned fail_at;
    unsigned delay_calls;
    uint32_t delay_total_ms;
    int dsi_live, rst_live, bl_gpio_live, pwm_live;
    /* Simulated physical electrical level on backlight pin 26:
     * -1 = reset/hi-z, 0 = driven LOW, 1 = driven HIGH, 2 = active PWM. */
    int bl_pin_level;
    /* Simulated physical electrical level on reset pin 27:
     * -1 = reset/hi-z, 0 = driven LOW, 1 = driven HIGH. */
    int rst_pin_level;
    int rst_level_at_close;
    unsigned rst_low_count;
    unsigned dcs_count;
    uint32_t last_bl_write_ms;
    uint32_t last_rst_write_ms;
    uint32_t last_pwm_ppm;
    bool bl_ever_lit;
    bool allow_light_on;
    bool active_low;
    bool check_reentry;
    bool strict_gpio_timeout;
    uint32_t dsi_limit;
    uint32_t pwm_limit;
    uint32_t dsi_open_stall_ms;
    uint32_t rst_low_stall_ms;
    bool hide_dsi, hide_gpio, hide_pwm;
    xiaotai_err_t pwm_set_err;
    xiaotai_err_t pwm_close_err;
    xiaotai_err_t dsi_close_err;
    unsigned rst_write_high_fail_count;
    bool pwm_set_corrupt_actual;
    unsigned pwm_close_calls;
} m;

int64_t xiaotai_time_us(void) { return s_now_us; }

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

static int record(ev_kind_t kind, uint32_t a, uint32_t b)
{
    if (m.count < 128) m.log[m.count++] = (ev_t){kind, a, b, xiaotai_time_us()};
    if (m.check_reentry) {
        assert(st7701_close(&s_dev, 0) == XIAOTAI_ERR_BUSY);
        assert(st7701_set_backlight_percent(&s_dev, 50, 0) == XIAOTAI_ERR_BUSY);
        assert(st7701_power(&s_dev, false, 0) == XIAOTAI_ERR_BUSY);
    }
    return ++m.calls == m.fail_at ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static xiaotai_err_t mock_dsi_open(uint32_t ep, xiaotai_dsi_t **out)
{
    int e = record(EV_DSI_OPEN, ep, 0);
    if (e) return e;
    if (m.dsi_open_stall_ms) s_now_us += 1000LL * (int64_t)m.dsi_open_stall_ms;
    ++m.dsi_live;
    *out = (xiaotai_dsi_t *)&s_dsi_tok;
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_dsi_write(xiaotai_dsi_t *bus, uint8_t cmd, const uint8_t *params,
                                    uint32_t bytes, uint32_t timeout_ms)
{
    (void)params; (void)timeout_ms;
    assert(bus == (xiaotai_dsi_t *)&s_dsi_tok && m.dsi_live == 1);
    assert(bytes == 0 || params != NULL);
    ++m.dcs_count;
    return record(EV_DSI_DCS, cmd, bytes);
}

static xiaotai_err_t mock_dsi_close(xiaotai_dsi_t *bus)
{
    assert(bus == (xiaotai_dsi_t *)&s_dsi_tok && m.dsi_live > 0);
    int e = record(EV_DSI_CLOSE, 0, 0);
    if (m.dsi_close_err != XIAOTAI_OK) return m.dsi_close_err;
    if (!e) --m.dsi_live;
    return e;
}

static xiaotai_err_t mock_gpio_open(uint32_t pin, uint32_t dir, uint32_t initial,
                                    uint32_t timeout_ms, xiaotai_gpio_t **out)
{
    assert(dir == XIAOTAI_GPIO_OUTPUT);
    if (m.strict_gpio_timeout && timeout_ms == 0u) return XIAOTAI_ERR_TIMEOUT;
    int e = record(EV_GPIO_OPEN, pin, initial);
    if (e) return e;
    if (pin == 27u) {
        m.rst_pin_level = initial ? 1 : 0;
        ++m.rst_live;
        *out = (xiaotai_gpio_t *)&s_rst_tok;
    } else {
        assert(m.pwm_live == 0); /* pin cannot be owned by PWM and GPIO simultaneously */
        check_backlight_level(initial ? 1 : 0);
        ++m.bl_gpio_live;
        *out = (xiaotai_gpio_t *)&s_bl_gpio_tok;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_gpio_write(xiaotai_gpio_t *p, uint32_t level, uint32_t timeout_ms)
{
    uint32_t id = p == (xiaotai_gpio_t *)&s_rst_tok ? 27u : 26u;
    if (m.strict_gpio_timeout && timeout_ms == 0u) return XIAOTAI_ERR_TIMEOUT;
    if (id == 26u) {
        m.last_bl_write_ms = timeout_ms;
        check_backlight_level(level ? 1 : 0);
    } else {
        m.last_rst_write_ms = timeout_ms;
        if (level && m.rst_write_high_fail_count) {
            --m.rst_write_high_fail_count;
            (void)record(EV_GPIO_WRITE, id, level);
            return XIAOTAI_FAIL;
        }
        m.rst_pin_level = level ? 1 : 0;
        if (!level) {
            ++m.rst_low_count;
            if (m.rst_low_stall_ms) s_now_us += 1000LL * (int64_t)m.rst_low_stall_ms;
        }
    }
    return record(EV_GPIO_WRITE, id, level);
}

static xiaotai_err_t mock_gpio_read(xiaotai_gpio_t *p, uint32_t *lvl, uint32_t ms)
{
    (void)p; (void)lvl; (void)ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t mock_gpio_close(xiaotai_gpio_t *p)
{
    uint32_t id = p == (xiaotai_gpio_t *)&s_rst_tok ? 27u : 26u;
    int e = record(EV_GPIO_CLOSE, id, 0);
    if (!e) {
        if (id == 27u) {
            m.rst_level_at_close = m.rst_pin_level;
            --m.rst_live;
            m.rst_pin_level = -1;
        } else {
            --m.bl_gpio_live;
            m.bl_pin_level = -1; /* models gpio_reset_pin */
        }
    }
    return e;
}

static xiaotai_err_t mock_pwm_open(uint32_t pin, xiaotai_pwm_t **out)
{
    int e = record(EV_PWM_OPEN, pin, 0);
    if (e) return e;
    assert(m.bl_gpio_live == 0); /* pin must be released from GPIO before PWM open */
    /* Mirror port/common/bus.c:439: pwm->open() drives the pin LOW (0). */
    m.last_pwm_ppm = 0u;
    check_backlight_level(0);
    ++m.pwm_live;
    *out = (xiaotai_pwm_t *)&s_pwm_tok;
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_pwm_set(xiaotai_pwm_t *p, uint32_t hz, uint32_t ppm,
                                  uint32_t *ahz, uint32_t *appm)
{
    assert(p == (xiaotai_pwm_t *)&s_pwm_tok && m.pwm_live == 1);
    int e = record(EV_PWM_SET, hz, ppm);
    if (m.pwm_set_err != XIAOTAI_OK) return m.pwm_set_err;
    if (e) return e;
    m.last_pwm_ppm = ppm;
    int lvl = (ppm == 0u) ? 0 : (ppm == 1000000u ? 1 : 2);
    check_backlight_level(lvl);
    *ahz = hz;
    *appm = m.pwm_set_corrupt_actual ? (ppm ^ 1u) : ppm;
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_pwm_close(xiaotai_pwm_t *p)
{
    assert(p == (xiaotai_pwm_t *)&s_pwm_tok && m.pwm_live > 0);
    int e = record(EV_PWM_CLOSE, 0, 0);
    if (m.pwm_close_err != XIAOTAI_OK) return m.pwm_close_err;
    if (!e) {
        --m.pwm_live;
        ++m.pwm_close_calls;
        /* Mirror docs/framework/chip-interface.md:105 & port/esp-idf/pins_idf.c
         * bus_wave_stop(): closing PWM always drives the pin LOW (0). */
        m.bl_pin_level = 0;
    }
    return e;
}

static const xiaotai_chip_cap_t *mock_query(uint32_t id)
{
    static const xiaotai_dsi_ops_t dsi_ops = {mock_dsi_open, mock_dsi_write, mock_dsi_close};
    static const xiaotai_gpio_ops_t gpio_ops = {
        .open = mock_gpio_open, .read = mock_gpio_read, .write = mock_gpio_write, .close = mock_gpio_close,
    };
    static const xiaotai_pwm_ops_t pwm_ops = {mock_pwm_open, mock_pwm_set, mock_pwm_close};
    static xiaotai_chip_cap_t dsi_cap, gpio_cap, pwm_cap;
    dsi_cap = (xiaotai_chip_cap_t){sizeof(dsi_cap), XIAOTAI_CHIP_DSI, 1, 0, 0, 0, m.dsi_limit, sizeof(dsi_ops), &dsi_ops};
    gpio_cap = (xiaotai_chip_cap_t){sizeof(gpio_cap), XIAOTAI_CHIP_GPIO, 1, 0, 0, 0, 64, sizeof(gpio_ops), &gpio_ops};
    pwm_cap = (xiaotai_chip_cap_t){sizeof(pwm_cap), XIAOTAI_CHIP_PWM, 1, 0, 0, 0, m.pwm_limit, sizeof(pwm_ops), &pwm_ops};
    if (id == XIAOTAI_CHIP_DSI && !m.hide_dsi) return &dsi_cap;
    if (id == XIAOTAI_CHIP_GPIO && !m.hide_gpio) return &gpio_cap;
    if (id == XIAOTAI_CHIP_PWM && !m.hide_pwm) return &pwm_cap;
    return NULL;
}

static void reset_mock(bool active_low)
{
    memset(&m, 0, sizeof(m));
    m.bl_pin_level = -1;
    m.rst_pin_level = -1;
    m.rst_level_at_close = -1;
    m.active_low = active_low;
    m.dsi_limit = 64;
    m.pwm_limit = 40000;
    m.check_reentry = true;
}

static st7701_config_t waveshare_cfg(void)
{
    return (st7701_config_t){
        .endpoint = 0, .native_width = 480, .native_height = 800, .rotation = 270,
        .reset_pin = 27, .backlight_pin = 26, .backlight_hz = 5000, .backlight_active_low = true,
    };
}

static void test_validation_and_caps(void)
{
    reset_mock(true);
    assert(strcmp(st7701_driver.model, "ST7701") == 0);
    st7701_config_t cfg = waveshare_cfg();

    assert(st7701_driver.open(NULL, mock_query, &cfg, 1000) == XIAOTAI_ERR_INVALID_ARG);
    assert(st7701_driver.open(&s_dev, NULL, &cfg, 1000) == XIAOTAI_ERR_INVALID_ARG);
    assert(st7701_driver.open(&s_dev, mock_query, NULL, 1000) == XIAOTAI_ERR_INVALID_ARG);

    cfg.rotation = 45;
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 1000) == XIAOTAI_ERR_INVALID_ARG);
    cfg.rotation = 270;

    cfg.native_width = 0;
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 1000) == XIAOTAI_ERR_INVALID_ARG);
    cfg.native_width = 480;

    cfg.backlight_pin = cfg.reset_pin;
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 1000) == XIAOTAI_ERR_INVALID_ARG);
    cfg.backlight_pin = 26;

    /* Missing caps */
    m.hide_dsi = true;
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 1000) == XIAOTAI_ERR_NOT_SUPPORTED);
    m.hide_dsi = false;
    m.dsi_limit = 15; /* vendor init has 16-byte commands */
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 1000) == XIAOTAI_ERR_NOT_SUPPORTED);
    m.dsi_limit = 64;
    m.hide_gpio = true;
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 1000) == XIAOTAI_ERR_NOT_SUPPORTED);
    m.hide_gpio = false;
    m.hide_pwm = true;
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 1000) == XIAOTAI_ERR_NOT_SUPPORTED);
    m.hide_pwm = false;
    m.pwm_limit = 1000; /* below requested 5000 Hz */
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 1000) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(m.count == 0);
}

static void test_active_low_timing_gate_and_sleep(void)
{
    xiaotai_mem_host_clear();
    reset_mock(true);
    st7701_config_t cfg = waveshare_cfg();

    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    /* Zero heap allocation guarantee */
    assert(xiaotai_mem_host_allocations() == 0);
    /* Active-low PWM starts in GPIO-HIGH (OFF) so pwm->open() NEVER flashes LOW */
    assert(m.dsi_live == 1 && m.rst_live == 1 && m.pwm_live == 0 && m.bl_gpio_live == 1);
    assert(m.bl_pin_level == 1 && !m.bl_ever_lit);

    /* Logical dimensions: 480x800 rotated 270 deg -> 800x480 */
    uint16_t lw = 0, lh = 0;
    assert(st7701_logical_size(&s_dev, &lw, &lh) == XIAOTAI_OK && lw == 800 && lh == 480);

    /* Verify exact hardware init invariants:
     * 1. Active-low backlight pin opened HIGH (OFF) before DSI/RST wake
     * 2. RST low >=10 ms, RST high >=120 ms before DCS
     * 3. 0x11 SLPOUT followed by >=120 ms before 0x29 DISPON
     */
    int idx_bl_off = -1, idx_rst_low = -1, idx_rst_high = -1, idx_first_dcs = -1;
    int idx_slpout = -1, idx_dispon = -1;
    for (unsigned i = 0; i < m.count; ++i) {
        if (m.log[i].kind == EV_GPIO_OPEN && m.log[i].a == 26u && m.log[i].b == 1u && idx_bl_off < 0)
            idx_bl_off = (int)i;
        if (m.log[i].kind == EV_GPIO_WRITE && m.log[i].a == 27u && m.log[i].b == 0u && idx_rst_low < 0)
            idx_rst_low = (int)i;
        if (m.log[i].kind == EV_GPIO_WRITE && m.log[i].a == 27u && m.log[i].b == 1u &&
            idx_rst_low >= 0 && idx_rst_high < 0)
            idx_rst_high = (int)i;
        if (m.log[i].kind == EV_DSI_DCS) {
            if (idx_first_dcs < 0) idx_first_dcs = (int)i;
            if (m.log[i].a == 0x11u) idx_slpout = (int)i;
            if (m.log[i].a == 0x29u) idx_dispon = (int)i;
        }
    }
    assert(idx_bl_off >= 0 && idx_rst_low > idx_bl_off && idx_rst_high > idx_rst_low);
    assert(idx_first_dcs > idx_rst_high && idx_slpout > idx_first_dcs && idx_dispon > idx_slpout);
    assert(m.log[idx_rst_high].ts_us - m.log[idx_rst_low].ts_us >= 10000);
    assert(m.log[idx_first_dcs].ts_us - m.log[idx_rst_high].ts_us >= 120000);
    assert(m.log[idx_dispon].ts_us - m.log[idx_slpout].ts_us >= 120000);

    /* Second open rejected with INVALID_STATE */
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 1000) == XIAOTAI_ERR_INVALID_STATE);

    /* First-frame gate: backlight > 0% MUST be rejected before frame_ready();
     * 0% stays allowed and keeps pin HIGH (OFF) without opening PWM. */
    assert(st7701_set_backlight_percent(&s_dev, 50, 100) == XIAOTAI_ERR_INVALID_STATE);
    assert(st7701_set_backlight_percent(&s_dev, 0, 100) == XIAOTAI_OK);
    assert(m.pwm_live == 0 && m.bl_gpio_live == 1 && m.bl_pin_level == 1 && !m.bl_ever_lit);

    /* Backlight boundaries and active-low PWM transition + off->on recovery */
    assert(st7701_set_backlight_percent(&s_dev, 101, 100) == XIAOTAI_ERR_INVALID_ARG);
    m.allow_light_on = true;
    m.count = 0;
    assert(st7701_frame_ready(&s_dev, 80, 100) == XIAOTAI_OK);
    assert(m.bl_gpio_live == 0 && m.pwm_live == 1);
    assert(m.count == 3 && m.log[0].kind == EV_GPIO_CLOSE && m.log[1].kind == EV_PWM_OPEN &&
           m.log[2].kind == EV_PWM_SET && m.log[2].b == 200000u); /* active_low: 80% -> 200000 ppm */

    /* Runtime OFF on active-low MUST stay at 100% duty (idle HIGH) via
     * pwm->set() and NEVER call pwm->close() / bus_wave_stop(). */
    m.allow_light_on = false;
    m.bl_ever_lit = false;
    m.count = 0;
    assert(st7701_set_backlight_percent(&s_dev, 0, 100) == XIAOTAI_OK);
    assert(m.count == 1 && m.log[0].kind == EV_PWM_SET && m.log[0].b == 1000000u);
    assert(m.pwm_live == 1 && m.pwm_close_calls == 0 && m.bl_pin_level == 1 && !m.bl_ever_lit);

    m.allow_light_on = true;
    assert(st7701_set_backlight_percent(&s_dev, 100, 100) == XIAOTAI_OK);
    assert(m.count == 2 && m.log[1].kind == EV_PWM_SET && m.log[1].b == 0u && m.bl_pin_level == 0);

    /* Sleep turns active-low backlight off at 100% duty without calling pwm->close()
     * -> 0x28 DISPOFF -> 0x10 SLPIN (>=120 ms). */
    m.allow_light_on = false;
    m.bl_ever_lit = false;
    m.count = 0;
    assert(st7701_power(&s_dev, false, 1000) == XIAOTAI_OK);
    assert(m.count == 3 && m.log[0].kind == EV_PWM_SET && m.log[0].b == 1000000u && m.bl_pin_level == 1);
    assert(m.pwm_live == 1 && m.pwm_close_calls == 0 && !m.bl_ever_lit);
    assert(m.log[1].kind == EV_DSI_DCS && m.log[1].a == 0x28u);
    assert(m.log[2].kind == EV_DSI_DCS && m.log[2].a == 0x10u);
    assert(xiaotai_time_us() - m.log[2].ts_us >= 120000);

    m.allow_light_on = true;
    m.count = 0;
    assert(st7701_power(&s_dev, true, 1000) == XIAOTAI_OK);
    assert(m.count == 3 && m.log[0].kind == EV_DSI_DCS && m.log[0].a == 0x11u);
    assert(m.log[1].kind == EV_DSI_DCS && m.log[1].a == 0x29u);
    assert(m.log[1].ts_us - m.log[0].ts_us >= 120000);
    assert(m.log[2].kind == EV_PWM_SET && m.log[2].b == 0u);

    /* Final close parks active-low PWM at 1,000,000 ppm (idle HIGH) BEFORE
     * releasing the PWM handle cleanly, with zero leaked handles. */
    m.allow_light_on = false;
    m.count = 0;
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);
    assert(m.pwm_close_calls == 1);
    int idx_park = -1, idx_pwm_close = -1;
    for (unsigned i = 0; i < m.count; ++i) {
        if (m.log[i].kind == EV_PWM_SET && m.log[i].b == 1000000u) idx_park = (int)i;
        if (m.log[i].kind == EV_PWM_CLOSE) idx_pwm_close = (int)i;
    }
    assert(idx_park >= 0 && idx_pwm_close > idx_park);
    assert(xiaotai_mem_host_allocations() == 0);
}

static void test_close_error_propagation(void)
{
    /* 1. pwm_ops->set error during close MUST propagate (never swallowed). */
    reset_mock(true);
    st7701_config_t cfg = waveshare_cfg();
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    m.allow_light_on = true;
    assert(st7701_frame_ready(&s_dev, 60, 100) == XIAOTAI_OK);
    m.pwm_set_err = XIAOTAI_FAIL;
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_FAIL);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0);
    m.pwm_set_err = XIAOTAI_OK;
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);

    /* 2. Mismatched actual duty on park-OFF during close propagates INVALID_RESPONSE. */
    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    m.allow_light_on = true;
    assert(st7701_frame_ready(&s_dev, 60, 100) == XIAOTAI_OK);
    m.pwm_set_corrupt_actual = true;
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0);

    /* 3. pwm_ops->close error propagates and retains bl_pwm for clean retry. */
    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    m.allow_light_on = true;
    assert(st7701_frame_ready(&s_dev, 60, 100) == XIAOTAI_OK);
    m.pwm_close_err = XIAOTAI_FAIL;
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_FAIL);
    assert(m.pwm_live == 1);
    m.pwm_close_err = XIAOTAI_OK;
    m.allow_light_on = false;
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);
    assert(m.pwm_live == 0 && m.pwm_close_calls == 1);
}

static void test_active_high_pwm_and_rollback(void)
{
    reset_mock(false);
    st7701_config_t cfg = waveshare_cfg();
    cfg.backlight_active_low = false;
    cfg.rotation = 90;

    /* Rollback on active-high PWM leaves pin LOW (OFF) with zero leaks */
    for (unsigned step = 1; step <= 8; ++step) {
        reset_mock(false);
        m.fail_at = step;
        m.check_reentry = false;
        assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_FAIL);
        assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);
        assert(!m.bl_ever_lit);
    }

    /* Active-high PWM: open stops PWM LOW (bus_wave_stop), frame_ready opens PWM,
     * runtime OFF calls pwm->close() (bus_wave_stop), wake/on re-opens PWM. */
    reset_mock(false);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    assert(m.pwm_live == 0 && m.pwm_close_calls == 1 && m.bl_gpio_live == 0 && m.bl_pin_level == 0 && !m.bl_ever_lit);
    assert(st7701_set_backlight_percent(&s_dev, 40, 100) == XIAOTAI_ERR_INVALID_STATE);
    assert(st7701_set_backlight_percent(&s_dev, 0, 100) == XIAOTAI_OK && m.bl_pin_level == 0);

    m.allow_light_on = true;
    m.count = 0;
    assert(st7701_frame_ready(&s_dev, 75, 100) == XIAOTAI_OK);
    assert(m.pwm_live == 1 && m.count == 2 && m.log[0].kind == EV_PWM_OPEN &&
           m.log[1].kind == EV_PWM_SET && m.log[1].b == 750000u);

    /* Active-high runtime OFF stops PWM via pwm->close() (bus_wave_stop) */
    assert(st7701_set_backlight_percent(&s_dev, 0, 100) == XIAOTAI_OK);
    assert(m.pwm_live == 0 && m.pwm_close_calls == 2 && m.bl_pin_level == 0);
    /* Turning back ON re-opens PWM cleanly */
    assert(st7701_set_backlight_percent(&s_dev, 100, 100) == XIAOTAI_OK);
    assert(m.pwm_live == 1 && m.bl_pin_level == 1);
    /* Active-high sleep stops PWM via pwm->close(); wake re-opens & restores */
    assert(st7701_power(&s_dev, false, 1000) == XIAOTAI_OK);
    assert(m.pwm_live == 0 && m.pwm_close_calls == 3 && m.bl_pin_level == 0);
    assert(st7701_power(&s_dev, true, 1000) == XIAOTAI_OK);
    assert(m.pwm_live == 1 && m.bl_pin_level == 1);

    m.allow_light_on = false;
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.pwm_close_calls == 4 && m.bl_pin_level == 0);
}

static void test_fault_rollback_every_step(void)
{
    st7701_config_t cfg = waveshare_cfg();
    /* Inject failure at every step of active-low open(): GPIO open, RST open,
     * DSI open, RST low/high, mid-DCS, SLPOUT, DISPON — verify 0 leaked handles
     * and backlight pin is NEVER driven LOW (ever_lit == false, pin_level != 0). */
    for (unsigned step = 1; step <= 12; ++step) {
        reset_mock(true);
        m.fail_at = step;
        m.check_reentry = false;
        assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_FAIL);
        assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);
        assert(!m.bl_ever_lit && m.bl_pin_level != 0);
    }

    /* Active-high GPIO backlight (backlight_hz == 0) + rotation 0 -> 480x800 */
    reset_mock(false);
    cfg.rotation = 0;
    cfg.backlight_hz = 0;
    cfg.backlight_active_low = false;
    cfg.reset_pin = -1;
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    uint16_t lw = 0, lh = 0;
    assert(st7701_logical_size(&s_dev, &lw, &lh) == XIAOTAI_OK && lw == 480 && lh == 800);
    assert(m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 1 && m.dsi_live == 1);
    assert(m.bl_pin_level == 0 && !m.bl_ever_lit);
    assert(st7701_set_backlight_percent(&s_dev, 50, 100) == XIAOTAI_ERR_INVALID_STATE);
    m.allow_light_on = true;
    assert(st7701_frame_ready(&s_dev, 50, 100) == XIAOTAI_OK && m.bl_pin_level == 1);
    assert(st7701_set_backlight_percent(&s_dev, 0, 100) == XIAOTAI_OK && m.bl_pin_level == 0);
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);
    assert(m.bl_gpio_live == 0 && m.dsi_live == 0);
}

static void test_timeout_contract(void)
{
    st7701_config_t cfg = waveshare_cfg();

    /* 1. timeout_ms == 0 on open() (with reset pin): 0 blocking, immediate
     *    TIMEOUT, zero leaked handles, active-low backlight never lit. */
    xiaotai_mem_host_clear();
    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0 && m.delay_total_ms == 0);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);
    assert(!m.bl_ever_lit && m.bl_pin_level != 0);
    assert(xiaotai_mem_host_allocations() == 0);

    /* 2. timeout_ms == 0 on open() (without reset pin -> hits SLPOUT 120 ms wait):
     *    0 blocking, immediate TIMEOUT, zero leaked handles. */
    reset_mock(true);
    st7701_config_t no_rst = cfg;
    no_rst.reset_pin = -1;
    assert(st7701_driver.open(&s_dev, mock_query, &no_rst, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0 && m.delay_total_ms == 0);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);
    assert(!m.bl_ever_lit && m.bl_pin_level != 0);

    /* 3. timeout_ms == 0 on power(false) (sleep): 0 blocking, immediate TIMEOUT,
     *    backlight safely OFF, fault latched, subsequent close() releases handles. */
    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    m.allow_light_on = true;
    assert(st7701_frame_ready(&s_dev, 80, 100) == XIAOTAI_OK);
    m.allow_light_on = false;
    m.bl_ever_lit = false;
    m.delay_calls = 0;
    m.delay_total_ms = 0;
    assert(st7701_power(&s_dev, false, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0 && m.delay_total_ms == 0);
    assert(m.bl_pin_level == 1 && !m.bl_ever_lit);
    assert(st7701_power(&s_dev, false, 1000) == XIAOTAI_ERR_INVALID_STATE);
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);

    /* 4. timeout_ms == 0 on power(true) (wake): 0 blocking, immediate TIMEOUT,
     *    fault latched, subsequent close() releases handles cleanly. */
    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    assert(st7701_power(&s_dev, false, 1000) == XIAOTAI_OK);
    m.delay_calls = 0;
    m.delay_total_ms = 0;
    assert(st7701_power(&s_dev, true, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0 && m.delay_total_ms == 0);
    assert(st7701_power(&s_dev, true, 1000) == XIAOTAI_ERR_INVALID_STATE);
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);

    /* 5. timeout_ms == 0 on close() while awake & lit: 0 blocking, returns
     *    TIMEOUT while STILL parking active-low PWM and releasing all handles. */
    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    m.allow_light_on = true;
    assert(st7701_frame_ready(&s_dev, 60, 100) == XIAOTAI_OK);
    m.allow_light_on = false;
    m.bl_ever_lit = false;
    m.count = 0;
    m.delay_calls = 0;
    m.delay_total_ms = 0;
    assert(st7701_close(&s_dev, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0 && m.delay_total_ms == 0);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);
    assert(m.pwm_close_calls == 1 && !m.bl_ever_lit);
    int idx_park = -1, idx_pwm_close = -1;
    for (unsigned i = 0; i < m.count; ++i) {
        if (m.log[i].kind == EV_PWM_SET && m.log[i].b == 1000000u) idx_park = (int)i;
        if (m.log[i].kind == EV_PWM_CLOSE) idx_pwm_close = (int)i;
    }
    assert(idx_park >= 0 && idx_pwm_close > idx_park);
    assert(st7701_close(&s_dev, 0) == XIAOTAI_OK);
    assert(m.delay_calls == 0 && m.delay_total_ms == 0);

    /* 6. XIAOTAI_WAIT_FOREVER (UINT32_MAX) continues to block full waits and
     *    succeed across open / power(false) / power(true) / close. */
    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, XIAOTAI_WAIT_FOREVER) == XIAOTAI_OK);
    assert(m.delay_total_ms == 250u);
    m.allow_light_on = true;
    assert(st7701_frame_ready(&s_dev, 70, XIAOTAI_WAIT_FOREVER) == XIAOTAI_OK);
    m.allow_light_on = false;
    m.delay_total_ms = 0;
    assert(st7701_power(&s_dev, false, XIAOTAI_WAIT_FOREVER) == XIAOTAI_OK);
    assert(m.delay_total_ms == 120u);
    m.allow_light_on = true;
    m.delay_total_ms = 0;
    assert(st7701_power(&s_dev, true, XIAOTAI_WAIT_FOREVER) == XIAOTAI_OK);
    assert(m.delay_total_ms == 120u);
    m.allow_light_on = false;
    m.delay_total_ms = 0;
    assert(st7701_close(&s_dev, XIAOTAI_WAIT_FOREVER) == XIAOTAI_OK);
    assert(m.delay_total_ms == 120u);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);

    /* 7. Insufficient finite timeout (< required 120 ms wait) fails without blocking. */
    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    m.delay_calls = 0;
    m.delay_total_ms = 0;
    assert(st7701_power(&s_dev, false, 50) == XIAOTAI_ERR_TIMEOUT);
    assert(m.delay_calls == 0 && m.delay_total_ms == 0);
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);
}

static void test_rollback_and_reset_guards(void)
{
    st7701_config_t gpio_cfg = waveshare_cfg();
    gpio_cfg.backlight_hz = 0;
    gpio_cfg.backlight_active_low = false;

    /* 1. All 4 backlight-off rollback paths must pass a bounded non-zero timeout
     *    so expander GPIO ports do not return TIMEOUT and leave backlight ON. */
    /* 1a. open() rollback */
    reset_mock(false);
    m.strict_gpio_timeout = true;
    m.fail_at = 3; /* fail dsi_open after bl_gpio & reset_gpio opened */
    m.check_reentry = false;
    assert(st7701_driver.open(&s_dev, mock_query, &gpio_cfg, 2000) == XIAOTAI_FAIL);
    assert(m.last_bl_write_ms > 0u && m.dsi_live == 0 && m.rst_live == 0 && m.bl_gpio_live == 0);

    /* 1b. frame_ready() failure rollback */
    reset_mock(false);
    m.strict_gpio_timeout = true;
    assert(st7701_driver.open(&s_dev, mock_query, &gpio_cfg, 2000) == XIAOTAI_OK);
    m.allow_light_on = true;
    m.last_bl_write_ms = 0u;
    m.fail_at = m.calls + 1; /* write(bl, 1) drives pin ON then returns FAIL */
    assert(st7701_frame_ready(&s_dev, 80, 100) == XIAOTAI_FAIL);
    m.fail_at = 0;
    assert(m.bl_pin_level == 0 && m.last_bl_write_ms > 0u);
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);

    /* 1c. set_backlight_percent() failure rollback */
    reset_mock(false);
    m.strict_gpio_timeout = true;
    assert(st7701_driver.open(&s_dev, mock_query, &gpio_cfg, 2000) == XIAOTAI_OK);
    m.allow_light_on = true;
    assert(st7701_frame_ready(&s_dev, 50, 100) == XIAOTAI_OK && m.bl_pin_level == 1);
    m.last_bl_write_ms = 0u;
    m.fail_at = m.calls + 1;
    assert(st7701_set_backlight_percent(&s_dev, 90, 100) == XIAOTAI_FAIL);
    m.fail_at = 0;
    assert(m.bl_pin_level == 0 && m.last_bl_write_ms > 0u);
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);

    /* 1d. power(false, 0) failure rollback on strict expander GPIO */
    reset_mock(false);
    m.strict_gpio_timeout = true;
    assert(st7701_driver.open(&s_dev, mock_query, &gpio_cfg, 2000) == XIAOTAI_OK);
    m.allow_light_on = true;
    assert(st7701_frame_ready(&s_dev, 80, 100) == XIAOTAI_OK && m.bl_pin_level == 1);
    m.last_bl_write_ms = 0u;
    m.dcs_count = 0u;
    assert(st7701_power(&s_dev, false, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(m.bl_pin_level == 0 && m.last_bl_write_ms > 0u && m.dcs_count == 0u);
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);

    /* 2. hw_reset() precheck + mid-reset abort releasing RESX HIGH before close. */
    st7701_config_t cfg = waveshare_cfg();
    /* 2a. open(..., 0) and open(..., 50) never pull RESX low or emit DCS. */
    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(m.rst_low_count == 0u && m.rst_pin_level != 0 && m.dcs_count == 0u);
    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 50) == XIAOTAI_ERR_TIMEOUT);
    assert(m.rst_low_count == 0u && m.rst_pin_level != 0 && m.dcs_count == 0u);

    /* 2b. Budget depleted during dsi_open before hw_reset() -> RESX never pulled low. */
    reset_mock(true);
    m.dsi_open_stall_ms = 200u;
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 300) == XIAOTAI_ERR_TIMEOUT);
    assert(m.rst_low_count == 0u && m.rst_level_at_close == 1 && m.dcs_count == 0u);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.bl_gpio_live == 0);

    /* 2c. Budget depleted while RESX is LOW -> hw_reset() releases RESX HIGH with
     *     bounded non-zero budget before closing reset_gpio. */
    reset_mock(true);
    m.strict_gpio_timeout = true;
    m.rst_low_stall_ms = 1995u;
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_ERR_TIMEOUT);
    assert(m.rst_low_count == 1u && m.rst_level_at_close == 1 && m.last_rst_write_ms > 0u);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.bl_gpio_live == 0);

    /* 2d. Transient write(RESX, 1) failure both in hw_reset() and its immediate
     *     cleanup -> release_handles() still drives RESX HIGH before close. */
    reset_mock(true);
    m.strict_gpio_timeout = true;
    m.rst_write_high_fail_count = 2u;
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_FAIL);
    assert(m.rst_low_count == 1u && m.rst_level_at_close == 1 && m.last_rst_write_ms > 0u);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.bl_gpio_live == 0);

    /* 3. st7701_close(0) and st7701_power(false/true, 0) must NOT emit doomed
     *    DISPOFF/SLPIN/SLPOUT when the mandatory 120 ms wait cannot fit. */
    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    m.allow_light_on = true;
    assert(st7701_frame_ready(&s_dev, 60, 100) == XIAOTAI_OK);
    m.allow_light_on = false;
    m.dcs_count = 0u;
    m.delay_calls = 0u;
    assert(st7701_close(&s_dev, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(m.dcs_count == 0u && m.delay_calls == 0u);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);

    reset_mock(true);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    assert(st7701_power(&s_dev, false, 1000) == XIAOTAI_OK);
    m.dcs_count = 0u;
    m.delay_calls = 0u;
    assert(st7701_power(&s_dev, true, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(m.dcs_count == 0u && m.delay_calls == 0u);
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);

    /* 4. st7701_open() rollback release_handles() failure must latch fault=true,
     *    refusing power(true)/frame_ready/open while permitting close() retry. */
    reset_mock(true);
    m.fail_at = 7; /* fail during DCS init after handles acquired */
    m.dsi_close_err = XIAOTAI_FAIL;
    m.check_reentry = false;
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_FAIL);
    m.fail_at = 0;
    assert(m.dsi_live == 1 && m.rst_live == 0 && m.bl_gpio_live == 0);
    assert(st7701_power(&s_dev, true, 1000) == XIAOTAI_ERR_INVALID_STATE);
    assert(st7701_power(&s_dev, false, 1000) == XIAOTAI_ERR_INVALID_STATE);
    assert(st7701_frame_ready(&s_dev, 50, 100) == XIAOTAI_ERR_INVALID_STATE);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_ERR_INVALID_STATE);
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_FAIL && m.dsi_live == 1);
    m.dsi_close_err = XIAOTAI_OK;
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK && m.dsi_live == 0);
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK && m.dsi_live == 0);
}

int main(void)
{
    test_validation_and_caps();
    test_active_low_timing_gate_and_sleep();
    test_close_error_propagation();
    test_active_high_pwm_and_rollback();
    test_fault_rollback_every_step();
    test_timeout_contract();
    test_rollback_and_reset_guards();
    puts("hal_st7701: ok");
    return 0;
}
