#pragma once

#include <stdint.h>
#include "esp_err.h"

esp_err_t cores3_board_oled_start(void);
void cores3_board_oled_stop(void);
int cores3_board_oled_write_page(void *context, unsigned y, const uint8_t *pixels);
