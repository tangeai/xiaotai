// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_panel_io.h"

typedef struct esp_lcd_dsi_bus_t *esp_lcd_dsi_bus_handle_t;

enum {
    MIPI_DSI_PHY_CLK_SRC_DEFAULT = 0,
    MIPI_DSI_DPI_CLK_SRC_DEFAULT = 0,
    LCD_COLOR_FMT_RGB565 = 1,
};

typedef struct {
    int bus_id;
    uint8_t num_data_lanes;
    int phy_clk_src;
    float lane_bit_rate_mbps;
    struct {
        uint32_t clock_lane_force_hs : 1;
    } flags;
} esp_lcd_dsi_bus_config_t;

typedef struct {
    uint8_t virtual_channel;
    int lcd_cmd_bits;
    int lcd_param_bits;
} esp_lcd_dbi_io_config_t;

typedef struct {
    uint32_t h_size;
    uint32_t v_size;
    uint32_t hsync_back_porch;
    uint32_t hsync_pulse_width;
    uint32_t hsync_front_porch;
    uint32_t vsync_back_porch;
    uint32_t vsync_pulse_width;
    uint32_t vsync_front_porch;
} esp_lcd_video_timing_t;

typedef struct {
    uint8_t virtual_channel;
    int dpi_clk_src;
    float dpi_clock_freq_mhz;
    int in_color_format;
    int out_color_format;
    uint8_t num_fbs;
    esp_lcd_video_timing_t video_timing;
} esp_lcd_dpi_panel_config_t;

typedef struct {
    int unused;
} esp_lcd_dpi_panel_event_data_t;

typedef bool (*esp_lcd_dpi_panel_general_cb_t)(esp_lcd_panel_handle_t panel,
                                               esp_lcd_dpi_panel_event_data_t *edata,
                                               void *user_ctx);
typedef esp_lcd_dpi_panel_general_cb_t esp_lcd_dpi_panel_color_trans_done_cb_t;

typedef struct {
    esp_lcd_dpi_panel_general_cb_t on_color_trans_done;
    esp_lcd_dpi_panel_general_cb_t on_frame_buf_complete;
    esp_lcd_dpi_panel_general_cb_t on_vsync;
} esp_lcd_dpi_panel_event_callbacks_t;

esp_err_t esp_lcd_new_dsi_bus(const esp_lcd_dsi_bus_config_t *bus_config, esp_lcd_dsi_bus_handle_t *ret_bus);
esp_err_t esp_lcd_del_dsi_bus(esp_lcd_dsi_bus_handle_t bus);
esp_err_t esp_lcd_new_panel_io_dbi(esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dbi_io_config_t *io_config,
                                   esp_lcd_panel_io_handle_t *ret_io);
esp_err_t esp_lcd_new_panel_dpi(esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dpi_panel_config_t *panel_config,
                                esp_lcd_panel_handle_t *ret_panel);
esp_err_t esp_lcd_dpi_panel_register_event_callbacks(esp_lcd_panel_handle_t dpi_panel,
                                                     const esp_lcd_dpi_panel_event_callbacks_t *cbs,
                                                     void *user_ctx);
esp_err_t esp_lcd_dpi_panel_enable_dma2d(esp_lcd_panel_handle_t dpi_panel);
esp_err_t esp_lcd_dpi_panel_disable_dma2d(esp_lcd_panel_handle_t dpi_panel);
esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t panel, uint32_t count, void **fb, ...);
