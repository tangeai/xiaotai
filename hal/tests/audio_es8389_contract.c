// SPDX-License-Identifier: MIT
#undef NDEBUG
#include "xiaotai/drivers/audio_es8389.h"
#include "xiaotai/hal.h"
#include <assert.h>
#include <stddef.h>

typedef xiaotai_audio_es8389_config_t config_t;
typedef xiaotai_err_t (*factory_t)(const config_t *, const xiaotai_audio_input_t **,
                                   const xiaotai_audio_output_t **);
typedef void (*report_t)(const xiaotai_audio_input_t *, xiaotai_hal_write_fn_t, void *);
typedef xiaotai_err_t (*rail_t)(void *, bool);
#ifdef __cplusplus
#include <type_traits>
#define CHECK_TYPE(expr, type) static_assert(std::is_same<decltype(expr), type>::value, #expr)
#else
#define CHECK_TYPE(expr, type) _Static_assert(_Generic(expr, type: 1, default: 0), #expr)
#endif
CHECK_TYPE(&xiaotai_audio_es8389_create, factory_t);
CHECK_TYPE(&xiaotai_audio_es8389_report, report_t);
CHECK_TYPE((xiaotai_audio_es8389_amp_fn_t)0, rail_t);
CHECK_TYPE(((config_t *)0)->amp, rail_t);

/* Natural ILP32 and LP64 layouts, including tail padding. */
static_assert(sizeof(config_t) == (sizeof(void *) == 8 ? 88 : 68), "configuration size");
static_assert(offsetof(config_t, bus) == 0, "shared bus");
static_assert(offsetof(config_t, rate_hz) == sizeof(void *) + 32, "I2S pins");
static_assert(offsetof(config_t, amp_pin) == offsetof(config_t, rate_hz) + 12, "PA enable");
static_assert(offsetof(config_t, amp_ctx) == offsetof(config_t, amp) + sizeof(rail_t), "rail context");
static_assert(offsetof(config_t, group) == offsetof(config_t, amp_ctx) + sizeof(void *) + 3, "group");

static xiaotai_err_t supply(void *ctx, bool on)
{
    *(bool *)ctx = on;
    return XIAOTAI_OK;
}

int main(void)
{
#ifdef __cplusplus
    constexpr config_t defaults{};
#else
    const config_t defaults = {0};
#endif
    assert(!defaults.address && !defaults.i2c_hz && !defaults.mclk_multiple);
    assert(defaults.rate_hz == 0 && defaults.mic_gain_db == 0 && defaults.group == 0);
    assert(!defaults.dma_descriptors && !defaults.dma_frames);
    assert(!defaults.amp_active_low && !defaults.amp && !defaults.amp_ctx && !defaults.amp_enable_ms);

    bool powered = false;
    config_t config = defaults;
    config.amp_pin = 7;
    config.amp = supply;
    config.amp_ctx = &powered;
    assert(config.amp(config.amp_ctx, true) == XIAOTAI_OK && powered);
    assert(config.amp(config.amp_ctx, false) == XIAOTAI_OK && !powered);
    assert(config.amp_pin == 7);
    return 0;
}
