// SPDX-License-Identifier: MIT
#include "ui_caption.h"
#include "ui_fonts.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Never pass a partial or malformed sequence to LVGL. Consume one byte on
 * error so a valid character following a broken sequence is still displayed. */
static size_t decode(const unsigned char *s, uint32_t *cp)
{
    uint32_t c = *s;
    *cp = 0xfffd;
    if (c < 0x80) { *cp = c; return 1; }
    if (c < 0xc2 || c > 0xf4) return 1;
    size_t n = c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
    c &= 0x7f >> n;
    for (size_t i = 1; i < n; ++i) {
        if ((s[i] & 0xc0) != 0x80) return 1;
        c = (c << 6) | (s[i] & 0x3f);
    }
    if ((n == 3 && c < 0x800) || (n == 4 && c < 0x10000) ||
        (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff) return 1;
    *cp = c;
    return n;
}

static const char *missing(uint32_t cp, char code[16])
{
    switch (cp) {
    case 0x1f60a: case 0x1f642: return "[微笑]";
    case 0x1f600: case 0x1f601: case 0x1f604: return "[笑脸]";
    case 0x1f602: return "[笑哭]";
    case 0x1f44b: return "[挥手]";
    case 0x1f44d: return "[赞]";
    case 0x2764: return "[爱心]";
    case 0xfffd: return "…";
    }
    if (cp >= 0x1f300 && cp < 0x1fb00) return "[表情]";
    /* Keep unknown ideographs distinguishable, without guessing a homophone. */
    snprintf(code, 16, "[U+%04X]", (unsigned)cp);
    return code;
}

void ui_caption_format(char *out, size_t capacity, const char *text)
{
    if (!capacity) return;
    size_t used = 0;
    while (*text) {
        uint32_t cp;
        const char *piece = text;
        size_t len = decode((const unsigned char *)text, &cp);
        text += len;
        if ((cp >= 0xfe00 && cp <= 0xfe0f) || (cp >= 0xe0100 && cp <= 0xe01ef) ||
            (cp >= 0x1f3fb && cp <= 0x1f3ff) || (cp >= 0x200b && cp <= 0x200f) ||
            cp == 0xfeff || (cp >= 0x7f && cp < 0xa0) ||
            (cp < 32 && cp != '\n' && cp != '\t')) continue;
        lv_font_glyph_dsc_t glyph;
        char code[16];
        if (cp == 0xa0 || cp == 0x3000 || (cp >= 0x2000 && cp <= 0x200a)) {
            piece = " ";
            len = 1;
        } else if (cp == 0xfffd || (cp > 0x7f &&
                   (!lv_font_get_glyph_dsc(&ui_font_caption_28, &glyph, cp, 0) || glyph.is_placeholder))) {
            piece = missing(cp, code);
            len = strlen(piece);
        }
        if (len >= capacity - used) break;
        memcpy(out + used, piece, len);
        used += len;
    }
    out[used] = 0;
}
