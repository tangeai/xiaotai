// SPDX-License-Identifier: MIT
/* Real companion pages and display. Advance the display clock independently
 * of host load and fence the owner between touch samples. */
#include "../src/ui_internal.h"
#include "xiaotai/companion_ui.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_types.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/product_policy.h"
#include "xiaotai/theme_lcd480.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/ui_live.h"
#include "lvgl.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdlib.h>
#include "xiaotai/theme_lcd_config.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)
#include <stdio.h>
#include <string.h>

static xiaotai_ui_snapshot_t snap;
static xiaotai_ui_request_t last;
static unsigned posts;
static uint16_t width, height;
static uint32_t now;
static xiaotai_signal_t done;
static unsigned left_flushes, right_flushes;
static uint16_t screen[480][800];
static const xiaotai_product_policy_t policy = {.branding.network_defaults = {
    .has_timezone_offset = true, .timezone_offset_min = 480}};
const xiaotai_product_policy_t *fixture_policy = &policy;

xiaotai_err_t replay_snapshot(xiaotai_ui_snapshot_t *out)
{
    *out = snap;
    return XIAOTAI_OK;
}

xiaotai_err_t replay_post(const xiaotai_ui_request_t *request)
{
    last = *request;
    ++posts;
    return XIAOTAI_OK;
}

xiaotai_err_t replay_timer(uint32_t delay, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    assert(delay && fn && !ctx);
    *id = 1;
    return XIAOTAI_OK;
}

xiaotai_err_t replay_member(uint64_t revision, uint16_t i, xiaotai_ui_room_member_t *out)
{
    assert(revision == snap.revision && i < snap.room_members);
    snprintf(out->name, sizeof out->name, "member-%u", (unsigned)i);
    return XIAOTAI_OK;
}

xiaotai_err_t replay_settings(uint64_t revision, xiaotai_ui_settings_view_t *out)
{
    assert(revision == snap.settings_revision);
    out->supported_mask = 1U << XIAOTAI_UI_SETTING_HOME_EMOTION;
    return XIAOTAI_OK;
}

xiaotai_err_t replay_peer(uint64_t revision, uint16_t i, xiaotai_ui_wechat_contact_t *out)
{
    assert(revision == snap.wechat_contacts_revision && i < snap.wechat_count);
    strcpy(out->name, i == (revision % 2) ? "甲" : "乙");
    return XIAOTAI_OK;
}

static xiaotai_err_t present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels)
{
    assert(w && h && h <= 32 && x + w <= width && y + h <= height);
    if (x < 640) ++left_flushes;
    else ++right_flushes;
    for (unsigned i = 0; i < h; ++i)
        memcpy(&screen[y + i][x], pixels + i * w, w * sizeof(*pixels));
    return XIAOTAI_OK;
}

static xiaotai_err_t poll_input(xiaotai_live_input_t *input)
{
    *input = (xiaotai_live_input_t){0};
    return XIAOTAI_OK;
}

static void owner(void *refresh)
{
    if (refresh) assert(!xiaotai_companion_ui_sync());
    xiaotai_signal_give(&done);
}

static void fence(bool refresh)
{
    assert(!xiaotai_run(owner, refresh ? &snap : NULL));
    assert(xiaotai_signal_take(&done, 5000));
}

static uint32_t clock_ms(void) { return now; }

static void step(void)
{
    now += 40;
    ui_driver_step(ui_display_at(0), now);
    fence(false);
}

static void refresh(void)
{
    ++snap.revision;
    fence(true);
    step();
    step();
}

static const xiaotai_view_t *page(void) { return &ui_display_at(0)->scene.page.view; }

static void expect(const char *id)
{
    const xiaotai_ui_scene_t *scene = &ui_display_at(0)->scene;
    const char *top = scene->overlay.present ? scene->overlay.view.id : page()->id;
    if (!top || strcmp(top, id)) fprintf(stderr, "expected %s, saw %s\n", id, top ? top : "-");
    assert(top && !strcmp(top, id));
}

typedef xiaotai_ui_control_t control_t;

static control_t control(const char *intent, unsigned index)
{
    ui_display_t *d = ui_display_at(0);
    control_t rows[40];
    ui_lvgl_enter(d);
    size_t count = d->theme->controls(d->theme_state, rows, 40);
    ui_lvgl_leave(d);
    assert(count <= 40);
    for (size_t i = 0; i < count; ++i) {
        control_t c = rows[i];
        const xiaotai_view_t *v = &ui_scene_layer(d, c.layer)->view;
        const char *name = NULL;
        if (c.element == XIAOTAI_UI_ELEMENT_ITEM) {
            name = v->items[c.index].intent;
            c.state |= v->items[c.index].state;
        } else if (c.element == XIAOTAI_UI_ELEMENT_ACTION) {
            name = v->actions[c.index].intent;
            c.state |= v->actions[c.index].state;
        }
        if (name) snprintf(rows[i].intent, sizeof rows[i].intent, "%s", name);
        if (name && !strcmp(name, intent) && c.index == index) {
            assert(c.x >= 0 && c.y >= 0 && c.width && c.height);
            assert(c.x + c.width <= width && c.y + c.height <= height);
            step();
            return c;
        }
    }
    fprintf(stderr, "%s: missing %s %u\n", page()->id, intent, index);
    for (size_t i = 0; i < count; ++i)
        fprintf(stderr, "%s %u (%d,%d)\n", rows[i].intent, rows[i].index, rows[i].x, rows[i].y);
    assert(false);
    return (control_t){0};
}

static void touch(control_t c, bool down)
{
    assert(!xiaotai_ui_pointer(0, c.x + c.width / 2, c.y + c.height / 2, down));
    step();
    step();
}

static void tap(control_t c)
{
    touch(c, true);
    touch(c, false);
    step();
}

static void swipe(int x0, int y0, int x1, int y1)
{
    assert(!xiaotai_ui_swipe(0, x0, y0, x1, y1, 160));
    for (int i = 0; i < 12; ++i) step();
}

static bool has_label(lv_obj_t *obj, const char *text)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return false;
    if (lv_obj_check_type(obj, &lv_label_class) && strstr(lv_label_get_text(obj), text)) return true;
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i)
        if (has_label(lv_obj_get_child(obj, (int32_t)i), text)) return true;
    return false;
}

static void label(const char *text)
{
    ui_display_t *d = ui_display_at(0);
    ui_lvgl_enter(d);
    bool found = has_label(lv_screen_active(), text);
    ui_lvgl_leave(d);
    if (!found) fprintf(stderr, "missing label %s\n", text);
    assert(found);
}

static uint32_t region(unsigned top, unsigned bottom)
{
    uint32_t hash = 2166136261U;
    for (unsigned y = top; y < bottom; ++y)
        for (unsigned x = 0; x < width; ++x) hash = (hash ^ screen[y][x]) * 16777619U;
    return hash;
}

static void captions(void)
{
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.ai.generation = 37;
    snap.ai_phase = XIAOTAI_UI_AI_SPEAKING;
    snap.ai_speaker = XIAOTAI_UI_SPEAKER_ASSISTANT;
    strcpy(snap.ai_text, "A😊\ufe0f\U000323ab");
    refresh();
    expect("ai.talk");
    label("A[微笑][U+323AB]");
    assert(!strcmp(page()->text, snap.ai_text));
    strcpy(snap.ai_text, "\xe6" "a\xf0\x9f");
    refresh();
    label("…a……");
    static const struct { const char *bytes, *expected; } invalid[] = {
        {"A\xc0\xaf!", "A……!"},             /* Overlong encodings. */
        {"B\xe0\x9f\xbf!", "B………!"},
        {"C\xf0\x8f\xbf\xbf!", "C…………!"},
        {"D\xed\xa0\x80!", "D………!"},         /* U+D800 */
        {"E\xed\xbf\xbf!", "E………!"},         /* U+DFFF */
        {"F\xf4\x90\x80\x80!", "F…………!"},    /* U+110000 */
    };
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        strcpy(snap.ai_text, invalid[i].bytes);
        refresh();
        label(invalid[i].expected);
        assert(!strcmp(page()->text, invalid[i].bytes));
    }
    strcpy(snap.ai_text, "stream");
    snap.ai_speaker = XIAOTAI_UI_SPEAKER_USER;
    refresh();
    assert(page()->speaker == XIAOTAI_SPEAKER_USER);
    uint32_t user = region(height * 3 / 5, height);
    snap.ai_speaker = XIAOTAI_UI_SPEAKER_ASSISTANT;
    refresh();
    assert(page()->speaker == XIAOTAI_SPEAKER_ASSISTANT && user != region(height * 3 / 5, height));
    snap.ai_caption_duration_ms = 1200;
    strcat(snap.ai_text, "，继续说。\n第二行\n第三行\n第四行");
    refresh();
    label("第三行");
    uint32_t start = region(height * 3 / 5, height);
    for (unsigned i = 0; i < 40; ++i) step();
    assert(region(height * 3 / 5, height) != start);
    strcat(snap.ai_text, "，追加到句尾。");
    refresh();
    label("追加到句尾");
    memset(snap.ai_text, 'A', sizeof snap.ai_text - 1);
    snap.ai_text[sizeof snap.ai_text - 2] = (char)0xe6;
    refresh();
    label("…");
    snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    refresh();
}

static void status_and_wake(void)
{
    const unsigned before = posts;
    snap.volume_percent = 68;
    snap.wifi_signal_bars = 3;
    refresh();
    assert(page()->indicator_count == 2 && page()->indicators[1].level == 68);
    uint32_t bar = region(0, height / 7);
    snap.online = false;
    snap.wifi_signal_bars = XIAOTAI_UI_SIGNAL_DISCONNECTED;
    snap.muted = true;
    refresh();
    label("网络离线");
    assert(page()->indicators[0].level == -1 && !page()->indicators[1].level);
    assert(!strcmp(page()->indicators[1].icon, XIAOTAI_ICON_SPEAKER_OFF));
    assert(region(0, height / 7) != bar);
    snap.online = true;
    snap.wifi_signal_bars = 3;
    snap.mic_muted = true;
    snap.muted = false;
    refresh();
    assert(page()->indicator_count == 3 && !strcmp(page()->indicators[2].icon, XIAOTAI_ICON_MIC_OFF));
    label("麦克风已关闭");
    snap.mic_muted = false;
    refresh();
    const control_t face = control("companion.ai.start", 0);
    assert(!xiaotai_ui_sleep(0) && !xiaotai_ui_awake(0));
    tap(face);
    assert(xiaotai_ui_awake(0) && posts == before);
    tap(face);
    assert(posts == before + 1 && last.action == XIAOTAI_UI_AI_START);
}

static void home(void)
{
    expect("home");
    const unsigned before = posts;
    swipe(width / 2, height / 3, width / 2, height * 2 / 3);
    expect("home");
    swipe(width * 3 / 4, height / 2, width / 4, height / 2);
    expect("clock");
    assert(page()->kind == XIAOTAI_VIEW_CLOCK && !page()->emotion);
    swipe(width / 4, height / 2, width * 3 / 4, height / 2);
    expect("home");
    assert(xiaotai_ui_tap(0, width, height - 1) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_tap(0, width - 1, height) == XIAOTAI_ERR_INVALID_ARG);
    tap((control_t){.x = width - 1, .y = height - 1});
    expect("home");
    assert(posts == before);
}

static void sent(unsigned before, uint8_t action, uint64_t generation)
{
    if (posts != before + 1 || last.action != action)
        fprintf(stderr, "posts %u -> %u, expected %u got %u\n", before, posts, action, last.action);
    assert(posts == before + 1 && last.action == action && last.generation == generation);
}

static void expressions(void)
{
    const unsigned before = posts;
    tap(control("companion.nav.menu", 2));
    swipe(width / 2, height * 3 / 4, width / 2, height / 4);
    tap(control("companion.nav.faces", 5));
    expect("faces");
    tap(control("companion.face.preview", 1));
    expect("face.preview");
    assert(!strcmp(page()->emotion, "happy") && posts == before);
    control_t back = control("companion.nav.back", 0);
    control_t apply = control("companion.face.apply", 1);
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    snap.call.generation = 22;
    refresh();
    expect("call.incoming");
    /* Tapping underlying face.preview controls away from the full-height
     * incoming-call buttons must neither bleed through nor dismiss the call. */
    tap((control_t){.x = back.x + 2, .y = back.y + back.height / 2});
    tap((control_t){.x = apply.x + apply.width - 2, .y = apply.y + apply.height / 2});
    expect("call.incoming");
    assert(posts == before);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    refresh();
    expect("face.preview");
    uint32_t face = region(height / 4, height * 2 / 3);
    for (int i = 0; i < 30 && region(height / 4, height * 2 / 3) == face; ++i) step();
    assert(region(height / 4, height * 2 / 3) != face);
    tap(control("companion.face.apply", 1));
    sent(before, XIAOTAI_UI_SETTING_SET, 0);
    assert(last.muted == XIAOTAI_UI_SETTING_HOME_EMOTION && last.value == 1);
    expect("home");
    assert(!strcmp(page()->emotion, "neutral"));
    snap.home_emotion_index = 1;
    refresh();
    assert(!strcmp(page()->emotion, "happy"));
}

static void quick_key(void *arg)
{
    (void)arg;
    size_t actions;
    assert(!xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_CALL_PRESSED, now, &actions));
    assert(!xiaotai_companion_ui_poll_keys(XIAOTAI_LIVE_KEY_CALL_RELEASED, now + 50, &actions));
    assert(!xiaotai_companion_ui_poll_keys(0, now + 400, &actions));
    xiaotai_signal_give(&done);
}

static void contacts(void)
{
    unsigned before = posts;
    tap(control("companion.call.quick", 1));
    expect("guide.wechat");
    assert(posts == before);
    tap(control("companion.overlay.dismiss", 0));
    snap.contacts_generation = 31;
    snap.wechat_contacts_revision = 11;
    snap.wechat_count = 1;
    refresh();
    tap(control("companion.call.quick", 1));
    expect("contact.detail");
    assert(posts == before);
    tap(control("companion.overlay.dismiss", 0));
    snap.contacts_generation = 32;
    snap.wechat_contacts_revision = 12;
    snap.wechat_count = 2;
    refresh();
    tap(control("companion.call.quick", 1));
    expect("contacts");
    sent(before++, XIAOTAI_UI_CONTACTS_REFRESH, 0);
    tap(control("companion.contacts.refresh", 1));
    sent(before++, XIAOTAI_UI_CONTACTS_REFRESH, 0);
    assert(!strcmp(page()->items[0].label, "甲"));
    control_t first = control("companion.call.wechat", 0);
    touch(first, true);
    ++snap.contacts_generation;
    ++snap.wechat_contacts_revision;
    refresh();
    touch(first, false);
    expect("contacts");
    assert(!strcmp(page()->items[0].label, "乙") && posts == before);
    tap(control("companion.call.wechat", 0));
    expect("contact.detail");
    assert(!strcmp(ui_display_at(0)->scene.overlay.view.title, "乙"));
    tap(control("companion.detail.audio", 0));
    sent(before++, XIAOTAI_UI_WECHAT_AUDIO_DIAL, 33);
    assert(!last.value);
    tap(control("companion.nav.back", 2));
    tap(control("companion.nav.home", 0));
    expect("home");
    assert(!xiaotai_run(quick_key, NULL));
    assert(xiaotai_signal_take(&done, 5000));
    sent(before, XIAOTAI_UI_WECHAT_AUDIO_DIAL, 33);
    assert(!last.value);
}

static unsigned acquired, returned;
static bool waiting;
static uint32_t sequence = 1, presented;
static xiaotai_err_t direct_result;

static xiaotai_err_t direct(void *ctx, const xiaotai_live_video_frame_t *src,
                            const xiaotai_ui_surface_rect_t *dst, uint16_t bg)
{
    CHECK(!ctx && !src->token && src->sequence == sequence && bg == 0x10a3);
    CHECK(src->rotation_deg == 90U * snap.call_video_rotation);
    CHECK(!dst->x && !dst->y && dst->width == 640 && dst->height == 480);
    ++presented;
    return direct_result;
}
static uint16_t video[] = {0xf800, 0xf800, 0x07e0, 0x07e0, 0x001f, 0x001f, 0xffff, 0xffff};

static bool acquire(void *ctx, uint32_t previous, xiaotai_live_video_frame_t *frame)
{
    (void)ctx;
    if (waiting || previous == sequence) return false;
    assert(acquired == returned);
    ++acquired;
    *frame = (xiaotai_live_video_frame_t){.pixels = (const uint8_t *)video, .size = sizeof video,
        .width = 4, .height = 2, .stride_bytes = 8, .sequence = sequence, .token = video};
    return true;
}

static void release(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    (void)ctx;
    assert(frame->token == video && acquired == returned + 1);
    ++returned;
}

static void sidebar(unsigned keys)
{
    ui_display_t *d = ui_display_at(0);
    control_t rows[8];
    ui_lvgl_enter(d);
    CHECK(d->theme->controls(d->theme_state, rows, 8) == keys);
    for (unsigned i = 0; i < keys; ++i) {
        const control_t c = rows[i];
        CHECK(c.index == i && c.x == 648 && c.width == 144);
        if (i + 1 == keys) CHECK(c.y == 384 && c.height == 84);
        else {
            CHECK(c.height == (XIAOTAI_THEME_LCD_LARGE_TEXT ? 66 : 68));
            CHECK(c.y == 132 + (int)i * (XIAOTAI_THEME_LCD_LARGE_TEXT ? 74 : 78));
            CHECK(c.y + c.height <= 372);
        }
        CHECK(has_label(lv_screen_active(), page()->actions[i].label));
    }
    ui_lvgl_leave(d);
}

static bool exclusive(void)
{
    ui_display_t *d = ui_display_at(0);
    xiaotai_ui_surface_rect_t area;
    const bool ok = d->video.query && d->video.query(d->theme_state, &area);
    if (ok) CHECK(!area.x && !area.y && area.width == 640 && area.height == 480);
    return ok;
}

static void full_width_video(void)
{
    CHECK(page()->flags & XIAOTAI_VIEW_VIDEO);
    CHECK(!exclusive() && !has_label(lv_screen_active(), "正在等待对方画面…"));
    CHECK(screen[100][0] == 0xf800 && screen[100][width - 1] == 0x07e0);
    const control_t mic = control("companion.call.mic_toggle", 0);
    const control_t rotate = control("companion.call.rotate", 1);
    const control_t hangup = control("companion.call.hangup", 2);
    CHECK(mic.y == rotate.y && rotate.y == hangup.y && hangup.y > height / 2);
    CHECK(mic.x + mic.width <= rotate.x && rotate.x + rotate.width <= hangup.x);
    CHECK(hangup.x + hangup.width <= width && hangup.y + hangup.height <= height);
}

static void wechat_bottom_row(void)
{
    snap.call_is_wechat = true;
    snap.call_video_dir = snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    refresh();
    CHECK(!exclusive() && page()->action_count == 4 && (page()->flags & XIAOTAI_VIEW_VIDEO));
    const control_t mic = control("companion.call.mic_toggle", 0);
    const control_t camera = control("companion.call.cam_toggle", 1);
    const control_t rotate = control("companion.call.rotate", 2);
    const control_t hangup = control("companion.call.hangup", 3);
    CHECK(mic.y > height / 2 && mic.y == camera.y && camera.y == rotate.y && rotate.y == hangup.y);
    CHECK(mic.x + mic.width <= camera.x && camera.x + camera.width <= rotate.x);
    CHECK(rotate.x + rotate.width <= hangup.x && hangup.x + hangup.width <= width);
    CHECK(!strcmp(page()->actions[2].label, "旋转画面"));
    for (unsigned i = 0; i < 4; ++i) CHECK(has_label(lv_screen_active(), page()->actions[i].label));
    unsigned before = posts;
    tap(rotate);
    sent(before, XIAOTAI_UI_CALL_VIDEO_ROTATE, snap.call.generation);
}

static void wide_video(void)
{
    CHECK(exclusive() && !presented);
    ++sequence;
    left_flushes = 0;
    step();
    CHECK(presented == 1 && !left_flushes);
    /* A pointer overlay can arrive without a view or another video frame. */
    lv_obj_t *tip = lv_obj_create(lv_layer_top());
    lv_obj_set_size(tip, 24, 24);
    lv_obj_set_pos(tip, 20, 20);
    lv_obj_update_layout(tip);
    CHECK(!exclusive());
    step();
    CHECK(left_flushes && screen[100][0] == 0xf800);
    lv_obj_delete(tip);
    step();
    CHECK(exclusive());
    ++sequence;
    direct_result = XIAOTAI_ERR_BUSY;
    video[0] = 0x1f;
    step();
    CHECK(presented == 2 && screen[100][0] == 0x1f);
    direct_result = XIAOTAI_OK;
    video[0] = 0xf800;
    ++sequence;
    step();
    CHECK(presented == 3);
}

static void wide_calls(void)
{
    snap.call = (xiaotai_ui_call_t){.generation = 85, .state = XIAOTAI_UI_CALL_TALKING,
                                    .video_dir = XIAOTAI_UI_CALL_VIDEO_SENDRECV};
    snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    snap.call_video_rotation = 0;
    snap.call_is_wechat = true;
    strcpy(snap.call.peer, "一二三四五六七八九十");
    waiting = true;
    refresh();
    sidebar(4);
    CHECK(!strcmp(page()->actions[0].label, "麦克风已开"));
    CHECK(!strcmp(page()->actions[1].label, "摄像头已开"));
    CHECK(!strcmp(page()->actions[2].label, "旋转画面"));
    CHECK(!strcmp(page()->actions[3].label, "挂断"));
    CHECK(!exclusive() && has_label(lv_screen_active(), "正在等待对方画面…"));
    CHECK(has_label(lv_screen_active(), "..."));
    waiting = false;
    step();
    CHECK(!has_label(lv_screen_active(), "正在等待对方画面…"));
    CHECK(screen[100][0] == 0xf800 && screen[100][639] == 0x07e0 && screen[100][640] != 0x07e0);
    wide_video();
    for (unsigned turn = 1; turn <= 4; ++turn) {
        const unsigned before = posts;
        tap(control("companion.call.rotate", 2));
        sent(before, XIAOTAI_UI_CALL_VIDEO_ROTATE, snap.call.generation);
        snap.call_video_rotation = turn & 3U;
        refresh();
        sidebar(4);
        /* The first frame after changing orientation restores the canvas.
         * The next one must reach the presenter with the new angle. */
        CHECK(exclusive());
        const unsigned previous = presented;
        ++sequence;
        step();
        CHECK(presented == previous + 1);
    }
    snap.call_is_wechat = false;
    refresh();
    sidebar(4);
    CHECK(!strcmp(page()->actions[2].label, "旋转画面"));
    snap.call_camera_off = snap.call_mic_muted = true;
    refresh();
    sidebar(4);
    CHECK(!strcmp(page()->actions[1].label, "摄像头已关") && !strcmp(page()->actions[0].label, "麦克风已关"));
    CHECK(screen[140][720] == 0x5e5e && screen[218][720] == 0x5e5e);
    snap.call_camera_off = snap.call_mic_muted = false;
    refresh();
    left_flushes = right_flushes = 0;
    now += 1000;
    step();
    CHECK(!left_flushes && right_flushes && exclusive());
    const control_t mic = control("companion.call.mic_toggle", 0);
    left_flushes = 0;
    touch(mic, true);
    CHECK(!left_flushes && exclusive());
    touch(mic, false);
    CHECK(!left_flushes && exclusive());
    snap.call_video_dir = snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    refresh();
    sidebar(3);
    CHECK(!strcmp(page()->actions[1].label, "旋转画面"));
    snap.call = (xiaotai_ui_call_t){0};
    snap.call_video_dir = 0;
    snap.call_is_wechat = false;
    snap.view = (xiaotai_ui_session_t){.state = XIAOTAI_UI_SESSION_ACTIVE, .generation = 86};
    snap.view_video = true;
    refresh();
    CHECK(page()->kind == XIAOTAI_VIEW_CALL && !strcmp(page()->id, "live.view"));
    CHECK(has_label(lv_screen_active(), "实时查看"));
    sidebar(1);
    ++sequence;
    step();
    CHECK(presented == 8 && exclusive());
    snap.view_talkback = true;
    refresh();
    sidebar(2);
    CHECK(!strcmp(page()->actions[0].label, "结束对讲") && !strcmp(page()->actions[1].label, "关闭查看"));
    snap.view = (xiaotai_ui_session_t){0};
    snap.view_video = snap.view_talkback = false;
    refresh();
}

static void calls(void)
{
    unsigned before = posts;
    snap.call = (xiaotai_ui_call_t){.state = XIAOTAI_UI_CALL_RINGING, .generation = 71};
    refresh();
    expect("call.incoming");
    assert(ui_display_at(0)->scene.overlay.present);
    assert(ui_display_at(0)->scene.overlay.view.actions[1].role == XIAOTAI_ROLE_BACK);
    tap((control_t){.x = 1, .y = 1});
    tap((control_t){.x = width - 1, .y = height - 1});
    expect("call.incoming");
    assert(posts == before);
    control_t answer = control("companion.call.answer", 0);
    control_t reject = control("companion.call.reject", 1);
    assert(reject.x + reject.width <= answer.x);
    /* Hybrid touch+key boards still accept physical UI_BACK / UI_CONFIRM on incoming overlay. */
    assert(!xiaotai_intent_post(XIAOTAI_INTENT_UI_BACK, NULL));
    fence(false);
    step();
    sent(before++, XIAOTAI_UI_REJECT, 71);
    assert(!xiaotai_intent_post(XIAOTAI_INTENT_UI_CONFIRM, NULL));
    fence(false);
    step();
    sent(before++, XIAOTAI_UI_ANSWER, 71);
    touch(answer, true);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    refresh();
    touch(answer, false);
    expect("home");
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    ++snap.call.generation;
    refresh();
    touch(answer, true);
    ++snap.call.generation;
    refresh();
    touch(answer, false);
    assert(posts == before);
    touch(answer, true);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    touch(answer, false);
    assert(posts == before);
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    refresh();
    tap(control("companion.call.reject", 1));
    sent(before++, XIAOTAI_UI_REJECT, 73);
    ++snap.call.generation;
    snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_SENDONLY;
    refresh();
    tap(control("companion.call.answer", 0));
    sent(before++, XIAOTAI_UI_ANSWER, 74);
    snap.call.state = XIAOTAI_UI_CALL_TALKING;
    snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
    refresh();
    expect("call.active");
    assert(!(page()->flags & XIAOTAI_VIEW_VIDEO) && page()->action_count == 2);
    tap(control("companion.call.mic_toggle", 0));
    sent(before++, XIAOTAI_UI_CALL_MIC_TOGGLE, 74);
    snap.call_mic_muted = true;
    snap.call.video_dir = snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_SENDONLY;
    refresh();
    assert(control("companion.call.mic_toggle", 0).state & XIAOTAI_STATE_CHECKED);
    assert(!(page()->flags & XIAOTAI_VIEW_VIDEO) && page()->action_count == 3);
    tap(control("companion.call.cam_toggle", 1));
    sent(before++, XIAOTAI_UI_CALL_CAMERA_TOGGLE, 74);
    const unsigned leases = acquired;
    snap.call.video_dir = snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    refresh();
    assert((page()->flags & XIAOTAI_VIEW_VIDEO) && page()->action_count == 3);
    assert(acquired == leases + 1 && returned == acquired);
    assert(screen[height * 2 / 5][(width == 800 ? 640 : width) * 2 / 5] == 0xf800);
    if (width == 480 && height == 320) full_width_video();
    tap(control("companion.call.rotate", 1));
    sent(before++, XIAOTAI_UI_CALL_VIDEO_ROTATE, 74);
    snap.call_video_rotation = 1;
    snap.call.video_dir = snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    refresh();
    assert(page()->action_count == 4 && acquired == leases + 2 && returned == acquired);
    assert(screen[height * 2 / 5][(width == 800 ? 640 : width) * 2 / 5] == 0x001f);
    CHECK(screen[height / 2][width / 8] == (width == 800 ? 0x10a3 : 0));
    tap(control("companion.call.hangup", 3));
    sent(before++, XIAOTAI_UI_HANGUP, 74);
    snap.call = (xiaotai_ui_call_t){0};
    snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
    refresh();
    expect("home");
    assert(!ui_display_at(0)->scene.video && returned == acquired && acquired == leases + 2);
    assert(screen[height * 2 / 5][(width == 800 ? 640 : width) * 2 / 5] != 0x001f);
}

static void enter_room(void)
{
    unsigned before = posts;
    tap(control("companion.nav.menu", 2));
    tap(control("companion.nav.room_menu", 2));
    expect("room.menu");
    sent(before, XIAOTAI_UI_ROOM_SYNC, 0);
}

static void key(unsigned index)
{
    tap(control("companion.room.key", index));
}

static void forms(void)
{
    enter_room();
    unsigned before = posts;
    tap(control("companion.room.create_open", 0));
    sent(before++, XIAOTAI_UI_ROOM_CREATE_OPEN, 0);
    assert(!last.invite.password[0]);
    tap(control("companion.room.create_prot", 1));
    expect("room.create");
    key(10);
    key(0);
    key(1);
    assert(control("companion.room.key", 11).state & XIAOTAI_STATE_DISABLED);
    key(11);
    assert(posts == before);
    key(3);
    key(9);
    key(2);
    assert(strstr(page()->title, "****") && !strstr(page()->title, "0123"));
    key(11);
    sent(before, XIAOTAI_UI_ROOM_CREATE_PROTECTED, 0);
    assert(!strcmp(last.invite.password, "0123") && !last.invite.code[0]);
    for (unsigned secret = 0; secret < 2; ++secret) {
        enter_room();
        before = posts;
        tap(control("companion.nav.room_invite", 1));
        expect("room.code");
        key(10);
        key(10);
        key(10);
        key(0);
        key(1);
        key(2);
        key(11);
        expect("room.password");
        assert(strstr(page()->status, "无密码"));
        if (secret) {
            key(10);
            key(11);
            assert(posts == before);
            key(0);
            key(1);
            key(2);
        }
        key(11);
        sent(before, XIAOTAI_UI_ROOM_JOIN_INVITE, 0);
        assert(!strcmp(last.invite.code, "000123"));
        assert(!strcmp(last.invite.password, secret ? "0123" : ""));
        expect("home");
    }
}

static void room_pixels(void)
{
    const control_t open = control("companion.room.create_open", 0);
    const control_t secret = control("companion.room.create_prot", 1);
    const control_t join = control("companion.room.join_assigned", 2);
    const control_t invite = control("companion.nav.room_invite", 1);
    assert(open.x + open.width < secret.x && open.y == secret.y);
    assert(join.y + join.height < invite.y);
    const bool small = width == 320 && height == 240;
    if (small) {
        assert(open.width >= 114 && secret.width >= 114);
        assert(join.y > open.y + open.height && join.width >= 280);
    } else {
        assert(secret.x + secret.width < join.x && join.y == open.y);
    }
    const control_t cards[] = {open, secret, join, invite};
    for (unsigned i = 0; i < 4; ++i) {
        const control_t c = cards[i];
        const uint16_t bg = screen[c.y + c.height / 2][c.x + 4];
        if (i == 3) assert(bg == (small ? 0x8f3f : 0x5e5e));
        unsigned pixels = 0, black = 0, icon = 0, title = 0, detail = 0;
        for (int y = 4; y < c.height - 4; ++y)
            for (int x = 10; x < c.width - 10; ++x) {
                const uint16_t pixel = screen[c.y + y][c.x + x];
                if (pixel == bg) continue;
                ++pixels;
                black += pixel == 0;
                if (small && i == 2) {
                    /* Clear gutter after the icon; ink in the final glyph of each line. */
                    assert(x < 34 || x >= 41);
                    icon += x < 34;
                    title += y < 29 && x >= 98 && x < 116;
                    detail += y >= 29 && x >= 134 && x < 152;
                }
            }
        assert(pixels > 40);
        if (small && i == 2) assert(icon && title && detail);
        if (small && i == 3) assert(black > 20);
    }
}

static void assigned_menu(void)
{
    enter_room();
    strcpy(snap.room_code, "000123");
    snap.room.generation = 75;
    refresh();
    room_pixels();
}

static void rooms(void)
{
    enter_room();
    unsigned before = posts;
    strcpy(snap.room_code, "000123");
    snap.room.generation = 75;
    snap.online = false;
    refresh();
    assert(control("companion.room.join_assigned", 2).state & XIAOTAI_STATE_DISABLED);
    tap(control("companion.room.join_assigned", 2));
    snap.online = true;
    refresh();
    room_pixels();
    control_t join = control("companion.room.join_assigned", 2);
    touch(join, true);
    strcpy(snap.room_code, "000124");
    refresh();
    touch(join, false);
    assert(posts == before);
    join = control("companion.room.join_assigned", 2);
    touch(join, true);
    snap.online = false;
    touch(join, false);
    assert(posts == before);
    snap.online = true;
    refresh();
    tap(control("companion.room.join_assigned", 2));
    sent(before++, XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0);
    snap.room.state = XIAOTAI_UI_SESSION_CONNECTING;
    refresh();
    expect("room.active");
    tap(control("companion.room.leave_ask", 1));
    expect("confirm.room_leave");
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    refresh();
    expect("ai.talk");
    snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.room_members = 7;
    refresh();
    expect("room.active");
    tap(control("companion.room.page_next", 2));
    label("member-3");
    tap(control("companion.room.page_next", 2));
    label("member-6");
    assert(control("companion.room.page_next", 2).state & XIAOTAI_STATE_DISABLED);
    tap(control("companion.room.prev", 1));
    label("member-3");
    control_t ptt = control("companion.room.ptt", 0);
    touch(ptt, true);
    sent(before++, XIAOTAI_UI_ROOM_TALK, 75);
    snap.ptt = true;
    refresh();
    assert(posts == before);
    ++snap.room.generation;
    snap.ptt = false;
    refresh();
    label("member-0");
    assert(!ui_display_at(0)->press.hold_intent[0]);
    touch(ptt, false);
    assert(posts == before); /* No LISTEN may target a replacement room. */
    touch(ptt, true);
    sent(before++, XIAOTAI_UI_ROOM_TALK, 76);
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    snap.call.generation = 64;
    refresh();
    expect("call.incoming");
    sent(before++, XIAOTAI_UI_ROOM_LISTEN, 76);
    touch(ptt, false);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    refresh();
    touch(ptt, true);
    sent(before++, XIAOTAI_UI_ROOM_TALK, 76);
    strcpy(snap.room_code, "000125");
    refresh();
    sent(before++, XIAOTAI_UI_ROOM_LISTEN, 76);
    touch(ptt, false);
    assert(posts == before);
    touch(ptt, true);
    sent(before++, XIAOTAI_UI_ROOM_TALK, 76);
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    refresh();
    expect("ai.talk");
    sent(before++, XIAOTAI_UI_ROOM_LISTEN, 76);
    touch(ptt, false);
    snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    refresh();
    expect("room.active");
    tap(control("companion.room.disconnect", 3));
    sent(before++, XIAOTAI_UI_ROOM_DISCONNECT, 76);
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    refresh();
    expect("room.menu");
    assert(posts == before);
    tap(control("companion.room.join_assigned", 2));
    sent(before++, XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0);
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    refresh();
    tap(control("companion.room.leave_ask", 4));
    expect("confirm.room_leave");
    tap(control("companion.overlay.dismiss", 1));
    expect("room.active");
    tap(control("companion.room.leave_ask", 4));
    control_t yes = control("companion.room.leave_confirm", 0);
    touch(yes, true);
    ++snap.room.generation;
    refresh();
    expect("room.active");
    touch(yes, false);
    assert(posts == before);
    tap(control("companion.room.leave_ask", 4));
    yes = control("companion.room.leave_confirm", 0);
    touch(yes, true);
    ++snap.room.generation; /* Owner has a new snapshot before the next projection. */
    touch(yes, false);
    assert(posts == before);
    refresh();
    expect("room.active");
    tap(control("companion.room.leave_ask", 4));
    tap(control("companion.room.leave_confirm", 0));
    sent(before++, XIAOTAI_UI_ROOM_LEAVE, 78);
    snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    snap.room_code[0] = 0;
    refresh();
    assert(posts == before);
}

static void long_list(void *arg)
{
    const char *text = arg;
    const xiaotai_view_item_t item = {.label = text, .intent = "companion.nav.home"};
    const xiaotai_view_t list = {.id = "list", .kind = XIAOTAI_VIEW_LIST, .title = text,
        .items = &item, .item_count = 1};
    xiaotai_view_show(&list);
    xiaotai_signal_give(&done);
}

static void layout(void)
{
    char text[400];
    for (size_t i = 0; i < sizeof text - 1; i += 3) memcpy(text + i, "长", 3);
    text[sizeof text - 1] = 0;
    assert(!xiaotai_run(long_list, text));
    assert(xiaotai_signal_take(&done, 5000));
    step();
    control_t row = control("companion.nav.home", 0);
    label("...");
    assert(!strcmp(page()->title, text) && !strcmp(page()->items[0].label, text));
    /* Mid-edge hits, clear of the rounded corners. */
    assert(row.x > 0);
    tap((control_t){.x = 0, .y = row.y + row.height / 2});
    expect("list");
    tap((control_t){.x = row.x + row.width - 1, .y = row.y + row.height / 2});
    expect("home");
}

static void reject_by_back(void)
{
    const unsigned before = posts;
    snap.call = (xiaotai_ui_call_t){.state = XIAOTAI_UI_CALL_RINGING, .generation = 81};
    refresh();
    expect("call.incoming");
    const xiaotai_ui_layer_t *overlay = &ui_display_at(0)->scene.overlay;
    assert(overlay->present && overlay->view.action_count == 2);
    const xiaotai_view_action_t *reject = &overlay->view.actions[1];
    assert(!strcmp(reject->label, "拒接") && reject->role == XIAOTAI_ROLE_BACK);
    assert(!xiaotai_intent_post(XIAOTAI_INTENT_UI_BACK, NULL));
    fence(false);
    step();
    sent(before, XIAOTAI_UI_REJECT, 81);
    snap.call = (xiaotai_ui_call_t){.state = XIAOTAI_UI_CALL_RINGING, .generation = 82};
    refresh();
    expect("call.incoming");
    assert(!xiaotai_intent_post(XIAOTAI_INTENT_UI_CONFIRM, NULL));
    fence(false);
    step();
    sent(before + 1, XIAOTAI_UI_ANSWER, 82);
}

static void run(uint16_t w, uint16_t h, bool has_touch)
{
    assert(w <= 800 && h <= 480);
    width = w;
    height = h;
    posts = 0;
    snap = (xiaotai_ui_snapshot_t){.binding.state = XIAOTAI_UI_BOUND, .online = true,
        .revision = 1, .actions = UINT64_MAX, .settings_revision = 1};
    const xiaotai_live_display_t panel = {.width = w, .height = h, .strip_rows = 32,
        .present = present, .poll = poll_input};
    const xiaotai_live_video_source_t source = {.acquire = acquire, .release = release};
    if (!has_touch)
        assert(!xiaotai_companion_ui_configure(&(xiaotai_companion_ui_config_t){
            .full_ui_capable = true, .has_touch = false}));
    assert(!xiaotai_companion_ui_install(&panel, &source));
    if (w == 800) CHECK(!xiaotai_ui_video_presenter_register(0, direct, NULL));
    static const xiaotai_module_t ui = {.name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start};
    static const xiaotai_module_t theme = {.name = "theme", .init = xiaotai_engine_theme_lcd480_init};
    static const xiaotai_module_t *const mods[] = {&ui, &theme};
    xiaotai_application_t app;
    assert(!xiaotai_companion_ui_app(&app));
    const xiaotai_application_t *apps[] = {&app};
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 2, .applications = apps, .application_count = 1}));
    refresh();
    if (has_touch) {
        status_and_wake();
        captions();
        expressions();
        contacts();
        if (w == 800) wide_calls();
        calls();
        home();
        forms();
        rooms();
        layout();
    } else {
        reject_by_back();
    }
    xiaotai_framework_reset();
    xiaotai_companion_ui_uninstall();
}

/* Install the real product provider rather than forcing one theme. */
static void touch_home(uint16_t w, uint16_t h, const char *theme, bool menu_only)
{
    width = w;
    height = h;
    posts = 0;
    snap = (xiaotai_ui_snapshot_t){.binding.state = XIAOTAI_UI_BOUND, .online = true,
        .revision = 1, .actions = UINT64_MAX, .settings_revision = 1,
        .wifi_signal_bars = 3, .volume_percent = 68};
    const xiaotai_live_display_t panel = {.width = w, .height = h, .strip_rows = 4,
        .present = present, .poll = poll_input};
    assert(!xiaotai_live_ui_install(&panel));
    if (menu_only) {
        const xiaotai_live_video_source_t source = {.acquire = acquire, .release = release};
        CHECK(!xiaotai_live_video_ui_install(&source));
    }
    xiaotai_live_ui_provider_t provider;
    assert(!xiaotai_live_ui_companion_bind(NULL, NULL, &provider));
    xiaotai_application_t app;
    assert(!provider.options.ui_app(&app));
    const xiaotai_application_t *apps[] = {&app};
    const int64_t epoch = 1767270845000LL;
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = provider.options.modules, .module_count = provider.options.module_count,
        .applications = apps, .application_count = 1}));
    refresh();
    expect("home");
    xiaotai_ui_info_t info;
    assert(!xiaotai_ui_inspect(0, &info));
    assert(!strcmp(info.theme, theme) && !info.theme_refused && info.ready && info.awake);
    if (menu_only) {
        assigned_menu();
        snap.call = (xiaotai_ui_call_t){.state = XIAOTAI_UI_CALL_TALKING, .generation = 99,
                                        .video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY};
        snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
        refresh();
        full_width_video();
        wechat_bottom_row();
        xiaotai_framework_reset();
        provider.cleanup();
        xiaotai_live_ui_reset();
        return;
    }
    if (w == 320 && h == 240) {
        label("点击开始对话");
        tap((control_t){.x = 160, .y = 216});
        assert(posts == 1 && last.action == XIAOTAI_UI_AI_START);
        snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
        snap.ai.generation = 37;
        snap.actions &= ~(UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT);
        refresh();
        expect("ai.talk");
        const control_t stop = control("companion.ai.stop", 0);
        touch(stop, true);
        snap.actions |= UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT;
        refresh();
        touch(stop, false);
        sent(1, XIAOTAI_UI_AI_STOP, 37);
        xiaotai_framework_reset();
        provider.cleanup();
        xiaotai_live_ui_reset();
        return;
    }
    if (w == h) {
        assert(!xiaotai_clock_synced());
        snap.online = false;
        refresh();
        label("--:--");
        label("网络离线");
        snap.online = true;
        refresh();
    }
    assert(!xiaotai_clock_set_unix_ms(epoch));
    for (int i = 0; i < 30; ++i) step();
    label("20:34");
    const uint32_t bar = region(0, height / 5);
    assert(!xiaotai_clock_set_unix_ms(epoch + 60000));
    for (int i = 0; i < 30; ++i) step();
    label("20:35");
    assert(region(0, height / 5) != bar);
    const control_t face = control("companion.ai.start", 0);
    const control_t phone = control("companion.call.quick", 1);
    if (w == h) assert(face.x + face.width <= phone.x);
    control("companion.nav.menu", 2);
    const unsigned before = posts;
    swipe(w * 3 / 4, h / 2, w / 4, h / 2);
    expect("clock");
    label("20:35");
    swipe(w / 4, h / 2, w * 3 / 4, h / 2);
    expect("home");
    assert(posts == before);
    if (w == 368) assigned_menu();
    if (w == h) {
        snap.online = false;
        refresh();
        label("20:35");
        label("网络离线");
    }
    xiaotai_framework_reset();
    provider.cleanup();
    xiaotai_live_ui_reset();
}

int main(void)
{
    const xiaotai_ui_surface_t square = {.width = 720, .height = 720,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565};
    assert(!xiaotai_theme_lcd480.match(&square));
    assert(!xiaotai_theme_lcd480.match(&(xiaotai_ui_surface_t){.width = 800, .height = 480,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888}));
    assert(!xiaotai_signal_init(&done));
    ui_core_set_clock(clock_ms);
    ui_driver_manual(true);
    run(480, 480, true);
    run(800, 480, true);
    run(480, 320, true);
    run(480, 320, false);
    static const char *const servers[] = {"clock.fixture.invalid"};
    assert(!xiaotai_clock_init(&(xiaotai_clock_config_t){.servers = servers, .server_count = 1}));
    touch_home(480, 480, "lcd480-square", false);
    touch_home(480, 320, "lcd480", false);
    touch_home(368, 448, "lcd320", false);
    touch_home(320, 240, "lcd320", true);
    touch_home(320, 240, "lcd320", false);
    ui_driver_manual(false);
    ui_core_set_clock(NULL);
    xiaotai_signal_deinit(&done);
    return 0;
}
