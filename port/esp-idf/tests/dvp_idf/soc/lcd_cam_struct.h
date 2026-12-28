// SPDX-License-Identifier: MIT
#pragma once
typedef struct {
    struct { unsigned cam_clkm_div_num, cam_clkm_div_a, cam_clkm_div_b, cam_clk_sel; } cam_ctrl;
} lcd_cam_dev_t;
extern lcd_cam_dev_t LCD_CAM;
