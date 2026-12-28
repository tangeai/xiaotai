// SPDX-License-Identifier: MIT
/* The board fixture supplies its panel. Exercise the host PCM endpoint
 * through the same public discovery table as the generated board. */
#include "xiaotai/port/chip.h"

const xiaotai_chip_cap_t *board_i2c_query(void);
const xiaotai_chip_cap_t *board_panel_query(uint32_t id);
const xiaotai_chip_cap_t *__real_xiaotai_chip_query(uint32_t id);
const xiaotai_chip_cap_t *__wrap_xiaotai_chip_query(uint32_t id)
{
    if (id == XIAOTAI_CHIP_I2C) return board_i2c_query();
    if (id == XIAOTAI_CHIP_DISCOVERY || id == XIAOTAI_CHIP_SPI) return board_panel_query(id);
    return __real_xiaotai_chip_query(id);
}
