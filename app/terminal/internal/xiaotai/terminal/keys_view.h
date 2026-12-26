// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

/* The compact display consumes these rows on its own UI task. */
typedef struct {
    uint8_t x, y, scale;
    char text[10];
} xt_keys_line_t;

typedef struct {
    uint8_t count;
    xt_keys_line_t lines[7];
} xt_keys_view_t;

void xt_keys_home(xt_keys_view_t *view, uint8_t selected, const char *network,
                  const char *wechat, const char *clock_text);
void xt_keys_settings(xt_keys_view_t *view, uint8_t selected, uint8_t speaker, uint8_t mic);
