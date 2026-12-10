#pragma once

/* Optional board-owned four-line status display. */
typedef struct {
    int (*start)(void);
    int (*render)(const char *const lines[4]);
    void (*stop)(void);
} xiaotai_board_text_display_t;

const xiaotai_board_text_display_t *xiaotai_board_text_display(void);
