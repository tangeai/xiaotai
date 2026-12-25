// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/audio_inmp441_max98357a.h"
#include "xiaotai/hal.h"
#include <assert.h>
#include <stddef.h>

/* The driver header names the HAL types without including them: hold it to the HAL ABI. */
typedef xiaotai_audio_inmp441_max98357a_config_t config_t;
typedef xiaotai_err_t (*create_t)(const config_t *, const xiaotai_audio_input_t **, const xiaotai_audio_output_t **);
typedef void (*report_t)(const xiaotai_audio_input_t *, xiaotai_hal_write_fn_t, void *);

_Static_assert(_Generic(&xiaotai_audio_inmp441_max98357a_create, create_t: 1, default: 0), "create");
_Static_assert(_Generic(&xiaotai_audio_inmp441_max98357a_report, report_t: 1, default: 0), "report");
_Static_assert(_Generic(((config_t *)0)->query, xiaotai_chip_query_t: 1, default: 0), "capability table");
_Static_assert(offsetof(config_t, query) == 0 && sizeof(((config_t *)0)->endpoint) == 4, "endpoint as in stream.h");

static const xiaotai_chip_cap_t *no_capability(uint32_t id)
{
    (void)id;
    return NULL;
}

int main(void)
{
    /* The whole description is a routed endpoint: no pin, slot or gain here. */
    const config_t config = {.query = no_capability, .rate_hz = 16000, .playback_frames = 1440, .group = 1};
    assert(!config.query(XIAOTAI_CHIP_PCM));
    assert(config.endpoint == 0 && config.group != 0);
    return 0;
}
