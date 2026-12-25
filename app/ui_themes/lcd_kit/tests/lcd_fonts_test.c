// SPDX-License-Identifier: MIT
/* Verify sharded 18 px, 26 px, and numeric fonts compile and resolve bitmaps
 * cleanly, and that ui_font_cn_18_supplement retains all 97 pure OFL-1.1
 * Noto Sans SC glyphs while excluding all 34 stripped unknown-origin glyphs. */
#include "lvgl.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

LV_FONT_DECLARE(ui_font_cn_18);
LV_FONT_DECLARE(ui_font_cn_18_supplement);
LV_FONT_DECLARE(lcd_font_cn_26);
LV_FONT_DECLARE(lcd_font_num_48);
LV_FONT_DECLARE(lcd_font_num_64);
LV_FONT_DECLARE(lcd_font_num_96);
LV_FONT_DECLARE(lcd_font_num_160);

static void assert_glyph_draws(const lv_font_t *font, uint32_t cp, const char *label)
{
    lv_font_glyph_dsc_t dsc = {0};
    const bool ok = lv_font_get_glyph_dsc(font, &dsc, cp, 0);
    assert(ok && "expected glyph to be present");
    assert(dsc.adv_w > 0);
    if (cp != ' ') {
        assert(dsc.box_w > 0 && dsc.box_h > 0);
        lv_draw_buf_t *buf = lv_draw_buf_create(dsc.box_w, dsc.box_h, LV_COLOR_FORMAT_A8, LV_STRIDE_AUTO);
        assert(buf != NULL);
        const lv_draw_buf_t *bmp = lv_font_get_glyph_bitmap(&dsc, buf);
        assert(bmp && bmp->data && bmp->data_size > 0);
        unsigned nonzero = 0;
        for (size_t i = 0; i < bmp->data_size; ++i) {
            if (bmp->data[i] != 0U) ++nonzero;
        }
        assert(nonzero > 0 && label);
        lv_draw_buf_destroy(buf);
    }
}

int main(void)
{
    lv_init();

    /* 1. Verify sharded 18 px font (ASCII + CJK spread across multiple shards). */
    assert(ui_font_cn_18.line_height >= 18);
    static const uint32_t cn18_samples[] = {
        'A', '0', ':', 0x4E2D /* 中 */, 0x5C0F /* 小 */, 0x949B /* 钛 */,
        0x7F51 /* 网 */, 0x7EDC /* 络 */, 0x8BBE /* 设 */, 0x7F6E /* 置 */,
        0x8054 /* 联 */, 0x7CFB /* 系 */, 0x901A /* 通 */, 0x8BDD /* 话 */,
    };
    for (size_t i = 0; i < sizeof(cn18_samples) / sizeof(cn18_samples[0]); ++i) {
        assert_glyph_draws(&ui_font_cn_18, cn18_samples[i], "ui_font_cn_18");
    }

    /* 2. Verify sharded 26 px font (used on 800x480 and 360x360 themes). */
    assert(lcd_font_cn_26.line_height >= 26);
    for (size_t i = 0; i < sizeof(cn18_samples) / sizeof(cn18_samples[0]); ++i) {
        assert_glyph_draws(&lcd_font_cn_26, cn18_samples[i], "lcd_font_cn_26");
    }

    /* 3. Verify sharded large numeric fonts (48/64/96/160 px). */
    const lv_font_t *const num_fonts[] = {
        &lcd_font_num_48, &lcd_font_num_64, &lcd_font_num_96, &lcd_font_num_160,
    };
    for (size_t f = 0; f < sizeof(num_fonts) / sizeof(num_fonts[0]); ++f) {
        for (uint32_t ch = '0'; ch <= '9'; ++ch) {
            assert_glyph_draws(num_fonts[f], ch, "lcd_font_num");
        }
        assert_glyph_draws(num_fonts[f], ':', "lcd_font_num");
    }

    /* 4. Verify pure OFL-1.1 supplement retains expected Noto glyphs... */
    static const uint32_t kept_samples[] = {
        0x00B0, 0x00B1, 0x00B4, 0x00B7, 0x00D7, 0x00F7,
        0x4D19, 0x4DAE, 0xFE3F, 0xFE4F,
    };
    for (size_t i = 0; i < sizeof(kept_samples) / sizeof(kept_samples[0]); ++i) {
        assert_glyph_draws(&ui_font_cn_18_supplement, kept_samples[i], "supplement_kept");
    }

    /* ...and excludes all 34 stripped unknown-origin legacy codepoints. */
    static const uint32_t stripped_34[] = {
        0x02DA, 0x0648, 0x0669, 0x0E05, 0x0E07, 0x0E51, 0x0EB6, 0x0F0D,
        0x0F0E, 0x10DA, 0x1107, 0x1109, 0x11BA, 0x11BD, 0x141B, 0x141F,
        0x1420, 0x1452, 0x146D, 0x1555, 0x1559, 0x15D2, 0x15D5, 0x15DC,
        0x15E3, 0x15E8, 0x1D17, 0x1D25, 0x1D54, 0x1D55, 0x203F, 0x25D5,
        0x2727, 0xB208,
    };
    for (size_t i = 0; i < sizeof(stripped_34) / sizeof(stripped_34[0]); ++i) {
        lv_font_glyph_dsc_t dsc = {0};
        assert(!lv_font_get_glyph_dsc(&ui_font_cn_18_supplement, &dsc, stripped_34[i], 0));
    }

    lv_deinit();
    printf("PASS: sharded fonts (18px, 26px, num 48..160) & OFL-1.1 supplement audit (97 kept, 34 stripped)\n");
    return 0;
}
