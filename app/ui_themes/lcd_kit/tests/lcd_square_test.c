// SPDX-License-Identifier: MIT
#include "lcd_layout.h"
#include <assert.h>

int main(void)
{
    const lcd_layout_t square = {720, 720};
    lcd_box_t b = lcd_scale(&square, (lcd_box_t){-1, -7, 161, 127});
    assert(!b.x && !b.y && b.width == 360 && b.height == 360);
    b = lcd_scale(&square, (lcd_box_t){319, 239, INT32_MAX, INT32_MAX});
    assert(b.x == 717 && b.y == 717 && b.width == 3 && b.height == 3);
    b = lcd_scale(&square, (lcd_box_t){3, 1, 1, 1});
    assert(b.x == 6 && b.width == 3 && b.y == 3 && b.height == 3);
    b = lcd_face_box(&square, 220, 108, false);
    assert(b.width == 660 && b.height == 324 && b.x == 30 && b.y == 198);
    return 0;
}
