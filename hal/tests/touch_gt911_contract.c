// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/touch_gt911.h"
#include "xiaotai/hal.h"
#include <assert.h>
#include <stddef.h>

typedef xiaotai_touch_gt911_config_t config_t;
typedef xiaotai_err_t (*factory_t)(const config_t *, const xiaotai_touch_t **);
#ifdef __cplusplus
#include <type_traits>
static_assert(std::is_same<decltype(&xiaotai_touch_gt911_create), factory_t>::value, "factory");
#else
_Static_assert(_Generic(&xiaotai_touch_gt911_create, factory_t: 1, default: 0), "factory");
#endif

static_assert(offsetof(config_t, bus) == 0, "shared bus");
static_assert(offsetof(config_t, alternate_address) == offsetof(config_t, address) + 1, "probe order");
static_assert(sizeof(((config_t *)0)->native_width) == 2 && sizeof(((config_t *)0)->native_height) == 2,
              "coordinate span");
static_assert(sizeof(((config_t *)0)->rotation) == 2, "rotation must fit 270 degrees");

int main(void)
{
#ifdef __cplusplus
    constexpr config_t defaults{};
    static_assert(!defaults.pins_explicit && !defaults.use_interrupt, "poll without GPIO");
#else
    const config_t defaults = {0};
#endif
    assert(!defaults.pins_explicit && !defaults.use_interrupt && !defaults.alternate_address);
    assert(!defaults.mirror_x && !defaults.mirror_y && !defaults.swap_xy && !defaults.rotation);

    config_t polling = defaults;
    polling.address = 0x5D;
    polling.alternate_address = 0x14;
    polling.pins_explicit = true;
    polling.reset_pin = polling.int_pin = -1;
    polling.native_width = 480;
    polling.native_height = 800;
    polling.rotation = 90;
    assert(polling.reset_pin < 0 && polling.int_pin < 0 && !polling.use_interrupt);
    return 0;
}
