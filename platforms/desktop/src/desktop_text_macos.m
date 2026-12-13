#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>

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
    @autoreleasepool {
        NSString *str = [NSString stringWithUTF8String:utf8];
        if (!str || [str length] == 0) return NULL;

        CFStringRef font_name = bold ? CFSTR("PingFangSC-Medium") : CFSTR("PingFangSC-Regular");
        CTFontRef font = CTFontCreateWithName(font_name, (CGFloat)font_px, NULL);
        if (!font) {
            font = CTFontCreateUIFontForLanguage(
                bold ? kCTFontUIFontEmphasizedSystem : kCTFontUIFontSystem,
                (CGFloat)font_px, NULL);
        }
        if (!font) return NULL;

        CTTextAlignment ct_align = kCTTextAlignmentLeft;
        if (align == DESKTOP_TEXT_ALIGN_CENTER) ct_align = kCTTextAlignmentCenter;
        else if (align == DESKTOP_TEXT_ALIGN_RIGHT) ct_align = kCTTextAlignmentRight;

        CTLineBreakMode lb_mode = wrap ? kCTLineBreakByCharWrapping : kCTLineBreakByTruncatingTail;
        CGFloat line_spacing = wrap ? (CGFloat)(font_px * 0.18f) : 0.0;
        CTParagraphStyleSetting settings[3] = {
            { kCTParagraphStyleSpecifierAlignment, sizeof(ct_align), &ct_align },
            { kCTParagraphStyleSpecifierLineBreakMode, sizeof(lb_mode), &lb_mode },
            { kCTParagraphStyleSpecifierLineSpacingAdjustment, sizeof(line_spacing), &line_spacing },
        };
        CTParagraphStyleRef para = CTParagraphStyleCreate(settings, 3);

        CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
        CGFloat rgba[4] = {
            (CGFloat)((rgb >> 16) & 0xFFU) / 255.0,
            (CGFloat)((rgb >> 8) & 0xFFU) / 255.0,
            (CGFloat)(rgb & 0xFFU) / 255.0,
            1.0
        };
        CGColorRef cg_color = CGColorCreate(cs, rgba);

        NSDictionary *attrs = @{
            (NSString *)kCTFontAttributeName: (__bridge id)font,
            (NSString *)kCTForegroundColorAttributeName: (__bridge id)cg_color,
            (NSString *)kCTParagraphStyleAttributeName: (__bridge id)para,
        };
        NSAttributedString *attr_str = [[NSAttributedString alloc] initWithString:str attributes:attrs];

        uint8_t *pixels = (uint8_t *)calloc((size_t)box_w * (size_t)box_h, 4U);
        SDL_Texture *tex = NULL;
        if (pixels) {
            CGContextRef cg = CGBitmapContextCreate(
                pixels, (size_t)box_w, (size_t)box_h, 8, (size_t)box_w * 4U,
                cs, kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
            if (cg) {
                CGContextSetAllowsAntialiasing(cg, true);
                CGContextSetShouldAntialias(cg, true);
                CGContextSetAllowsFontSmoothing(cg, true);
                CGContextSetShouldSmoothFonts(cg, false); /* clean alpha on dark bg */
                CGContextSetTextMatrix(cg, CGAffineTransformIdentity);

                if (!wrap) {
                    CTLineRef line = CTLineCreateWithAttributedString(
                        (__bridge CFAttributedStringRef)attr_str);
                    if (line) {
                        double line_w = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
                        if (line_w > (double)box_w + 1.0) {
                            NSAttributedString *ell = [[NSAttributedString alloc] initWithString:@"…" attributes:attrs];
                            CTLineRef ell_line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)ell);
                            if (ell_line) {
                                CTLineRef trunc = CTLineCreateTruncatedLine(line, (double)box_w, kCTLineTruncationEnd, ell_line);
                                CFRelease(ell_line);
                                if (trunc) {
                                    CFRelease(line);
                                    line = trunc;
                                }
                            }
                        }
                        CGFloat ascent = 0.0, descent = 0.0, leading = 0.0;
                        double draw_w = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
                        CGFloat pen_x = 0.0;
                        if (align == DESKTOP_TEXT_ALIGN_CENTER) {
                            pen_x = floor(((CGFloat)box_w - (CGFloat)draw_w) * 0.5);
                        } else if (align == DESKTOP_TEXT_ALIGN_RIGHT) {
                            pen_x = floor((CGFloat)box_w - (CGFloat)draw_w);
                        }
                        if (pen_x < 0.0) pen_x = 0.0;
                        /* CoreGraphics y=0 is bottom; center visually using ascent/descent. */
                        CGFloat baseline_y;
                        if (vcenter) {
                            baseline_y = floor(((CGFloat)box_h - (ascent - descent)) * 0.5);
                        } else {
                            baseline_y = floor((CGFloat)box_h - ascent - 1.0);
                        }
                        if (baseline_y < descent) baseline_y = descent;
                        CGContextSetTextPosition(cg, pen_x, baseline_y);
                        CTLineDraw(line, cg);
                        CFRelease(line);
                    }
                } else {
                    CTFramesetterRef framesetter = CTFramesetterCreateWithAttributedString(
                        (__bridge CFAttributedStringRef)attr_str);
                    if (framesetter) {
                        CGSize fit = CTFramesetterSuggestFrameSizeWithConstraints(
                            framesetter, CFRangeMake(0, 0), NULL,
                            CGSizeMake((CGFloat)box_w, (CGFloat)box_h), NULL);
                        CGFloat draw_h = fit.height;
                        if (draw_h > (CGFloat)box_h) draw_h = (CGFloat)box_h;
                        CGFloat origin_y = 0.0;
                        if (vcenter) {
                            CGFloat top_pad = floor(((CGFloat)box_h - draw_h) * 0.5);
                            if (top_pad < 0.0) top_pad = 0.0;
                            origin_y = (CGFloat)box_h - top_pad - draw_h;
                            if (origin_y < 0.0) origin_y = 0.0;
                        } else {
                            origin_y = (CGFloat)box_h - draw_h;
                            if (origin_y < 0.0) origin_y = 0.0;
                        }
                        CGRect rect = CGRectMake(0.0, origin_y, (CGFloat)box_w, draw_h + 2.0);
                        CGPathRef path = CGPathCreateWithRect(rect, NULL);
                        CTFrameRef frame = CTFramesetterCreateFrame(
                            framesetter, CFRangeMake(0, 0), path, NULL);
                        if (frame) {
                            CTFrameDraw(frame, cg);
                            CFRelease(frame);
                        }
                        CGPathRelease(path);
                        CFRelease(framesetter);
                    }
                }
                CGContextRelease(cg);

                /* Un-premultiply RGB so SDL_BLENDMODE_BLEND blends crisp smooth edges cleanly. */
                const size_t count = (size_t)box_w * (size_t)box_h;
                for (size_t i = 0; i < count; ++i) {
                    uint8_t *p = pixels + i * 4U;
                    const uint8_t a = p[3];
                    if (a > 0U && a < 255U) {
                        p[0] = (uint8_t)((uint32_t)p[0] * 255U / a);
                        p[1] = (uint8_t)((uint32_t)p[1] * 255U / a);
                        p[2] = (uint8_t)((uint32_t)p[2] * 255U / a);
                    }
                }

                tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888,
                                        SDL_TEXTUREACCESS_STATIC, box_w, box_h);
                if (tex) {
                    SDL_UpdateTexture(tex, NULL, pixels, box_w * 4);
                    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
                    SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
                }
            }
            free(pixels);
        }

        CGColorRelease(cg_color);
        CGColorSpaceRelease(cs);
        CFRelease(para);
        CFRelease(font);
        return tex;
    }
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
