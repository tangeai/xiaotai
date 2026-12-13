#include "desktop_gfx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "icon_big.h"
#include "xiaotai_verification_code.h"

#define GFX_CACHE_SLOTS 96U
#define PI_F 3.14159265358979323846f

typedef struct {
    uint64_t hash;
    uint32_t last_used;
    int tex_w;
    int tex_h;
    SDL_Texture *texture;
} gfx_cache_entry_t;

struct desktop_gfx {
    SDL_Renderer *renderer;
    float scale;
    uint32_t tick;
    gfx_cache_entry_t cache[GFX_CACHE_SLOTS];
    SDL_Texture *wechat_icon_tex;
    SDL_Texture *wechat_qr_tex;
    SDL_Texture *face_tex;
    int face_tex_w, face_tex_h;
    uint64_t face_hash;
};

static inline uint8_t rgb_r(uint32_t rgb) { return (uint8_t)((rgb >> 16) & 0xFFU); }
static inline uint8_t rgb_g(uint32_t rgb) { return (uint8_t)((rgb >> 8) & 0xFFU); }
static inline uint8_t rgb_b(uint32_t rgb) { return (uint8_t)(rgb & 0xFFU); }

static uint64_t fnv1a(uint64_t h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float sd_rounded_box(float px, float py, float bx, float by, float r)
{
    float qx = fabsf(px) - bx + r;
    float qy = fabsf(py) - by + r;
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float inside = qx > qy ? qx : qy;
    if (inside > 0.0f) inside = 0.0f;
    return sqrtf(ox * ox + oy * oy) + inside - r;
}

static void cache_clear(desktop_gfx_t *gfx)
{
    for (unsigned i = 0; i < GFX_CACHE_SLOTS; ++i) {
        if (gfx->cache[i].texture) {
            SDL_DestroyTexture(gfx->cache[i].texture);
            gfx->cache[i].texture = NULL;
        }
        gfx->cache[i].hash = 0;
        gfx->cache[i].last_used = 0;
    }
    if (gfx->face_tex) {
        SDL_DestroyTexture(gfx->face_tex);
        gfx->face_tex = NULL;
    }
    gfx->face_hash = 0;
}

static SDL_Texture *build_wechat_icon_tex(SDL_Renderer *renderer)
{
    const unsigned w = XIAOTAI_WECHAT_CALL_BIG_WIDTH;
    const unsigned h = XIAOTAI_WECHAT_CALL_BIG_HEIGHT;
    uint8_t *rgba = (uint8_t *)calloc((size_t)w * (size_t)h, 4U);
    if (!rgba) return NULL;
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            uint8_t a = xiaotai_icon_alpha4(xiaotai_wechat_call_big, w, h, x, y);
            uint8_t *p = rgba + ((size_t)y * w + x) * 4U;
            p[0] = 255; p[1] = 255; p[2] = 255; p[3] = a;
        }
    }
    SDL_Texture *tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888,
                                         SDL_TEXTUREACCESS_STATIC, (int)w, (int)h);
    if (tex) {
        SDL_UpdateTexture(tex, NULL, rgba, (int)(w * 4U));
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
    }
    free(rgba);
    return tex;
}

/* Exact 37x37 XiaoTai WeChat QR matrix from starter_product.c lines 2306-2317. */
static const uint64_t k_wechat_qr_rows[37] = {
    0x1fd8daaf7fULL,0x1057ecf141ULL,0x175eadfd5dULL,0x1753a3fe5dULL,
    0x175729535dULL,0x1056c09c41ULL,0x1fd555557fULL,0x00045f3800ULL,
    0x1d36e8b3f9ULL,0x0fa7057714ULL,0x1002b9eb5eULL,0x1fc99b0515ULL,
    0x10c5c58ec8ULL,0x133ea9d89cULL,0x1f2a1d8e6aULL,0x1690e869b7ULL,
    0x0cf5668aceULL,0x04f6e2502dULL,0x12690f4043ULL,0x1346ddeb09ULL,
    0x07dd981a58ULL,0x150a82641aULL,0x129aa0c6ffULL,0x17a3150ca4ULL,
    0x081afa6ffcULL,0x03576e3887ULL,0x18b204f24bULL,0x17894d2529ULL,
    0x11f3c8e6d5ULL,0x15142e4b00ULL,0x11578eb37fULL,0x091aa8c741ULL,
    0x19fbbd4b5dULL,0x0c68502f5dULL,0x1905220c5dULL,0x1f7c02d041ULL,
    0x10dd1b777fULL,
};

static SDL_Texture *build_wechat_qr_tex(SDL_Renderer *renderer)
{
    const int dim = 136;
    uint8_t *rgba = (uint8_t *)malloc((size_t)dim * (size_t)dim * 4U);
    if (!rgba) return NULL;
    memset(rgba, 255, (size_t)dim * (size_t)dim * 4U);
    for (unsigned y = 0; y < 37U; ++y) {
        for (unsigned x = 0; x < 37U; ++x) {
            if ((k_wechat_qr_rows[y] & (1ULL << x)) == 0U) continue;
            for (unsigned dy = 0; dy < 3U; ++dy) {
                for (unsigned dx = 0; dx < 3U; ++dx) {
                    int px = 12 + (int)(x * 3U + dx);
                    int py = 12 + (int)(y * 3U + dy);
                    uint8_t *p = rgba + ((size_t)py * (size_t)dim + (size_t)px) * 4U;
                    p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 255;
                }
            }
        }
    }
    SDL_Texture *tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888,
                                         SDL_TEXTUREACCESS_STATIC, dim, dim);
    if (tex) {
        SDL_UpdateTexture(tex, NULL, rgba, dim * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_NEAREST);
    }
    free(rgba);
    return tex;
}

desktop_gfx_t *desktop_gfx_create(SDL_Renderer *renderer, float scale_px_per_unit)
{
    desktop_gfx_t *gfx = (desktop_gfx_t *)calloc(1, sizeof(*gfx));
    if (!gfx) return NULL;
    gfx->renderer = renderer;
    gfx->scale = scale_px_per_unit > 0.5f ? scale_px_per_unit : 2.0f;
    gfx->wechat_icon_tex = build_wechat_icon_tex(renderer);
    gfx->wechat_qr_tex = build_wechat_qr_tex(renderer);
    return gfx;
}

void desktop_gfx_destroy(desktop_gfx_t *gfx)
{
    if (!gfx) return;
    cache_clear(gfx);
    if (gfx->wechat_icon_tex) SDL_DestroyTexture(gfx->wechat_icon_tex);
    if (gfx->wechat_qr_tex) SDL_DestroyTexture(gfx->wechat_qr_tex);
    free(gfx);
}

void desktop_gfx_set_scale(desktop_gfx_t *gfx, float scale_px_per_unit)
{
    if (!gfx || scale_px_per_unit <= 0.5f) return;
    if (fabsf(gfx->scale - scale_px_per_unit) > 0.05f) {
        cache_clear(gfx);
        gfx->scale = scale_px_per_unit;
    }
}

void desktop_gfx_fill_bg(desktop_gfx_t *gfx, uint32_t rgb)
{
    if (!gfx || !gfx->renderer) return;
    SDL_SetRenderDrawColor(gfx->renderer, rgb_r(rgb), rgb_g(rgb), rgb_b(rgb), 255);
    SDL_RenderClear(gfx->renderer);
}

static gfx_cache_entry_t *cache_lookup_or_alloc(desktop_gfx_t *gfx, uint64_t key, bool *hit)
{
    ++gfx->tick;
    int oldest = 0;
    uint32_t oldest_tick = UINT32_MAX;
    for (unsigned i = 0; i < GFX_CACHE_SLOTS; ++i) {
        if (gfx->cache[i].hash == key && gfx->cache[i].texture) {
            gfx->cache[i].last_used = gfx->tick;
            *hit = true;
            return &gfx->cache[i];
        }
        if (!gfx->cache[i].texture) {
            oldest = (int)i;
            oldest_tick = 0;
        } else if (gfx->cache[i].last_used < oldest_tick) {
            oldest_tick = gfx->cache[i].last_used;
            oldest = (int)i;
        }
    }
    if (gfx->cache[oldest].texture) {
        SDL_DestroyTexture(gfx->cache[oldest].texture);
        gfx->cache[oldest].texture = NULL;
    }
    gfx->cache[oldest].hash = key;
    gfx->cache[oldest].last_used = gfx->tick;
    *hit = false;
    return &gfx->cache[oldest];
}

void desktop_gfx_rounded_rect(desktop_gfx_t *gfx,
                              float x, float y, float w, float h, float radius,
                              uint32_t fill_rgb, uint8_t fill_a,
                              uint32_t border_rgb, uint8_t border_a, float border_w)
{
    if (!gfx || !gfx->renderer || w <= 0.5f || h <= 0.5f) return;
    const float s = gfx->scale;
    const int pw = (int)lroundf(w * s);
    const int ph = (int)lroundf(h * s);
    if (pw <= 0 || ph <= 0) return;

    float pr = radius * s;
    const float max_r = 0.5f * (float)(pw < ph ? pw : ph);
    if (pr > max_r) pr = max_r;
    const float pbw = border_a > 0 && border_w > 0.0f ? border_w * s : 0.0f;

    uint32_t key_data[8] = {
        0x52454354U, (uint32_t)pw, (uint32_t)ph,
        (uint32_t)lroundf(pr * 10.0f),
        fill_rgb, ((uint32_t)fill_a << 8) | border_a,
        border_rgb, (uint32_t)lroundf(pbw * 10.0f),
    };
    uint64_t key = fnv1a(14695981039346656037ULL, key_data, sizeof(key_data));
    if (key == 0) key = 1ULL;

    bool hit = false;
    gfx_cache_entry_t *entry = cache_lookup_or_alloc(gfx, key, &hit);
    if (!hit) {
        uint8_t *rgba = (uint8_t *)calloc((size_t)pw * (size_t)ph, 4U);
        if (rgba) {
            const float cx = 0.5f * (float)pw;
            const float cy = 0.5f * (float)ph;
            const float bx = cx - 0.5f;
            const float by = cy - 0.5f;
            const float fr = (float)rgb_r(fill_rgb), fg = (float)rgb_g(fill_rgb), fb = (float)rgb_b(fill_rgb);
            const float fa = (float)fill_a / 255.0f;
            const float br = (float)rgb_r(border_rgb), bg = (float)rgb_g(border_rgb), bb = (float)rgb_b(border_rgb);
            const float ba = (float)border_a / 255.0f;

            for (int py = 0; py < ph; ++py) {
                for (int px = 0; px < pw; ++px) {
                    const float d = sd_rounded_box((float)px + 0.5f - cx, (float)py + 0.5f - cy, bx, by, pr);
                    const float outer_cov = clampf(0.5f - d, 0.0f, 1.0f);
                    if (outer_cov <= 0.0f) continue;

                    float r_out = fr, g_out = fg, b_out = fb, a_out = fa * outer_cov;
                    if (pbw > 0.0f) {
                        const float inner_cov = clampf(0.5f - (d + pbw), 0.0f, 1.0f);
                        const float ring = outer_cov - inner_cov;
                        const float src_a = ba * ring;
                        const float dst_a = fa * inner_cov;
                        const float total_a = src_a + dst_a;
                        if (total_a > 1e-4f) {
                            r_out = (br * src_a + fr * dst_a) / total_a;
                            g_out = (bg * src_a + fg * dst_a) / total_a;
                            b_out = (bb * src_a + fb * dst_a) / total_a;
                            a_out = total_a;
                        } else {
                            a_out = 0.0f;
                        }
                    }
                    uint8_t *p = rgba + ((size_t)py * (size_t)pw + (size_t)px) * 4U;
                    p[0] = (uint8_t)clampf(r_out, 0.0f, 255.0f);
                    p[1] = (uint8_t)clampf(g_out, 0.0f, 255.0f);
                    p[2] = (uint8_t)clampf(b_out, 0.0f, 255.0f);
                    p[3] = (uint8_t)clampf(a_out * 255.0f, 0.0f, 255.0f);
                }
            }
            entry->texture = SDL_CreateTexture(gfx->renderer, SDL_PIXELFORMAT_ABGR8888,
                                               SDL_TEXTUREACCESS_STATIC, pw, ph);
            if (entry->texture) {
                SDL_UpdateTexture(entry->texture, NULL, rgba, pw * 4);
                SDL_SetTextureBlendMode(entry->texture, SDL_BLENDMODE_BLEND);
            }
            entry->tex_w = pw;
            entry->tex_h = ph;
            free(rgba);
        }
    }
    if (entry->texture) {
        SDL_FRect dst = {floorf(x * s), floorf(y * s), (float)entry->tex_w, (float)entry->tex_h};
        SDL_RenderTexture(gfx->renderer, entry->texture, NULL, &dst);
    }
}

void desktop_gfx_circle(desktop_gfx_t *gfx,
                        float cx, float cy, float radius,
                        uint32_t fill_rgb, uint8_t fill_a,
                        uint32_t border_rgb, uint8_t border_a, float border_w)
{
    desktop_gfx_rounded_rect(gfx, cx - radius, cy - radius, radius * 2.0f, radius * 2.0f,
                             radius, fill_rgb, fill_a, border_rgb, border_a, border_w);
}

void desktop_gfx_robot_mark(desktop_gfx_t *gfx, float x, float y)
{
    /* Exact S3 header mark: 20x20 rounded cyan square (r=6) + two 3x5 dark pill eyes. */
    desktop_gfx_rounded_rect(gfx, x, y, 20.0f, 20.0f, 6.0f, 0x72DEF8, 255, 0, 0, 0.0f);
    desktop_gfx_rounded_rect(gfx, x + 4.0f, y + 7.0f, 3.0f, 5.0f, 1.5f, 0x07151C, 255, 0, 0, 0.0f);
    desktop_gfx_rounded_rect(gfx, x + 13.0f, y + 7.0f, 3.0f, 5.0f, 1.5f, 0x07151C, 255, 0, 0, 0.0f);
}

void desktop_gfx_wechat_source_mark(desktop_gfx_t *gfx, float x, float y)
{
    /* Exact S3 render_contacts WeChat source icon: 20x20 green square + double white bubbles. */
    desktop_gfx_rounded_rect(gfx, x, y, 20.0f, 20.0f, 6.0f, 0x55C98A, 255, 0, 0, 0.0f);
    desktop_gfx_rounded_rect(gfx, x + 3.0f, y + 4.0f, 10.0f, 8.0f, 4.0f, 0xFFFFFF, 255, 0, 0, 0.0f);
    desktop_gfx_rounded_rect(gfx, x + 9.0f, y + 9.0f, 8.0f, 7.0f, 3.5f, 0xFFFFFF, 255, 0, 0, 0.0f);
}

void desktop_gfx_wifi_icon(desktop_gfx_t *gfx, float x, float y, uint32_t rgb)
{
    if (!gfx || !gfx->renderer) return;
    const float s = gfx->scale;
    const int pw = (int)lroundf(22.0f * s);
    const int ph = (int)lroundf(24.0f * s);
    uint32_t key_data[4] = {0x57494649U, (uint32_t)pw, (uint32_t)ph, rgb};
    uint64_t key = fnv1a(14695981039346656037ULL, key_data, sizeof(key_data));
    bool hit = false;
    gfx_cache_entry_t *entry = cache_lookup_or_alloc(gfx, key, &hit);
    if (!hit) {
        uint8_t *rgba = (uint8_t *)calloc((size_t)pw * (size_t)ph, 4U);
        if (rgba) {
            const float cx = 11.0f * s;
            const float cy = 18.0f * s;
            const float stroke = 1.65f * s;
            const float radii[3] = {4.8f * s, 8.6f * s, 12.4f * s};
            const float dot_r = 1.85f * s;
            const uint8_t cr = rgb_r(rgb), cg = rgb_g(rgb), cb = rgb_b(rgb);
            for (int py = 0; py < ph; ++py) {
                for (int px = 0; px < pw; ++px) {
                    const float dx = (float)px + 0.5f - cx;
                    const float dy = (float)py + 0.5f - cy;
                    const float dist = sqrtf(dx * dx + dy * dy);
                    float cov = clampf(dot_r + 0.5f - dist, 0.0f, 1.0f);
                    if (dy < 0.0f) {
                        const float angle = atan2f(-dy, dx); /* PI/2 is straight up */
                        const float half_span = 0.78f; /* ~45 deg each side */
                        const float ang_dist = fabsf(angle - (PI_F * 0.5f));
                        for (int k = 0; k < 3; ++k) {
                            const float rd = fabsf(dist - radii[k]) - stroke * 0.5f;
                            const float arc_edge = (ang_dist - half_span) * radii[k];
                            const float d = rd > arc_edge ? rd : arc_edge;
                            const float c = clampf(0.5f - d, 0.0f, 1.0f);
                            if (c > cov) cov = c;
                        }
                    }
                    if (cov > 0.0f) {
                        uint8_t *p = rgba + ((size_t)py * (size_t)pw + (size_t)px) * 4U;
                        p[0] = cr; p[1] = cg; p[2] = cb;
                        p[3] = (uint8_t)clampf(cov * 255.0f, 0.0f, 255.0f);
                    }
                }
            }
            entry->texture = SDL_CreateTexture(gfx->renderer, SDL_PIXELFORMAT_ABGR8888,
                                               SDL_TEXTUREACCESS_STATIC, pw, ph);
            if (entry->texture) {
                SDL_UpdateTexture(entry->texture, NULL, rgba, pw * 4);
                SDL_SetTextureBlendMode(entry->texture, SDL_BLENDMODE_BLEND);
            }
            entry->tex_w = pw;
            entry->tex_h = ph;
            free(rgba);
        }
    }
    if (entry->texture) {
        SDL_FRect dst = {floorf(x * s), floorf(y * s), (float)entry->tex_w, (float)entry->tex_h};
        SDL_RenderTexture(gfx->renderer, entry->texture, NULL, &dst);
    }
}

static float sd_segment(float px, float py, float ax, float ay, float bx, float by)
{
    float pax = px - ax, pay = py - ay;
    float bax = bx - ax, bay = by - ay;
    float denom = bax * bax + bay * bay;
    float h = denom > 1e-6f ? clampf((pax * bax + pay * bay) / denom, 0.0f, 1.0f) : 0.0f;
    float dx = pax - bax * h, dy = pay - bay * h;
    return sqrtf(dx * dx + dy * dy);
}

void desktop_gfx_chevron_left(desktop_gfx_t *gfx, float cx, float cy, uint32_t rgb)
{
    if (!gfx || !gfx->renderer) return;
    const float s = gfx->scale;
    const int pw = (int)lroundf(18.0f * s);
    const int ph = (int)lroundf(18.0f * s);
    uint32_t key_data[4] = {0x43484556U, (uint32_t)pw, (uint32_t)ph, rgb};
    uint64_t key = fnv1a(14695981039346656037ULL, key_data, sizeof(key_data));
    bool hit = false;
    gfx_cache_entry_t *entry = cache_lookup_or_alloc(gfx, key, &hit);
    if (!hit) {
        uint8_t *rgba = (uint8_t *)calloc((size_t)pw * (size_t)ph, 4U);
        if (rgba) {
            const float x_tip = 5.5f * s;
            const float x_end = 12.0f * s;
            const float y_mid = 9.0f * s;
            const float y_top = 3.2f * s;
            const float y_bot = 14.8f * s;
            const float radius = 1.25f * s;
            const uint8_t cr = rgb_r(rgb), cg = rgb_g(rgb), cb = rgb_b(rgb);
            for (int py = 0; py < ph; ++py) {
                for (int px = 0; px < pw; ++px) {
                    const float fx = (float)px + 0.5f, fy = (float)py + 0.5f;
                    const float d1 = sd_segment(fx, fy, x_end, y_top, x_tip, y_mid) - radius;
                    const float d2 = sd_segment(fx, fy, x_tip, y_mid, x_end, y_bot) - radius;
                    const float d = d1 < d2 ? d1 : d2;
                    const float cov = clampf(0.5f - d, 0.0f, 1.0f);
                    if (cov > 0.0f) {
                        uint8_t *p = rgba + ((size_t)py * (size_t)pw + (size_t)px) * 4U;
                        p[0] = cr; p[1] = cg; p[2] = cb;
                        p[3] = (uint8_t)clampf(cov * 255.0f, 0.0f, 255.0f);
                    }
                }
            }
            entry->texture = SDL_CreateTexture(gfx->renderer, SDL_PIXELFORMAT_ABGR8888,
                                               SDL_TEXTUREACCESS_STATIC, pw, ph);
            if (entry->texture) {
                SDL_UpdateTexture(entry->texture, NULL, rgba, pw * 4);
                SDL_SetTextureBlendMode(entry->texture, SDL_BLENDMODE_BLEND);
            }
            entry->tex_w = pw;
            entry->tex_h = ph;
            free(rgba);
        }
    }
    if (entry->texture) {
        SDL_FRect dst = {
            floorf((cx - 9.0f) * s),
            floorf((cy - 9.0f) * s),
            (float)entry->tex_w,
            (float)entry->tex_h,
        };
        SDL_RenderTexture(gfx->renderer, entry->texture, NULL, &dst);
    }
}

void desktop_gfx_wechat_call_button(desktop_gfx_t *gfx, float x, float y,
                                    bool enabled, bool hovered)
{
    if (!gfx || !gfx->renderer) return;
    /* Exact S3 make_home_wechat_button: 48x48 circle at (264, 134), shared icon_big.h A4 artwork. */
    const uint32_t bg = !enabled ? 0x152724U :
                        hovered ? XIAOTAI_WECHAT_CALL_PRESSED : XIAOTAI_WECHAT_CALL_BACKGROUND;
    const uint32_t border = !enabled ? 0x29443EU : XIAOTAI_WECHAT_CALL_BORDER;
    desktop_gfx_circle(gfx, x + 24.0f, y + 24.0f, 24.0f, bg, 255, border, 255, 1.0f);
    if (gfx->wechat_icon_tex) {
        const float s = gfx->scale;
        const uint8_t fg_r = enabled ? 255 : 108;
        const uint8_t fg_g = enabled ? 255 : 136;
        const uint8_t fg_b = enabled ? 255 : 126;
        SDL_SetTextureColorMod(gfx->wechat_icon_tex, fg_r, fg_g, fg_b);
        SDL_SetTextureAlphaMod(gfx->wechat_icon_tex, enabled ? 255 : 170);
        const float icon_sz = 28.0f * s;
        SDL_FRect dst = {
            floorf((x + 10.0f) * s),
            floorf((y + 10.0f) * s),
            icon_sz,
            icon_sz,
        };
        SDL_RenderTexture(gfx->renderer, gfx->wechat_icon_tex, NULL, &dst);
    }
}

void desktop_gfx_menu_dots_button(desktop_gfx_t *gfx, float x, float y, bool hovered)
{
    if (!gfx || !gfx->renderer) return;
    /* Exact S3 make_home_menu_button: 48x48 transparent circle at (264, 186) with 3 cyan 5x5 dots. */
    if (hovered) {
        desktop_gfx_circle(gfx, x + 24.0f, y + 24.0f, 24.0f, 0x17313D, 140, 0x2C5466, 160, 1.0f);
    }
    for (int i = 0; i < 3; ++i) {
        desktop_gfx_circle(gfx, x + 13.5f + (float)i * 10.0f, y + 23.5f, 2.6f,
                           0x72DEF8, 215, 0, 0, 0.0f);
    }
}

void desktop_gfx_wechat_qr(desktop_gfx_t *gfx, float x, float y, float size)
{
    if (!gfx || !gfx->renderer || !gfx->wechat_qr_tex) return;
    const float s = gfx->scale;
    SDL_FRect dst = {floorf(x * s), floorf(y * s), floorf(size * s), floorf(size * s)};
    SDL_RenderTexture(gfx->renderer, gfx->wechat_qr_tex, NULL, &dst);
}

typedef struct {
    SDL_Renderer *renderer;
    float ox, oy;
    uint32_t rgb;
} code_fill_ctx_t;

static void code_fill_cb(void *context, int x, int y, int w, int h)
{
    code_fill_ctx_t *c = (code_fill_ctx_t *)context;
    SDL_SetRenderDrawColor(c->renderer, rgb_r(c->rgb), rgb_g(c->rgb), rgb_b(c->rgb), 255);
    SDL_FRect rect = {c->ox + (float)x, c->oy + (float)y, (float)w, (float)h};
    SDL_RenderFillRect(c->renderer, &rect);
}

void desktop_gfx_verification_code(desktop_gfx_t *gfx, float x, float y, float w, float h,
                                   const char *code, uint32_t rgb)
{
    if (!gfx || !gfx->renderer) return;
    const float s = gfx->scale;
    code_fill_ctx_t ctx = {
        .renderer = gfx->renderer,
        .ox = floorf(x * s),
        .oy = floorf(y * s),
        .rgb = rgb,
    };
    xiaotai_verification_code_draw(code, (int)lroundf(w * s), (int)lroundf(h * s),
                                   code_fill_cb, &ctx);
}

static void paint_sdf_part(uint8_t *rgba, int pw, int ph,
                           float cx, float cy, float bw, float bh,
                           float radius, float angle_deg,
                           uint32_t rgb)
{
    const float rad = angle_deg * (PI_F / 180.0f);
    const float cs = cosf(-rad), sn = sinf(-rad);
    const float hx = bw * 0.5f, hy = bh * 0.5f;
    float r = radius;
    const float max_r = hx < hy ? hx : hy;
    if (r > max_r) r = max_r;
    const float bound = sqrtf(hx * hx + hy * hy) + 2.0f;
    int x0 = (int)floorf(cx - bound), x1 = (int)ceilf(cx + bound);
    int y0 = (int)floorf(cy - bound), y1 = (int)ceilf(cy + bound);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > pw) x1 = pw;
    if (y1 > ph) y1 = ph;

    const float cr = (float)rgb_r(rgb), cg = (float)rgb_g(rgb), cb = (float)rgb_b(rgb);
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            const float dx = (float)px + 0.5f - cx;
            const float dy = (float)py + 0.5f - cy;
            const float rx = dx * cs - dy * sn;
            const float ry = dx * sn + dy * cs;
            const float d = sd_rounded_box(rx, ry, hx, hy, r);
            const float cov = clampf(0.5f - d, 0.0f, 1.0f);
            if (cov <= 0.0f) continue;
            uint8_t *p = rgba + ((size_t)py * (size_t)pw + (size_t)px) * 4U;
            const float inv = 1.0f - cov;
            p[0] = (uint8_t)clampf(cr * cov + (float)p[0] * inv, 0.0f, 255.0f);
            p[1] = (uint8_t)clampf(cg * cov + (float)p[1] * inv, 0.0f, 255.0f);
            p[2] = (uint8_t)clampf(cb * cov + (float)p[2] * inv, 0.0f, 255.0f);
            p[3] = 255;
        }
    }
}

void desktop_gfx_face(desktop_gfx_t *gfx,
                      float x, float y, float w, float h,
                      const desktop_expression_geometry_t *geom,
                      uint32_t dot_columns,
                      uint32_t bg_rgb)
{
    if (!gfx || !gfx->renderer || !geom) return;
    const float s = gfx->scale;
    const int pw = (int)lroundf(w * s);
    const int ph = (int)lroundf(h * s);
    if (pw <= 0 || ph <= 0) return;

    uint64_t hash = 14695981039346656037ULL;
    hash = fnv1a(hash, geom, sizeof(*geom));
    hash = fnv1a(hash, &dot_columns, sizeof(dot_columns));
    hash = fnv1a(hash, &bg_rgb, sizeof(bg_rgb));
    hash = fnv1a(hash, &pw, sizeof(pw));
    hash = fnv1a(hash, &ph, sizeof(ph));

    if (!gfx->face_tex || gfx->face_tex_w != pw || gfx->face_tex_h != ph || gfx->face_hash != hash) {
        uint8_t *rgba = (uint8_t *)malloc((size_t)pw * (size_t)ph * 4U);
        if (!rgba) return;
        const uint8_t br = rgb_r(bg_rgb), bg = rgb_g(bg_rgb), bb = rgb_b(bg_rgb);
        for (int i = 0; i < pw * ph; ++i) {
            rgba[i * 4 + 0] = br;
            rgba[i * 4 + 1] = bg;
            rgba[i * 4 + 2] = bb;
            rgba[i * 4 + 3] = 255;
        }
        /* Logical face canvas is 220x108 (exact starter_product.c FACE_CANVAS_W x FACE_CANVAS_H). */
        const float sx = (float)pw / 220.0f;
        const float sy = (float)ph / 108.0f;
        const float sr = sx < sy ? sx : sy;

        paint_sdf_part(rgba, pw, ph,
                       ((float)geom->left_x + (float)geom->left_w * 0.5f) * sx,
                       ((float)geom->left_y + (float)geom->left_h * 0.5f) * sy,
                       (float)geom->left_w * sx, (float)geom->left_h * sy,
                       (float)geom->eye_radius * sr, (float)geom->left_angle * 0.1f,
                       geom->color);
        paint_sdf_part(rgba, pw, ph,
                       ((float)geom->right_x + (float)geom->right_w * 0.5f) * sx,
                       ((float)geom->right_y + (float)geom->right_h * 0.5f) * sy,
                       (float)geom->right_w * sx, (float)geom->right_h * sy,
                       (float)geom->eye_radius * sr, (float)geom->right_angle * 0.1f,
                       geom->color);

        if (geom->dot_mouth) {
            /* Exact S3 draw_dot_mouth(): 7 columns x up to 7 rows, 3 cyan / 2 green / 2 amber. */
            static const uint32_t k_dot_palette[7] = {
                0x55B8C4, 0x55B8C4, 0x55B8C4,
                0x72C79B, 0x72C79B,
                0xD8B66A, 0xD8B66A,
            };
            const float mx = (float)geom->mouth_x;
            const float my = (float)geom->mouth_y;
            for (unsigned col = 0; col < 7U; ++col) {
                unsigned height = (dot_columns >> (col * 4U)) & 15U;
                if (height > 7U) height = 7U;
                if (height == 0U) height = 1U;
                for (unsigned row = 0; row < height; ++row) {
                    const float dx = mx + 6.0f + (float)col * 9.0f;
                    const float dy = my + 32.0f - (float)row * 5.0f;
                    paint_sdf_part(rgba, pw, ph,
                                   (dx + 2.0f) * sx, (dy + 2.0f) * sy,
                                   4.0f * sx, 4.0f * sy, 1.0f * sr, 0.0f,
                                   k_dot_palette[row]);
                }
            }
        } else {
            paint_sdf_part(rgba, pw, ph,
                           ((float)geom->mouth_x + (float)geom->mouth_w * 0.5f) * sx,
                           ((float)geom->mouth_y + (float)geom->mouth_h * 0.5f) * sy,
                           (float)geom->mouth_w * sx, (float)geom->mouth_h * sy,
                           (float)geom->mouth_radius * sr, 0.0f,
                           geom->color);
        }

        if (!gfx->face_tex || gfx->face_tex_w != pw || gfx->face_tex_h != ph) {
            if (gfx->face_tex) SDL_DestroyTexture(gfx->face_tex);
            gfx->face_tex = SDL_CreateTexture(gfx->renderer, SDL_PIXELFORMAT_ABGR8888,
                                              SDL_TEXTUREACCESS_STREAMING, pw, ph);
            gfx->face_tex_w = pw;
            gfx->face_tex_h = ph;
        }
        if (gfx->face_tex) {
            SDL_UpdateTexture(gfx->face_tex, NULL, rgba, pw * 4);
            gfx->face_hash = hash;
        }
        free(rgba);
    }

    if (gfx->face_tex) {
        SDL_FRect dst = {floorf(x * s), floorf(y * s), (float)gfx->face_tex_w, (float)gfx->face_tex_h};
        SDL_RenderTexture(gfx->renderer, gfx->face_tex, NULL, &dst);
    }
}
