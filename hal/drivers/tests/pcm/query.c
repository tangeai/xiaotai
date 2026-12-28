// SPDX-License-Identifier: MIT
#include <stddef.h>
#include "streams_idf.h"

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    static const xiaotai_chip_cap_t cap = {
        .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_PCM, .major = XIAOTAI_PCM_API_VERSION_MAJOR,
        .features = XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK, .limit = IDF_PCM_LIMIT,
        .ops_size = sizeof(bus_pcm), .ops = &bus_pcm,
    };
#ifdef TEST_BOARD_PANEL
    extern const xiaotai_chip_cap_t *board_panel_query(uint32_t id);
    if (id == XIAOTAI_CHIP_DISCOVERY || id == XIAOTAI_CHIP_SPI) return board_panel_query(id);
#endif
    return id == XIAOTAI_CHIP_PCM ? &cap : NULL;
}
