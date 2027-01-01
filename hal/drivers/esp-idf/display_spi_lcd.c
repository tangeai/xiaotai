// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include "xiaotai/port/err.h"

xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected);
/* Optional board hook for panels whose chip-select sits on an I/O expander
 * (cs_pin < 0). Select only once the bus is ready, deselect on rollback. */
__attribute__((weak)) xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected)
{
    (void)selected;
    return XIAOTAI_OK;
}
