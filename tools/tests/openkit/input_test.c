// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/button_filter.h"
#include "xiaotai/terminal/terminal_input.h"
#include "xiaotai/terminal/keys_view.h"
#include <string.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

static xiaotai_button_filter_t volume, primary;
static xt_volume_gesture_t repeat;
static xt_main_gesture_t main_key;

static int step(int mask, uint32_t now)
{
    bool stable = xiaotai_button_settled(&volume, mask, now, 80);
    return xt_volume_step(&repeat, mask, stable, now);
}

static bool press(int down, uint32_t now)
{
    bool stable = xiaotai_button_settled(&primary, down, now, 40);
    return xt_main_press(&main_key, down, stable, now);
}

static void check_rows(const xt_keys_view_t *view, unsigned offset, unsigned selected)
{
    for (unsigned i = 0; i < view->count; ++i) {
        const xt_keys_line_t *row = &view->lines[i];
        assert(row->x + 6 * row->scale * strlen(row->text) <= 128);
        assert(row->y + 8 * row->scale <= 64);
        if (i >= offset && i < offset + 4)
            assert(row->text[0] == (i == offset + selected ? '>' : ' '));
    }
}

static void check_menu(void)
{
    xt_keys_view_t menu;
    for (unsigned i = 0; i < 4; ++i) {
        xt_keys_home(&menu, i, "4G:REG", "WX:CALL", "18:55");
        assert(menu.count == 7 && !strcmp(menu.lines[2].text, "18:55"));
        check_rows(&menu, 3, i);
        xt_keys_home(&menu, i, "4G:--", "WX:--", NULL);
        assert(menu.count == 6 && !strcmp(menu.lines[4].text + 1, "DEV"));
        check_rows(&menu, 2, i);
        xt_keys_settings(&menu, i, 10, 4);
        assert(menu.count == 7 && !strcmp(menu.lines[0].text, "SETTINGS"));
        assert(!strcmp(menu.lines[5].text, "10") && !strcmp(menu.lines[6].text, "4"));
        check_rows(&menu, 1, i);
    }
}

int main(void)
{
    check_menu();
    volatile uint32_t edge = UINT32_MAX - 39u;
    assert(!xiaotai_button_edge(&edge, 39, 80));
    assert(xiaotai_button_edge(&edge, 40, 80));
    assert(!xiaotai_button_edge(&edge, 119, 80));
    assert(xiaotai_button_edge(&edge, 120, 80));

    assert(!step(1, 0) && !step(1, 100)); /* held at boot */
    assert(!step(0, 110) && !step(0, 190));
    assert(!step(3, 200)); /* a chord shorter than the debounce interval */
    assert(!step(0, 220) && !step(0, 300));
    assert(!step(1, 320) && !step(1, 399));
    assert(step(1, 400) == -1);
    assert(!step(1, 999) && step(1, 1000) == -1);
    assert(step(1, 2400) == -1 && !step(1, 2401));
    assert(!step(2, 2402) && !step(2, 2500));
    assert(!step(-1, 2600) && !step(2, 2700) && !step(2, 2800));
    assert(!step(0, 2900) && !step(0, 2980));
    assert(!step(2, UINT32_MAX - 119) && step(2, UINT32_MAX - 39) == 1);
    assert(!step(2, 559) && step(2, 560) == 1);

    assert(!press(1, 0) && !press(1, 40));
    assert(!xt_main_held(&main_key, 1600));
    assert(!press(0, 2000) && !press(0, 2040));
    assert(!press(1, 2050) && !press(1, 2089));
    assert(press(1, 2090) && !press(1, 3000));
    assert(!xt_main_held(&main_key, 3589));
    assert(xt_main_held(&main_key, 3590) && !xt_main_held(&main_key, 5090));
    assert(!press(0, 5200) && !press(0, 5240));
    assert(!press(1, 5300) && press(1, 5340));
    assert(!press(-1, 5400) && !xt_main_held(&main_key, 7100));
    assert(!press(0, 7300) && !press(0, 7340));
    assert(!press(1, UINT32_MAX - 99) && press(1, UINT32_MAX - 59));
    assert(!xt_main_held(&main_key, 1439) && xt_main_held(&main_key, 1440));
    puts("key gestures OK");
}
