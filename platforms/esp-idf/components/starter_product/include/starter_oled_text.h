#pragma once

#include <stdbool.h>
#include <stdint.h>

#define STARTER_OLED_WIDTH 128U
#define STARTER_OLED_HEIGHT 64U
#define STARTER_OLED_LINES 4U

typedef int (*starter_oled_write_page_t)(void *context, unsigned y, const uint8_t *pixels);

typedef struct {
    uint8_t valid;
    char lines[STARTER_OLED_LINES][STARTER_OLED_WIDTH / 6U];
} starter_oled_text_t;

/* Writes only changed 8-row SSD1306 pages. Each line clips to 21 cells. */
int starter_oled_text_update(starter_oled_text_t *view, const char *const lines[STARTER_OLED_LINES],
                            starter_oled_write_page_t write_page, void *context);
