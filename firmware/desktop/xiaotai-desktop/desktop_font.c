#include "desktop_font.h"
#include "xiaotai_ui_assets.h"

#include <string.h>

enum { GLYPH_CACHE_SLOTS = 512 };

typedef struct {
    uint32_t codepoint;
    SDL_Texture *texture;
} glyph_cache_entry_t;

struct desktop_font {
    glyph_cache_entry_t cache[GLYPH_CACHE_SLOTS];
};

static uint32_t next_utf8(const char **cursor)
{
    const unsigned char *p = (const unsigned char *)*cursor;
    if (!p || !*p) return 0;
    uint32_t cp = 0;
    if (p[0] < 0x80U) {
        cp = p[0];
        *cursor += 1;
    } else if ((p[0] & 0xE0U) == 0xC0U && (p[1] & 0xC0U) == 0x80U) {
        cp = ((uint32_t)(p[0] & 0x1FU) << 6) | (uint32_t)(p[1] & 0x3FU);
        *cursor += 2;
    } else if ((p[0] & 0xF0U) == 0xE0U && (p[1] & 0xC0U) == 0x80U && (p[2] & 0xC0U) == 0x80U) {
        cp = ((uint32_t)(p[0] & 0x0FU) << 12) | ((uint32_t)(p[1] & 0x3FU) << 6) |
             (uint32_t)(p[2] & 0x3FU);
        *cursor += 3;
    } else if ((p[0] & 0xF8U) == 0xF0U && (p[1] & 0xC0U) == 0x80U &&
               (p[2] & 0xC0U) == 0x80U && (p[3] & 0xC0U) == 0x80U) {
        cp = ((uint32_t)(p[0] & 0x07U) << 18) | ((uint32_t)(p[1] & 0x3FU) << 12) |
             ((uint32_t)(p[2] & 0x3FU) << 6) | (uint32_t)(p[3] & 0x3FU);
        *cursor += 4;
    } else {
        cp = '?';
        *cursor += 1;
    }
    return cp;
}

static const xiaotai_cjk_glyph_t *lookup_glyph(uint32_t cp)
{
    size_t lo = 0, hi = xiaotai_cjk_glyph_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2U;
        const uint32_t cur = xiaotai_cjk_glyphs[mid].codepoint;
        if (cur == cp) return &xiaotai_cjk_glyphs[mid];
        if (cur < cp) lo = mid + 1U;
        else hi = mid;
    }
    return NULL;
}

static int glyph_advance(uint32_t cp)
{
    if (cp == ' ') return 6;
    if (cp < 0x80U || cp == 0x00B0U) return 9;
    return 17;
}

desktop_font_t *desktop_font_create(SDL_Renderer *renderer)
{
    (void)renderer;
    return SDL_calloc(1, sizeof(desktop_font_t));
}

void desktop_font_destroy(desktop_font_t *font)
{
    if (!font) return;
    for (unsigned i = 0; i < GLYPH_CACHE_SLOTS; ++i) {
        if (font->cache[i].texture) SDL_DestroyTexture(font->cache[i].texture);
    }
    SDL_free(font);
}

static SDL_Texture *get_glyph_texture(desktop_font_t *font, SDL_Renderer *renderer, uint32_t cp)
{
    if (!font || !renderer || cp == ' ') return NULL;
    const unsigned slot = (unsigned)((cp * 2654435761U) % GLYPH_CACHE_SLOTS);
    if (font->cache[slot].codepoint == cp && font->cache[slot].texture)
        return font->cache[slot].texture;
    const xiaotai_cjk_glyph_t *glyph = lookup_glyph(cp);
    if (!glyph) glyph = lookup_glyph('?');
    if (!glyph) return NULL;
    uint32_t pixels[16 * 16];
    for (unsigned y = 0; y < 16; ++y) {
        const uint16_t row = (uint16_t)(((uint16_t)glyph->bitmap[y * 2] << 8) |
                                        glyph->bitmap[y * 2 + 1]);
        for (unsigned x = 0; x < 16; ++x) {
            const bool on = (row & (0x8000U >> x)) != 0;
            pixels[y * 16 + x] = on ? 0xFFFFFFFFU : 0x00000000U;
        }
    }
    if (font->cache[slot].texture) {
        SDL_DestroyTexture(font->cache[slot].texture);
        font->cache[slot].texture = NULL;
        font->cache[slot].codepoint = 0;
    }
    SDL_Texture *tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA8888,
                                         SDL_TEXTUREACCESS_STATIC, 16, 16);
    if (!tex) return NULL;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
    if (!SDL_UpdateTexture(tex, NULL, pixels, 16 * sizeof(uint32_t))) {
        SDL_DestroyTexture(tex);
        return NULL;
    }
    font->cache[slot].codepoint = cp;
    font->cache[slot].texture = tex;
    return tex;
}

int desktop_font_measure(const char *utf8, float scale)
{
    if (!utf8) return 0;
    const char *p = utf8;
    float w = 0.0f;
    while (*p) {
        const uint32_t cp = next_utf8(&p);
        if (!cp) break;
        w += (float)glyph_advance(cp) * scale;
    }
    return (int)(w + 0.5f);
}

void desktop_font_draw(desktop_font_t *font, SDL_Renderer *renderer,
                       float x, float y, float scale, SDL_Color color,
                       const char *utf8)
{
    if (!font || !renderer || !utf8) return;
    const char *p = utf8;
    float cx = x;
    while (*p) {
        const uint32_t cp = next_utf8(&p);
        if (!cp) break;
        if (cp != ' ' && cp != '\n' && cp != '\r') {
            SDL_Texture *tex = get_glyph_texture(font, renderer, cp);
            if (tex) {
                SDL_SetTextureColorMod(tex, color.r, color.g, color.b);
                SDL_SetTextureAlphaMod(tex, color.a);
                const SDL_FRect dst = {cx, y, 16.0f * scale, 16.0f * scale};
                SDL_RenderTexture(renderer, tex, NULL, &dst);
            }
        }
        cx += (float)glyph_advance(cp) * scale;
    }
}

void desktop_font_draw_centered(desktop_font_t *font, SDL_Renderer *renderer,
                                SDL_FRect box, float scale, SDL_Color color,
                                const char *utf8)
{
    const float w = (float)desktop_font_measure(utf8, scale);
    const float h = 16.0f * scale;
    desktop_font_draw(font, renderer, box.x + (box.w - w) * 0.5f,
                      box.y + (box.h - h) * 0.5f, scale, color, utf8);
}

int desktop_font_draw_wrapped(desktop_font_t *font, SDL_Renderer *renderer,
                              float x, float y, float max_w, int max_lines,
                              float scale, SDL_Color color, const char *utf8)
{
    if (!font || !renderer || !utf8 || max_lines <= 0) return 0;
    const float line_h = 20.0f * scale;
    const char *p = utf8;
    int line = 0;
    float cx = x;
    while (*p && line < max_lines) {
        const uint32_t cp = next_utf8(&p);
        if (!cp) break;
        if (cp == '\n') {
            ++line;
            cx = x;
            continue;
        }
        if (cp == '\r') continue;
        const float adv = (float)glyph_advance(cp) * scale;
        if (cx > x && cx + adv > x + max_w) {
            ++line;
            if (line >= max_lines) break;
            cx = x;
        }
        if (cp != ' ') {
            SDL_Texture *tex = get_glyph_texture(font, renderer, cp);
            if (tex) {
                SDL_SetTextureColorMod(tex, color.r, color.g, color.b);
                SDL_SetTextureAlphaMod(tex, color.a);
                const SDL_FRect dst = {cx, y + (float)line * line_h, 16.0f * scale, 16.0f * scale};
                SDL_RenderTexture(renderer, tex, NULL, &dst);
            }
        }
        cx += adv;
    }
    return line + 1;
}

void desktop_font_draw_qr(SDL_Renderer *renderer, float x, float y, float module_px)
{
    if (!renderer) return;
    const float pad = module_px * 2.0f;
    const float total = (float)XIAOTAI_WX_QR_MODULES * module_px + pad * 2.0f;
    SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
    const SDL_FRect bg = {x, y, total, total};
    SDL_RenderFillRect(renderer, &bg);
    SDL_SetRenderDrawColor(renderer, 16, 24, 32, 255);
    for (unsigned row = 0; row < XIAOTAI_WX_QR_MODULES; ++row) {
        for (unsigned col = 0; col < XIAOTAI_WX_QR_MODULES; ++col) {
            const unsigned bit = row * XIAOTAI_WX_QR_MODULES + col;
            if (xiaotai_wx_qr_bits[bit >> 3] & (0x80U >> (bit & 7U))) {
                const SDL_FRect cell = {
                    x + pad + (float)col * module_px,
                    y + pad + (float)row * module_px,
                    module_px,
                    module_px,
                };
                SDL_RenderFillRect(renderer, &cell);
            }
        }
    }
}
