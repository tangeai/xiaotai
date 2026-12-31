// SPDX-License-Identifier: MIT
#include "xiaotai/ui_theme.h"
#if XIAOTAI_UI_LVGL
#include "lvgl.h"
#if LV_USE_QRCODE
#include "src/libs/qrcode/qrcodegen.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#endif
#include "xiaotai/port/mem.h"
#include <stdio.h>
#include <string.h>

enum {
    LEFT = 80, RIGHT = 240, CY = 80, QR_SIDE = 96,
    MINT = 0x52ffcd, BLUE = 0x49caff, GOLD = 0xffbc50, CORAL = 0xff6868, WHITE = 0xf4ffff, INK = 0x031928,
    FACE_TEXT_MAX = 16, CALL_TEXT_MAX = 48, PAIR_TEXT_MAX = 64,
    DUAL_EYE_STACK_BYTES = 8192,
};

typedef enum {
    EYE_MODE_NONE = 0,
    EYE_MODE_FACE,
    EYE_MODE_CALL,
    EYE_MODE_QR,
    EYE_MODE_DIGITS,
    EYE_MODE_SPLIT,
    EYE_MODE_AP,
    EYE_MODE_DUAL,
} eye_mode_t;

typedef enum {
    EYE_MOOD_PLAIN = 0,
    EYE_MOOD_OFFLINE,
    EYE_MOOD_SLEEPY,
    EYE_MOOD_SMILE,
} eye_mood_t;

typedef enum {
    EYE_CALL_ACTIVE = 0,
    EYE_CALL_DIALING,
    EYE_CALL_RINGING,
} eye_call_t;

typedef struct {
    lv_obj_t *root;
    uint8_t mode;
    uint8_t step;
    union {
        struct {
            bool talk;
            uint8_t mood;
            uint8_t phase;
            uint8_t level;
            char left[FACE_TEXT_MAX];
            char right[FACE_TEXT_MAX];
        } face;
        struct {
            uint8_t state;
            char peer[CALL_TEXT_MAX];
            char left[CALL_TEXT_MAX];
            char right[CALL_TEXT_MAX];
        } call;
        struct {
            char left[PAIR_TEXT_MAX];
            char right[PAIR_TEXT_MAX];
        } pair;
    } view;
#if LV_USE_QRCODE
    lv_image_dsc_t qr;
    uint32_t image[2 + QR_SIDE * QR_SIDE / 32]; /* two palette entries, then packed bits */
#endif
} eyes_t;

_Static_assert(sizeof(eyes_t) + sizeof(xiaotai_theme_t) <= 2048U, "dual eye state and registration budget");

static int match(const xiaotai_ui_surface_t *d)
{
    return d && d->width == 320 && d->height == 160 && d->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_RGB565 &&
           !(d->flags & (XIAOTAI_UI_SURFACE_HAS_TOUCH | XIAOTAI_UI_SURFACE_SLOW_REFRESH)) ? 100 : 0;
}

static bool same(const char *text, const char *value)
{
    return text && !strcmp(text, value);
}

static const char *latin(const char *text, const char *fallback)
{
    if (!text || !*text) return fallback;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p)
        if (*p < 32 || *p > 126) return fallback;
    return text;
}

static void copy_text(char *dst, size_t cap, const char *text)
{
    if (!cap) return;
    if (!text) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(text);
    if (n >= cap) n = cap - 1;
    memcpy(dst, text, n);
    dst[n] = '\0';
}

/* All coordinates are centres. The outermost disk has radius 68, leaving
 * room for antialiasing inside R72. No frame buffer or image assets. */
static void pill(lv_layer_t *layer, int x, int y, int w, int h, uint32_t color)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(color);
    d.bg_opa = LV_OPA_COVER;
    d.radius = LV_RADIUS_CIRCLE;
    const lv_area_t box = {x - w / 2, y - h / 2, x + (w - 1) / 2, y + (h - 1) / 2};
    lv_draw_rect(layer, &d, &box);
}

/* Clip to the inscribed rectangle intersected with the active strip layer. */
static void label(lv_layer_t *layer, int x, int y, int w, int h, const char *text, uint32_t color)
{
    if (!text || !*text || w <= 0 || h <= 0) return;
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.text = text;
    d.text_local = 1;
    d.color = lv_color_hex(color);
    d.align = LV_TEXT_ALIGN_CENTER;
    lv_point_t size;
    lv_text_get_size(&size, text, d.font, 0, 0, w, LV_TEXT_FLAG_NONE);
    if (size.y < h) h = size.y;
    if (h <= 0) return;
    const lv_area_t box = {x - w / 2, y - h / 2, x + w / 2 - 1, y + (h - 1) / 2};
    const lv_area_t saved = layer->_clip_area;
    const lv_area_t clip = {
        .x1 = saved.x1 > box.x1 ? saved.x1 : box.x1,
        .y1 = saved.y1 > box.y1 ? saved.y1 : box.y1,
        .x2 = saved.x2 < box.x2 ? saved.x2 : box.x2,
        .y2 = saved.y2 < box.y2 ? saved.y2 : box.y2,
    };
    if (clip.x1 > clip.x2 || clip.y1 > clip.y2) return;
    layer->_clip_area = clip;
    lv_draw_label(layer, &d, &box);
    layer->_clip_area = saved;
}

static void line(lv_layer_t *layer, int x, int y, const char *text, uint32_t color)
{
    label(layer, x, y, 104, 16, text, color);
}

static void eye(lv_layer_t *layer, int x, int dx, int dy, int opening, uint32_t color)
{
    pill(layer, x, 72, 84, opening, color);
    if (opening < 48) return;
    pill(layer, x + dx, 72 + dy, 53, 51, INK);
    pill(layer, x + dx - 10, 62 + dy, 16, 16, WHITE);
    pill(layer, x + dx + 11, 80 + dy, 7, 7, color);
}

static void draw_face(lv_layer_t *layer, const eyes_t *s)
{
    const bool talk = s->view.face.talk;
    const bool think = s->view.face.phase == XIAOTAI_TALK_THINKING;
    const bool speak = s->view.face.phase == XIAOTAI_TALK_SPEAKING;
    const bool offline = s->view.face.mood == EYE_MOOD_OFFLINE;
    const int pulse = s->step < 4 ? (int)s->step : 7 - (int)s->step;
    const uint32_t color = offline ? CORAL : think ? GOLD : speak ? MINT : BLUE;
    const int dx = think ? 3 * pulse - 4 : 0;
    const int dy = think ? -7 : talk ? pulse - 1 : 0;
    const int opening = s->view.face.mood == EYE_MOOD_SLEEPY ? 16 + 2 * pulse :
                        speak ? 72 + 4 * pulse + 2 * (int)s->view.face.level :
                        talk ? 84 + 2 * pulse : 80;
    for (int x = LEFT; x <= RIGHT; x += 160) {
        if (s->view.face.mood == EYE_MOOD_SMILE) {
            pill(layer, x, 74 + dy, 80, 60, color);
            pill(layer, x, 90 + dy, 84, 58, INK);
        } else {
            eye(layer, x, dx + (x == LEFT ? 3 : -3), dy, opening, color);
        }
    }
    if (talk) {
        for (int x = LEFT; x <= RIGHT; x += 160)
            label(layer, x, 127, 82, 16, s->view.face.left, color);
        return;
    }
    label(layer, LEFT, 126, 86, 16, s->view.face.left, color);
    label(layer, RIGHT, 126, 86, 16, s->view.face.right, color);
}

static void draw_call(lv_layer_t *layer, const eyes_t *s)
{
    const bool ring = s->view.call.state == EYE_CALL_RINGING;
    const bool dial = s->view.call.state == EYE_CALL_DIALING;
    const uint32_t accent = ring ? MINT : dial ? GOLD : BLUE;
    line(layer, LEFT, 68, ring ? "Incoming" : dial ? "Dialing" : "In call", accent);
    line(layer, RIGHT, 68, s->view.call.peer, WHITE);
    line(layer, LEFT, 97, s->view.call.left, WHITE);
    line(layer, RIGHT, 97, s->view.call.right, ring ? CORAL : WHITE);
}

/* Large codes use seven strokes per digit instead of a second font. */
static void digits(lv_layer_t *layer, int x, const char *text, int n)
{
    static const uint8_t masks[] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};
    static const int8_t strokes[][2] = {{0,-18}, {10,-9}, {10,9}, {0,18}, {-10,9}, {-10,-9}, {0,0}};
    for (int i = 0; i < n; ++i) {
        const int cx = x + (2 * i - n + 1) * 14;
        for (int j = 0; j < 7; ++j) {
            if (!(masks[text[i] - '0'] & (1U << j))) continue;
            const int dx = strokes[j][0], dy = strokes[j][1];
            pill(layer, cx + dx, CY + dy, dx ? 5 : 20, dx ? 17 : 5, WHITE);
        }
    }
}

#if LV_USE_QRCODE
/* Encode before drawing strips. The 96-pixel square fits the circle even at
 * its corners. Leave at least four quiet modules on each edge (V5 max: 37+8=45, scale 2). */
static bool prepare_qr(eyes_t *s, const xiaotai_view_t *v)
{
    if (!(v->flags & XIAOTAI_VIEW_QR) || !v->text || !*v->text) return false;
    enum { VERSION = 5, BYTES = qrcodegen_BUFFER_LEN_FOR_VERSION(VERSION) };
    uint8_t tmp[BYTES], bits[BYTES];
    if (!qrcodegen_encodeText(v->text, tmp, bits, qrcodegen_Ecc_MEDIUM, 1, VERSION, qrcodegen_Mask_AUTO, true))
        return false;
    const int n = qrcodegen_getSize(bits);
    const int scale = QR_SIDE / (n + 8), margin = (QR_SIDE - n * scale) / 2;
    if (scale < 2) return false;
    memset(s->image, 0, sizeof s->image);
    s->image[0] = 0xffffffff;
    s->image[1] = 0xff000000;
    uint8_t *pixels = (uint8_t *)(s->image + 2);
    for (int y = 0; y < n * scale; ++y)
        for (int x = 0; x < n * scale; ++x)
            if (qrcodegen_getModule(bits, x / scale, y / scale))
                pixels[(y + margin) * (QR_SIDE / 8) + (x + margin) / 8] |= 0x80U >> ((x + margin) % 8);
    s->qr = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_I1,
                   .w = QR_SIDE, .h = QR_SIDE, .stride = QR_SIDE / 8},
        .data_size = sizeof s->image, .data = (const uint8_t *)s->image,
    };
    return true;
}
#endif

static void draw(lv_event_t *event)
{
    const eyes_t *s = lv_event_get_user_data(event);
    if (!s || s->mode == EYE_MODE_NONE) return;
    lv_layer_t *layer = lv_event_get_layer(event);
    for (int x = LEFT; x <= RIGHT; x += 160) {
        pill(layer, x, CY, 136, 136, 0x164158);
        pill(layer, x, CY, 132, 132, INK);
    }
    switch (s->mode) {
    case EYE_MODE_FACE:
        draw_face(layer, s);
        break;
    case EYE_MODE_CALL:
        draw_call(layer, s);
        break;
#if LV_USE_QRCODE
    case EYE_MODE_QR:
        if (s->qr.data) {
            lv_draw_image_dsc_t image;
            lv_draw_image_dsc_init(&image);
            image.src = &s->qr;
            const lv_area_t area = {RIGHT - QR_SIDE / 2, CY - QR_SIDE / 2,
                                    RIGHT + QR_SIDE / 2 - 1, CY + QR_SIDE / 2 - 1};
            lv_draw_image(layer, &image, &area);
            label(layer, LEFT, 62, 106, 32, s->view.pair.left, MINT);
            label(layer, LEFT, 98, 106, 32, s->view.pair.right, WHITE);
        }
        break;
#endif
    case EYE_MODE_DIGITS: {
        const int n = (int)strlen(s->view.pair.left);
        const int split = (n + 1) / 2;
        digits(layer, LEFT, s->view.pair.left, split);
        digits(layer, RIGHT, s->view.pair.left + split, n - split);
        break;
    }
    case EYE_MODE_AP:
        /* The farthest corner is (64, 24) from the centre, within R72. */
        label(layer, LEFT, 66, 128, 20, "Wi-Fi AP", MINT);
        label(layer, RIGHT, 66, 128, 20, "Browser", MINT);
        label(layer, LEFT, 94, 128, 20, s->view.pair.left, WHITE);
        label(layer, RIGHT, 94, 128, 20, s->view.pair.right, WHITE);
        break;
    case EYE_MODE_SPLIT:
        line(layer, LEFT, CY, s->view.pair.left, WHITE);
        line(layer, RIGHT, CY, s->view.pair.right, WHITE);
        break;
    case EYE_MODE_DUAL:
        label(layer, LEFT, CY, 110, 48, s->view.pair.left, MINT);
        label(layer, RIGHT, CY, 110, 48, s->view.pair.right, WHITE);
        break;
    default:
        break;
    }
}

static void materialize_face(eyes_t *s, const xiaotai_view_t *v)
{
    s->mode = EYE_MODE_FACE;
    s->view.face.talk = v->kind == XIAOTAI_VIEW_TALK;
    s->view.face.phase = v->phase;
    s->view.face.level = v->level < 3 ? v->level : 3;
    if (same(v->emotion, XIAOTAI_EMOTION_OFFLINE) || same(v->emotion, XIAOTAI_EMOTION_ERROR))
        s->view.face.mood = EYE_MOOD_OFFLINE;
    else if (same(v->emotion, XIAOTAI_EMOTION_SLEEPY))
        s->view.face.mood = EYE_MOOD_SLEEPY;
    else if (same(v->emotion, "happy") || same(v->emotion, "laughing"))
        s->view.face.mood = EYE_MOOD_SMILE;
    else
        s->view.face.mood = EYE_MOOD_PLAIN;

    if (s->view.face.talk) {
        const char *phase = v->phase == XIAOTAI_TALK_THINKING ? "Thinking" :
                            v->phase == XIAOTAI_TALK_SPEAKING ? "Speaking" :
                            v->phase == XIAOTAI_TALK_LISTENING ? "Listening" : "AI";
        copy_text(s->view.face.left, sizeof s->view.face.left, phase);
        copy_text(s->view.face.right, sizeof s->view.face.right, phase);
        return;
    }
    const char *status = s->view.face.mood == EYE_MOOD_OFFLINE ? "Offline" : "Online";
    copy_text(s->view.face.right, sizeof s->view.face.right, "Ready");
    for (size_t i = 0; v->indicators && i < v->indicator_count; ++i) {
        const xiaotai_view_indicator_t *ind = &v->indicators[i];
        if (same(ind->icon, XIAOTAI_ICON_WIFI) && ind->level < 0) status = "No Wi-Fi";
        if (same(ind->icon, XIAOTAI_ICON_VOLUME))
            snprintf(s->view.face.right, sizeof s->view.face.right, "Vol %d", (int)ind->level);
        if (same(ind->icon, XIAOTAI_ICON_SPEAKER_OFF))
            copy_text(s->view.face.right, sizeof s->view.face.right, "Muted");
        if (same(ind->icon, XIAOTAI_ICON_MIC_OFF))
            copy_text(s->view.face.right, sizeof s->view.face.right, "Mic off");
    }
    copy_text(s->view.face.left, sizeof s->view.face.left, status);
}

static void materialize_call(eyes_t *s, const xiaotai_ui_layer_t *top)
{
    const xiaotai_view_t *v = &top->view;
    s->mode = EYE_MODE_CALL;
    if (same(v->emotion, XIAOTAI_EMOTION_RINGING)) s->view.call.state = EYE_CALL_RINGING;
    else if (same(v->emotion, XIAOTAI_EMOTION_DIALING)) s->view.call.state = EYE_CALL_DIALING;
    else s->view.call.state = EYE_CALL_ACTIVE;
    if (v->timer_mode) {
        const unsigned sec = top->timer_s > 0 ? (unsigned)top->timer_s : 0;
        snprintf(s->view.call.peer, sizeof s->view.call.peer, "%02u:%02u", sec / 60U, sec % 60U);
    } else {
        copy_text(s->view.call.peer, sizeof s->view.call.peer, latin(v->subtitle, "Call"));
    }
    copy_text(s->view.call.left, sizeof s->view.call.left, latin(v->title, "Call"));
    copy_text(s->view.call.right, sizeof s->view.call.right, latin(v->text, "Audio"));
}

static void materialize_code(eyes_t *s, const xiaotai_view_t *v)
{
    if (same(v->id, "setup.ap") && !(v->flags & XIAOTAI_VIEW_QR) && v->items && v->item_count == 2) {
        const char *address = latin(v->items[1].detail, "");
        if (!strncmp(address, "http://", 7)) address += 7;
        s->mode = EYE_MODE_AP;
        copy_text(s->view.pair.left, sizeof s->view.pair.left, v->items[0].detail);
        copy_text(s->view.pair.right, sizeof s->view.pair.right, address);
        return;
    }
    const char *text = latin(v->text, "------");
    const char *detail = v->item_count && v->items ? v->items[0].detail : NULL;
#if LV_USE_QRCODE
    if (prepare_qr(s, v)) {
        s->mode = EYE_MODE_QR;
        copy_text(s->view.pair.left, sizeof s->view.pair.left, latin(detail, "Scan code"));
        copy_text(s->view.pair.right, sizeof s->view.pair.right, detail ? text : "Use phone");
        return;
    }
#endif
    const size_t n = strlen(text);
    if (!(v->flags & XIAOTAI_VIEW_QR) && n >= 2 && n <= 8 && strspn(text, "0123456789") == n) {
        s->mode = EYE_MODE_DIGITS;
        copy_text(s->view.pair.left, sizeof s->view.pair.left, text);
        return;
    }
    if (!(v->flags & XIAOTAI_VIEW_QR) && n > 8 && n <= 16) {
        const size_t split = (n + 1) / 2;
        s->mode = EYE_MODE_SPLIT;
        memcpy(s->view.pair.left, text, split);
        s->view.pair.left[split] = '\0';
        copy_text(s->view.pair.right, sizeof s->view.pair.right, text + split);
        return;
    }
    const char *title = v->flags & XIAOTAI_VIEW_QR ? "Open" : "Code";
    s->mode = EYE_MODE_DUAL;
    copy_text(s->view.pair.left, sizeof s->view.pair.left, latin(detail, title));
    copy_text(s->view.pair.right, sizeof s->view.pair.right, text);
}

static void materialize_summary(eyes_t *s, const xiaotai_ui_layer_t *top, const xiaotai_ui_clock_t *clock)
{
    const xiaotai_view_t *v = &top->view;
    const char *left = latin(v->title, NULL), *right = latin(v->text, NULL);
    char value[28];
    if (v->kind == XIAOTAI_VIEW_LIST || v->kind == XIAOTAI_VIEW_FORM) {
        const bool list = v->kind == XIAOTAI_VIEW_LIST;
        const size_t n = list ? (v->items ? v->item_count : 0) : (v->fields ? v->field_count : 0);
        const size_t at = top->focus < n ? top->focus : 0;
        snprintf(value, sizeof value, "%u / %u", n ? (unsigned)at + 1 : 0, (unsigned)n);
        left = n ? latin(list ? v->items[at].label : v->fields[at].label, list ? "List" : "Settings") : "Empty";
        right = value;
    } else if (v->kind == XIAOTAI_VIEW_PROGRESS) {
        if (!left) left = "Progress";
        if (v->flags & XIAOTAI_VIEW_PERCENT) {
            snprintf(value, sizeof value, "%u%%", (unsigned)v->progress);
            right = value;
        } else if (!right) {
            right = "Please wait";
        }
    } else if (v->kind == XIAOTAI_VIEW_CLOCK) {
        left = "Time";
        snprintf(value, sizeof value, "%02u:%02u", (unsigned)clock->hour, (unsigned)clock->minute);
        right = clock->valid ? value : "--:--";
    }
    s->mode = EYE_MODE_DUAL;
    copy_text(s->view.pair.left, sizeof s->view.pair.left, left ? left : "Notice");
    copy_text(s->view.pair.right, sizeof s->view.pair.right, right ? right : latin(v->status, "Info"));
}

static xiaotai_err_t start(const xiaotai_ui_host_t *host, void **out)
{
    if (!host || !out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    lv_display_t *display = xiaotai_ui_host_root(host);
    if (!display || !match(xiaotai_ui_host_display(host))) return XIAOTAI_ERR_NOT_SUPPORTED;
    eyes_t *s = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*s));
    if (!s) return XIAOTAI_ERR_NO_MEM;
    s->root = lv_obj_create(lv_display_get_screen_active(display));
    if (!s->root || !lv_obj_add_event_cb(s->root, draw, LV_EVENT_DRAW_MAIN, s)) {
        if (s->root) lv_obj_delete(s->root);
        xiaotai_mem_free(s);
        return XIAOTAI_ERR_NO_MEM;
    }
    lv_obj_remove_style_all(s->root);
    lv_obj_remove_flag(s->root, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(s->root, 320, 160);
    lv_obj_set_style_bg_color(s->root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s->root, LV_OPA_COVER, 0);
    *out = s;
    return XIAOTAI_OK;
}

static void render(void *state, const xiaotai_ui_scene_t *scene)
{
    eyes_t *s = state;
    if (!s || !scene) return;
#if LV_USE_QRCODE
    if (s->qr.data) {
        lv_image_cache_drop(&s->qr);
        s->qr.data = NULL;
    }
#endif
    s->mode = EYE_MODE_NONE;
    memset(&s->view, 0, sizeof s->view);
    const xiaotai_ui_layer_t *top = scene->overlay.present ? &scene->overlay : &scene->page;
    if (top->present) {
        switch (top->view.kind) {
        case XIAOTAI_VIEW_HOME:
        case XIAOTAI_VIEW_TALK:
            materialize_face(s, &top->view);
            break;
        case XIAOTAI_VIEW_CALL:
            materialize_call(s, top);
            break;
        case XIAOTAI_VIEW_CODE:
            materialize_code(s, &top->view);
            break;
        default:
            materialize_summary(s, top, &scene->clock);
            break;
        }
    }
    if (s->mode != EYE_MODE_FACE || !s->view.face.talk) s->step = 0;
    if (s->root) lv_obj_invalidate(s->root);
}

static uint32_t tick(void *state, uint32_t now)
{
    eyes_t *s = state;
    if (!s || s->mode != EYE_MODE_FACE || !s->view.face.talk) return 0;
    const uint8_t step = (uint8_t)(now / 160U % 8U);
    if (s->step != step) {
        s->step = step;
        if (s->root) lv_obj_invalidate(s->root);
    }
    return 160U;
}

static void stop(void *state)
{
    eyes_t *s = state;
    if (!s) return;
#if LV_USE_QRCODE
    if (s->qr.data) {
        lv_image_cache_drop(&s->qr);
        s->qr.data = NULL;
    }
#endif
    if (s->root) lv_obj_delete(s->root);
    xiaotai_mem_free(s);
}

const xiaotai_theme_t xiaotai_theme_dual_eye = {
    .name = "dual_eye", .backend = XIAOTAI_UI_BACKEND_LVGL, .match = match,
    .start = start, .render = render, .tick = tick, .stop = stop,
    .stack_bytes = DUAL_EYE_STACK_BYTES,
};
#endif
