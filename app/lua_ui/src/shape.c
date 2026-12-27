// SPDX-License-Identifier: MIT
/* Rasterise an SVG path subset once into an 8-bit mask. Drawing, moving and
 * tinting it afterwards is an ordinary LVGL image. Fill uses signed area
 * coverage, a stroke uses the distance to the nearest segment. */
#include <math.h>
#include <stdlib.h>
#include "internal.h"

typedef struct { float x0, y0, x1, y1; } edge_t;
typedef struct { lua_State *L; edge_t *e; int n, cap; bool stroke; float half, x, y, sx, sy; bool open; uint32_t work; } path_t;
/* Eight points looked at cost one instruction. Paid while drawing, so that the
 * budgets and the main key also end a picture that is half done. */
static void spend(path_t *p, int points)
{
    p->work += (uint32_t)points; if (p->work >= 4096) { const uint32_t w = p->work; p->work = w % 8; lu_charge(p->L, w / 8); }
}

static void edge(path_t *p, float x0, float y0, float x1, float y1)
{
    if (p->n == p->cap) luaL_error(p->L, "图形太复杂（最多 %d 段）", p->cap);
    p->e[p->n++] = (edge_t){x0, y0, x1, y1};
}
static void line(path_t *p, float x, float y)
{
    if (!p->stroke || x != p->x || y != p->y) edge(p, p->x, p->y, x, y);
    p->x = x; p->y = y;
}
static void cubic(path_t *p, float x1, float y1, float x2, float y2, float x, float y)
{
    const float x0 = p->x, y0 = p->y, d = fabsf(x1 - x0) + fabsf(y1 - y0) + fabsf(x2 - x1) + fabsf(y2 - y1) + fabsf(x - x2) + fabsf(y - y2);
    int n = (int)(sqrtf(d) * 1.1f) + 2; if (n > 24) n = 24;
    for (int i = 1; i <= n; ++i) {
        const float t = (float)i / (float)n, u = 1 - t, a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, e = t * t * t;
        line(p, a * x0 + b * x1 + c * x2 + e * x, a * y0 + b * y1 + c * y2 + e * y);
    }
}
static void close_path(path_t *p) { if (p->open && (p->x != p->sx || p->y != p->sy)) line(p, p->sx, p->sy); }

static const char *number(path_t *p, const char *s, float *out)
{
    while (*s == ' ' || *s == ',' || *s == '\n' || *s == '\t' || *s == '\r') ++s;
    char *end; *out = strtof(s, &end);
    if (end == s || !(fabsf(*out) < 100000.f)) { char near[13]; lv_strlcpy(near, s, sizeof near); luaL_error(p->L, "图形路径在 \"%s\" 处少一个数字", near); }
    return end;
}
static void parse(path_t *p, const char *s, float kx, float ky)
{
    static const char ops[] = "MLHVCQOZ"; static const uint8_t need[] = {2, 2, 1, 1, 6, 4, 3, 0};
    char op = 0;
    for (;;) {
        while (*s == ' ' || *s == ',' || *s == '\n' || *s == '\t' || *s == '\r') ++s;
        if (!*s) break;
        if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z')) op = *s++;
        else if (op == 'M') op = 'L'; else if (op == 'm') op = 'l';
        const bool rel = op >= 'a'; const char up = rel ? (char)(op - 32) : op; const char *at = op ? strchr(ops, up) : NULL;
        if (!at) luaL_error(p->L, "图形路径不认识 \"%c\"", op ? op : *s);
        float v[6] = {0}; const int n = need[at - ops];
        for (int i = 0; i < n; ++i) {
            s = number(p, s, &v[i]);
            const bool vertical = up == 'V' || (up != 'H' && i % 2);
            if (up == 'O' && i == 2) v[i] *= (kx + ky) / 2;
            else v[i] = v[i] * (vertical ? ky : kx) + (rel ? vertical ? p->y : p->x : 0);
        }
        switch (up) {
        case 'M': if (!p->stroke) close_path(p); p->x = p->sx = v[0]; p->y = p->sy = v[1]; p->open = true; break;
        case 'L': line(p, v[0], v[1]); break;
        case 'H': line(p, v[0], p->y); break;
        case 'V': line(p, p->x, v[0]); break;
        case 'C': cubic(p, v[0], v[1], v[2], v[3], v[4], v[5]); break;
        case 'Q': cubic(p, p->x + (v[0] - p->x) * 2 / 3, p->y + (v[1] - p->y) * 2 / 3, v[2] + (v[0] - v[2]) * 2 / 3, v[3] + (v[1] - v[3]) * 2 / 3, v[2], v[3]); break;
        case 'O': {
            if (!p->stroke) close_path(p);
            const float r = v[2], k = r * 0.5522848f, x = v[0], y = v[1];
            p->x = p->sx = x + r; p->y = p->sy = y; p->open = true;
            cubic(p, x + r, y + k, x + k, y + r, x, y + r); cubic(p, x - k, y + r, x - r, y + k, x - r, y);
            cubic(p, x - r, y - k, x - k, y - r, x, y - r); cubic(p, x + k, y - r, x + r, y - k, x + r, y); break;
        }
        default: close_path(p); op = 0; break;
        }
    }
    if (!p->stroke) close_path(p);
}
static float limit(float v, float hi) { return !(v > 0) ? 0 : v > hi ? hi : v; } /* also when v is not a number */
static void row(path_t *p, int y, float *a, int w)
{
    for (int i = 0; i < p->n; ++i) {
        edge_t e = p->e[i]; float dir = 1;
        if (e.y0 > e.y1) { e = (edge_t){e.x1, e.y1, e.x0, e.y0}; dir = -1; }
        if (!(e.y1 - e.y0 > 1e-6f)) continue; /* covers nothing, and its slope may be infinite */
        if (e.y1 <= (float)y || e.y0 >= (float)(y + 1)) continue;
        const float top = e.y0 > (float)y ? e.y0 : (float)y, bottom = e.y1 < (float)(y + 1) ? e.y1 : (float)(y + 1), slope = (e.x1 - e.x0) / (e.y1 - e.y0);
        float xa = limit(e.x0 + (top - e.y0) * slope, (float)w), xb = limit(e.x0 + (bottom - e.y0) * slope, (float)w);
        const float d = (bottom - top) * dir; if (xa > xb) { const float t = xa; xa = xb; xb = t; }
        const int i0 = (int)xa, i1 = (int)ceilf(xb); spend(p, i1 - i0);
        if (i1 <= i0 + 1) { const float m = (xa + xb) / 2 - (float)i0; a[i0] += d * (1 - m); a[i0 + 1] += d * m; continue; }
        const float s = 1 / (xb - xa), f0 = xa - (float)i0, a0 = 0.5f * s * (1 - f0) * (1 - f0), f1 = xb - (float)i1 + 1, am = 0.5f * s * f1 * f1;
        a[i0] += d * a0;
        if (i1 == i0 + 2) a[i0 + 1] += d * (1 - a0 - am);
        else {
            const float a1 = s * (1.5f - f0); a[i0 + 1] += d * (a1 - a0);
            for (int x = i0 + 2; x < i1 - 1; ++x) a[x] += d * s;
            const float a2 = a1 + (float)(i1 - i0 - 3) * s; a[i1 - 1] += d * (1 - a2 - am);
        }
        a[i1] += d * am;
    }
}
/* Round caps and joins fall out of the distance. In each row only the points
 * that can be near enough are looked at: those around the part of the segment
 * that passes within r of this row. */
static void stroke_segment(path_t *p, const edge_t *e, uint8_t *px, int w, int h)
{
    const float r = p->half, dx = e->x1 - e->x0, dy = e->y1 - e->y0, len = dx * dx + dy * dy, reach = r + 1;
    const int ya = (int)limit(floorf((e->y0 < e->y1 ? e->y0 : e->y1) - reach), (float)h), yb = (int)limit(ceilf((e->y0 > e->y1 ? e->y0 : e->y1) + reach), (float)h);
    spend(p, 64);
    for (int y = ya; y < yb; ++y) {
        const float ay = (float)y + 0.5f - e->y0; float t0 = 0, t1 = 1;
        if (dy != 0) { t0 = limit((ay - reach) / dy, 1); t1 = limit((ay + reach) / dy, 1); }
        const float a = e->x0 + t0 * dx, b = e->x0 + t1 * dx;
        const int xa = (int)limit(floorf((a < b ? a : b) - reach), (float)w), xb = (int)limit(ceilf((a > b ? a : b) + reach), (float)w);
        spend(p, xb - xa + 4);
        for (int x = xa; x < xb; ++x) {
            const float ax = (float)x + 0.5f - e->x0, t = limit(len > 0 ? (ax * dx + ay * dy) / len : 0, 1);
            const float ox = ax - t * dx, oy = ay - t * dy, c = r + 0.5f - sqrtf(ox * ox + oy * oy);
            if (!(c > 0)) continue;
            const uint8_t v = c >= 1 ? 255 : (uint8_t)(c * 255 + 0.5f); if (px[y * w + x] < v) px[y * w + x] = v;
        }
    }
}
/* Everything a script can get wrong is checked before the old picture goes. It
 * goes before the new one is allocated: two large ones do not fit. From then on
 * an error leaves a node without a picture, never one that shows freed memory. */
void lu_shape(lua_State *L, lu_node_t *n, const char *d, bool fill, float stroke, int w, int h, float vw, float vh)
{
    if (w < 1 || h < 1 || w > 800 || h > 480) luaL_error(L, "图形大小 %dx%d 不对，要写 w 和 h（像素）", w, h);
    if (strlen(d) > 2048) luaL_error(L, "图形路径不能超过 2 KB");
    enum { CAP = 1200 };
    const float kx = (float)w / vw, ky = (float)h / vh;
    path_t p = {.L = L, .cap = CAP, .stroke = !fill, .half = stroke * (kx + ky) / 4};
    _Static_assert(LU_SCRATCH >= CAP * sizeof *p.e + 802 * sizeof(float), "edges and one row of up to 800 pixels");
    p.e = lu_scratch(L);
    parse(&p, d, kx, ky);
    lu_drop_picture(n);
    lv_image_dsc_t *im = lu_alloc(L, sizeof *im + (size_t)w * (size_t)h); n->data = im;
    uint8_t *px = (uint8_t *)(im + 1);
    if (!fill) for (int i = 0; i < p.n; ++i) stroke_segment(&p, &p.e[i], px, w, h);
    else {
        float *a = (float *)(void *)(p.e + CAP); spend(&p, p.n * 16);
        for (int y = 0; y < h; ++y) {
            spend(&p, w + p.n / 2); memset(a, 0, (size_t)(w + 2) * sizeof *a); row(&p, y, a, w);
            float sum = 0; for (int x = 0; x < w; ++x) { sum += a[x]; const float c = fabsf(sum); px[y * w + x] = (uint8_t)(c >= 1 ? 255 : c * 255 + 0.5f); }
        }
    }
    lu_charge(L, p.work / 8 + 1);
    im->header = (lv_image_header_t){.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = (uint32_t)w, .h = (uint32_t)h, .stride = (uint32_t)w};
    im->data_size = (uint32_t)(w * h); im->data = px; n->images = im; n->image_count = 1;
}

/* 24x24, 2 px round strokes, drawn for this runtime. */
const char *lu_icon_path(const char *name, bool *fill)
{
    static const struct { const char *name; bool fill; const char *d; } icons[] = {
        {"mic", false, "M12 3C10 3 9 4.4 9 6V11C9 12.7 10 14 12 14C14 14 15 12.7 15 11V6C15 4.4 14 3 12 3Z M5.5 11C5.5 15 8.4 17.5 12 17.5C15.6 17.5 18.5 15 18.5 11 M12 17.5V21"},
        {"mic_off", false, "M15 9V6C15 4.4 14 3 12 3C10.6 3 9.6 3.7 9.2 4.8 M9 9V11C9 12.7 10 14 12 14C12.7 14 13.3 13.8 13.8 13.5 M5.5 11C5.5 15 8.4 17.5 12 17.5C13.6 17.5 15.1 17 16.2 16.1 M18.5 11C18.5 12 18.3 12.9 18 13.7 M12 17.5V21 M4 4L20 20"},
        {"call", true, "M6.6 3.2L9.2 2.6C9.9 2.4 10.6 2.8 10.9 3.4L12.1 6.3C12.4 6.9 12.2 7.6 11.7 8L10.2 9.3C11.1 11.2 12.7 12.8 14.7 13.8L16 12.3C16.4 11.8 17.1 11.6 17.7 11.9L20.6 13.1C21.2 13.4 21.6 14.1 21.4 14.8L20.8 17.4C20.6 18.3 19.9 18.9 19 18.9C10.8 18.6 5.4 13.2 5.1 5C5.1 4.1 5.7 3.4 6.6 3.2Z"},
        {"hangup", true, "M12 8.5C16 8.5 19.4 9.8 21.4 12C22 12.7 22 13.7 21.4 14.3L19.8 16C19.3 16.5 18.6 16.6 18 16.2L15.6 14.7C15.1 14.4 14.8 13.8 14.9 13.2L15.1 11.7C13.1 11.1 10.9 11.1 8.9 11.7L9.1 13.2C9.2 13.8 8.9 14.4 8.4 14.7L6 16.2C5.4 16.6 4.7 16.5 4.2 16L2.6 14.3C2 13.7 2 12.7 2.6 12C4.6 9.8 8 8.5 12 8.5Z"},
        {"video", false, "M5 6.5H13C14.1 6.5 15 7.4 15 8.5V15.5C15 16.6 14.1 17.5 13 17.5H5C3.9 17.5 3 16.6 3 15.5V8.5C3 7.4 3.9 6.5 5 6.5Z M15 11L21 7.5V16.5L15 13"},
        {"volume", false, "M4 9.5V14.5H7.5L12 18.5V5.5L7.5 9.5Z M15.5 9C17 10.6 17 13.4 15.5 15 M18 6.5C21 9.5 21 14.5 18 17.5"},
        {"mute", false, "M4 9.5V14.5H7.5L12 18.5V5.5L7.5 9.5Z M16 9.5L21 14.5 M21 9.5L16 14.5"},
        {"user", false, "O12 8 4 M4.5 20C5 16 8 14.5 12 14.5C16 14.5 19 16 19.5 20"},
        {"users", false, "O9 8.5 3.5 M2.5 19.5C3 16 5.5 14.7 9 14.7C12.5 14.7 15 16 15.5 19.5 M15.5 5.3C17.6 5.3 19 6.7 19 8.5C19 10.3 17.6 11.7 15.8 11.7 M18 15C20 15.6 21.2 17 21.5 19.5"},
        {"home", false, "M4 11L12 4L20 11 M6 9.5V19.5H18V9.5 M10 19.5V14.5H14V19.5"},
        {"wifi", false, "M3 9.5C8 4.8 16 4.8 21 9.5 M6.2 13C9.6 9.9 14.4 9.9 17.8 13 M9.3 16.3C10.9 14.9 13.1 14.9 14.7 16.3 M12 19.5V19.4"},
        {"wifi_off", false, "M3 9.5C5 7.6 7.5 6.5 10 6.1 M14.5 6.2C17 6.7 19.2 7.8 21 9.5 M6.2 13C7.4 11.9 8.8 11.2 10.3 10.9 M9.3 16.3C10.9 14.9 13.1 14.9 14.7 16.3 M12 19.5V19.4 M4 4L20 20"},
        {"check", false, "M5 12.5L10 17.5L19.5 7"}, {"close", false, "M6 6L18 18 M18 6L6 18"}, {"plus", false, "M12 5V19 M5 12H19"},
        {"back", false, "M14.5 5L7.5 12L14.5 19"}, {"next", false, "M9.5 5L16.5 12L9.5 19"}, {"up", false, "M5 15L12 8L19 15"}, {"down", false, "M5 9L12 16L19 9"},
        {"play", true, "M8 5.2C8 4.3 9 3.8 9.7 4.3L19 10.9C19.7 11.4 19.7 12.6 19 13.1L9.7 19.7C9 20.2 8 19.7 8 18.8Z"}, {"pause", false, "M8.5 6V18 M15.5 6V18"},
        {"stop", true, "M8 6H16C17.1 6 18 6.9 18 8V16C18 17.1 17.1 18 16 18H8C6.9 18 6 17.1 6 16V8C6 6.9 6.9 6 8 6Z"},
        {"heart", true, "M12 20.5C6 16.3 3 13 3 9C3 6.2 5.1 4.2 7.7 4.2C9.5 4.2 11.1 5.2 12 6.7C12.9 5.2 14.5 4.2 16.3 4.2C18.9 4.2 21 6.2 21 9C21 13 18 16.3 12 20.5Z"},
        {"star", true, "M12 2.8L14.8 8.7L21.2 9.5L16.5 14L17.7 20.4L12 17.3L6.3 20.4L7.5 14L2.8 9.5L9.2 8.7Z"},
        {"bell", false, "M6 16.5V11C6 7.4 8.4 5 12 5C15.6 5 18 7.4 18 11V16.5L19.5 18H4.5Z M10 21C11.2 21.8 12.8 21.8 14 21 M12 5V3"},
        {"moon", true, "M20 14.5C18.8 15 17.6 15.2 16.3 15.2C11.9 15.2 8.5 11.8 8.5 7.5C8.5 6 8.9 4.6 9.6 3.4C5.8 4.4 3 7.8 3 12C3 17 7 21 12 21C15.6 21 18.7 18.3 20 14.5Z"},
        {"sun", false, "O12 12 4 M12 2.5V4.5 M12 19.5V21.5 M2.5 12H4.5 M19.5 12H21.5 M5.3 5.3L6.7 6.7 M17.3 17.3L18.7 18.7 M18.7 5.3L17.3 6.7 M6.7 17.3L5.3 18.7"},
        {"chat", false, "M6 5H18C19.7 5 21 6.3 21 8V14C21 15.7 19.7 17 18 17H11L7 20.5V17H6C4.3 17 3 15.7 3 14V8C3 6.3 4.3 5 6 5Z"},
        {"settings", false, "M4 7H11 M17 7H20 M4 17H7 M13 17H20 O14 7 2.6 O10 17 2.6"},
        {"dots", false, "M5.5 12V12.1 M12 12V12.1 M18.5 12V12.1"},
    };
    for (unsigned i = 0; i < sizeof icons / sizeof *icons; ++i) if (!strcmp(icons[i].name, name)) { *fill = icons[i].fill; return icons[i].d; }
    return NULL;
}
