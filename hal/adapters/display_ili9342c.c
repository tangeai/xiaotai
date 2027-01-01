// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/display_ili9342c.h"
#include "spi_lcd_internal.h"
#include "../drivers/ili9342c/init.h"
#include "xiaotai/port/os.h"

/* Use the same power/gamma sequence as the portable driver. In particular
 * 0xb0 takes one byte, not the transport controller's RAMCTRL pair. */
static int init_panel(const xiaotai_spi_panel_ops_t *ops, xiaotai_spi_panel_t *panel)
{
    xiaotai_delay_ms(120);
    enum { count = sizeof(ili9342c_init) / sizeof(*ili9342c_init) };
    xiaotai_spi_panel_cmd_t cmds[count + 3];
    for (size_t i = 0; i < count; ++i)
        cmds[i] = (xiaotai_spi_panel_cmd_t){ili9342c_init[i].cmd, ili9342c_init[i].count, 0, ili9342c_init[i].data};
    const uint8_t rgb565 = 0x55;
    cmds[count] = (xiaotai_spi_panel_cmd_t){0x38, 0, 0, NULL};
    cmds[count + 1] = (xiaotai_spi_panel_cmd_t){0x11, 0, 120, NULL};
    cmds[count + 2] = (xiaotai_spi_panel_cmd_t){0x3a, 1, 0, &rgb565};
    return ops->init(panel, cmds, count + 3, 1000);
}

xiaotai_err_t xiaotai_display_ili9342c_create(const xiaotai_display_ili9342c_config_t *config,
                                              const xiaotai_display_t **out)
{
    if (!config || config->native_width != 320 || config->native_height != 240)
        return XIAOTAI_ERR_INVALID_ARG;
    return xiaotai_display_spi_lcd_create(config, "ili9342c", XIAOTAI_SPI_PANEL_DCS, init_panel, out);
}

void xiaotai_display_ili9342c_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx)
{
    xiaotai_display_spi_lcd_report(display, write, ctx);
}
