// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/keys_view.h"
#include <stdio.h>

static char *line(xt_keys_view_t *view, uint8_t x, uint8_t y, uint8_t scale)
{
    xt_keys_line_t *row = &view->lines[view->count++];
    row->x = x;
    row->y = y;
    row->scale = scale;
    return row->text;
}

static void grid(xt_keys_view_t *view, const char *const labels[4], uint8_t selected,
                 uint8_t second_column)
{
    for (unsigned i = 0; i < 4; ++i)
        snprintf(line(view, (i & 1u) ? second_column : 0, i < 2 ? 12 : 40, 2),
                 sizeof(view->lines[0].text), "%c%s", i == selected ? '>' : ' ', labels[i]);
}

void xt_keys_home(xt_keys_view_t *view, uint8_t selected, const char *network,
                  const char *wechat, const char *clock_text)
{
    static const char *const home[] = {"AI", "WX", "DEV", "SET"};
    view->count = 0;
    snprintf(line(view, 0, 0, 1), sizeof(view->lines[0].text), "%.7s", network);
    snprintf(line(view, 42, 0, 1), sizeof(view->lines[0].text), "%.9s", wechat);
    if (clock_text && *clock_text)
        snprintf(line(view, 96, 0, 1), sizeof(view->lines[0].text), "%.5s", clock_text);
    grid(view, home, selected, 68);
}

void xt_keys_settings(xt_keys_view_t *view, uint8_t selected, uint8_t speaker, uint8_t mic)
{
    static const char *const settings[] = {"V+", "V-", "M+", "M-"};
    view->count = 0;
    snprintf(line(view, 40, 0, 1), sizeof(view->lines[0].text), "SETTINGS");
    grid(view, settings, selected, 48);
    snprintf(line(view, 104, 12, 2), sizeof(view->lines[0].text), "%u", (unsigned)speaker);
    snprintf(line(view, 104, 40, 2), sizeof(view->lines[0].text), "%u", (unsigned)mic);
}
