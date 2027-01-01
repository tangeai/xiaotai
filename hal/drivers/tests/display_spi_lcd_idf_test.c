// SPDX-License-Identifier: MIT
/* Host regression tests for hal/adapters/spi_lcd.c:
 * - active-low and active-high PWM polarity and logical duty in ppm;
 * - close/rollback close_at idle level without double inversion;
 * - direct fixed-level GPIO backlight mode (backlight_hz == 0);
 * - external CS hook ordering for cs_pin < 0 (including Mode 2 clock warmup)
 *   and rollback deselection before close;
 * - native CS (cs_pin >= 0) never invoking the external CS hook. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/pwm.h"
#include "output_query.h"
#include "xiaotai/drivers/display_st7796.h"
#include "xiaotai/hal.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/drivers/display_ili9342c.h"
#include "xiaotai/drivers/display_st7789.h"
#include "i2c_bus_esp.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "display_dma_idf.h"

enum {
    EV_GPIO_CFG = 1,
    EV_GPIO_SET,
    EV_PWM_SET,
    EV_SPI_INIT,
    EV_SPI_FREE,
    EV_IO_NEW,
    EV_IO_DEL,
    EV_PANEL_NEW,
    EV_PANEL_DEL,
    EV_PANEL_RESET,
    EV_EXT_CS_ON,
    EV_EXT_CS_OFF,
    EV_PANEL_INIT,
    EV_PANEL_DISP_ON,
    EV_LIGHT_OFF,
    EV_LIGHT_ON,
    EV_CMD,
    EV_WAIT,
};

static struct {
    int events[64];
    size_t count;
    int gpio_pin;
    uint32_t gpio_level;
    unsigned gpio_configs;
    unsigned pwm_opens, pwm_closes;
    bool fail_set, fail_close;
    xiaotai_pwm_config_t route;
    uint32_t last_duty;
    uint32_t last_stop_idle;
    int ext_cs_calls;
    bool ext_cs_selected;
    bool fail_panel_init;
    unsigned panel_resets, fail_reset_at;
    bool fail_ext_cs;
    bool fail_touch, fail_remove, fail_io_del, fail_reset_high;
    uint8_t touch_frame[7];
    unsigned adds, reads, removes, warnings;
    bool fail_light;
    bool fail_dma;
    int fail_cmd;
    uint8_t commands[20];
    size_t sent;
    unsigned waits, draws, reset_waits;
    int last_y;
    const void *last_pixels;
    void *strip;
} s_hw;

bool xiaotai_log_enabled(uint8_t level, const char *tag)
{
    assert(tag);
    if (level <= XIAOTAI_LOG_LEVEL_WARN) ++s_hw.warnings;
    return true;
}

static void record(int ev)
{
    assert(s_hw.count < sizeof(s_hw.events) / sizeof(s_hw.events[0]));
    s_hw.events[s_hw.count++] = ev;
}

static int find_event(int ev)
{
    for (size_t i = 0; i < s_hw.count; ++i) {
        if (s_hw.events[i] == ev) return (int)i;
    }
    return -1;
}

static void reset_hw(void)
{
    assert(!dma.pending);
    memset(&dma, 0, sizeof(dma));
    memset(&s_hw, 0, sizeof(s_hw));
    s_hw.gpio_pin = -1;
}

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (kind == XIAOTAI_MEM_DMA && s_hw.fail_dma) return NULL;
    void *block = calloc(count, size);
    if (kind == XIAOTAI_MEM_DMA) {
        assert(!s_hw.strip && count * size <= 4096);
        s_hw.strip = block;
    }
    return block;
}

void xiaotai_mem_free(void *ptr)
{
    assert(!ptr || ptr != dma.pending);
    if (ptr == s_hw.strip) s_hw.strip = NULL;
    free(ptr);
}
uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *bus) { (void)bus; return 100000u; }

static int pin_open(uint32_t pin, uint32_t dir, uint32_t initial, uint32_t ms, xiaotai_gpio_t **out)
{
    assert(dir == XIAOTAI_GPIO_OUTPUT && ms && (pin == 42 || pin == 29));
    ++s_hw.gpio_configs;
    s_hw.gpio_pin = (int)pin;
    s_hw.gpio_level = initial;
    *out = (xiaotai_gpio_t *)&s_hw;
    record(EV_GPIO_CFG);
    return 0;
}

static int pin_write(xiaotai_gpio_t *p, uint32_t level, uint32_t ms)
{
    assert(p == (xiaotai_gpio_t *)&s_hw && ms);
    s_hw.gpio_level = level;
    record(EV_GPIO_SET);
    return s_hw.gpio_pin == 29 && level && s_hw.fail_reset_high ? XIAOTAI_FAIL : 0;
}

static int pin_close(xiaotai_gpio_t *p)
{
    assert(p == (xiaotai_gpio_t *)&s_hw);
    return 0;
}

static int pwm_open(uint32_t pin, const xiaotai_pwm_config_t *cfg, xiaotai_pwm_t **out)
{
    assert((pin == 42 || pin == 28) && cfg->explicit_route && cfg->resolution_bits == 10);
    ++s_hw.pwm_opens;
    s_hw.route = *cfg;
    if (s_hw.fail_light) return XIAOTAI_ERR_TIMEOUT;
    *out = (xiaotai_pwm_t *)&s_hw;
    return 0;
}

static int pwm_set(xiaotai_pwm_t *p, uint32_t hz, uint32_t duty, uint32_t *freq, uint32_t *ppm)
{
    assert(p == (xiaotai_pwm_t *)&s_hw && hz == 5000);
    record(EV_PWM_SET);
    if (s_hw.fail_set) return XIAOTAI_ERR_TIMEOUT;
    *freq = hz;
    *ppm = s_hw.last_duty = duty;
    return 0;
}

static int pwm_close_at(xiaotai_pwm_t *p, uint32_t idle)
{
    assert(p == (xiaotai_pwm_t *)&s_hw);
    ++s_hw.pwm_closes;
    s_hw.last_stop_idle = idle;
    return s_hw.fail_close ? XIAOTAI_FAIL : 0;
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_gpio_ops_t pins = {.open = pin_open, .write = pin_write, .close = pin_close};
    static const xiaotai_chip_cap_t gpio = {
        .struct_size = sizeof(gpio), .id = XIAOTAI_CHIP_GPIO, .major = 1,
        .ops_size = sizeof(pins), .ops = &pins,
    };
    static const xiaotai_pwm_config_ops_t pwm = {
        .open_config = pwm_open, .base.set = pwm_set, .close_at = pwm_close_at,
    };
    static const xiaotai_chip_cap_t cap = {
        .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_PWM, .major = 1, .minor = 1,
        .features = XIAOTAI_PWM_CONFIG, .limit = 100000, .ops_size = sizeof(pwm), .ops = &pwm,
    };
    return id == XIAOTAI_CHIP_PWM ? &cap : id == XIAOTAI_CHIP_GPIO ? &gpio : panel_query(id);
}

const xiaotai_chip_query_t xiaotai_output_query = query;

static int lcd_open(const xiaotai_spi_panel_config_t *c, xiaotai_spi_panel_t **p, uint32_t *align)
{
    record(EV_SPI_INIT);
    record(EV_IO_NEW);
    record(EV_PANEL_NEW);
    assert(c->dc == 39 && c->sclk == 41 && c->data[0] == 40 && c->data[1] == UINT32_MAX);
    return fake_open(c, p, align);
}

static int lcd_close(xiaotai_spi_panel_t *p, uint32_t ms)
{
    assert(p && ms && !dma.pending && !s_hw.ext_cs_selected);
    record(EV_PANEL_DEL);
    record(EV_IO_DEL);
    if (s_hw.fail_io_del) return XIAOTAI_FAIL;
    record(EV_SPI_FREE);
    return 0;
}

void xiaotai_delay_ms(uint32_t ms)
{
    if (ms == 10 || ms == 200) {
        assert(ms == (s_hw.reset_waits ? 200u : 10u));
        ++s_hw.reset_waits;
        return;
    }
    assert(ms == 120);
    ++s_hw.waits;
    record(EV_WAIT);
}

static int lcd_control(xiaotai_spi_panel_t *p, uint32_t op, uint32_t value, uint32_t ms)
{
    assert(p && ms);
    if (op == XIAOTAI_SPI_PANEL_RESET) {
        assert(!value);
        record(EV_PANEL_RESET);
        if (++s_hw.panel_resets == s_hw.fail_reset_at) return XIAOTAI_FAIL;
    } else {
        assert(op == XIAOTAI_SPI_PANEL_DISPLAY && value == 1);
        record(EV_PANEL_DISP_ON);
    }
    return 0;
}

static int lcd_init(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_cmd_t *cmds, uint32_t n, uint32_t ms)
{
    assert(p && ms);
    if (dma.config.profile != XIAOTAI_SPI_PANEL_DCS) {
        assert(!cmds && !n);
        record(EV_PANEL_INIT);
        return s_hw.fail_panel_init ? XIAOTAI_FAIL : 0;
    }
    assert(n == 12 && (dma.config.flags & XIAOTAI_SPI_PANEL_BGR));
    for (unsigned i = 0; i < n; ++i) {
        const uint8_t cmd = cmds[i].command, bytes = cmds[i].bytes;
        const uint8_t *data = cmds[i].params;
        s_hw.commands[s_hw.sent++] = cmd;
        record(EV_CMD);
        if (cmd == 0xb0) assert(bytes == 1 && *data == 0xe0);
        if (cmd == 0xc8) assert(bytes == 3 && memcmp(data, "\xff\x93\x42", 3) == 0);
        if (cmd == 0x3a) assert(bytes == 1 && *data == 0x55);
        if (cmd == 0x11 || cmd == 0x38) assert(!bytes);
        if (cmd == s_hw.fail_cmd) return XIAOTAI_ERR_TIMEOUT;
        assert(cmds[i].delay_ms == (cmd == 0x11 ? 120 : 0));
        if (cmds[i].delay_ms) xiaotai_delay_ms(cmds[i].delay_ms);
    }
    return 0;
}

static int lcd_submit(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_rect_t *r, const uint8_t *color,
                      uint32_t bytes, xiaotai_spi_panel_done_t done, void *ctx)
{
    ++s_hw.draws;
    s_hw.last_y = r->y;
    s_hw.last_pixels = color;
    return fake_submit(p, r, color, bytes, done, ctx);
}

xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz, void **out_dev)
{
    assert(bus && address == 0x38 && hz == 100000);
    *out_dev = (void *)(uintptr_t)0x4001u;
    ++s_hw.adds;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *bus, void *dev)
{
    (void)bus;
    ++s_hw.removes;
    assert((uintptr_t)dev == 0x4001u && s_hw.removes <= s_hw.adds);
    return s_hw.fail_remove ? XIAOTAI_FAIL : XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms)
{
    (void)bus;
    assert((uintptr_t)dev == 0x4001u && tx_size == 1 && timeout_ms > 0);
    ++s_hw.reads;
    if (s_hw.fail_touch && tx[0] == 0xa8) return XIAOTAI_ERR_TIMEOUT;
    if (tx[0] == 0x02) {
        assert(rx_size == sizeof(s_hw.touch_frame));
        memcpy(rx, s_hw.touch_frame, rx_size);
    } else {
        memset(rx, 0x11, rx_size);
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected);
xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected)
{
    ++s_hw.ext_cs_calls;
    record(selected ? EV_EXT_CS_ON : EV_EXT_CS_OFF);
    if (selected && s_hw.fail_ext_cs) return XIAOTAI_FAIL;
    s_hw.ext_cs_selected = selected;
    return XIAOTAI_OK;
}

static xiaotai_display_spi_lcd_config_t base_config(void)
{
    return (xiaotai_display_spi_lcd_config_t){
        .spi_host = 2,
        .sclk_pin = 41,
        .mosi_pin = 40,
        .cs_pin = -1,
        .dc_pin = 39,
        .reset_pin = -1,
        .hz = 80000000u,
        .spi_mode = 2,
        .native_width = 240,
        .native_height = 320,
        .invert = true,
        .swap_xy = true,
        .mirror_x = true,
        .transfer_pixels = 320u * 10u,
        .backlight_pin = 42,
        .backlight_active_low = true,
        .backlight_hz = 0,
    };
}

static void test_active_low_gpio_and_ext_cs_sequence(void)
{
    reset_hw();
    xiaotai_display_spi_lcd_config_t cfg = base_config();
    cfg.reset_pin = 18;
    const xiaotai_display_t *disp = NULL;
    int rc = xiaotai_display_st7789_create(&cfg, &disp);
    assert(rc == XIAOTAI_OK);
    assert((disp->desc.flags & XIAOTAI_DISPLAY_DIMMABLE) == 0u);

    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_OK);
    assert(!s_hw.pwm_opens);
    assert(s_hw.gpio_configs == 1 && s_hw.gpio_pin == 42 && s_hw.gpio_level == 1u);
    assert(s_hw.ext_cs_calls == 1 && s_hw.ext_cs_selected);

    /* Strict hardware ordering: backlight off before SPI/panel; external CS after panel_reset and before panel_init. */
    const int i_gpio = find_event(EV_GPIO_CFG);
    const int i_spi = find_event(EV_SPI_INIT);
    const int i_io = find_event(EV_IO_NEW);
    const int i_panel = find_event(EV_PANEL_NEW);
    const int i_reset = find_event(EV_PANEL_RESET);
    const int i_cs = find_event(EV_EXT_CS_ON);
    const int i_init = find_event(EV_PANEL_INIT);
    const int i_on = find_event(EV_PANEL_DISP_ON);
    assert(i_gpio >= 0 && i_gpio < i_spi);
    assert(i_spi < i_io && i_io < i_panel && i_panel < i_reset);
    assert(i_reset < i_cs && i_cs < i_init && i_init < i_on);
    assert(s_hw.panel_resets == 1 && !s_hw.waits);

    /* Active-low GPIO42: percent > 0 drives solid LOW (0), percent == 0 drives solid HIGH (1). */
    rc = disp->set_backlight(disp->self, 100u);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.gpio_pin == 42 && s_hw.gpio_level == 0u);
    rc = disp->set_backlight(disp->self, 1u);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.gpio_level == 0u);
    rc = disp->set_backlight(disp->self, 0u);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.gpio_level == 1u);
    rc = disp->set_backlight(disp->self, 101u);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    free(disp->self);
}

static void test_st7789_external_cs_without_reset_pin(void)
{
    reset_hw();
    xiaotai_display_spi_lcd_config_t cfg = base_config();
    assert(cfg.cs_pin < 0 && cfg.reset_pin == -1 && cfg.spi_mode == 2);
    const xiaotai_display_t *disp = NULL;
    int rc = xiaotai_display_st7789_create(&cfg, &disp);
    assert(rc == XIAOTAI_OK);
    s_hw.fail_reset_at = 1;
    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_FAIL);
    assert(!s_hw.ext_cs_calls && find_event(EV_PANEL_INIT) < 0 && find_event(EV_SPI_FREE) >= 0);

    reset_hw();
    s_hw.fail_reset_at = 2;
    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_FAIL);
    assert(!s_hw.waits && find_event(EV_PANEL_INIT) < 0);
    assert(find_event(EV_EXT_CS_OFF) > find_event(EV_EXT_CS_ON) && !s_hw.ext_cs_selected);
    assert(find_event(EV_SPI_FREE) > find_event(EV_EXT_CS_OFF));

    reset_hw();
    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_OK);
    const int sequence[] = {EV_PANEL_NEW, EV_PANEL_RESET, EV_EXT_CS_ON, EV_PANEL_RESET,
                            EV_WAIT, EV_PANEL_INIT, EV_PANEL_DISP_ON};
    const int start = find_event(EV_PANEL_NEW);
    assert(start >= 0 && s_hw.count >= (size_t)start + sizeof(sequence) / sizeof(sequence[0]));
    assert(memcmp(s_hw.events + start, sequence, sizeof(sequence)) == 0);
    assert(s_hw.panel_resets == 2 && s_hw.waits == 1 && s_hw.ext_cs_calls == 1);
    free(disp->self);

    reset_hw();
    cfg.spi_mode = 0;
    rc = xiaotai_display_st7789_create(&cfg, &disp);
    assert(rc == XIAOTAI_OK);
    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.ext_cs_calls == 1 && find_event(EV_EXT_CS_ON) < find_event(EV_PANEL_RESET));
    assert(s_hw.panel_resets == 1 && !s_hw.waits && find_event(EV_PANEL_RESET) < find_event(EV_PANEL_INIT));
    free(disp->self);
}

static void test_active_low_pwm_no_double_invert(void)
{
    reset_hw();
    xiaotai_display_spi_lcd_config_t cfg = base_config();
    cfg.backlight_hz = 5000u;
    cfg.backlight_timer = 0;
    cfg.backlight_channel = 0;
    const xiaotai_display_t *disp = NULL;
    int rc = xiaotai_display_st7789_create(&cfg, &disp);
    assert(rc == XIAOTAI_OK);
    assert((disp->desc.flags & XIAOTAI_DISPLAY_DIMMABLE) != 0u);

    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.pwm_opens == 1 && s_hw.route.active_low && !s_hw.route.timer && !s_hw.route.channel);
    s_hw.fail_set = true;
    rc = disp->set_backlight(disp->self, 50);
    assert(rc == XIAOTAI_ERR_TIMEOUT && !s_hw.last_duty);
    s_hw.fail_set = false;

    rc = disp->set_backlight(disp->self, 100u);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.last_duty == 1000000u);
    rc = disp->set_backlight(disp->self, 50u);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.last_duty == 500000u);
    rc = disp->set_backlight(disp->self, 0u);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.last_duty == 0u);
    free(disp->self);

    /* Rollback on active-low PWM must stop at physical HIGH (idle_level = 1). */
    reset_hw();
    s_hw.fail_panel_init = true;
    rc = xiaotai_display_st7789_create(&cfg, &disp);
    assert(rc == XIAOTAI_OK);
    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_FAIL);
    assert(s_hw.pwm_closes == 1 && s_hw.last_stop_idle == 1u);
    assert(!s_hw.ext_cs_selected);
    assert(find_event(EV_EXT_CS_OFF) >= 0 && find_event(EV_EXT_CS_OFF) < find_event(EV_SPI_FREE));
    free(disp->self);

    reset_hw();
    s_hw.fail_close = s_hw.fail_panel_init = true;
    rc = xiaotai_display_st7789_create(&cfg, &disp);
    assert(!rc);
    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    assert(s_hw.pwm_closes == 2 && s_hw.last_stop_idle == 1);
    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_ERR_BUSY && s_hw.pwm_opens == 1);
    free(disp->self);
}

static void test_active_high_pwm_and_native_cs(void)
{
    reset_hw();
    xiaotai_display_spi_lcd_config_t cfg = base_config();
    cfg.cs_pin = 23;
    cfg.native_width = 320;
    cfg.native_height = 480;
    cfg.transfer_pixels = 19200;
    cfg.backlight_pin = 28;
    cfg.backlight_active_low = false;
    cfg.backlight_hz = 5000u;
    cfg.backlight_timer = 1;
    cfg.backlight_channel = 1;
    const xiaotai_display_t *disp = NULL;
    int rc = xiaotai_display_st7796_create(&cfg, &disp);
    assert(rc == XIAOTAI_OK);
    assert((disp->desc.flags & XIAOTAI_DISPLAY_DIMMABLE) != 0u);

    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.ext_cs_calls == 0);
    assert(dma.config.profile == XIAOTAI_SPI_PANEL_ST7796 && dma.config.max_bytes == 38400);
    test_dma_lifetime(disp, false);
    assert(!s_hw.route.active_low && s_hw.route.timer == 1 && s_hw.route.channel == 1);

    rc = disp->set_backlight(disp->self, 100u);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.last_duty == 1000000u);
    rc = disp->set_backlight(disp->self, 50u);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.last_duty == 500000u);
    rc = disp->set_backlight(disp->self, 0u);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.last_duty == 0u);
    xiaotai_mem_free(s_hw.strip);
    free(disp->self);

    /* Rollback on active-high PWM must stop at physical LOW (idle_level = 0) and never touch external CS. */
    reset_hw();
    s_hw.fail_panel_init = true;
    rc = xiaotai_display_st7796_create(&cfg, &disp);
    assert(rc == XIAOTAI_OK);
    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_FAIL);
    assert(s_hw.ext_cs_calls == 0);
    assert(s_hw.pwm_closes == 1 && s_hw.last_stop_idle == 0u);
    free(disp->self);
}

static void test_ext_cs_failure_skips_panel_init(void)
{
    reset_hw();
    s_hw.fail_ext_cs = true;
    const xiaotai_display_spi_lcd_config_t cfg = base_config();
    const xiaotai_display_t *disp = NULL;
    int rc = xiaotai_display_st7789_create(&cfg, &disp);
    assert(rc == XIAOTAI_OK);
    rc = disp->open(disp->self, NULL);
    assert(rc == XIAOTAI_FAIL);
    assert(find_event(EV_PANEL_INIT) < 0);
    assert(find_event(EV_EXT_CS_OFF) < 0);
    assert(s_hw.gpio_level == 1u);
    free(disp->self);
}

static xiaotai_err_t switch_light(void *ctx, bool on)
{
    assert(ctx == &s_hw);
    record(on ? EV_LIGHT_ON : EV_LIGHT_OFF);
    return s_hw.fail_light ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
}

static void test_board_switch(void)
{
    reset_hw();
    xiaotai_display_spi_lcd_config_t cfg = base_config();
    cfg.bgr = true;
    cfg.transfer_pixels = 65536;
    cfg.backlight = switch_light;
    cfg.backlight_ctx = &s_hw;
    const xiaotai_display_t sentinel = {0};
    const xiaotai_display_t *d = &sentinel;
    int rc = xiaotai_display_st7789_create(&cfg, &d);
    assert(rc == XIAOTAI_ERR_INVALID_ARG && d == &sentinel);
    cfg.backlight_hz = 5000;
    rc = xiaotai_display_st7796_create(&cfg, &d);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    cfg.backlight_pin = -1;
    rc = xiaotai_display_st7789_create(&cfg, &d);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.count == 0 && !(d->desc.flags & XIAOTAI_DISPLAY_DIMMABLE));
    rc = d->set_backlight(d->self, 1);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    s_hw.fail_light = true;
    s_hw.fail_panel_init = true;
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_FAIL);
    assert(s_hw.warnings && find_event(EV_PANEL_INIT) > 0 && find_event(EV_SPI_FREE) > 0);
    assert(s_hw.events[0] == EV_LIGHT_OFF && s_hw.events[s_hw.count - 1] == EV_LIGHT_OFF);
    reset_hw();
    s_hw.fail_light = true;
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK && s_hw.warnings && find_event(EV_PANEL_DISP_ON) > 0);
    rc = d->set_backlight(d->self, 100);
    assert(rc == XIAOTAI_ERR_TIMEOUT && find_event(EV_LIGHT_ON) < 0);
    free(d->self);
    reset_hw();
    rc = xiaotai_display_st7789_create(&cfg, &d);
    assert(rc == XIAOTAI_OK);
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.events[0] == EV_LIGHT_OFF && find_event(EV_PANEL_INIT) > 0 && find_event(EV_LIGHT_ON) < 0);
    assert(!s_hw.gpio_configs && !s_hw.pwm_opens);
    /* One column on a panel with a >= 64K-pixel transfer budget. */
    const xiaotai_rect_t dot = {.width = 1, .height = 1};
    const uint16_t pixel = 0;
    s_hw.fail_dma = true;
    rc = d->present(d->self, &dot, &pixel);
    assert(rc == XIAOTAI_ERR_NO_MEM && !s_hw.draws);
    s_hw.fail_dma = false;
    rc = d->present(d->self, &dot, &pixel);
    assert(rc == XIAOTAI_OK && s_hw.draws == 1);
    test_dma_lifetime(d, false);
    rc = d->set_backlight(d->self, 1);
    assert(rc == XIAOTAI_OK && s_hw.events[s_hw.count - 1] == EV_LIGHT_ON);
    rc = d->set_backlight(d->self, 0);
    assert(rc == XIAOTAI_OK && s_hw.events[s_hw.count - 1] == EV_LIGHT_OFF);
    s_hw.fail_light = true;
    rc = d->set_backlight(d->self, 100);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    rc = d->set_backlight(d->self, 101);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_mem_free(s_hw.strip);
    free(d->self);
}

static void check_report(void *ctx, const char *line)
{
    assert(strstr(line, "ili9342c 240x320") && strstr(line, "open"));
    *(bool *)ctx = true;
}

static void test_ili9342c(void)
{
    reset_hw();
    xiaotai_display_ili9342c_config_t cfg = base_config();
    const xiaotai_display_t sentinel = {0};
    const xiaotai_display_t *d = &sentinel;
    int rc = xiaotai_display_ili9342c_create(NULL, &d);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    cfg.native_height = 240;
    rc = xiaotai_display_ili9342c_create(&cfg, &d);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    cfg.native_width = 320;
    cfg.native_height = 320;
    rc = xiaotai_display_ili9342c_create(&cfg, &d);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    cfg.native_height = 240;
    cfg.bgr = true;
    cfg.cs_pin = 3;
    cfg.backlight = switch_light;
    cfg.backlight_ctx = &s_hw;
    cfg.transfer_pixels = 240;
    rc = xiaotai_display_ili9342c_create(&cfg, &d);
    assert(rc == XIAOTAI_ERR_INVALID_ARG && d == &sentinel);
    cfg.backlight_pin = -1;
    rc = xiaotai_display_ili9342c_create(&cfg, &d);
    assert(rc == XIAOTAI_OK && !s_hw.count);
    cfg.backlight_ctx = NULL;
    assert(d->desc.width == 240 && d->desc.height == 320 && !d->read_touch);
    assert(!(d->desc.flags & XIAOTAI_DISPLAY_DIMMABLE));
    for (unsigned i = 0; i < 100; ++i) {
        reset_hw();
        s_hw.fail_cmd = 0xb0;
        rc = d->open(d->self, NULL);
        assert(rc == XIAOTAI_ERR_TIMEOUT);
        assert(s_hw.sent == 5 && find_event(EV_PANEL_DISP_ON) < 0);
        assert(find_event(EV_IO_DEL) > 0 && find_event(EV_SPI_FREE) > 0);
        assert(s_hw.events[0] == EV_LIGHT_OFF && s_hw.events[s_hw.count - 1] == EV_LIGHT_OFF);
    }
    reset_hw();
    xiaotai_display_handles_t handles;
    rc = d->open(d->self, &handles);
    assert(rc == XIAOTAI_OK);
    assert(handles.panel && handles.panel_io && handles.swap_xy && handles.mirror_x);
    const uint8_t init[] = {0xc8,0xc0,0xc1,0xc5,0xb0,0xf6,0xe0,0xe1,0xb6,0x38,0x11,0x3a};
    assert(s_hw.sent == sizeof(init) && memcmp(s_hw.commands, init, sizeof(init)) == 0);
    assert(find_event(EV_PANEL_INIT) < 0 && find_event(EV_PANEL_RESET) < find_event(EV_WAIT));
    assert(s_hw.waits == 2 && find_event(EV_WAIT) < find_event(EV_CMD));
    assert(find_event(EV_PANEL_DISP_ON) > find_event(EV_CMD) && find_event(EV_LIGHT_ON) < 0);
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK && s_hw.sent == sizeof(init));
    uint16_t pixels[480] = {0};
    pixels[240] = 0xabcd;
    xiaotai_rect_t area = {.y = 318, .width = 240, .height = 2};
    rc = d->present(d->self, &area, pixels);
    assert(rc == XIAOTAI_OK);
    assert(s_hw.draws == 2 && s_hw.last_y == 319 && !memcmp(s_hw.last_pixels, pixels + 240, 480));
    ++area.y;
    rc = d->present(d->self, &area, pixels);
    assert(rc == XIAOTAI_ERR_INVALID_ARG && s_hw.draws == 2);
    rc = d->set_backlight(d->self, 100);
    assert(rc == XIAOTAI_OK && find_event(EV_LIGHT_ON) > 0);
    bool reported = false;
    xiaotai_display_ili9342c_report(d, check_report, &reported);
    assert(reported);
    test_dma_lifetime(d, false);
    xiaotai_mem_free(s_hw.strip);
    free(d->self);

    reset_hw();
    cfg.cs_pin = -1;
    cfg.backlight_ctx = &s_hw;
    cfg.swap_xy = false;
    cfg.transfer_pixels = 320;
    rc = xiaotai_display_ili9342c_create(&cfg, &d);
    assert(rc == XIAOTAI_OK);
    s_hw.fail_cmd = 0x3a;
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(find_event(EV_EXT_CS_ON) >= 0 && find_event(EV_EXT_CS_ON) < find_event(EV_PANEL_RESET));
    assert(find_event(EV_EXT_CS_OFF) > find_event(EV_CMD) && !s_hw.ext_cs_selected);
    assert(find_event(EV_PANEL_DISP_ON) < 0 && find_event(EV_LIGHT_ON) < 0);
    free(d->self);
}

typedef struct {
    const xiaotai_display_t *d;
    xiaotai_err_t touch_error, result;
    bool borrowed, release;
    unsigned calls;
} binding_t;

static const xiaotai_rect_t dot = {.width = 1, .height = 1};
static const uint16_t first = 0x5432;

static xiaotai_err_t bind_display(void *ctx, const xiaotai_display_handles_t *h, bool *released)
{
    binding_t *b = ctx;
    const xiaotai_display_t *d = b->d;
    ++b->calls;
    assert(h->panel && h->panel_io && !h->touch && h->touch_error == b->touch_error);
    assert(!*released);
    int rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_BUSY);
    rc = d->open_bound(d->self, bind_display, ctx);
    assert(rc == XIAOTAI_ERR_BUSY);
    if (b->touch_error != XIAOTAI_OK) assert(s_hw.removes == s_hw.adds);
    if (!b->borrowed) {
        rc = d->set_backlight(d->self, 100);
        assert(rc == XIAOTAI_ERR_INVALID_STATE);
        if (d->read_touch) {
            const unsigned reads = s_hw.reads;
            size_t count = 9;
            rc = d->read_touch(d->self, NULL, 0, &count);
            assert(rc == XIAOTAI_ERR_INVALID_STATE);
            assert(count == 0 && s_hw.reads == reads);
        }
    }
    *released = b->release;
    xiaotai_err_t err = d->present(d->self, &dot, &first);
    return err == XIAOTAI_OK ? b->result : err;
}

static void test_ili9342c_degraded_bind(void)
{
    reset_hw();
    xiaotai_display_ili9342c_config_t cfg = base_config();
    cfg.native_width = 320;
    cfg.native_height = 240;
    cfg.spi_mode = 0;
    cfg.cs_pin = 3;
    cfg.bgr = true;
    cfg.backlight_pin = -1;
    cfg.backlight = switch_light;
    cfg.backlight_ctx = &s_hw;
    cfg.touch_bus = (xiaotai_i2c_bus_t *)&s_hw;
    cfg.touch_reset_pin = -1;
    const xiaotai_display_t *d = NULL;
    int rc = xiaotai_display_ili9342c_create(&cfg, &d);
    assert(rc == XIAOTAI_OK && d->open_bound);
    binding_t b = {.d = d, .touch_error = XIAOTAI_ERR_TIMEOUT};
    rc = d->open_bound(d->self, NULL, NULL);
    assert(rc == XIAOTAI_ERR_INVALID_ARG && !s_hw.count);
    s_hw.fail_touch = true;
    s_hw.fail_light = true;
    rc = d->open_bound(d->self, bind_display, &b);
    assert(rc == XIAOTAI_OK);
    assert(b.calls == 1 && s_hw.reads == 2 && s_hw.removes == 1 && s_hw.draws == 1 && s_hw.warnings);
    assert(d->desc.touch);
    rc = d->set_backlight(d->self, 100);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    s_hw.fail_touch = false;
    xiaotai_display_handles_t out = {.panel = &b, .touch_error = XIAOTAI_FAIL};
    rc = d->open(d->self, &out);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(out.panel == &b && out.touch_error == XIAOTAI_FAIL);
    size_t count = 7;
    xiaotai_touch_point_t pt;
    rc = d->read_touch(d->self, &pt, 1, &count);
    assert(rc != XIAOTAI_OK && !count && s_hw.reads == 2);
    b.borrowed = true;
    b.release = true;
    b.result = XIAOTAI_FAIL;
    rc = d->open_bound(d->self, bind_display, &b);
    assert(rc == XIAOTAI_FAIL);
    rc = d->present(d->self, &dot, &first);
    assert(rc == XIAOTAI_OK);
    b.result = XIAOTAI_OK;
    rc = d->open_bound(d->self, bind_display, &b);
    assert(rc == XIAOTAI_OK);
    assert(b.calls == 3 && s_hw.adds == 1 && find_event(EV_PANEL_DEL) < 0);
    dma.hold = true;
    rc = d->open_bound(d->self, bind_display, &b);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    rc = d->open_bound(d->self, bind_display, &b);
    assert(rc == XIAOTAI_ERR_TIMEOUT && b.calls == 4);
    assert(dma.pending == s_hw.strip && find_event(EV_PANEL_DEL) < 0);
    dma_complete();
    dma.hold = false;
    rc = d->open_bound(d->self, bind_display, &b);
    assert(rc == XIAOTAI_OK && b.calls == 5);
    xiaotai_mem_free(s_hw.strip);
    free(d->self);
}

static const xiaotai_display_t *new_touch_panel(void)
{
    xiaotai_display_spi_lcd_config_t cfg = base_config();
    cfg.native_width = 320;
    cfg.native_height = 480;
    cfg.touch_mirror_y = true;
    cfg.touch_swap_xy = true;
    cfg.cs_pin = 23;
    cfg.backlight_pin = 28;
    cfg.backlight_hz = 5000;
    cfg.touch_bus = (xiaotai_i2c_bus_t *)&s_hw;
    cfg.touch_reset_pin = 29;
    const xiaotai_display_t *d = NULL;
    int rc = xiaotai_display_st7796_create(&cfg, &d);
    assert(rc == XIAOTAI_OK);
    assert(d->open_bound && d->read_touch);
    return d;
}

static void set_contact(uint16_t x, uint16_t y)
{
    s_hw.touch_frame[0] = 1;
    s_hw.touch_frame[1] = (uint8_t)(x >> 8);
    s_hw.touch_frame[2] = (uint8_t)x;
    s_hw.touch_frame[3] = (uint8_t)(y >> 8);
    s_hw.touch_frame[4] = (uint8_t)y;
}

static void expect_contact(const xiaotai_display_t *d, uint16_t x, uint16_t y, uint16_t out_x, uint16_t out_y)
{
    set_contact(x, y);
    size_t count = 0;
    xiaotai_touch_point_t pt;
    int rc = d->read_touch(d->self, &pt, 1, &count);
    assert(rc == XIAOTAI_OK && count == 1);
    assert(pt.x == out_x && pt.y == out_y);
}

static void expect_bad_contact(const xiaotai_display_t *d, uint16_t x, uint16_t y)
{
    set_contact(x, y);
    size_t count = 1;
    xiaotai_touch_point_t pt = {.x = 42, .y = 73};
    /* Mid-press, OK with zero points would commit a release, not cancel. */
    int rc = d->read_touch(d->self, &pt, 1, &count);
    assert(rc == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(count == 0 && pt.x == 42 && pt.y == 73);
}

static void test_ft5x06_native_bounds(void)
{
    /* Waveshare P4 3.5: mirror Y, then swap. */
    reset_hw();
    const xiaotai_display_t *d = new_touch_panel();
    int rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK);
    expect_contact(d, 319, 479, 0, 319);
    expect_bad_contact(d, 320, 479);
    expect_bad_contact(d, 4095, 100);
    expect_bad_contact(d, 100, 480);
    s_hw.touch_frame[0] = 0; /* A real lift ignores stale coordinates. */
    size_t count = 1;
    xiaotai_touch_point_t pt;
    rc = d->read_touch(d->self, &pt, 1, &count);
    assert(rc == XIAOTAI_OK && count == 0);
    expect_contact(d, 0, 0, 479, 0);
    free(d->self);

    /* LCKFB S3: mirror X, then swap. */
    reset_hw();
    xiaotai_display_spi_lcd_config_t cfg = base_config();
    cfg.touch_bus = (xiaotai_i2c_bus_t *)&s_hw;
    cfg.touch_reset_pin = -1;
    cfg.touch_mirror_x = true;
    cfg.touch_swap_xy = true;
    rc = xiaotai_display_st7789_create(&cfg, &d);
    assert(rc == XIAOTAI_OK);
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK);
    expect_contact(d, 239, 319, 319, 0);
    expect_bad_contact(d, 240, 10);
    expect_bad_contact(d, 10, 320);
    free(d->self);

    /* CoreS3 Lite: mirror both axes without swapping. */
    reset_hw();
    cfg.native_width = 320;
    cfg.native_height = 240;
    cfg.bgr = true;
    cfg.swap_xy = false;
    cfg.touch_swap_xy = false;
    cfg.touch_mirror_y = true;
    rc = xiaotai_display_ili9342c_create(&cfg, &d);
    assert(rc == XIAOTAI_OK);
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK);
    expect_contact(d, 10, 20, 309, 219);
    expect_bad_contact(d, 320, 20);
    expect_bad_contact(d, 10, 240);
    free(d->self);
}

static void test_bound_retry(void)
{
    reset_hw();
    const xiaotai_display_t *d = new_touch_panel();
    s_hw.fail_touch = true;
    int rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(s_hw.reset_waits == 2);
    assert(s_hw.removes == 1 && find_event(EV_SPI_FREE) > 0);
    binding_t b = {.d = d, .result = XIAOTAI_FAIL, .release = true};
    for (unsigned i = 0; i < 100; ++i) {
        reset_hw();
        rc = d->open_bound(d->self, bind_display, &b);
        assert(rc == XIAOTAI_FAIL);
        assert(s_hw.removes == 1 && !s_hw.strip && find_event(EV_SPI_FREE) > 0);
    }
    reset_hw();
    s_hw.fail_reset_high = true;
    b.touch_error = XIAOTAI_FAIL;
    rc = d->open_bound(d->self, bind_display, &b);
    assert(rc == XIAOTAI_FAIL && !s_hw.adds);
    reset_hw();
    s_hw.fail_light = true;
    b.touch_error = b.result = XIAOTAI_OK;
    rc = d->open_bound(d->self, bind_display, &b);
    assert(rc == XIAOTAI_OK && s_hw.warnings);
    rc = d->set_backlight(d->self, 70);
    assert(rc == XIAOTAI_ERR_TIMEOUT && find_event(EV_PWM_SET) < 0);
    xiaotai_display_handles_t h;
    rc = d->open(d->self, &h);
    assert(rc == XIAOTAI_OK && !h.touch && h.touch_error == XIAOTAI_OK);
    expect_contact(d, 123, 234, 245, 123);
    xiaotai_mem_free(s_hw.strip);
    free(d->self);
}

static void test_deferred_rollback_failure(bool pwm)
{
    reset_hw();
    const xiaotai_display_t *d = new_touch_panel();
    binding_t b = {.d = d, .release = true};
    dma.hold = true;
    int rc = d->open_bound(d->self, bind_display, &b);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(dma.pending && !s_hw.removes && !s_hw.pwm_closes);
    dma_complete();
    dma.hold = false;

    /* The first retry can drain the strip, but cannot retire every device. */
    s_hw.fail_close = pwm;
    s_hw.fail_remove = !pwm;
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_BUSY);
    assert(!dma.pending && !s_hw.strip && find_event(EV_SPI_FREE) > 0);
    assert(s_hw.removes == 1 && s_hw.pwm_closes == (pwm ? 2u : 1u));

    s_hw.fail_close = s_hw.fail_remove = false;
    s_hw.reset_waits = 0;
    const size_t events = s_hw.count;
    for (unsigned i = 0; i < 3; ++i) {
        rc = d->open(d->self, NULL);
        assert(rc == XIAOTAI_ERR_BUSY);
        rc = d->open_bound(d->self, bind_display, &b);
        assert(rc == XIAOTAI_ERR_BUSY);
    }
    assert(b.calls == 1 && s_hw.count == events && s_hw.pwm_opens == 1);
    assert(s_hw.adds == 1 && s_hw.removes == 1 && s_hw.pwm_closes == (pwm ? 2u : 1u));
    free(d->self);
}

static void test_failed_bind_quarantine(void)
{
    enum { UNRELEASED, PENDING, REMOVE_FAILED, IO_DEL_FAILED };
    for (int fault = UNRELEASED; fault <= IO_DEL_FAILED; ++fault) {
        reset_hw();
        const xiaotai_display_t *d = new_touch_panel();
        binding_t b = {.d = d, .result = XIAOTAI_FAIL, .release = fault != UNRELEASED};
        dma.hold = fault == PENDING;
        s_hw.fail_touch = s_hw.fail_remove = fault == REMOVE_FAILED;
        s_hw.fail_io_del = fault == IO_DEL_FAILED;
        const xiaotai_err_t err = d->open_bound(d->self, bind_display, &b);
        assert(err == (fault == PENDING || fault == REMOVE_FAILED ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL));
        if (fault == REMOVE_FAILED) {
            assert(!b.calls && s_hw.removes == 1);
        } else if (fault == IO_DEL_FAILED) {
            assert(find_event(EV_IO_DEL) > 0 && find_event(EV_SPI_FREE) < 0);
        } else {
            assert(find_event(EV_PANEL_DEL) < 0 && !s_hw.removes && s_hw.strip);
        }
        if (dma.hold) {
            assert(dma.pending == s_hw.strip && dma.pending != &first && !memcmp(dma.pending, &first, 2));
            int rc = d->open_bound(d->self, bind_display, &b);
            assert(rc == XIAOTAI_ERR_BUSY);
            dma_complete();
            dma.hold = false;
            s_hw.reset_waits = 0;
            rc = d->open(d->self, NULL);
            assert(!rc && !dma.pending && !s_hw.strip);
            free(d->self);
            continue;
        }
        int rc = d->open(d->self, NULL);
        assert(rc == XIAOTAI_ERR_BUSY);
        rc = d->open_bound(d->self, bind_display, &b);
        assert(rc == XIAOTAI_ERR_BUSY);
        rc = d->present(d->self, &dot, &first);
        assert(rc == XIAOTAI_ERR_INVALID_STATE);
        assert(s_hw.adds == 1);
        xiaotai_mem_free(s_hw.strip);
        free(d->self);
    }
}

int main(void)
{
    const xiaotai_display_spi_lcd_config_t cfg = base_config();
    const xiaotai_display_t *display = NULL;
    xiaotai_display_spi_lcd_config_t large = cfg;
    large.transfer_pixels = UINT32_MAX;
    int rc = xiaotai_display_st7789_create(&large, &display);
    assert(rc == XIAOTAI_ERR_INVALID_SIZE && !display);
    panel_ops.open_panel = lcd_open;
    panel_ops.close_panel = lcd_close;
    panel_ops.init = lcd_init;
    panel_ops.control = lcd_control;
    panel_ops.submit = lcd_submit;
    rc = xiaotai_display_st7789_create(&cfg, &display);
    assert(!rc);
    panel_cap.features = 0;
    rc = display->open(display->self, NULL);
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED);
    panel_cap.features = XIAOTAI_SPI_PANEL;
    --panel_cap.ops_size;
    rc = display->open(display->self, NULL);
    assert(rc == XIAOTAI_ERR_INVALID_SIZE);
    ++panel_cap.ops_size;
    panel_ops.cancel = NULL;
    rc = display->open(display->self, NULL);
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED);
    panel_ops.cancel = fake_cancel;
    assert(!s_hw.count);
    free(display->self);
    test_board_switch();
    test_ili9342c_degraded_bind();
    test_ft5x06_native_bounds();
    test_bound_retry();
    test_failed_bind_quarantine();
    test_deferred_rollback_failure(false);
    test_deferred_rollback_failure(true);
    test_active_high_pwm_and_native_cs();
    test_ili9342c();
    test_active_low_gpio_and_ext_cs_sequence();
    test_st7789_external_cs_without_reset_pin();
    test_active_low_pwm_no_double_invert();
    test_ext_cs_failure_skips_panel_init();
    return 0;
}
