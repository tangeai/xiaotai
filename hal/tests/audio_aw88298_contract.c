// SPDX-License-Identifier: MIT
/* The factory must also be usable before the HAL typedefs are in scope. */
#include "xiaotai/drivers/audio_aw88298.h"
#include "xiaotai/hal.h"
#include <assert.h>
#include <stddef.h>

typedef xiaotai_audio_aw88298_config_t config_t;
typedef xiaotai_err_t (*factory_t)(const config_t *, const xiaotai_audio_input_t **,
                                   const xiaotai_audio_output_t **);
typedef void (*report_t)(const xiaotai_audio_input_t *, xiaotai_hal_write_fn_t, void *);
#ifdef __cplusplus
#include <type_traits>
static_assert(std::is_same<decltype(&xiaotai_audio_aw88298_create), factory_t>::value, "factory");
static_assert(std::is_same<decltype(&xiaotai_audio_aw88298_report), report_t>::value, "report");
#else
_Static_assert(_Generic(&xiaotai_audio_aw88298_create, factory_t: 1, default: 0), "factory");
_Static_assert(_Generic(&xiaotai_audio_aw88298_report, report_t: 1, default: 0), "report");
#endif
static_assert(sizeof(((config_t *)0)->adc_addresses) == 4, "four probe addresses");
static_assert(offsetof(config_t, adc_address_count) == offsetof(config_t, adc_addresses) + 4, "count");
static_assert(offsetof(config_t, mic_slot) == offsetof(config_t, adc_address_count) + 1, "mic");
static_assert(offsetof(config_t, reference_slot) == offsetof(config_t, mic_slot) + 1, "reference");

int main(void)
{
#ifdef __cplusplus
    constexpr config_t defaults{};
#else
    const config_t defaults = {0};
#endif
    assert(!defaults.address && !defaults.adc_address_count);
    assert(!defaults.dma_frames && !defaults.dma_descriptors && !defaults.mclk_multiple);
    return 0;
}
