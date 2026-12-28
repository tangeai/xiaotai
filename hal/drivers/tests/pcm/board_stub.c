// SPDX-License-Identifier: MIT
/* Board recorders stub both codec factories. Verify wiring without opening I2S. */
#include "audio_pcm.h"
#include "bus_idf.h"
#include "streams_idf.h"

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
#ifdef TEST_BOARD_GPIO
    extern const xiaotai_chip_cap_t *board_gpio_cap(void);
    extern const xiaotai_chip_cap_t *board_panel_query(uint32_t id);
    if (id == XIAOTAI_CHIP_DISCOVERY || id == XIAOTAI_CHIP_SPI) return board_panel_query(id);
    if (id == XIAOTAI_CHIP_GPIO) return board_gpio_cap();
#endif
    (void)id;
    return NULL;
}

int bus_route_pcm(uint32_t mode, void *channel, uint32_t rate_hz, uint32_t channels)
{
    (void)mode;
    (void)channel;
    (void)rate_hz;
    (void)channels;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_audio_bind_pcm(const struct xiaotai_audio_input *input, audio_pcm_binding_t binding)
{
    (void)input;
    return binding.query == xiaotai_chip_query && binding.route == bus_route_pcm ? XIAOTAI_OK : XIAOTAI_FAIL;
}
