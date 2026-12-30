// SPDX-License-Identifier: MIT
/* T1 monochrome status, shared display/video bindings and physical keys. */
#include "live_screen.h"
#include "binding_qr.h"
#include "../../ui_themes/ai_start_notice.h"
#include "xiaotai/product_policy.h"
#if defined(XIAOTAI_BRANDING_POLICY_HEADER) && defined(__has_include)
#if !__has_include(XIAOTAI_BRANDING_POLICY_HEADER)
#undef XIAOTAI_BRANDING_POLICY_HEADER
#endif
#endif
#ifdef XIAOTAI_BRANDING_POLICY_HEADER
#include XIAOTAI_BRANDING_POLICY_HEADER
#else
/* Standalone builds without a generated manifest use the zero policy. */
static const xiaotai_product_policy_t g_xiaotai_product_policy = {0};
#endif

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/key_gesture.h"
#include "status_panel_font.h"
#include "classic_glyphs.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define LIVE_UI_TAG "live_ui"

#define CELL_COLUMNS (STATUS_PANEL_GLYPH_COLUMNS + 1U)
#define LINE_HEIGHT (STATUS_PANEL_GLYPH_ROWS + 2U)
#define TITLE_HEIGHT (64U - XIAOTAI_LIVE_SCREEN_LINES * LINE_HEIGHT)
#define VOLUME_STEP 10U

static void wipe_bytes(void *p, size_t n)
{
    volatile unsigned char *b = (volatile unsigned char *)p;
    if (!b) return;
    while (n--) *b++ = 0U;
}

/* Keep stale sessions out of both the compact projection and the gesture classifier. */
static void panel_filter(xiaotai_ui_snapshot_t *snap)
{
#if !XIAOTAI_FEATURE_CALL || !XIAOTAI_FEATURE_WECHAT || !XIAOTAI_FEATURE_VIDEO_CALL
    const bool video = snap->call.video || snap->call.video_dir || snap->call_video_dir;
    if ((snap->call_is_wechat && !XIAOTAI_FEATURE_WECHAT) ||
        (video ? !XIAOTAI_FEATURE_VIDEO_CALL : !snap->call_is_wechat && !XIAOTAI_FEATURE_CALL))
        snap->call = (xiaotai_ui_call_t){0};
#endif
#if !XIAOTAI_FEATURE_ROOM
    snap->room = (xiaotai_ui_session_t){0};
    snap->ptt = 0;
#endif
#if !XIAOTAI_FEATURE_AI_TALK
    snap->ai = (xiaotai_ui_session_t){0};
#endif
#if !XIAOTAI_FEATURE_LIVE_VIEW
    snap->view = (xiaotai_ui_session_t){0};
#endif
    (void)snap;
}

static xiaotai_err_t panel_snapshot(xiaotai_ui_snapshot_t *snap)
{
    const xiaotai_err_t err = xiaotai_ui_snapshot(snap);
    if (!err) panel_filter(snap);
    return err;
}

#if PANEL_PHONE
static bool call_answerable(const xiaotai_ui_call_t *call)
{
    return call->ringing != 0U && call->state <= XIAOTAI_UI_CALL_RINGING;
}
#endif

static bool remote_unbind(const xiaotai_ui_snapshot_t *snap)
{
    return snap->bind_reason == XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND &&
           (snap->binding.state == XIAOTAI_UI_UNBOUND ||
            (snap->binding.state == XIAOTAI_UI_BIND_WAITING && !snap->binding.code[0]));
}

/* For a local cancellation generation 0 has not started binding yet. */
static bool binding_cancelled(const xiaotai_ui_binding_t *binding)
{
    return binding->state == XIAOTAI_UI_UNBOUND && binding->generation != 0U;
}

static bool binding_is_foreground(const xiaotai_ui_binding_t *binding)
{
    const uint8_t state = binding->state;
    return state == XIAOTAI_UI_BIND_WAITING || state == XIAOTAI_UI_BIND_PENDING_CONFIRM ||
           state == XIAOTAI_UI_BIND_SAVING || state == XIAOTAI_UI_BIND_SAVE_FAILED ||
           state == XIAOTAI_UI_BIND_FAILED || binding_cancelled(binding);
}

/* The compact font has no wide glyphs. Keep the status legible even if a
 * display name or caption cannot be represented by the 5x7 character set. */
static bool compact_text(const char *text)
{
    for (; *text; ++text) {
        if ((*text < ' ' || *text > '_') && (*text < 'a' || *text > 'z')) return false;
    }
    return true;
}

/* Centre whole 5x7 cells, preserving the four-pixel margin at 128 columns. */
static unsigned text_columns(uint16_t width)
{
    const unsigned cells = width / CELL_COLUMNS;
    return cells < XIAOTAI_LIVE_SCREEN_TEXT_MAX ? cells : XIAOTAI_LIVE_SCREEN_TEXT_MAX - 1U;
}

static unsigned wrap_lines(const xiaotai_live_screen_t *s, xiaotai_live_screen_view_t *v, unsigned first,
                           unsigned count, const char *text)
{
    const unsigned columns = text_columns(s->config.width);
    while (count && first < XIAOTAI_LIVE_SCREEN_LINES && *text) {
        size_t n = 0;
        while (n < columns && text[n]) ++n;
        memcpy(v->lines[first++].text, text, n);
        text += n;
        --count;
    }
    return first;
}

static void build_title(xiaotai_live_screen_view_t *v, unsigned cols, const char *network)
{
    const xiaotai_branding_policy_t *brand = &g_xiaotai_product_policy.branding;
    const char *name = brand->display_name;
    if (!name || !*name) {
        snprintf(v->title, sizeof v->title, "%s%s", cols >= 20U ? "XIAOTAI 3.0  " : "", network);
        return;
    }
    if (compact_text(name)) {
        if (strlen(name) + 2 + strlen(network) <= cols) {
            const size_t n = strlen(name);
            memcpy(v->title, name, n);
            memcpy(v->title + n, "  ", 2);
            memcpy(v->title + n + 2, network, strlen(network) + 1);
            return;
        }
    } else if (cols >= 20U) {
        /* The 5x7 font can use the product's ASCII hotspot prefix as a
         * short label. Preserve the network status and version when they fit. */
        const char *alias = brand->ap_ssid_prefix;
        if (alias && compact_text(alias)) {
            size_t n = strlen(alias);
            if (n && alias[n - 1] == '-') --n;
            if (n && n + 2 + strlen(network) <= cols) {
                const char *version = n + 6 + strlen(network) <= cols ? " 3.0" : "";
                snprintf(v->title, sizeof v->title, "%.*s%s  %s", (int)n, alias, version, network);
                return;
            }
        }
    }
    snprintf(v->title, sizeof v->title, "%s", network);
}

static uint32_t monotonic_now_ms(void);

static void build_compact_view(const xiaotai_live_screen_t *s, const xiaotai_ui_snapshot_t *snap,
                               xiaotai_live_screen_view_t *v)
{
    const char *network = snap->no_memory ? "LOW MEM" : snap->online ? "ONLINE" : "OFFLINE";
    build_title(v, text_columns(s->config.width), network);
    if (snap->provisioning != XIAOTAI_UI_SETUP_OFF && !remote_unbind(snap)) {
        const char *status = "WI-FI SETUP";
        switch (snap->provisioning) {
        case XIAOTAI_UI_SETUP_CONNECTING: status = "WI-FI CONNECTING"; break;
        case XIAOTAI_UI_SETUP_REJECTED: status = "CHECK WI-FI SETTINGS"; break;
        case XIAOTAI_UI_SETUP_SAVING: status = "SAVING WI-FI"; break;
        case XIAOTAI_UI_SETUP_SAVE_FAILED: status = "SAVE FAILED - RETRY"; break;
        case XIAOTAI_UI_SETUP_DONE: status = "SAVED - RESTARTING"; break;
        default: break;
        }
        unsigned next = wrap_lines(s, v, 0, 2, status);
        if (compact_text(snap->setup_name)) next = wrap_lines(s, v, next, 2, snap->setup_name);
        /* Keep the original address band when all three lines fit. */
        if (next < 3U && text_columns(s->config.width) >= 16U) next = 3U;
        if (compact_text(snap->setup_address)) wrap_lines(s, v, next, XIAOTAI_LIVE_SCREEN_LINES, snap->setup_address);
    } else if (binding_is_foreground(&snap->binding) || remote_unbind(snap)) {
        if (remote_unbind(snap)) {
            v->remote_unbind = true;
            memcpy(v->lines[0].text, "设备已解绑，", sizeof "设备已解绑，");
            memcpy(v->lines[1].text, "正在获取", sizeof "正在获取");
            memcpy(v->lines[2].text, "绑定码", sizeof "绑定码");
            return;
        }
        const char *status = "BIND FAILED";
        switch (snap->binding.state) {
        case XIAOTAI_UI_UNBOUND: status = "BIND CANCELLED"; break;
        case XIAOTAI_UI_BIND_WAITING: status = "BIND CODE"; break;
        case XIAOTAI_UI_BIND_PENDING_CONFIRM: status = "PRESS TO CONFIRM"; break;
        case XIAOTAI_UI_BIND_SAVING: status = "SAVING IDENTITY"; break;
        case XIAOTAI_UI_BIND_SAVE_FAILED: status = "BIND SAVE FAILED"; break;
        default: break;
        }
        unsigned next = wrap_lines(s, v, 0, 2, status);
        if (snap->binding.state == XIAOTAI_UI_BIND_WAITING) {
            const char *code = snap->binding.code;
            wrap_lines(s, v, next, 1, code[0] ? code : "------");
            v->binding_code = strspn(code, "0123456789") == 6 && !code[6];
            if (v->binding_code && snap->bind_expiry_known) {
                if (snap->bind_remaining_s)
                    snprintf(v->lines[2].text, sizeof v->lines[2].text, "%" PRIu32 " S", snap->bind_remaining_s);
                else
                    memcpy(v->lines[2].text, "REFRESHING", sizeof "REFRESHING");
            }
        }
#if PANEL_PHONE
    } else if (snap->call.ringing || snap->call.state != XIAOTAI_UI_CALL_IDLE) {
        v->call_visible = true;
        const char *status = call_answerable(&snap->call) ? "INCOMING CALL" :
                             snap->call.state == XIAOTAI_UI_CALL_TALKING ? "IN CALL" : "CALL CONNECTING";
        const unsigned next = wrap_lines(s, v, 0, 2, status);
        if (compact_text(snap->call.peer)) wrap_lines(s, v, next, 4, snap->call.peer);
#endif
#if XIAOTAI_FEATURE_ROOM
    } else if (snap->room.state != XIAOTAI_UI_SESSION_IDLE) {
        unsigned next = wrap_lines(s, v, 0, 2, snap->ptt ? "ROOM TALK" : "ROOM");
        wrap_lines(s, v, next, 1, snap->room_code);
#endif
#if XIAOTAI_FEATURE_AI_TALK
    } else if (snap->ai.state != XIAOTAI_UI_SESSION_IDLE) {
        v->ai_visible = true;
        const char *status = snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE ? "AI ACTIVE" :
                             snap->ai.state == XIAOTAI_UI_SESSION_ENDING ? "AI ENDING" : "AI CONNECTING";
        if (s->config.width == 128 && snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE) {
            if (snap->ai_phase == XIAOTAI_UI_AI_LISTENING) status = "AI LISTENING";
            if (snap->ai_phase == XIAOTAI_UI_AI_THINKING) status = "AI THINKING";
            if (snap->ai_phase == XIAOTAI_UI_AI_SPEAKING) status = "AI SPEAKING";
        }
        const unsigned next = wrap_lines(s, v, 0, 2, status);
        if (compact_text(snap->ai_text)) wrap_lines(s, v, next, 5, snap->ai_text);
    } else if (s->ai_notice.reason) {
        wrap_lines(s, v, 0, 1, AI_START_NOTICE_TITLE);
        wrap_lines(s, v, 1, 1, ai_start_short_text(s->ai_notice.reason));
#endif
    } else {
        unsigned next = wrap_lines(s, v, 0, 2, snap->binding.state == XIAOTAI_UI_BOUND ? "BOUND" : "NOT BOUND");
    (void)next;
#if XIAOTAI_FEATURE_AI_TALK
        if (snap->resident) wrap_lines(s, v, next, 1, "AI IDLE");
#endif
        /* Include the minute in the existing dirty-frame key, never the seconds. */
        if (s->config.width == 128 && snap->binding.state == XIAOTAI_UI_BOUND) {
            xiaotai_clock_fields_t t;
            if (snap->time_synced && !xiaotai_clock_local(xiaotai_clock_unix_ms(), &t)) {
                snprintf(v->lines[2].text, sizeof v->lines[2].text, "%02u:%02u", t.hour, t.minute);
                snprintf(v->lines[3].text, sizeof v->lines[3].text, "%04d-%02u-%02u", t.year, t.month, t.day);
            } else {
                memcpy(v->lines[2].text, "--:--", sizeof "--:--");
            }
        }
    }
}

/* Hand-drawn 11x12 cells for this fixed notice only. The fallback is also
 * built without the optional CJK font. Leave the network header intact. */
static const uint16_t notice_glyphs[][12] = {
    {0x23c, 0x124, 0x024, 0x047, 0x700, 0x17e, 0x122, 0x124, 0x118, 0x198, 0x166, 0x081}, /* 设 */
    {0x080, 0x1fc, 0x288, 0x470, 0x18c, 0x603, 0x1fc, 0x124, 0x1fc, 0x124, 0x1fc, 0x104}, /* 备 */
    {0x000, 0x3fe, 0x002, 0x002, 0x202, 0x3fe, 0x202, 0x200, 0x200, 0x201, 0x201, 0x1fe}, /* 已 */
    {0x21f, 0x389, 0x489, 0x3d3, 0x2ca, 0x3d2, 0x2df, 0x3c2, 0x2df, 0x2c2, 0x2c2, 0x4c2}, /* 解 */
    {0x220, 0x277, 0x525, 0x725, 0x275, 0x226, 0x525, 0x775, 0x025, 0x126, 0x644, 0x084}, /* 绑 */
    {0x000, 0x7ff, 0x020, 0x020, 0x020, 0x13e, 0x120, 0x120, 0x120, 0x120, 0x7ff, 0x000}, /* 正 */
    {0x040, 0x040, 0x7ff, 0x080, 0x108, 0x108, 0x27f, 0x508, 0x108, 0x108, 0x17f, 0x100}, /* 在 */
    {0x104, 0x7ff, 0x104, 0x08a, 0x509, 0x27f, 0x108, 0x208, 0x514, 0x114, 0x122, 0x641}, /* 获 */
    {0x7e0, 0x25f, 0x251, 0x3d1, 0x251, 0x24a, 0x3ca, 0x244, 0x2e4, 0x74a, 0x051, 0x060}, /* 取 */
    {0x020, 0x020, 0x3fe, 0x202, 0x000, 0x1fc, 0x020, 0x13c, 0x120, 0x1a0, 0x260, 0x41f}, /* 定 */
    {0x000, 0x7de, 0x102, 0x112, 0x212, 0x3d2, 0x65f, 0x241, 0x25d, 0x3c1, 0x201, 0x006}, /* 码 */
};

static void notice_row(unsigned width, unsigned y, uint16_t *row)
{
    static const uint8_t lines[][5] = {{0, 1, 2, 3, 4}, {5, 6, 7, 8}, {4, 9, 10}};
    if (y < 13 || y >= 61) return;
    const unsigned line = (y - 13) / 16, scan = (y - 13) % 16;
    if (scan >= 12) return;
    const unsigned count = 5 - line;
    const unsigned start = (width - (line ? count * 12 : 61)) / 2;
    for (unsigned i = 0; i < count; ++i) {
        const uint16_t bits = notice_glyphs[lines[line][i]][scan];
        for (unsigned x = 0; x < 11; ++x)
            if (bits & (1024U >> x)) row[start + i * 12 + x] = UINT16_MAX;
    }
    /* The comma occupies the last two columns on the narrowest screen. */
    if (!line && scan >= 9) row[start + (scan == 11 ? 59 : 60)] = UINT16_MAX;
}

static void centered(uint16_t *row, const char *text, unsigned scan, unsigned scale)
{
    if (scan >= 7 * scale) return;
    unsigned span = (unsigned)strlen(text) * CELL_COLUMNS * scale;
    unsigned x = span < 128 ? (128 - span) / 2 : 0;
    if (scale == 1) {
        status_panel_font_row(row + x, 128 - x, text, scan);
        return;
    }
    while (*text && x + 5 * scale <= 128) {
        const unsigned bits = status_panel_font_glyph((unsigned char)*text++)[scan / scale];
        for (unsigned i = 0; i < 5 * scale; ++i)
            if (bits & (16U >> (i / scale))) row[x + i] = UINT16_MAX;
        x += CELL_COLUMNS * scale;
    }
}

/* Only fixed, three-byte UTF-8 glyphs. Dynamic content stays on the bounded text path. */
static void label_row(uint16_t *row, const char *label, unsigned scan)
{
    if (!label || scan >= 16) return;
    const size_t len = strlen(label);
    if (len > 8 * 3 || len % 3 != 0) return;
    unsigned left = 64 - (unsigned)(len / 3) * 8;
    for (; *label; label += 3, left += 16) {
        for (size_t i = 0; i < sizeof classic_bits / sizeof classic_bits[0]; ++i) {
            if (memcmp(classic_chars + 3 * i, label, 3)) continue;
            const unsigned bits = classic_bits[i][scan];
            for (unsigned j = 0; j < 16; ++j)
                if (bits & (0x8000U >> j)) row[left + j] = UINT16_MAX;
            break;
        }
    }
}

static const char *classic_label(const char *s)
{
    if (!strcmp(s, "AI LISTENING")) return "请说话";
    if (!strcmp(s, "AI SPEAKING")) return "正在回答";
    if (!strcmp(s, "AI THINKING")) return "正在思考";
    if (!strcmp(s, "AI ENDING")) return "正在结束";
    if (!strcmp(s, "AI CONNECTING") || !strcmp(s, "CALL CONNECTING")) return "正在连接";
    if (!strcmp(s, "INCOMING CALL")) return "来电";
    if (!strcmp(s, "IN CALL")) return "通话中";
    if (!strcmp(s, "WI-FI SETUP")) return "手机连接热点";
    if (!strcmp(s, "WI-FI CONNECTING")) return "连接中";
    if (!strcmp(s, "CHECK WI-FI SETTINGS")) return "连接失败请重试";
    if (!strcmp(s, "SAVING WI-FI")) return "正在保存";
    if (!strcmp(s, "SAVED - RESTARTING")) return "正在重启";
    if (!strcmp(s, "NOT BOUND")) return "未绑定";
    if (!strcmp(s, "BIND FAILED")) return "绑定失败";
    if (!strcmp(s, "BIND CANCELLED")) return "取消绑定";
    return NULL;
}

static void classic_row(const xiaotai_live_screen_view_t *v, unsigned y, uint16_t *row)
{
    const char *status = v->lines[0].text;
    if (y < 13) {
        /* Product names can contain spaces; only the final gap precedes network status. */
        const char *right = NULL;
        for (const char *p = v->title; *p; ++p)
            if (p[0] == ' ' && p[1] == ' ') right = p;
        const unsigned inset = 3;
        unsigned left_width = right ? (unsigned)(right - v->title) * CELL_COLUMNS : 128 - 2 * inset;
        status_panel_font_row(row + inset, left_width, v->title, y - 3);
        if (right) {
            right += 2;
            unsigned span = (unsigned)strlen(right) * CELL_COLUMNS;
            /* The last cell already has one blank trailing column. */
            status_panel_font_row(row + 128 - inset + 1 - span, span, right, y - 3);
        }
    } else if (y == 13) {
        memset(row, 0xff, 128 * sizeof *row);
    } else if (!strcmp(status, "BOUND")) {
        centered(row, v->lines[2].text, y - 20, 2);
        centered(row, v->lines[3].text, y - 38, 1);
        label_row(row, v->lines[1].text[0] ? "待机" : "已绑定", y - 48);
    } else if (v->ai_visible && !v->lines[1].text[0] && strcmp(status, "AI ACTIVE")) {
        label_row(row, classic_label(status), y - 24);
        if (!strcmp(status, "AI SPEAKING")) {
            static const uint8_t bars[] = {4, 8, 10, 11, 14, 5, 6, 9, 12};
            for (unsigned i = 0; i < sizeof bars; ++i)
                if (y < 60 && y >= 60U - bars[i]) memset(row + 30 + 8 * i, 0xff, 4 * sizeof *row);
        } else if (y >= 52 && y < 58) {
            memset(row + 50, 0xff, 6 * sizeof *row);
            if (y >= 53 && y < 56) {
                memset(row + 63, 0xff, 3 * sizeof *row);
                memset(row + 75, 0xff, 3 * sizeof *row);
            }
        }
    } else {
        const char *label = classic_label(status);
        if (label && !v->lines[4].text[0]) {
            const bool detail = v->lines[1].text[0] || v->lines[3].text[0];
            label_row(row, label, y - (detail ? 17 : 26));
            for (unsigned i = 1; i <= 3; ++i) centered(row, v->lines[i].text, y - 26 - i * 9, 1);
        } else {
            y -= 15;
            if (y < 48) centered(row, v->lines[y / 8].text, y % 8, 1);
        }
    }
}

static void render_row(uint16_t width, const xiaotai_live_screen_view_t *v, const binding_qr_t *qr,
                       unsigned y, uint16_t *row)
{
    const unsigned qr_width = qr->side + 2U * BIND_QR_BORDER;
    const unsigned margin = (width - text_columns(width) * CELL_COLUMNS) / 2U;
    memset(row, 0, width * sizeof *row);
    if (width == 128 && !v->remote_unbind && !v->binding_code && strcmp(v->lines[0].text, "BIND CODE")) {
        classic_row(v, y, row);
    } else if (v->remote_unbind && y >= TITLE_HEIGHT) {
        notice_row(width, y, row);
    } else if (v->binding_code && y >= 64 - qr_width) {
        const unsigned scan = y - (64 - qr_width);
        const unsigned left = (width - qr_width) / 2;
        for (unsigned x = 0; x < qr_width; ++x) {
            const unsigned i = x - BIND_QR_BORDER, j = scan - BIND_QR_BORDER;
            if (i >= qr->side || j >= qr->side || !(qr->rows[j][i / 8] & (1U << (i % 8))))
                row[left + x] = UINT16_MAX;
        }
    } else if (v->binding_code && (v->lines[2].text[0] || qr->side > 25U)) {
        /* Reserve the full quiet zone. Larger symbols leave room for just
         * the code and expiry when both are present. */
        const unsigned first = qr_width > 37U && v->lines[2].text[0] ? 1U : 0U;
        const unsigned band = qr_width == 33U ? 10U : 9U;
        if (first + y / band >= 3U) return;
        const char *text = v->lines[first + y / band].text;
        const unsigned span = (unsigned)strlen(text) * CELL_COLUMNS;
        const unsigned left = span < width ? (width - span) / 2 : 0;
        status_panel_font_row(row + left, width - left, text, y % band);
    } else if (y < TITLE_HEIGHT) {
        status_panel_font_row(row + margin, width - margin, v->title, y);
    } else {
        y -= TITLE_HEIGHT;
        status_panel_font_row(row + margin, width - margin, v->lines[y / LINE_HEIGHT].text, y % LINE_HEIGHT);
    }
}

static xiaotai_err_t check_geometry(uint16_t width, uint16_t height, bool dual_eyes)
{
    if (width < 61U || height < 64U) return XIAOTAI_ERR_INVALID_ARG;
#if defined(XIAOTAI_DUAL_EYES) && XIAOTAI_DUAL_EYES
    dual_eyes = true;
#endif
    if (width > 128U || height > 64U || dual_eyes) return XIAOTAI_ERR_NOT_SUPPORTED;
    return XIAOTAI_OK;
}

static xiaotai_err_t check_config(const xiaotai_live_screen_config_t *cfg)
{
    if (!cfg || !cfg->strip || !cfg->present || !cfg->strip_rows) return XIAOTAI_ERR_INVALID_ARG;
    return check_geometry(cfg->width, cfg->height, cfg->dual_eyes);
}

xiaotai_err_t xiaotai_live_screen_init(xiaotai_live_screen_t *screen, const xiaotai_live_screen_config_t *config)
{
    if (!screen) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t err = check_config(config);
    if (err != XIAOTAI_OK) return err;
    memset(screen, 0, sizeof *screen);
    screen->config = *config;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_screen_draw_snapshot(xiaotai_live_screen_t *screen, const xiaotai_ui_snapshot_t *snap,
                                                bool *painted)
{
    if (painted) *painted = false;
    if (!screen || !snap) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t valid = check_config(&screen->config);
    if (valid != XIAOTAI_OK) return valid;

    xiaotai_live_screen_view_t view = {0};
    screen->last_snapshot = *snap;
    panel_filter(&screen->last_snapshot);
    if (!memchr(snap->binding.code, '\0', sizeof snap->binding.code))
        screen->last_snapshot.binding.code[0] = '\0';
#if XIAOTAI_FEATURE_AI_TALK
    ai_start_notice_update(&screen->ai_notice, &screen->last_snapshot, true, monotonic_now_ms());
#endif
    build_compact_view(screen, &screen->last_snapshot, &view);
    char url[BIND_QR_MAX_BYTES + 1U];
    const size_t length = view.binding_code ?
        binding_url(url, g_xiaotai_product_policy.branding.bind_base_url, view.lines[1].text) : 0;
    view.binding_code = length != 0;
    if (screen->drawn && !screen->in_progress && !memcmp(&view, &screen->shown, sizeof view)) {
        if (length) wipe_bytes(url, length);
        wipe_bytes(&view, sizeof view);
        return XIAOTAI_OK;
    }

    if (!screen->in_progress || memcmp(&view, &screen->pending_view, sizeof view)) {
        screen->pending_view = view;
        screen->resume_y = 0U;
    }
    const xiaotai_live_screen_config_t *cfg = &screen->config;
    binding_qr_t qr = {0};
    if (view.binding_code) {
        binding_qr(url, (unsigned)length, &qr);
        wipe_bytes(url, length);
    }
    uint16_t y = screen->resume_y;
    while (y < cfg->height) {
        uint16_t rows = cfg->strip_rows;
        if (y + rows > cfg->height) rows = (uint16_t)(cfg->height - y);
        for (uint16_t r = 0U; r < rows; ++r)
            render_row(cfg->width, &view, &qr, y + r, cfg->strip + (size_t)r * cfg->width);

        const xiaotai_live_screen_area_t area = {0U, y, cfg->width, rows};
        const xiaotai_err_t err = cfg->present(&area, cfg->strip, cfg->ctx);
        ++screen->presents;
        if (err != XIAOTAI_OK) {
            ++screen->failures;
            if (err == XIAOTAI_ERR_BUSY) {
                screen->in_progress = true;
                screen->resume_y = y;
            } else {
                xiaotai_live_screen_invalidate(screen);
            }
            wipe_bytes(&view, sizeof view);
            return err;
        }
        y = (uint16_t)(y + rows);
    }
    screen->shown = view;
    wipe_bytes(&view, sizeof view);
    wipe_bytes(&screen->pending_view, sizeof screen->pending_view);
    screen->in_progress = false;
    screen->resume_y = 0U;
    screen->drawn = true;
    ++screen->draws;
    if (painted) *painted = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_screen_draw(xiaotai_live_screen_t *screen, bool *painted)
{
    if (painted) *painted = false;
    if (!screen) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = panel_snapshot(&snap);
    if (err != XIAOTAI_OK) return err;
    return xiaotai_live_screen_draw_snapshot(screen, &snap, painted);
}

static xiaotai_err_t post_action(uint8_t action, uint64_t generation, uint16_t value, uint8_t muted)
{
    const xiaotai_ui_request_t req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof req,
        .action = (uint8_t)action,
        .muted = muted,
        .value = value,
        .generation = generation,
    };
    return xiaotai_ui_post(&req);
}

/* Guard the ending key until the old status disappears and a double-click
 * window elapses. A new call can still be answered immediately. */
#define ENDED_PAGE_WAIT_MS 2000U
static struct {
    uint64_t generation;             /* what the user ended; 0: nothing to watch */
    bool ai;                         /* a talk with 小钛, not a call */
    bool gone;
    uint32_t key;
    uint32_t over_ms, gone_ms;
} s_ui_ended;

#if PANEL_PHONE || XIAOTAI_FEATURE_AI_TALK
static xiaotai_err_t end_by_user(uint8_t action, uint64_t generation, uint32_t key)
{
    const xiaotai_err_t err = post_action(action, generation, 0U, 0U);
    if (err == XIAOTAI_OK) {
        memset(&s_ui_ended, 0, sizeof s_ui_ended);
        s_ui_ended.generation = generation;
        s_ui_ended.ai = action == XIAOTAI_UI_AI_STOP;
        s_ui_ended.key = key;
        s_ui_ended.over_ms = monotonic_now_ms();
    }
    return err;
}
#endif

/* A dropped press starts the window again, for a user who keeps pressing. */
static bool drop_second_press(const xiaotai_ui_snapshot_t *snap)
{
    if (s_ui_ended.generation == 0U || snap->call.state != XIAOTAI_UI_CALL_IDLE ||
        (s_ui_ended.ai && snap->ai.state != XIAOTAI_UI_SESSION_IDLE)) {
        return false;
    }
    s_ui_ended.gone = false;
    return true;
}

/* The key edges that count. In a room the key is the microphone and keeps working. */
static uint32_t drop_second_key(const xiaotai_ui_snapshot_t *snap, uint32_t keys)
{
    const uint32_t second = keys & s_ui_ended.key;
    if (second == 0U || snap->room.state != XIAOTAI_UI_SESSION_IDLE || !drop_second_press(snap)) return keys;
    return keys & ~second;
}

static xiaotai_err_t adjust_volume(const xiaotai_ui_snapshot_t *snap, bool up, bool *acted)
{
    int next = snap->volume_percent + (up ? (int)VOLUME_STEP : -(int)VOLUME_STEP);
    if (next < 0) next = 0;
    if (next > 100) next = 100;
    if (snap->muted || next == snap->volume_percent) return XIAOTAI_OK;
    xiaotai_err_t err = post_action(XIAOTAI_UI_SET_OUTPUT, 0, (uint16_t)next, snap->muted);
    if (acted && err == XIAOTAI_OK) *acted = true;
    return err;
}

#if XIAOTAI_FEATURE_AI_TALK
static xiaotai_err_t press_ai_key(const xiaotai_ui_snapshot_t *snap, bool *acted)
{
    /* Cancel a pending start through the same cooldown as other user exits.
     * Once connected, only interrupt speech and leave the session running. */
    if (snap->ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
        const xiaotai_err_t err = end_by_user(XIAOTAI_UI_AI_STOP, snap->ai.generation, XIAOTAI_LIVE_KEY_PRESSED);
        if (!err && acted) *acted = true;
        return err;
    }
    if (snap->ai.state != XIAOTAI_UI_SESSION_ACTIVE || snap->ai_phase != XIAOTAI_UI_AI_SPEAKING ||
        !(snap->actions & (UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT))) return XIAOTAI_OK;
    const xiaotai_err_t err = post_action(XIAOTAI_UI_AI_INTERRUPT, snap->ai.generation, 0U, 0U);
    if (!err && acted) *acted = true;
    return err;
}
#endif

xiaotai_err_t xiaotai_live_screen_key(xiaotai_live_screen_t *screen)
{
    if (!screen) return XIAOTAI_ERR_INVALID_ARG;
#if XIAOTAI_FEATURE_AI_TALK
    ui_notice_dismiss(&screen->ai_notice);
#endif
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = panel_snapshot(&snap);
    if (err != XIAOTAI_OK) return err;
    if (remote_unbind(&snap) || snap.binding.state == XIAOTAI_UI_BIND_WAITING) return XIAOTAI_OK;
    if (!snap.resident) return XIAOTAI_ERR_NOT_SUPPORTED;
#if PANEL_PHONE
    if (snap.call.ringing || snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        return post_action(call_answerable(&snap.call) ? XIAOTAI_UI_ANSWER : XIAOTAI_UI_HANGUP, snap.call.generation,
                           0U, 0U);
    }
#endif
#if XIAOTAI_FEATURE_AI_TALK
    if (snap.ai.state != XIAOTAI_UI_SESSION_IDLE) return press_ai_key(&snap, NULL);
    return post_action(XIAOTAI_UI_AI_START, 0U, 0U, 0U);
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

void xiaotai_live_screen_invalidate(xiaotai_live_screen_t *screen)
{
    if (!screen) return;
    wipe_bytes(&screen->shown, sizeof screen->shown);
    wipe_bytes(&screen->pending_view, sizeof screen->pending_view);
    screen->drawn = false;
    screen->in_progress = false;
    screen->resume_y = 0U;
}

/* ------------------------------------------- ui_live.h L1 wiring */

enum {
    LIVE_UI_INSTALL_EMPTY = 0U,
    LIVE_UI_INSTALL_BUSY = 1U,
    LIVE_UI_INSTALL_DONE = 2U
};

#define LIVE_UI_STEP_PERIOD_MS 20U
#define LIVE_UI_KEY_CAPS_KEYS                                                                              \
    (XIAOTAI_LIVE_KEY_CAP_MAIN | XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN |             \
     XIAOTAI_LIVE_KEY_CAP_PTT | XIAOTAI_LIVE_KEY_CAP_CALL | XIAOTAI_LIVE_KEY_CAP_AUX1 |                    \
     XIAOTAI_LIVE_KEY_CAP_AUX2)
#define LIVE_UI_KEY_CAPS_ALL (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | LIVE_UI_KEY_CAPS_KEYS)

static atomic_uint s_ui_install_state;
static xiaotai_live_display_t s_ui_display;
static atomic_uint s_ui_video_state;
static xiaotai_live_video_source_t s_ui_video_source;
#if XIAOTAI_FEATURE_ROOM
static uint64_t s_ui_last_room_gen;
static uint64_t s_ui_room_hold_gen;
static uint64_t s_ui_room_press_gen;
#endif
static bool s_ui_app_foreground = true;
static bool s_ui_pending_release;
#if XIAOTAI_FEATURE_ROOM
static uint64_t s_ui_pending_release_gen;
#endif
static xiaotai_key_gesture_state_t s_ui_gesture;
#if PANEL_PHONE
static uint64_t s_ui_answered_gen; /* undeclared keys only: the call a press answered, and the latest press on it */
static uint32_t s_ui_answered_ms;
#endif
static xiaotai_live_screen_t s_ui_app_screen;
static uint16_t *s_ui_app_strip;
static bool s_ui_app_bound;
static uint32_t s_ui_app_timer;
static uint32_t s_ui_poll_err_count;
static xiaotai_err_t s_ui_poll_last_err;
static uint32_t s_ui_draw_err_count;
static xiaotai_err_t s_ui_draw_last_err;
static uint32_t s_ui_step_err_count;
static xiaotai_err_t s_ui_step_last_err;

#define LIVE_UI_LOG_REPEAT_STRIDE 256U

static bool should_log_repeated_error(uint32_t count, xiaotai_err_t err, xiaotai_err_t prev_err)
{
    return count == 1U || err != prev_err || (count % LIVE_UI_LOG_REPEAT_STRIDE) == 0U;
}

#if XIAOTAI_FEATURE_ROOM
static void clear_pending_release(void)
{
    s_ui_pending_release = false;
    s_ui_pending_release_gen = 0U;
}

static xiaotai_err_t post_room_listen_with_retry(uint64_t room_gen, bool *acted)
{
    if (room_gen == 0U) return XIAOTAI_OK;
    const xiaotai_err_t perr = post_action(XIAOTAI_UI_ROOM_LISTEN, room_gen, 0U, 0U);
    if (perr == XIAOTAI_OK) {
        clear_pending_release();
        if (acted) *acted = true;
    } else if (perr == XIAOTAI_ERR_BUSY) {
        s_ui_pending_release = true;
        s_ui_pending_release_gen = room_gen;
    } else {
        clear_pending_release();
    }
    return perr;
}

static xiaotai_err_t service_pending_room_release(const xiaotai_ui_snapshot_t *snap, bool *acted)
{
    if (!s_ui_pending_release) return XIAOTAI_OK;
    if (snap->room.state != XIAOTAI_UI_SESSION_ACTIVE) {
        clear_pending_release();
        return XIAOTAI_OK;
    }
    if (s_ui_pending_release_gen != 0U && snap->room.generation != s_ui_pending_release_gen) {
        clear_pending_release();
        return XIAOTAI_OK;
    }
    if (s_ui_pending_release_gen == 0U && snap->ptt == 0U) {
        clear_pending_release();
        return XIAOTAI_OK;
    }
    return post_room_listen_with_retry(snap->room.generation, acted);
}

static void release_mic_on_background(xiaotai_live_screen_t *screen)
{
    const uint64_t held_gen = s_ui_room_hold_gen;
    xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = panel_snapshot(&snap);
    if (err != XIAOTAI_OK) {
        if (err == XIAOTAI_ERR_BUSY && !s_ui_pending_release) {
            uint64_t known_gen = held_gen;
            if (known_gen == 0U && screen && screen->last_snapshot.room.state == XIAOTAI_UI_SESSION_ACTIVE &&
                screen->last_snapshot.ptt != 0U) {
                known_gen = screen->last_snapshot.room.generation;
            }
            if (known_gen == 0U && s_ui_last_room_gen != 0U &&
                (screen == NULL || screen->last_snapshot.ptt != 0U)) {
                known_gen = s_ui_last_room_gen;
            }
            s_ui_pending_release = true;
            s_ui_pending_release_gen = known_gen;
        }
        s_ui_room_hold_gen = 0U;
        return;
    }
    s_ui_last_room_gen = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE) ? snap.room.generation : 0U;
    if (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE &&
        (snap.ptt || held_gen == snap.room.generation ||
         (s_ui_pending_release && (!s_ui_pending_release_gen || s_ui_pending_release_gen == snap.room.generation)))) {
        (void)post_room_listen_with_retry(snap.room.generation, NULL);
    } else {
        clear_pending_release();
    }
    s_ui_room_hold_gen = 0U;
}
#endif

static void release_ui_app_resources(void)
{
    if (s_ui_app_timer != 0U) {
        if (xiaotai_framework_active()) xiaotai_timer_cancel(s_ui_app_timer);
        s_ui_app_timer = 0U;
    }
    s_ui_app_bound = false;
    wipe_bytes(&s_ui_app_screen, sizeof s_ui_app_screen);
    if (s_ui_app_strip) {
        xiaotai_mem_free(s_ui_app_strip);
        s_ui_app_strip = NULL;
    }
}

static void reset_ui_input_state(void)
{
#if XIAOTAI_FEATURE_ROOM
    s_ui_last_room_gen = 0U;
    s_ui_room_hold_gen = 0U;
    s_ui_room_press_gen = 0U;
#endif
#if PANEL_PHONE
    s_ui_answered_gen = 0U;
#endif
    memset(&s_ui_ended, 0, sizeof s_ui_ended);
    s_ui_app_foreground = true;
    s_ui_poll_err_count = 0U;
    s_ui_poll_last_err = XIAOTAI_OK;
    s_ui_draw_err_count = 0U;
    s_ui_draw_last_err = XIAOTAI_OK;
    s_ui_step_err_count = 0U;
    s_ui_step_last_err = XIAOTAI_OK;
    xiaotai_key_gesture_init(&s_ui_gesture, s_ui_display.declared_keys);
#if XIAOTAI_FEATURE_ROOM
    clear_pending_release();
#endif
    release_ui_app_resources();
}

static xiaotai_err_t installed_present_adapter(const xiaotai_live_screen_area_t *area, const uint16_t *pixels,
                                               void *ctx)
{
    (void)ctx;
    if (!area || !pixels) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_load_explicit(&s_ui_install_state, memory_order_acquire) != LIVE_UI_INSTALL_DONE ||
        !s_ui_display.present) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    return s_ui_display.present(area->x, area->y, area->width, area->height, pixels);
}

static uint32_t monotonic_now_ms(void)
{
    const int64_t us = xiaotai_time_us();
    return us > 0 ? (uint32_t)((uint64_t)us / 1000U) : 0U;
}

static bool ended_page_shown(const xiaotai_live_screen_t *screen)
{
    if (!screen || !screen->drawn) return false;
    return s_ui_ended.ai ? screen->shown.ai_visible : screen->shown.call_visible;
}

/* Runs on every input poll. The window counts from the poll that finds the old page gone, not from the request: the
 * platform and the panel may be slow. A panel that stays busy does not hold the key back for longer than the wait. */
static void watch_ended(const xiaotai_live_screen_t *screen)
{
    if (s_ui_ended.generation == 0U) return;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    if (panel_snapshot(&snap) != XIAOTAI_OK) return;
    const uint32_t now_ms = monotonic_now_ms();
    const bool live = s_ui_ended.ai ? snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
                                          snap.ai.generation == s_ui_ended.generation
                                    : snap.call.state != XIAOTAI_UI_CALL_IDLE &&
                                          snap.call.generation == s_ui_ended.generation;
    if (live) s_ui_ended.over_ms = now_ms;
    if (live || (ended_page_shown(screen) && (uint32_t)(now_ms - s_ui_ended.over_ms) < ENDED_PAGE_WAIT_MS)) {
        s_ui_ended.gone = false;
    } else if (!s_ui_ended.gone) {
        s_ui_ended.gone = true;
        s_ui_ended.gone_ms = now_ms;
    } else if ((uint32_t)(now_ms - s_ui_ended.gone_ms) >= XIAOTAI_KEY_DOUBLE_WINDOW_MS) {
        s_ui_ended.generation = 0U;
    }
}

#if PANEL_PHONE
/* Undeclared keys act on the press itself. The rest of a double click must not hang up the call it just answered. */
static xiaotai_err_t press_call(const xiaotai_ui_call_t *call, bool *acted)
{
    const uint32_t now_ms = monotonic_now_ms();
    const bool answer = call_answerable(call);
    if (!answer && s_ui_answered_gen == call->generation &&
        (uint32_t)(now_ms - s_ui_answered_ms) < XIAOTAI_KEY_DOUBLE_WINDOW_MS) {
        s_ui_answered_ms = now_ms;
        return XIAOTAI_OK;
    }
    if (acted) *acted = true;
    const xiaotai_err_t err = answer ? post_action(XIAOTAI_UI_ANSWER, call->generation, 0U, 0U)
                                     : end_by_user(XIAOTAI_UI_HANGUP, call->generation, XIAOTAI_LIVE_KEY_PRESSED);
    if (answer && err == XIAOTAI_OK) {
        s_ui_answered_gen = call->generation;
        s_ui_answered_ms = now_ms;
    }
    return err;
}
#endif

static xiaotai_err_t dispatch_main_key(const xiaotai_live_screen_t *screen, uint32_t keys, bool *acted)
{
    const bool pressed = (keys & XIAOTAI_LIVE_KEY_PRESSED) != 0U;
#if XIAOTAI_FEATURE_ROOM
    const bool released = (keys & XIAOTAI_LIVE_KEY_RELEASED) != 0U;

    /* A fresh press immediately supersedes any stale pending release intent. */
    if (pressed && !released) {
        clear_pending_release();
    }
    if (!pressed && !released && !s_ui_pending_release) return XIAOTAI_OK;
#else
    (void)screen;
    if (!pressed) return XIAOTAI_OK;
#endif

    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = panel_snapshot(&snap);
    if (err != XIAOTAI_OK) {
#if XIAOTAI_FEATURE_ROOM
        if (released && err == XIAOTAI_ERR_BUSY) {
            /* Never discard KEY_RELEASED when snapshot read contends: retain
             * pending release locked to the last observed active room gen. */
            uint64_t known_gen = s_ui_last_room_gen;
            if (known_gen == 0U && screen != NULL && screen->drawn &&
                screen->last_snapshot.room.state == XIAOTAI_UI_SESSION_ACTIVE) {
                known_gen = screen->last_snapshot.room.generation;
            }
            s_ui_pending_release = true;
            s_ui_pending_release_gen = known_gen;
        }
#endif
        return err;
    }

#if XIAOTAI_FEATURE_ROOM
    s_ui_last_room_gen = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE) ? snap.room.generation : 0U;

    if (released || (!pressed && s_ui_pending_release)) {
        const bool is_retry = !released && s_ui_pending_release;
        if (snap.room.state != XIAOTAI_UI_SESSION_ACTIVE) {
            clear_pending_release();
            return XIAOTAI_OK;
        }
        if (is_retry && s_ui_pending_release_gen != 0U && snap.room.generation != s_ui_pending_release_gen) {
            /* Room changed generation: clear pending release, never affect new room. */
            clear_pending_release();
            return XIAOTAI_OK;
        }
        /* Never clear pending_release solely from transient snap.ptt == 0:
         * an earlier LISTEN1 + queued TALK2 in FIFO can momentarily show ptt==0
         * before TALK2 dequeues. Deliver one ROOM_LISTEN into FIFO to close. */
        const xiaotai_err_t perr = post_action(XIAOTAI_UI_ROOM_LISTEN, snap.room.generation, 0U, 0U);
        if (perr == XIAOTAI_OK) {
            clear_pending_release();
            if (acted) *acted = true;
        } else if (perr == XIAOTAI_ERR_BUSY) {
            s_ui_pending_release = true;
            s_ui_pending_release_gen = snap.room.generation;
        } else {
            clear_pending_release();
        }
        return perr;
    }
#endif

    if (remote_unbind(&snap) || snap.binding.state == XIAOTAI_UI_BIND_WAITING) return XIAOTAI_OK;
    if (pressed && drop_second_key(&snap, XIAOTAI_LIVE_KEY_PRESSED) == 0U) return XIAOTAI_OK;
#if XIAOTAI_FEATURE_ROOM
    if (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE && pressed) {
        const xiaotai_err_t perr = post_action(XIAOTAI_UI_ROOM_TALK, snap.room.generation, 0U, 0U);
        if (perr == XIAOTAI_OK && acted) *acted = true;
        return perr;
    }
#endif
    if (!pressed) return XIAOTAI_OK;

    if (snap.binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM) {
        if (acted) *acted = true;
        return post_action(XIAOTAI_UI_BIND_CONFIRM, snap.binding.generation, 0U, 0U);
    }
#if PANEL_PHONE
    if (snap.call.ringing || snap.call.state != XIAOTAI_UI_CALL_IDLE) return press_call(&snap.call, acted);
#endif
#if XIAOTAI_FEATURE_AI_TALK
    if (!snap.resident) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (snap.ai.state != XIAOTAI_UI_SESSION_IDLE) return press_ai_key(&snap, acted);
    if (acted) *acted = true;
    return post_action(XIAOTAI_UI_AI_START, 0U, 0U, 0U);
#else
    return XIAOTAI_OK;
#endif
}

/* The binding page holds nothing a key could interrupt, except while saving.
 * A board with keys only has no other way out of it than retry, a new network or a reset. */
static bool binding_takes_keys(const xiaotai_ui_snapshot_t *snap)
{
    return snap->provisioning == XIAOTAI_UI_SETUP_OFF &&
           (snap->binding.state == XIAOTAI_UI_BIND_WAITING || snap->binding.state == XIAOTAI_UI_BIND_FAILED ||
            snap->binding.state == XIAOTAI_UI_BIND_SAVE_FAILED || binding_cancelled(&snap->binding));
}

static xiaotai_key_ctx_t snapshot_key_ctx(const xiaotai_ui_snapshot_t *snap)
{
    if (snap->provisioning != XIAOTAI_UI_SETUP_OFF) return XIAOTAI_KEY_CTX_PROVISIONING;
    if (binding_takes_keys(snap) || remote_unbind(snap)) return XIAOTAI_KEY_CTX_IDLE; /* the standby holds; see dispatch for clicks */
    if (snap->binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM) return XIAOTAI_KEY_CTX_BIND_CONFIRM;
    if (binding_is_foreground(&snap->binding)) return XIAOTAI_KEY_CTX_PROVISIONING;
#if PANEL_PHONE
    if (call_answerable(&snap->call)) return XIAOTAI_KEY_CTX_RINGING;
    if (snap->call.state != XIAOTAI_UI_CALL_IDLE) return XIAOTAI_KEY_CTX_IN_CALL;
#endif
#if XIAOTAI_FEATURE_ROOM
    if (snap->room.state == XIAOTAI_UI_SESSION_ACTIVE) return XIAOTAI_KEY_CTX_ROOM_ACTIVE;
    if (snap->room.state == XIAOTAI_UI_SESSION_CONNECTING) return XIAOTAI_KEY_CTX_ROOM_CONNECTING;
#endif
#if XIAOTAI_FEATURE_AI_TALK
    if (snap->ai.state != XIAOTAI_UI_SESSION_IDLE) return XIAOTAI_KEY_CTX_AI;
#endif
    return XIAOTAI_KEY_CTX_IDLE;
}

static xiaotai_err_t post_with_acted(uint8_t action, uint64_t generation, uint16_t value, uint8_t muted, bool *acted)
{
    const xiaotai_err_t err = post_action(action, generation, value, muted);
    if (err == XIAOTAI_OK && acted) *acted = true;
    return err;
}

#if PANEL_PHONE || XIAOTAI_FEATURE_AI_TALK
static xiaotai_err_t end_by_key(uint8_t action, uint64_t generation, xiaotai_key_id_t key, bool *acted)
{
    const uint32_t edge = key == XIAOTAI_KEY_ID_CALL ? XIAOTAI_LIVE_KEY_CALL_PRESSED : XIAOTAI_LIVE_KEY_PRESSED;
    const xiaotai_err_t err = end_by_user(action, generation, edge);
    if (err == XIAOTAI_OK && acted) *acted = true;
    return err;
}
#endif

#if XIAOTAI_FEATURE_WECHAT || XIAOTAI_FEATURE_CALL
static xiaotai_err_t dial_first_audio(const xiaotai_ui_snapshot_t *snap, bool *acted)
{
    if (!snap->contacts_generation || snap->view.state != XIAOTAI_UI_SESSION_IDLE) return XIAOTAI_OK;
#if XIAOTAI_FEATURE_WECHAT
    /* Only standby may use index zero on an empty book to request guidance. */
    const bool guide = !snap->device_count && snap->ai.state == XIAOTAI_UI_SESSION_IDLE;
    if ((snap->wechat_count || guide) && (snap->actions & (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL)))
        return post_with_acted(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap->contacts_generation, 0U, 0U, acted);
#endif
#if XIAOTAI_FEATURE_CALL
    if (!(snap->actions & (UINT64_C(1) << XIAOTAI_UI_DIAL))) return XIAOTAI_OK;
    for (uint16_t i = 0; i < snap->device_count; ++i) {
        xiaotai_ui_contact_t device = {0};
        const xiaotai_err_t err = xiaotai_ui_contact(snap->contacts_generation, i, &device);
        if (err) return err;
        if (!device.online_known || device.online)
            return post_with_acted(XIAOTAI_UI_DIAL, snap->contacts_generation, i, 0U, acted);
    }
#endif
    return XIAOTAI_OK;
}
#endif

static xiaotai_err_t dispatch_gesture_event(const xiaotai_ui_snapshot_t *snap, xiaotai_key_ctx_t ctx,
                                            const xiaotai_key_gesture_event_t *ev, bool *acted)
{
    switch (ev->kind) {
#if XIAOTAI_FEATURE_ROOM
    case XIAOTAI_KEY_GESTURE_HOLD_START: {
        if (!s_ui_app_foreground || snap->room.state != XIAOTAI_UI_SESSION_ACTIVE ||
            (s_ui_room_press_gen != 0U && s_ui_room_press_gen != snap->room.generation)) {
            xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
            return XIAOTAI_OK;
        }
        clear_pending_release();
        const xiaotai_err_t perr = post_with_acted(XIAOTAI_UI_ROOM_TALK, snap->room.generation, 0U, 0U, acted);
        s_ui_room_hold_gen = (perr == XIAOTAI_OK) ? snap->room.generation : 0U;
        return perr;
    }
    case XIAOTAI_KEY_GESTURE_HOLD_END: {
        const uint64_t hold_gen = s_ui_room_hold_gen;
        s_ui_room_hold_gen = 0U;
        if (snap->room.state != XIAOTAI_UI_SESSION_ACTIVE || hold_gen == 0U || snap->room.generation != hold_gen) {
            if (s_ui_pending_release &&
                (s_ui_pending_release_gen == 0U || s_ui_pending_release_gen == hold_gen)) {
                clear_pending_release();
            }
            return XIAOTAI_OK;
        }
        return post_room_listen_with_retry(hold_gen, acted);
    }
#endif
    case XIAOTAI_KEY_GESTURE_REPROVISION:
        return post_with_acted(XIAOTAI_UI_REPROVISION, 0U, 0U, 0U, acted);
    case XIAOTAI_KEY_GESTURE_FACTORY_RESET:
        return post_with_acted(XIAOTAI_UI_FACTORY_RESET, 0U, 0U, 0U, acted);
    default:
        break;
    }

    if (ev->key == XIAOTAI_KEY_ID_VOL_UP || ev->key == XIAOTAI_KEY_ID_VOL_DOWN) {
        if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT) {
            return adjust_volume(snap, ev->key == XIAOTAI_KEY_ID_VOL_UP, acted);
        }
        return XIAOTAI_OK;
    }

    if (remote_unbind(snap)) return XIAOTAI_OK;
    if (binding_takes_keys(snap)) {
        if (ev->key == XIAOTAI_KEY_ID_MAIN && ev->kind == XIAOTAI_KEY_GESTURE_SHORT &&
            snap->binding.state != XIAOTAI_UI_BIND_WAITING &&
            (!binding_cancelled(&snap->binding) || (snap->actions & (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY)))) {
            return post_with_acted(XIAOTAI_UI_BIND_RETRY, snap->binding.generation, 0U, 0U, acted);
        }
        return XIAOTAI_OK;
    }

    const bool main = ev->key == XIAOTAI_KEY_ID_MAIN;
    const bool single = ev->kind == XIAOTAI_KEY_GESTURE_SHORT;
    if (!main && ev->key != XIAOTAI_KEY_ID_CALL) return XIAOTAI_OK;
#if PANEL_PHONE
    if (ctx == XIAOTAI_KEY_CTX_RINGING) {
        if (single) return post_with_acted(XIAOTAI_UI_ANSWER, snap->call.generation, 0U, 0U, acted);
        if (ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE || ev->kind == XIAOTAI_KEY_GESTURE_LONG_700)
            return end_by_key(XIAOTAI_UI_REJECT, snap->call.generation, ev->key, acted);
    }
    if (ctx == XIAOTAI_KEY_CTX_IN_CALL && single)
        return end_by_key(XIAOTAI_UI_HANGUP, snap->call.generation, ev->key, acted);
#endif
#if XIAOTAI_FEATURE_WECHAT || XIAOTAI_FEATURE_CALL
    if (ctx == XIAOTAI_KEY_CTX_IDLE && ((main && ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE) || (!main && single)))
        return dial_first_audio(snap, acted);
#endif
    if (!main) return XIAOTAI_OK;
    if (ctx == XIAOTAI_KEY_CTX_BIND_CONFIRM && single)
        return post_with_acted(XIAOTAI_UI_BIND_CONFIRM, snap->binding.generation, 0U, 0U, acted);
#if XIAOTAI_FEATURE_AI_TALK
    if (ctx == XIAOTAI_KEY_CTX_AI) {
        if (ev->kind == XIAOTAI_KEY_GESTURE_LONG_700 ||
            (ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE && snap->ai.state == XIAOTAI_UI_SESSION_CONNECTING))
            return end_by_key(XIAOTAI_UI_AI_STOP, snap->ai.generation, ev->key, acted);
#if XIAOTAI_FEATURE_WECHAT || XIAOTAI_FEATURE_CALL
        if (ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE && snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE)
            return dial_first_audio(snap, acted);
#endif
        if (single) return press_ai_key(snap, acted);
    }
    if (ctx == XIAOTAI_KEY_CTX_IDLE && single) {
        if (!snap->resident) return XIAOTAI_ERR_NOT_SUPPORTED;
        return post_with_acted(XIAOTAI_UI_AI_START, 0U, 0U, 0U, acted);
    }
#endif
    return XIAOTAI_OK;
}

static xiaotai_err_t dispatch_explicit_keys(uint32_t declared_keys, uint32_t raw_keys, bool *acted)
{
    const uint32_t filtered = xiaotai_key_gesture_filter_keys(declared_keys, raw_keys);
    if (filtered == 0U && xiaotai_key_gesture_idle(&s_ui_gesture) && !s_ui_pending_release) {
        return XIAOTAI_OK;
    }

    const uint32_t now_ms = monotonic_now_ms();
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = panel_snapshot(&snap);
    if (err != XIAOTAI_OK) {
        if (xiaotai_key_gesture_consume_busy(&s_ui_gesture, filtered, now_ms)) {
#if XIAOTAI_FEATURE_ROOM
            const uint64_t hold_gen = s_ui_room_hold_gen;
            s_ui_room_hold_gen = 0U;
            if (err == XIAOTAI_ERR_BUSY && hold_gen != 0U) {
                s_ui_pending_release = true;
                s_ui_pending_release_gen = hold_gen;
            }
#endif
        }
        return err;
    }

#if XIAOTAI_FEATURE_ROOM
    s_ui_last_room_gen = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE) ? snap.room.generation : 0U;

    /* Never let a room hold or <250ms residual press carried across a room
     * generation change or background state fire ROOM_TALK or release the new room's mic. */
    const bool room_active = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE);
    if (!s_ui_app_foreground || !room_active) {
        if (s_ui_room_hold_gen != 0U || s_ui_room_press_gen != 0U) {
            xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
            s_ui_room_hold_gen = 0U;
            s_ui_room_press_gen = 0U;
        }
    } else if ((s_ui_room_hold_gen != 0U && snap.room.generation != s_ui_room_hold_gen) ||
               (s_ui_room_press_gen != 0U && snap.room.generation != s_ui_room_press_gen)) {
        xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
        s_ui_room_hold_gen = 0U;
        s_ui_room_press_gen = 0U;
    }

    /* Always service a pending room release before spending another queue slot. */
    const xiaotai_err_t rerr = service_pending_room_release(&snap, acted);
    if (rerr != XIAOTAI_OK) {
        if (xiaotai_key_gesture_consume_busy(&s_ui_gesture, filtered, now_ms)) {
            const uint64_t hold_gen = s_ui_room_hold_gen;
            s_ui_room_hold_gen = 0U;
            if (rerr == XIAOTAI_ERR_BUSY && hold_gen != 0U && !s_ui_pending_release) {
                s_ui_pending_release = true;
                s_ui_pending_release_gen = hold_gen;
            }
        }
        return rerr;
    }

    const bool room_key_pressed =
        (filtered & (XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_PTT_PRESSED)) != 0U;
    if (room_active && room_key_pressed && s_ui_app_foreground &&
        !s_ui_gesture.slots[XIAOTAI_KEY_ID_MAIN].down &&
        !s_ui_gesture.slots[XIAOTAI_KEY_ID_PTT].down) {
        s_ui_room_press_gen = snap.room.generation;
    }
#endif

    const xiaotai_key_ctx_t ctx = snapshot_key_ctx(&snap);
    xiaotai_key_gesture_event_t events[XIAOTAI_KEY_EVENTS_MAX];
    const size_t n = xiaotai_key_gesture_step(&s_ui_gesture, drop_second_key(&snap, filtered), now_ms, ctx, events,
                                              XIAOTAI_KEY_EVENTS_MAX);
#if XIAOTAI_FEATURE_ROOM
    if (!s_ui_gesture.slots[XIAOTAI_KEY_ID_MAIN].down &&
        !s_ui_gesture.slots[XIAOTAI_KEY_ID_PTT].down) {
        s_ui_room_press_gen = 0U;
    } else if (!s_ui_app_foreground && room_active) {
        xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
        s_ui_room_press_gen = 0U;
    }
#endif
    xiaotai_err_t first_err = XIAOTAI_OK;
    for (size_t i = 0U; i < n; ++i) {
        const xiaotai_err_t derr = dispatch_gesture_event(&snap, ctx, &events[i], acted);
        if (first_err == XIAOTAI_OK && derr != XIAOTAI_OK) first_err = derr;
    }
    return first_err;
}

static xiaotai_err_t dispatch_key_edges(const xiaotai_live_screen_t *screen, uint32_t keys, bool *acted)
{
    if ((s_ui_display.declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) != 0U) {
        return dispatch_explicit_keys(s_ui_display.declared_keys, keys, acted);
    }
    /* Legacy zero-initialized callers (declared_keys == 0U): preserve existing
     * main / vol_up / vol_down immediate edge behavior for zero regression. */
    /* Always service a pending room release before spending another queue slot. */
    xiaotai_err_t err = dispatch_main_key(screen, keys, acted);
    const bool up = (keys & XIAOTAI_LIVE_KEY_VOL_UP_PRESSED) != 0;
    const bool down = (keys & XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED) != 0;
    if (err != XIAOTAI_OK || up == down) return err;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    err = panel_snapshot(&snap);
    return err == XIAOTAI_OK ? adjust_volume(&snap, up, acted) : err;
}

xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display)
{
    if (!display) return XIAOTAI_ERR_INVALID_ARG;
    if ((display->declared_keys & ~LIVE_UI_KEY_CAPS_ALL) != 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (display->declared_keys != 0U && (display->declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) == 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (display->poll == NULL && (display->declared_keys & LIVE_UI_KEY_CAPS_KEYS) != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (display->present != NULL) {
        if (display->width == 0U || display->height == 0U || display->strip_rows == 0U ||
            display->strip_rows > display->height) {
            return XIAOTAI_ERR_INVALID_ARG;
        }
    } else {
        /* Headless (with or without poll) MUST have all display geometry fields zeroed. */
        if (display->width != 0U || display->height != 0U || display->strip_rows != 0U || display->swap_bytes) {
            return XIAOTAI_ERR_INVALID_ARG;
        }
    }
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;

    unsigned expected = LIVE_UI_INSTALL_EMPTY;
    if (!atomic_compare_exchange_strong_explicit(&s_ui_install_state, &expected, LIVE_UI_INSTALL_BUSY,
                                                 memory_order_acq_rel, memory_order_acquire)) {
        return XIAOTAI_ERR_INVALID_STATE;
    }

    s_ui_display = *display;
    reset_ui_input_state();
    if (xiaotai_framework_active()) {
        wipe_bytes(&s_ui_display, sizeof s_ui_display);
        atomic_store_explicit(&s_ui_install_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    atomic_store_explicit(&s_ui_install_state, LIVE_UI_INSTALL_DONE, memory_order_release);
    return XIAOTAI_OK;
}

void xiaotai_live_ui_reset(void)
{
    (void)atomic_exchange_explicit(&s_ui_install_state, LIVE_UI_INSTALL_BUSY, memory_order_acq_rel);
    wipe_bytes(&s_ui_display, sizeof s_ui_display);
    (void)atomic_exchange_explicit(&s_ui_video_state, LIVE_UI_INSTALL_BUSY, memory_order_acq_rel);
    wipe_bytes(&s_ui_video_source, sizeof s_ui_video_source);
    atomic_store_explicit(&s_ui_video_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
    reset_ui_input_state();
    atomic_store_explicit(&s_ui_install_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
}

bool xiaotai_live_ui_installed(xiaotai_live_display_t *out)
{
    if (atomic_load_explicit(&s_ui_install_state, memory_order_acquire) != LIVE_UI_INSTALL_DONE) {
        return false;
    }
    if (out) *out = s_ui_display;
    return true;
}

xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *source)
{
    const bool clear = (source == NULL) || (source->acquire == NULL && source->release == NULL);
    if (!clear && (source->acquire == NULL || source->release == NULL)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;

    unsigned prev = atomic_load_explicit(&s_ui_video_state, memory_order_acquire);
    for (;;) {
        if (prev == LIVE_UI_INSTALL_BUSY) return XIAOTAI_ERR_INVALID_STATE;
        if (atomic_compare_exchange_weak_explicit(&s_ui_video_state, &prev, LIVE_UI_INSTALL_BUSY,
                                                  memory_order_acq_rel, memory_order_acquire)) {
            break;
        }
    }

    if (xiaotai_framework_active()) {
        atomic_store_explicit(&s_ui_video_state, prev, memory_order_release);
        return XIAOTAI_ERR_INVALID_STATE;
    }

    if (clear) {
        wipe_bytes(&s_ui_video_source, sizeof s_ui_video_source);
        atomic_store_explicit(&s_ui_video_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
    } else {
        s_ui_video_source = *source;
        atomic_store_explicit(&s_ui_video_state, LIVE_UI_INSTALL_DONE, memory_order_release);
    }
    return XIAOTAI_OK;
}

bool xiaotai_live_video_ui_installed(xiaotai_live_video_source_t *out)
{
    if (atomic_load_explicit(&s_ui_video_state, memory_order_acquire) != LIVE_UI_INSTALL_DONE) {
        return false;
    }
    if (out) *out = s_ui_video_source;
    return true;
}

xiaotai_err_t xiaotai_live_ui_bind_screen(xiaotai_live_screen_t *screen, uint16_t *strip)
{
    if (!screen || !strip) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;
    if (!disp.present) return XIAOTAI_ERR_NOT_SUPPORTED;

    const xiaotai_live_screen_config_t cfg = {
        .width = disp.width,
        .height = disp.height,
        .strip = strip,
        .strip_rows = disp.strip_rows,
        .swap_bytes = disp.swap_bytes,
        .present = installed_present_adapter,
        .ctx = NULL,
    };
    return xiaotai_live_screen_init(screen, &cfg);
}

xiaotai_err_t xiaotai_live_ui_poll_input(xiaotai_live_screen_t *screen, xiaotai_live_input_t *out_sample, bool *acted)
{
    if (acted) *acted = false;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;
    if (!disp.poll) return XIAOTAI_OK;
    watch_ended(screen);

    xiaotai_live_input_t sample = {0};
    const xiaotai_err_t err = disp.poll(&sample);
    if (err != XIAOTAI_OK) {
        /* A panel that keeps failing must not stop the keys: without a new edge this retries a release that found
         * the UI busy and lets held keys and clicks reach their time. The caller still gets the poll error. */
        (void)dispatch_key_edges(screen, 0U, acted);
        return err;
    }
#if XIAOTAI_FEATURE_AI_TALK
    const bool main = !disp.declared_keys || (disp.declared_keys & XIAOTAI_LIVE_KEY_CAP_MAIN);
    if (screen && (sample.down || (main && (sample.keys & XIAOTAI_LIVE_KEY_PRESSED))))
        ui_notice_dismiss(&screen->ai_notice);
#endif
    if (out_sample) *out_sample = sample;
    return dispatch_key_edges(screen, sample.keys, acted);
}

xiaotai_err_t xiaotai_live_ui_step(xiaotai_live_screen_t *screen, bool *painted, bool *acted)
{
    if (painted) *painted = false;
    if (acted) *acted = false;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;

    xiaotai_err_t perr = XIAOTAI_OK;
    if (disp.poll != NULL) {
        perr = xiaotai_live_ui_poll_input(screen, NULL, acted);
        if (perr != XIAOTAI_OK) {
            const xiaotai_err_t prev = s_ui_poll_last_err;
            ++s_ui_poll_err_count;
            s_ui_poll_last_err = perr;
            if (should_log_repeated_error(s_ui_poll_err_count, perr, prev)) {
                XIAOTAI_LOGW(LIVE_UI_TAG, "input poll failed: err=%d count=%" PRIu32, (int)perr, s_ui_poll_err_count);
            }
        } else if (s_ui_poll_err_count > 0U) {
            XIAOTAI_LOGI(LIVE_UI_TAG, "input poll recovered after %" PRIu32 " errors", s_ui_poll_err_count);
            s_ui_poll_err_count = 0U;
            s_ui_poll_last_err = XIAOTAI_OK;
        }
    }

#if XIAOTAI_FEATURE_ROOM
    if (disp.poll == NULL && s_ui_pending_release) {
        xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
        if (panel_snapshot(&snap) == XIAOTAI_OK) {
            (void)service_pending_room_release(&snap, acted);
        }
    }
#endif

    if (disp.present != NULL && screen != NULL) {
        const bool first_pending = (screen->draws == 0U);
        bool local_painted = false;
        const xiaotai_err_t derr = xiaotai_live_screen_draw(screen, &local_painted);
        if (painted) *painted = local_painted;
        if (derr != XIAOTAI_OK) {
            const xiaotai_err_t prev = s_ui_draw_last_err;
            ++s_ui_draw_err_count;
            s_ui_draw_last_err = derr;
            if (should_log_repeated_error(s_ui_draw_err_count, derr, prev)) {
                if (derr == XIAOTAI_ERR_BUSY) {
                    XIAOTAI_LOGW(LIVE_UI_TAG, "display present busy: retry next tick (y=%u count=%" PRIu32 ")",
                                 (unsigned)screen->resume_y, s_ui_draw_err_count);
                } else {
                    XIAOTAI_LOGE(LIVE_UI_TAG, "display present failed: err=%d count=%" PRIu32,
                                 (int)derr, s_ui_draw_err_count);
                }
            }
            return derr;
        }
        if (s_ui_draw_err_count > 0U) {
            XIAOTAI_LOGI(LIVE_UI_TAG, "display present recovered after %" PRIu32 " errors", s_ui_draw_err_count);
            s_ui_draw_err_count = 0U;
            s_ui_draw_last_err = XIAOTAI_OK;
        }
        if (first_pending && local_painted && screen->drawn) {
            XIAOTAI_LOGI(LIVE_UI_TAG, "first frame painted (%ux%u strip_rows=%u swap=%u)",
                         (unsigned)screen->config.width, (unsigned)screen->config.height,
                         (unsigned)screen->config.strip_rows, (unsigned)screen->config.swap_bytes);
        }
        return XIAOTAI_OK;
    }

    return perr;
}

static void live_ui_app_tick(void *ctx);

static void live_ui_app_run_step(void)
{
    const xiaotai_err_t serr = xiaotai_live_ui_step(s_ui_app_bound ? &s_ui_app_screen : NULL, NULL, NULL);
    if (serr == XIAOTAI_ERR_INVALID_STATE) {
        const xiaotai_err_t prev = s_ui_step_last_err;
        ++s_ui_step_err_count;
        s_ui_step_last_err = serr;
        if (should_log_repeated_error(s_ui_step_err_count, serr, prev)) {
            XIAOTAI_LOGW(LIVE_UI_TAG, "ui step invalid state: err=%d count=%" PRIu32,
                         (int)serr, s_ui_step_err_count);
        }
    } else if (serr == XIAOTAI_OK && s_ui_step_err_count > 0U) {
        s_ui_step_err_count = 0U;
        s_ui_step_last_err = XIAOTAI_OK;
    }
    const xiaotai_err_t terr = xiaotai_timer_start(LIVE_UI_STEP_PERIOD_MS, live_ui_app_tick, NULL, &s_ui_app_timer);
    if (terr != XIAOTAI_OK) {
        XIAOTAI_LOGE(LIVE_UI_TAG, "ui timer start failed: err=%d", (int)terr);
    }
}

static void live_ui_app_tick(void *ctx)
{
    (void)ctx;
    s_ui_app_timer = 0U;
    if (!xiaotai_framework_active()) return;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return;
    if (!s_ui_app_bound && !disp.poll) return;

    live_ui_app_run_step();
}

static xiaotai_err_t live_ui_app_init(void)
{
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;

    release_ui_app_resources();
    if (disp.present != NULL) {
        /* Unsupported displays keep their shared binding and input, without
         * allocating a colour strip or scheduling a display-only timer. */
        const xiaotai_err_t geometry = check_geometry(disp.width, disp.height, false);
        if (geometry == XIAOTAI_ERR_NOT_SUPPORTED) return XIAOTAI_OK;
        if (geometry != XIAOTAI_OK) return geometry;
        const size_t pixels = (size_t)disp.width * (size_t)disp.strip_rows;
        s_ui_app_strip = (uint16_t *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, pixels, sizeof(uint16_t));
        if (!s_ui_app_strip) return XIAOTAI_ERR_NO_MEM;
        const xiaotai_err_t err = xiaotai_live_ui_bind_screen(&s_ui_app_screen, s_ui_app_strip);
        if (err != XIAOTAI_OK) {
            release_ui_app_resources();
            return err;
        }
        s_ui_app_bound = true;
    }
    return XIAOTAI_OK;
}

static void live_ui_app_start(void)
{
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return;
    if (!s_ui_app_bound && !disp.poll) return;

    live_ui_app_run_step();
}

static void live_ui_app_foreground(bool foreground)
{
    s_ui_app_foreground = foreground;
    if (foreground) {
#if XIAOTAI_FEATURE_ROOM
        xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
        s_ui_room_press_gen = 0U;
#endif
        if (s_ui_app_bound) xiaotai_live_screen_invalidate(&s_ui_app_screen);
        return;
    }
#if XIAOTAI_FEATURE_ROOM
    s_ui_room_press_gen = 0U;
    release_mic_on_background(s_ui_app_bound ? &s_ui_app_screen : NULL);
#endif
}

xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;

    const xiaotai_application_t app = {
        .name = "live_ui",
        .init = live_ui_app_init,
        .start = live_ui_app_start,
        .foreground = live_ui_app_foreground,
    };
    *out = app;
    return XIAOTAI_OK;
}
