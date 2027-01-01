// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/display_ili9342c.h"
#include "xiaotai/hal.h"
#include <assert.h>
#include <stddef.h>
#include <stdalign.h>

typedef xiaotai_display_spi_lcd_config_t config_t;
typedef xiaotai_err_t (*factory_t)(const config_t *, const xiaotai_display_t **);
typedef void (*report_t)(const xiaotai_display_t *, xiaotai_hal_write_fn_t, void *);
typedef xiaotai_err_t (*switch_t)(void *, bool);
#ifdef __cplusplus
#include <type_traits>
#define HAS_TYPE(expr, type) std::is_same<decltype(expr), type>::value
#else
#define HAS_TYPE(expr, type) _Generic((expr), type: 1, default: 0)
#endif

static_assert(HAS_TYPE(&xiaotai_display_ili9342c_create, factory_t), "SPI LCD factory");
static_assert(HAS_TYPE(&xiaotai_display_ili9342c_report, report_t), "report");
static_assert(HAS_TYPE(((config_t *)0)->backlight, switch_t), "logical switch");
static_assert(HAS_TYPE(((config_t *)0)->backlight_ctx, void *), "switch context");
static_assert(offsetof(config_t, backlight) ==
              (offsetof(config_t, touch_swap_xy) + sizeof(bool) + alignof(switch_t) - 1) /
                  alignof(switch_t) * alignof(switch_t), "switch follows the old touch flags");
static_assert(offsetof(config_t, backlight_ctx) == offsetof(config_t, backlight) + sizeof(switch_t),
              "context follows switch");
static_assert(sizeof(config_t) == offsetof(config_t, backlight_ctx) + sizeof(void *), "append only");

int main(void)
{
#ifdef __cplusplus
    constexpr config_t defaults{};
#else
    const config_t defaults = {0};
#endif
    assert(!defaults.backlight && !defaults.backlight_ctx);
    return 0;
}
