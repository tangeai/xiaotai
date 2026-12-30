// SPDX-License-Identifier: MIT
/* boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board_hooks.c against a simulated
 * TCA9554: reset order and timing, the amplifier line, and bus errors. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/port/os.h"

xiaotai_err_t xiaotai_board_hook_init(xiaotai_i2c_bus_t *bus);
xiaotai_err_t xiaotai_board_hook_amp(void *ctx, bool on);

enum { PANEL = 0x10, TOUCH = 0x20, AMP = 0x80 };

static int s_token;
static xiaotai_i2c_bus_t *const s_bus = (xiaotai_i2c_bus_t *)(void *)&s_token;

/* Power-on defaults of the chip: outputs latched high, every line an input. */
static struct { uint8_t output, config; int writes, fail_at; unsigned now_ms; bool amp_was_on; } s;
static struct { unsigned low_at, high_at; int pulses; } s_panel, s_touch;

static void reset(int fail_at)
{
    memset(&s, 0, sizeof s);
    memset(&s_panel, 0, sizeof s_panel);
    memset(&s_touch, 0, sizeof s_touch);
    s.output = s.config = 0xff;
    s.fail_at = fail_at;
}

void xiaotai_delay_ms(uint32_t ms) { s.now_ms += ms; }

static bool driven(uint8_t line, bool high)
{
    return !(s.config & line) && !(s.output & line) == !high;
}

xiaotai_err_t xiaotai_i2c_bus_write(xiaotai_i2c_bus_t *bus, uint8_t address, const uint8_t *bytes, size_t size)
{
    assert(bus == s_bus && address == 0x20 && size == 2);
    if (++s.writes == s.fail_at) return XIAOTAI_ERR_TIMEOUT;
    const bool panel_low = driven(PANEL, false), touch_low = driven(TOUCH, false);
    if (bytes[0] == 1) s.output = bytes[1];
    else if (bytes[0] == 3) s.config = bytes[1];
    else assert(!"unexpected register");
    s.amp_was_on |= driven(AMP, true);
    if (!panel_low && driven(PANEL, false)) s_panel.low_at = s.now_ms, ++s_panel.pulses;
    if (panel_low && driven(PANEL, true)) s_panel.high_at = s.now_ms;
    if (!touch_low && driven(TOUCH, false)) s_touch.low_at = s.now_ms, ++s_touch.pulses;
    if (touch_low && driven(TOUCH, true)) s_touch.high_at = s.now_ms;
    return XIAOTAI_OK;
}

static void test_resets_touch_then_panel_with_amplifier_off(void)
{
    reset(0);
    int rc = xiaotai_board_hook_init(s_bus);
    assert(rc == XIAOTAI_OK);
    assert(s_touch.pulses == 1 && s_touch.high_at - s_touch.low_at == 20);
    assert(s_panel.low_at - s_touch.high_at == 120);
    assert(s_panel.pulses == 1 && s_panel.high_at - s_panel.low_at == 20);
    assert(s.now_ms - s_panel.high_at == 150);
    assert(driven(PANEL, true) && driven(TOUCH, true) && driven(AMP, false) && !s.amp_was_on);
    assert(s.config == (uint8_t)~(PANEL | TOUCH | AMP)); /* the other lines stay inputs */
}

static void test_amplifier_never_touches_the_resets(void)
{
    int rc = xiaotai_board_hook_amp(s_bus, true);
    assert(rc == XIAOTAI_OK && driven(AMP, true));
    rc = xiaotai_board_hook_amp(s_bus, false);
    assert(rc == XIAOTAI_OK && driven(AMP, false));
    assert(s_panel.pulses == 1 && s_touch.pulses == 1);
    s.fail_at = s.writes + 1;
    rc = xiaotai_board_hook_amp(s_bus, true);
    assert(rc == XIAOTAI_ERR_TIMEOUT && driven(AMP, false));
}

static void test_every_bus_error_stops_the_sequence(void)
{
    reset(0);
    int rc = xiaotai_board_hook_init(s_bus);
    assert(rc == XIAOTAI_OK);
    const int total = s.writes;
    for (int i = 1; i <= total; ++i) {
        reset(i);
        rc = xiaotai_board_hook_init(s_bus);
        assert(rc == XIAOTAI_ERR_TIMEOUT && s.writes == i);
        assert(!s.amp_was_on);
    }
}

int main(void)
{
    test_resets_touch_then_panel_with_amplifier_off();
    test_amplifier_never_touches_the_resets();
    test_every_bus_error_stops_the_sequence();
    return 0;
}
