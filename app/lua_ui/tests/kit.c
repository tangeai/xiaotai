// SPDX-License-Identifier: MIT
#include "kit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int W, H;
static uint16_t *fb;
static uint32_t now_ms;
static lv_display_t *disp;
static int tx, ty; static bool tdown;
static kit_stats_t st; static uint32_t cur_px;

static uint32_t tick(void) { return now_ms; }
static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    const uint16_t *s = (const uint16_t *)px; const int w = lv_area_get_width(a);
    for (int y = a->y1; y <= a->y2; ++y, s += w)
        if (y >= 0 && y < H) memcpy(fb + y * W + a->x1, s, (size_t)w * 2);
    ++st.flushes; cur_px += (uint32_t)lv_area_get_size(a);
    if (lv_display_flush_is_last(d)) {
        ++st.refreshes; st.pixels += cur_px; if (cur_px > st.max_pixels) st.max_pixels = cur_px; cur_px = 0;
    }
    lv_display_flush_ready(d);
}
uint16_t kit_pixel(int x, int y) { return x < 0 || y < 0 || x >= W || y >= H ? 0 : fb[y * W + x]; }
static void read_touch(lv_indev_t *i, lv_indev_data_t *d)
{
    (void)i; d->point.x = tx; d->point.y = ty; d->state = tdown ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
lv_display_t *kit_open(int w, int h)
{
    W = w; H = h; fb = calloc((size_t)w * h, 2);
    lv_init(); lv_tick_set_cb(tick);
    disp = lv_display_create(w, h);
    const size_t n = (size_t)w * 40 * 2; void *buf = aligned_alloc(64, (n + 63) & ~(size_t)63);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, buf, NULL, (uint32_t)n, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush);
    lv_indev_t *in = lv_indev_create(); lv_indev_set_type(in, LV_INDEV_TYPE_POINTER); lv_indev_set_read_cb(in, read_touch);
    lv_timer_t *const every[] = {lv_display_get_refr_timer(disp), lv_indev_get_read_timer(in), lv_anim_get_timer()}; /* one kit step each, whatever LV_DEF_REFR_PERIOD says */
    for (unsigned i = 0; i < sizeof every / sizeof *every; ++i) lv_timer_set_period(every[i], 16);
    kit_state(KIT_IDLE);
    return disp;
}
void kit_run(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 16) {
        now_ms += 16; lv_timer_handler();
        lv_mem_monitor_t m; lv_mem_monitor(&m);
        st.mem_used = (uint32_t)(m.total_size - m.free_size); if (st.mem_used > st.mem_peak) st.mem_peak = st.mem_used;
    }
}
void kit_skip(uint32_t ms) { now_ms += ms; }
void kit_touch(int x, int y, bool down) { tx = x; ty = y; tdown = down; }
void kit_tap(int x, int y) { kit_touch(x, y, true); kit_run(64); kit_touch(x, y, false); kit_run(64); }
void kit_stats_reset(void) { memset(&st, 0, sizeof st); cur_px = 0; }
kit_stats_t kit_stats(void) { return st; }

const lv_font_t *kit_font(int px, bool bold)
{
    (void)bold; return px < 18 ? &lv_font_montserrat_14 : px < 26 ? &lv_font_montserrat_20 : px < 40 ? &lv_font_montserrat_28 : &lv_font_montserrat_48;
}

/* ---- 业务假数据 ---- */
static xiaotai_ui_snapshot_t S; static xiaotai_ui_request_t last; static unsigned posts;
static const struct { const char *name; uint8_t known, online; } book[] = {
    {"妈妈", 1, 1}, {"爸爸", 1, 1}, {"客厅小钛", 1, 1}, {"外婆", 1, 0}, {"书房", 1, 0}, {"小雨", 0, 0}, {"厨房", 1, 1}, {"爷爷奶奶家", 1, 1} };
static const struct { const char *name; uint8_t speaking; } room[] = { {"我", 0}, {"妈妈", 1}, {"客厅小钛", 0}, {"小雨", 0} };
const char *const kit_state_name[KIT_STATES] = { "idle", "offline", "setup", "binding", "listening", "thinking", "speaking",
    "incoming", "dialing", "talking", "video", "ended", "room", "room_talk", "muted" };
xiaotai_ui_snapshot_t *kit_snap(void) { return &S; }
void kit_bump(void) { ++S.revision; }
unsigned kit_posts(void) { return posts; }
xiaotai_ui_request_t kit_last_post(void) { return last; }
#define PUT(d, s) snprintf(d, sizeof(d), "%s", s)
void kit_state(kit_state_t k)
{
    const uint64_t rev = S.revision; memset(&S, 0, sizeof S);
    S.version = XIAOTAI_UI_CONTRACT_VERSION; S.size = sizeof S; S.revision = rev + 1;
    S.volume_percent = 60; S.online = 1; S.resident = 1; S.contacts_generation = 7; S.device_count = 8; S.wechat_count = 1;
    S.actions = ~UINT64_C(0) >> 38; S.binding.state = XIAOTAI_UI_BOUND; S.call.cloud_connected = 1;
    switch (k) {
    case KIT_OFFLINE: S.online = 0; S.call.cloud_connected = 0; break;
    case KIT_SETUP: S.online = 0; S.provisioning = XIAOTAI_UI_SETUP_WAITING; PUT(S.setup_name, "XiaoTai-8F2A"); PUT(S.setup_address, "192.168.4.1"); S.binding.state = XIAOTAI_UI_UNBOUND; break;
    case KIT_BINDING: S.binding.state = XIAOTAI_UI_BIND_WAITING; S.binding.generation = 3; PUT(S.binding.code, "048213"); break;
    case KIT_LISTENING: S.ai.state = XIAOTAI_UI_SESSION_ACTIVE; S.ai.generation = 11; S.ai.elapsed_s = 4; S.ptt = 1; PUT(S.ai_emotion, "neutral"); break;
    case KIT_THINKING: S.ai.state = XIAOTAI_UI_SESSION_ACTIVE; S.ai.generation = 11; S.ai.elapsed_s = 7; PUT(S.ai_emotion, "thinking"); break;
    case KIT_SPEAKING: S.ai.state = XIAOTAI_UI_SESSION_ACTIVE; S.ai.generation = 11; S.ai.elapsed_s = 9; PUT(S.ai_emotion, "happy"); PUT(S.ai_text, "今天多云，傍晚有小雨，出门记得带伞。"); break;
    case KIT_INCOMING: S.call.state = XIAOTAI_UI_CALL_RINGING; S.call.generation = 21; S.call.incoming = S.call.ringing = 1; PUT(S.call.peer, "妈妈"); break;
    case KIT_DIALING: S.call.state = XIAOTAI_UI_CALL_DIALING; S.call.generation = 21; PUT(S.call.peer, "爸爸"); break;
    case KIT_TALKING: S.call.state = XIAOTAI_UI_CALL_TALKING; S.call.generation = 21; S.call.media_ready = 1; S.call.talking_s = 83; PUT(S.call.peer, "妈妈"); break;
    case KIT_VIDEO: S.call.state = XIAOTAI_UI_CALL_TALKING; S.call.generation = 21; S.call.media_ready = S.call.video = 1; S.call.talking_s = 156; PUT(S.call.peer, "外婆"); break;
    case KIT_ENDED: S.call.generation = 21; S.call.end_reason = XIAOTAI_UI_PEER_HANGUP; S.call.talking_s = 183; PUT(S.call.peer, "妈妈"); break;
    case KIT_ROOM: case KIT_ROOM_TALK: S.room.state = XIAOTAI_UI_SESSION_ACTIVE; S.room.generation = 31; S.room.elapsed_s = 65; S.room_members = 4; PUT(S.room_code, "602817");
        if (k == KIT_ROOM_TALK) S.ptt = 1; else PUT(S.talker, "妈妈"); break;
    case KIT_MUTED: S.muted = 1; break;
    default: break;
    }
}
xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *o)
{
    if (!o) return XIAOTAI_ERR_INVALID_ARG;
    if (o->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (o->size != sizeof *o) return XIAOTAI_ERR_INVALID_SIZE;
    *o = S; return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_contact(uint64_t g, uint16_t i, xiaotai_ui_contact_t *o)
{
    if (!o) return XIAOTAI_ERR_INVALID_ARG;
    if (g != S.contacts_generation) return XIAOTAI_ERR_INVALID_STATE;
    if (i >= S.device_count || i >= sizeof book / sizeof *book) return XIAOTAI_ERR_NOT_FOUND;
    memset(o, 0, sizeof *o); o->online_known = book[i].known; o->online = book[i].online; PUT(o->name, book[i].name); return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_room_member(uint64_t rev, uint16_t i, xiaotai_ui_room_member_t *o)
{
    if (!o) return XIAOTAI_ERR_INVALID_ARG;
    if (rev != S.revision) return XIAOTAI_ERR_INVALID_STATE;
    if (i >= S.room_members || i >= sizeof room / sizeof *room) return XIAOTAI_ERR_NOT_FOUND;
    memset(o, 0, sizeof *o); PUT(o->name, room[i].name); o->speaking = room[i].speaking; return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_wechat_view(uint64_t rev, xiaotai_ui_wechat_view_t *o)
{ if (!o) return XIAOTAI_ERR_INVALID_ARG; if (rev != S.revision) return XIAOTAI_ERR_INVALID_STATE; memset(o, 0, sizeof *o); return XIAOTAI_OK; }
xiaotai_err_t xiaotai_ui_video_view(uint64_t rev, xiaotai_ui_video_view_t *o)
{ if (!o) return XIAOTAI_ERR_INVALID_ARG; if (rev != S.revision) return XIAOTAI_ERR_INVALID_STATE; memset(o, 0, sizeof *o); return XIAOTAI_OK; }
static unsigned refuse;
void kit_refuse(unsigned n) { refuse = n; }
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *r)
{
    if (!r) return XIAOTAI_ERR_INVALID_ARG;
    if (r->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (r->size != sizeof *r) return XIAOTAI_ERR_INVALID_SIZE;
    if (refuse) { --refuse; return XIAOTAI_ERR_BUSY; }
    last = *r; ++posts; return XIAOTAI_OK;
}
