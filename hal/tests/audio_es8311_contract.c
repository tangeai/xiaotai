// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/hal.h"
#include <assert.h>
#include <stddef.h>

typedef xiaotai_audio_es8311_config_t config_t;
typedef xiaotai_err_t (*factory_t)(const config_t *, const xiaotai_audio_input_t **,
                                   const xiaotai_audio_output_t **);
#ifdef __cplusplus
#include <type_traits>
static_assert(std::is_same<decltype(&xiaotai_audio_es8311_create), factory_t>::value, "factory");
#else
_Static_assert(_Generic(&xiaotai_audio_es8311_create, factory_t: 1, default: 0), "factory");
#endif

static_assert(offsetof(config_t, adc_address) == offsetof(config_t, amp_ctx) + sizeof(void *) + 3,
              "legacy address after amp_enable_ms and mic_gain_db");
static_assert(offsetof(config_t, group) == offsetof(config_t, adc_address) + 1, "legacy group");
static_assert(offsetof(config_t, adc_addresses) == offsetof(config_t, group) + 1, "append only");
static_assert(sizeof(((config_t *)0)->adc_addresses) == 4, "four probe addresses");
static_assert(offsetof(config_t, adc_address_count) == offsetof(config_t, adc_addresses) + 4, "count");
static_assert(offsetof(config_t, mic_slot) == offsetof(config_t, adc_address_count) + 1, "mic");
static_assert(offsetof(config_t, reference_slot) == offsetof(config_t, mic_slot) + 1, "reference");
static_assert(sizeof(((config_t *)0)->reference_slot) == 1, "slot width");

int main(void)
{
#ifdef __cplusplus
    constexpr config_t defaults{};
    static_assert(!defaults.adc_address && !defaults.adc_address_count, "ES8311 full duplex");
#else
    const config_t defaults = {0};
#endif
    assert(!defaults.adc_address && !defaults.adc_address_count);
    assert(!defaults.mic_slot && !defaults.reference_slot);
    for (size_t i = 0; i < 4; ++i) assert(defaults.adc_addresses[i] == 0);

    config_t tdm = defaults;
    tdm.adc_address_count = 4;
    for (size_t i = 0; i < 4; ++i) tdm.adc_addresses[i] = (uint8_t)(0x40 + i);
    tdm.mic_slot = 2;
    tdm.reference_slot = 1;
    assert(!tdm.adc_address && tdm.adc_addresses[tdm.adc_address_count - 1] == 0x43);
    assert(tdm.mic_slot == 2 && tdm.reference_slot == 1);
    return 0;
}
