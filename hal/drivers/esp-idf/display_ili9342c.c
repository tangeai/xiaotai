// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/display_ili9342c.h"
#include "display_spi_lcd_esp.h"
#include "../ili9342c/init.h"
#include "xiaotai/port/os.h"

/* Use the same power/gamma sequence as the portable driver. In particular
 * 0xb0 takes one byte, not the transport controller's RAMCTRL pair. */
static esp_err_t init_panel(esp_lcd_panel_io_handle_t io)
{
    xiaotai_delay_ms(120); /* allow a full reset before programming the panel */
    for (size_t i = 0; i < sizeof(ili9342c_init) / sizeof(*ili9342c_init); ++i) {
        esp_err_t err = esp_lcd_panel_io_tx_param(io, ili9342c_init[i].cmd,
                                                  ili9342c_init[i].data, ili9342c_init[i].count);
        if (err != ESP_OK) return err;
    }
    esp_err_t err = esp_lcd_panel_io_tx_param(io, 0x38, NULL, 0); /* idle off */
    if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(io, 0x11, NULL, 0); /* sleep out */
    if (err != ESP_OK) return err;
    xiaotai_delay_ms(120);
    const uint8_t rgb565 = 0x55;
    return esp_lcd_panel_io_tx_param(io, 0x3a, &rgb565, 1);
}

xiaotai_err_t xiaotai_display_ili9342c_create(const xiaotai_display_ili9342c_config_t *config,
                                              const xiaotai_display_t **out)
{
    if (!config || config->native_width != 320 || config->native_height != 240)
        return XIAOTAI_ERR_INVALID_ARG;
    return xiaotai_display_spi_lcd_create_dcs(config, "ili9342c", init_panel, out);
}

void xiaotai_display_ili9342c_report(const xiaotai_display_t *display, xiaotai_hal_write_fn_t write, void *ctx)
{
    xiaotai_display_spi_lcd_report(display, write, ctx);
}
