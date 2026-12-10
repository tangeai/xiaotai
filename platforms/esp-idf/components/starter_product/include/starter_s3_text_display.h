#pragma once

#include "esp_err.h"

/* Optional board-owned four-line status display. */
typedef struct {
    esp_err_t (*start)(void);
    esp_err_t (*render)(const char *const lines[4]);
    void (*stop)(void);
} starter_s3_text_display_t;

const starter_s3_text_display_t *starter_s3_board_text_display(void);
