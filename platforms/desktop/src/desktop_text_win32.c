#include <windows.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "desktop_text.h"

#define TEXT_CACHE_SLOTS 192U

typedef struct {
    uint64_t hash;
    uint32_t last_used;
    int tex_w;
    int tex_h;
    SDL_Texture *texture;
} text_cache_entry_t;

struct desktop_text {
    SDL_Renderer *renderer;
    float scale;
    uint32_t tick;
    text_cache_entry_t cache[TEXT_CACHE_SLOTS];
};

static uint64_t fnv1a_bytes(uint64_t h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t compute_key(const char *utf8, int pw, int ph, int fpx10,
                            uint32_t rgb, desktop_text_align_t align,
                            bool vcenter, bool wrap, bool bold)
{
    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_bytes(h, utf8, strlen(utf8));
    uint32_t meta[6] = {
        (uint32_t)pw, (uint32_t)ph, (uint32_t)fpx10, rgb,
        (uint32_t)align,
        (uint32_t)((vcenter ? 1U : 0U) | (wrap ? 2U : 0U) | (bold ? 4U : 0U)),
    };
    h = fnv1a_bytes(h, meta, sizeof(meta));
    return h == 0 ? 1ULL : h;
}

desktop_text_t *desktop_text_create(SDL_Renderer *renderer, float scale_px_per_unit)
{
    desktop_text_t *ctx = (desktop_text_t *)calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;
    ctx->renderer = renderer;
    ctx->scale = scale_px_per_unit > 0.5f ? scale_px_per_unit : 2.0f;
    return ctx;
}

static void cache_clear(desktop_text_t *ctx)
{
    for (unsigned i = 0; i < TEXT_CACHE_SLOTS; ++i) {
        if (ctx->cache[i].texture) {
            SDL_DestroyTexture(ctx->cache[i].texture);
            ctx->cache[i].texture = NULL;
        }
        ctx->cache[i].hash = 0;
        ctx->cache[i].last_used = 0;
    }
}

void desktop_text_destroy(desktop_text_t *ctx)
{
    if (!ctx) return;
    cache_clear(ctx);
    free(ctx);
}

void desktop_text_set_scale(desktop_text_t *ctx, float scale_px_per_unit)
{
    if (!ctx || scale_px_per_unit <= 0.5f) return;
    if (fabsf(ctx->scale - scale_px_per_unit) > 0.05f) {
        cache_clear(ctx);
        ctx->scale = scale_px_per_unit;
    }
}

static SDL_Texture *rasterize_text(SDL_Renderer *renderer,
                                   const char *utf8,
                                   int box_w, int box_h,
                                   float font_px,
                                   uint32_t rgb,
                                   desktop_text_align_t align,
                                   bool vcenter,
                                   bool wrap,
                                   bool bold)
{
    if (box_w <= 0 || box_h <= 0 || !utf8 || !*utf8) return NULL;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (wlen <= 1) return NULL;
    WCHAR *wstr = (WCHAR *)malloc((size_t)wlen * sizeof(WCHAR));
    if (!wstr) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wstr, wlen);

    HDC hdc = CreateCompatibleDC(NULL);
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = box_w;
    bmi.bmiHeader.biHeight = -box_h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *dib_bits = NULL;
    HBITMAP bmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &dib_bits, NULL, 0);
    SDL_Texture *tex = NULL;
    if (bmp && dib_bits) {
        HGDIOBJ old_bmp = SelectObject(hdc, bmp);
        memset(dib_bits, 0, (size_t)box_w * (size_t)box_h * 4U);
        HFONT font = CreateFontW(
            -(int)lroundf(font_px), 0, 0, 0,
            bold ? FW_SEMIBOLD : FW_NORMAL,
            FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS,
            L"Microsoft YaHei UI");
        HGDIOBJ old_font = font ? SelectObject(hdc, font) : NULL;
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(255, 255, 255));

        UINT flags = DT_NOPREFIX;
        if (align == DESKTOP_TEXT_ALIGN_CENTER) flags |= DT_CENTER;
        else if (align == DESKTOP_TEXT_ALIGN_RIGHT) flags |= DT_RIGHT;
        else flags |= DT_LEFT;

        RECT rc = {0, 0, box_w, box_h};
        if (wrap) {
            flags |= DT_WORDBREAK;
            if (vcenter) {
                RECT calc = rc;
                DrawTextW(hdc, wstr, wlen - 1, &calc, flags | DT_CALCRECT);
                int th = calc.bottom - calc.top;
                if (th < box_h) rc.top = (box_h - th) / 2;
            }
        } else {
            flags |= DT_SINGLELINE | DT_END_ELLIPSIS;
            if (vcenter) flags |= DT_VCENTER;
        }
        DrawTextW(hdc, wstr, wlen - 1, &rc, flags);
        GdiFlush();

        uint8_t *rgba = (uint8_t *)malloc((size_t)box_w * (size_t)box_h * 4U);
        if (rgba) {
            const uint8_t cr = (uint8_t)((rgb >> 16) & 0xFFU);
            const uint8_t cg = (uint8_t)((rgb >> 8) & 0xFFU);
            const uint8_t cb = (uint8_t)(rgb & 0xFFU);
            const uint8_t *src = (const uint8_t *)dib_bits;
            const size_t count = (size_t)box_w * (size_t)box_h;
            for (size_t i = 0; i < count; ++i) {
                /* GDI wrote white antialiased text on black -> channel intensity is coverage alpha. */
                uint8_t cov = src[i * 4U + 1U];
                rgba[i * 4U + 0U] = cr;
                rgba[i * 4U + 1U] = cg;
                rgba[i * 4U + 2U] = cb;
                rgba[i * 4U + 3U] = cov;
            }
            tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888,
                                    SDL_TEXTUREACCESS_STATIC, box_w, box_h);
            if (tex) {
                SDL_UpdateTexture(tex, NULL, rgba, box_w * 4);
                SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
            }
            free(rgba);
        }

        if (old_font) SelectObject(hdc, old_font);
        if (font) DeleteObject(font);
        SelectObject(hdc, old_bmp);
        DeleteObject(bmp);
    }
    DeleteDC(hdc);
    free(wstr);
    return tex;
}

void desktop_text_draw(desktop_text_t *ctx,
                       const char *utf8,
                       float x, float y, float max_w, float max_h,
                       float font_size, uint32_t rgb, uint8_t alpha,
                       desktop_text_align_t align, bool vcenter,
                       bool wrap, bool bold)
{
    if (!ctx || !ctx->renderer || !utf8 || !*utf8 || max_w <= 1.0f || max_h <= 1.0f) return;
    const float s = ctx->scale;
    const int pw = (int)ceilf(max_w * s);
    const int ph = (int)ceilf(max_h * s);
    const float fpx = font_size * s;
    const int fpx10 = (int)lroundf(fpx * 10.0f);
    const uint64_t key = compute_key(utf8, pw, ph, fpx10, rgb, align, vcenter, wrap, bold);

    ++ctx->tick;
    int slot = -1;
    uint32_t oldest_tick = UINT32_MAX;
    int oldest_slot = 0;
    for (unsigned i = 0; i < TEXT_CACHE_SLOTS; ++i) {
        if (ctx->cache[i].hash == key && ctx->cache[i].texture) {
            slot = (int)i;
            break;
        }
        if (!ctx->cache[i].texture) {
            oldest_slot = (int)i;
            oldest_tick = 0;
        } else if (ctx->cache[i].last_used < oldest_tick) {
            oldest_tick = ctx->cache[i].last_used;
            oldest_slot = (int)i;
        }
    }

    if (slot < 0) {
        slot = oldest_slot;
        if (ctx->cache[slot].texture) {
            SDL_DestroyTexture(ctx->cache[slot].texture);
            ctx->cache[slot].texture = NULL;
        }
        ctx->cache[slot].texture = rasterize_text(
            ctx->renderer, utf8, pw, ph, fpx, rgb, align, vcenter, wrap, bold);
        ctx->cache[slot].hash = key;
        ctx->cache[slot].tex_w = pw;
        ctx->cache[slot].tex_h = ph;
    }

    if (!ctx->cache[slot].texture) return;
    ctx->cache[slot].last_used = ctx->tick;
    SDL_SetTextureAlphaMod(ctx->cache[slot].texture, alpha);
    SDL_FRect dst = {
        floorf(x * s),
        floorf(y * s),
        (float)ctx->cache[slot].tex_w,
        (float)ctx->cache[slot].tex_h,
    };
    SDL_RenderTexture(ctx->renderer, ctx->cache[slot].texture, NULL, &dst);
}
