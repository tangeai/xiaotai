/* SPDX-License-Identifier: MIT */
/* 中文断行：标点不落行首，开括号不留行尾，英文和数字不拆开，末行不剩一两个字。
 * 只依赖 LVGL，候选位置 app/ 公共件。用法：把结果当普通文本交给 label（宽度 >= width）。
 * 返回行数；out 放不下时在完整字符处截断。 */
#pragma once
#include <stdbool.h>
#include <string.h>
#include "lvgl.h"
static inline uint32_t cjk_next(const char *s, uint32_t *i)
{
    const uint8_t *p = (const uint8_t *)s + *i; uint32_t c = *p; int n = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    c = n ? c & (0x3F >> n) : c; ++*i; while (n-- && (*++p & 0xC0) == 0x80) { c = c << 6 | (*p & 0x3F); ++*i; } return c;
}
static inline bool cjk_in(const char *set, uint32_t c) { for (uint32_t i = 0; set[i];) if (cjk_next(set, &i) == c) return true; return false; }
static inline bool cjk_word(uint32_t c) { return c < 0x80 && c > ' ' && c != '-'; }
static inline bool cjk_can_break(uint32_t a, uint32_t b)
{
    if (cjk_in("，。、；：？！…—·）」』】》〉”’％℃°,.;:?!)]}%", b) || cjk_in("（「『【《〈“‘([{", a)) return false;
    return !(cjk_word(a) && cjk_word(b));
}
static inline int cjk_fill(char *out, size_t size, const char *in, const lv_font_t *f, int width, int gap)
{
    size_t o = 0; int lines = 1; uint32_t i = 0;
    while (in[i]) {
        uint32_t j = i, last = 0, prev = 0; int w = 0; bool nl = false;
        while (in[j]) {
            uint32_t k = j; const uint32_t c = cjk_next(in, &k); if (c == '\n') { nl = true; break; }
            uint32_t m = k; const uint32_t nx = in[k] ? cjk_next(in, &m) : 0;
            if (prev && cjk_can_break(prev, c)) last = j;
            w += lv_font_get_glyph_width(f, c, nx == '\n' ? 0 : nx) + gap; if (w - gap > width && j > i) break;
            prev = c; j = k;
        }
        uint32_t e = (!in[j] || nl) ? j : last > i ? last : j;
        size_t n = e - i; if (o + n + 2 > size) { n = size - o - 1; while (n && ((uint8_t)in[i + n] & 0xC0) == 0x80) --n; memcpy(out + o, in + i, n); out[o + n] = 0; return lines; }
        memcpy(out + o, in + i, n); o += n; i = e; if (nl && in[i] == '\n') ++i; while (!nl && in[i] == ' ') ++i;
        if (in[i]) { out[o++] = '\n'; ++lines; }
    }
    out[o] = 0; return lines;
}
/* 先按整宽排；末行太短就把宽度逐步收窄，在不增加行数的前提下让各行更匀 */
static inline int cjk_wrap(char *out, size_t size, const char *in, const lv_font_t *f, int width, int gap)
{
    int n = cjk_fill(out, size, in, f, width, gap); if (n < 2) return n;
    const int em = lv_font_get_glyph_width(f, 0x4E2D, 0); int best = width; if (em < 2) return n; /* 下面每次收窄半个字，不能是 0 */
    for (int w = width - em / 2; w > width / 2; w -= em / 2) {
        const char *l = strrchr(out, '\n'); uint32_t i = 0; int c = 0; if (l) for (++l; l[i];) { cjk_next(l, &i); ++c; }
        if (c >= 4) break;
        if (cjk_fill(out, size, in, f, w, gap) != n) break;
        best = w;
    }
    return cjk_fill(out, size, in, f, best, gap);
}
