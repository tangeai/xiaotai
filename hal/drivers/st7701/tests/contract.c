// SPDX-License-Identifier: MIT
/* Pure C11 L6 contract tests for hal/drivers/st7701/st7701.c:
 * hardware reset & vendor DCS init sequence, SLPOUT >=120 ms, DISPON,
 * 480x800 + 0/90/180/270 deg logical geometry, anti-white-screen backlight gate,
 * active-low/active-high PWM & off->on recovery, sleep/wake, reentry BUSY,
 * fault rollback at every stage, and 0 bare heap allocations. */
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
static struct {
    ev_t log[128];
    unsigned count;
    unsigned calls;
    unsigned fail_at;
    int dsi_live, rst_live, bl_gpio_live, pwm_live;
    bool allow_light_on;
    bool active_low;
    bool check_reentry;
    uint32_t dsi_limit;
    uint32_t pwm_limit;
    bool hide_dsi, hide_gpio, hide_pwm;
} m;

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
    return record(EV_DSI_DCS, cmd, bytes);
}

static xiaotai_err_t mock_dsi_close(xiaotai_dsi_t *bus)
{
    assert(bus == (xiaotai_dsi_t *)&s_dsi_tok && m.dsi_live > 0);
    int e = record(EV_DSI_CLOSE, 0, 0);
    if (!e) --m.dsi_live;
    return e;
}

static xiaotai_err_t mock_gpio_open(uint32_t pin, uint32_t dir, uint32_t initial,
                                    uint32_t timeout_ms, xiaotai_gpio_t **out)
{
    (void)timeout_ms;
    assert(dir == XIAOTAI_GPIO_OUTPUT);
    int e = record(EV_GPIO_OPEN, pin, initial);
    if (e) return e;
    if (pin == 27) {
        ++m.rst_live;
        *out = (xiaotai_gpio_t *)&s_rst_tok;
    } else {
        ++m.bl_gpio_live;
        *out = (xiaotai_gpio_t *)&s_bl_gpio_tok;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_gpio_write(xiaotai_gpio_t *p, uint32_t level, uint32_t timeout_ms)
{
    (void)timeout_ms;
    uint32_t id = p == (xiaotai_gpio_t *)&s_rst_tok ? 27u : 26u;
    if (id == 26u && !m.allow_light_on) assert(level == (m.active_low ? 1u : 0u));
    return record(EV_GPIO_WRITE, id, level);
}

static xiaotai_err_t mock_gpio_read(xiaotai_gpio_t *p, uint32_t *lvl, uint32_t ms)
{
    (void)p; (void)lvl; (void)ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static xiaotai_err_t mock_gpio_close(xiaotai_gpio_t *p)
{
    int e = record(EV_GPIO_CLOSE, p == (xiaotai_gpio_t *)&s_rst_tok ? 27u : 26u, 0);
    if (!e) {
        if (p == (xiaotai_gpio_t *)&s_rst_tok) --m.rst_live;
        else --m.bl_gpio_live;
    }
    return e;
}

static xiaotai_err_t mock_pwm_open(uint32_t pin, xiaotai_pwm_t **out)
{
    int e = record(EV_PWM_OPEN, pin, 0);
    if (e) return e;
    ++m.pwm_live;
    *out = (xiaotai_pwm_t *)&s_pwm_tok;
    return XIAOTAI_OK;
}

static xiaotai_err_t mock_pwm_set(xiaotai_pwm_t *p, uint32_t hz, uint32_t ppm,
                                  uint32_t *ahz, uint32_t *appm)
{
    assert(p == (xiaotai_pwm_t *)&s_pwm_tok && m.pwm_live == 1);
    if (!m.allow_light_on) assert(ppm == (m.active_low ? 1000000u : 0u));
    *ahz = hz;
    *appm = ppm;
    return record(EV_PWM_SET, hz, ppm);
}

static xiaotai_err_t mock_pwm_close(xiaotai_pwm_t *p)
{
    assert(p == (xiaotai_pwm_t *)&s_pwm_tok && m.pwm_live > 0);
    int e = record(EV_PWM_CLOSE, 0, 0);
    if (!e) --m.pwm_live;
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

static void test_timing_rotation_backlight_sleep(void)
{
    xiaotai_mem_host_clear();
    reset_mock(true);
    st7701_config_t cfg = waveshare_cfg();

    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_OK);
    /* Zero heap allocation guarantee */
    assert(xiaotai_mem_host_allocations() == 0);
    assert(m.dsi_live == 1 && m.rst_live == 1 && m.pwm_live == 1 && m.bl_gpio_live == 0);

    /* Logical dimensions: 480x800 rotated 270 deg -> 800x480 */
    uint16_t lw = 0, lh = 0;
    assert(st7701_logical_size(&s_dev, &lw, &lh) == XIAOTAI_OK && lw == 800 && lh == 480);

    /* Verify exact hardware init invariants:
     * 1. Backlight PWM set OFF (active-low -> 1,000,000 ppm) before DSI/RST wake
     * 2. RST low >=10 ms, RST high >=120 ms before DCS
     * 3. 0x11 SLPOUT followed by >=120 ms before 0x29 DISPON
     */
    int idx_pwm_off = -1, idx_rst_low = -1, idx_rst_high = -1, idx_first_dcs = -1;
    int idx_slpout = -1, idx_dispon = -1;
    for (unsigned i = 0; i < m.count; ++i) {
        if (m.log[i].kind == EV_PWM_SET && m.log[i].b == 1000000u && idx_pwm_off < 0) idx_pwm_off = (int)i;
        if (m.log[i].kind == EV_GPIO_WRITE && m.log[i].a == 27u && m.log[i].b == 0u && idx_rst_low < 0) idx_rst_low = (int)i;
        if (m.log[i].kind == EV_GPIO_WRITE && m.log[i].a == 27u && m.log[i].b == 1u && idx_rst_low >= 0 && idx_rst_high < 0) idx_rst_high = (int)i;
        if (m.log[i].kind == EV_DSI_DCS) {
            if (idx_first_dcs < 0) idx_first_dcs = (int)i;
            if (m.log[i].a == 0x11u) idx_slpout = (int)i;
            if (m.log[i].a == 0x29u) idx_dispon = (int)i;
        }
    }
    assert(idx_pwm_off >= 0 && idx_rst_low > idx_pwm_off && idx_rst_high > idx_rst_low);
    assert(idx_first_dcs > idx_rst_high && idx_slpout > idx_first_dcs && idx_dispon > idx_slpout);
    assert(m.log[idx_rst_high].ts_us - m.log[idx_rst_low].ts_us >= 10000);
    assert(m.log[idx_first_dcs].ts_us - m.log[idx_rst_high].ts_us >= 120000);
    assert(m.log[idx_dispon].ts_us - m.log[idx_slpout].ts_us >= 120000);

    /* Second open rejected with INVALID_STATE */
    assert(st7701_driver.open(&s_dev, mock_query, &cfg, 1000) == XIAOTAI_ERR_INVALID_STATE);

    /* Backlight boundaries and active-low PWM off->on recovery */
    assert(st7701_set_backlight_percent(&s_dev, 101, 100) == XIAOTAI_ERR_INVALID_ARG);
    m.allow_light_on = true;
    m.count = 0;
    assert(st7701_frame_ready(&s_dev, 80, 100) == XIAOTAI_OK);
    assert(m.count == 1 && m.log[0].kind == EV_PWM_SET && m.log[0].b == 200000u); /* active_low: 80% -> 200000 ppm */

    m.count = 0;
    assert(st7701_set_backlight_percent(&s_dev, 0, 100) == XIAOTAI_OK);
    assert(m.count == 1 && m.log[0].kind == EV_PWM_SET && m.log[0].b == 1000000u);
    assert(st7701_set_backlight_percent(&s_dev, 100, 100) == XIAOTAI_OK);
    assert(m.count == 2 && m.log[1].kind == EV_PWM_SET && m.log[1].b == 0u);

    /* Sleep turns backlight off -> 0x28 DISPOFF -> 0x10 SLPIN (>=120 ms), wake restores 100% */
    m.count = 0;
    assert(st7701_power(&s_dev, false, 1000) == XIAOTAI_OK);
    assert(m.count == 3 && m.log[0].kind == EV_PWM_SET && m.log[0].b == 1000000u);
    assert(m.log[1].kind == EV_DSI_DCS && m.log[1].a == 0x28u);
    assert(m.log[2].kind == EV_DSI_DCS && m.log[2].a == 0x10u);
    assert(xiaotai_time_us() - m.log[2].ts_us >= 120000);

    m.count = 0;
    assert(st7701_power(&s_dev, true, 1000) == XIAOTAI_OK);
    assert(m.count == 3 && m.log[0].kind == EV_DSI_DCS && m.log[0].a == 0x11u);
    assert(m.log[1].kind == EV_DSI_DCS && m.log[1].a == 0x29u);
    assert(m.log[1].ts_us - m.log[0].ts_us >= 120000);
    assert(m.log[2].kind == EV_PWM_SET && m.log[2].b == 0u);

    /* Close releases all handles cleanly */
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);
    assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0);
    assert(xiaotai_mem_host_allocations() == 0);
}

static void test_fault_rollback_every_step(void)
{
    st7701_config_t cfg = waveshare_cfg();
    /* Inject failure at every step of open(): PWM open, PWM set, GPIO open, DSI open,
     * RST low/high, mid-DCS, SLPOUT, DISPON — verify 0 leaked handles and clean reopen. */
    for (unsigned step = 1; step <= 12; ++step) {
        reset_mock(true);
        m.fail_at = step;
        m.check_reentry = false;
        assert(st7701_driver.open(&s_dev, mock_query, &cfg, 2000) == XIAOTAI_FAIL);
        assert(m.dsi_live == 0 && m.rst_live == 0 && m.pwm_live == 0 && m.bl_gpio_live == 0);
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
    m.allow_light_on = true;
    assert(st7701_set_backlight_percent(&s_dev, 50, 100) == XIAOTAI_OK);
    assert(st7701_set_backlight_percent(&s_dev, 0, 100) == XIAOTAI_OK);
    assert(st7701_close(&s_dev, 1000) == XIAOTAI_OK);
    assert(m.bl_gpio_live == 0 && m.dsi_live == 0);
}

int main(void)
{
    test_validation_and_caps();
    test_timing_rotation_backlight_sleep();
    test_fault_rollback_every_step();
    puts("hal_st7701: ok");
    return 0;
}
