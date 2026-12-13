#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "lvgl.h"
#include "xiaotai_aquarium.h"
#include "starter_speech_envelope.h"

#if LVGL_VERSION_MAJOR != 8 || LVGL_VERSION_MINOR != 3 || LVGL_VERSION_PATCH != 11
#error Replay requires the ESP project LVGL 8.3.11
#endif
#define CONFIG_IDF_TARGET_ESP32S3 1
#define CONFIG_STARTER_AQUARIUM 1
#ifdef XIAOTAI_LUA_VISUAL
#define CONFIG_STARTER_LUA_APP 1
#endif
#define ESP_LOGI(...) ((void)0)
#define ESP_OK 0
#define ESP_ERR_TIMEOUT 1
#define ESP_ERR_NO_MEM 2
#define ESP_ERR_INVALID_ARG 3
#define ESP_ERR_INVALID_STATE 4
#include "starter_runtime.h"
LV_FONT_DECLARE(ui_font_cn_16);
enum { PAGE_AQUARIUM, PAGE_MENU };
static int s_page = PAGE_AQUARIUM;
static bool starter_product_full_ui_available(void) { return true; }
static bool lvgl_port_lock(int wait) { (void)wait; return true; }
static void lvgl_port_unlock(void) {}
static void render_page(void) {}
esp_err_t starter_runtime_aquarium_action(starter_aquarium_action_t action, uint8_t argument)
{
    (void)action;
    (void)argument;
    return ESP_OK;
}
typedef enum {
    ACTION_AQUARIUM_CLOSE, ACTION_AQUARIUM_MIC, ACTION_CONTACTS,
    ACTION_AQUARIUM_REJECT, ACTION_AQUARIUM_ACCEPT
} product_action_t;
static lv_obj_t *s_header_title;
static bool s_header_has_back;
static aquarium_t s_aqua, peer;
static bool s_aqua_mic_owned, s_aqua_saved_mute, muted, uplink, s_aqua_open = true;
static bool published_available = true;
static aquarium_view_t published;
static uint32_t clock_ms = 33;
static unsigned feeds, decisions, rejects, toggles, mutes;
static unsigned ai_starts, ai_stops;
static bool ai_queue_full;
static starter_runtime_status_t ai_runtime;
static starter_aquarium_ai_feedback_t ai_feedback;
static uint32_t ai_owner, caption_revision, caption_segment;
static unsigned flush_pixels;
static bool check_caption_damage;
static lv_area_t caption_clip;
static const char *caption_text;
esp_err_t starter_runtime_aquarium_ai_start(void)
{
    ++ai_starts;
    return ai_queue_full ? ESP_ERR_TIMEOUT : ESP_OK;
}
esp_err_t starter_runtime_aquarium_ai_stop(uint32_t generation)
{
    assert(generation && generation == ai_owner);
    ++ai_stops;
    return ESP_OK;
}
starter_runtime_status_t starter_runtime_status_snapshot(void) { return ai_runtime; }
uint32_t starter_runtime_aquarium_ai_owner(void) { return ai_owner; }
starter_aquarium_ai_feedback_t starter_runtime_aquarium_ai_feedback(void) { return ai_feedback; }
bool starter_runtime_aquarium_caption(uint32_t generation, uint32_t *sequence, uint32_t *segment,
                                      char text[STARTER_AI_SUBTITLE_SIZE])
{
    if (generation != ai_owner || *sequence == caption_revision) return false;
    *sequence = caption_revision;
    *segment = caption_segment;
    snprintf(text, STARTER_AI_SUBTITLE_SIZE, "%s", caption_text);
    return true;
}
static uint32_t s_aqua_offer_sequence, s_aqua_contact_verified;
static void starter_media_set_uplink_enabled(bool value) { uplink = value; }
static void starter_media_set_microphone_muted(bool value) { muted = value; }
static struct { bool microphone_muted; } media_status;
#define starter_media_status() media_status
#define pdTRUE 1
#define pdMS_TO_TICKS(value) (value)
enum { EVENT_AQUARIUM };
typedef struct {
    unsigned type, command;
    uint32_t request_tag, generation;
    bool flag;
    const char *text;
    size_t length;
} runtime_event_t;
static runtime_event_t queue[8];
static runtime_event_t *s_queue = queue;
static unsigned queued;
static bool xQueueSend(runtime_event_t *q, const runtime_event_t *event, unsigned wait)
{
    assert(q == queue && wait == 0 && event->type == EVENT_AQUARIUM);
    if (queued == sizeof(queue) / sizeof(*queue)) return false;
    assert(event->command == STARTER_AQUARIUM_MIC);
    queue[queued++] = *event;
    if (event->flag) ++mutes;
    else ++toggles;
    return true;
}
/* SDK boundaries outside the exercised microphone and return actions. */
static int s_product_mutex;
static int xSemaphoreTake(int mutex, int ticks) { (void)mutex; (void)ticks; return 0; }
static void xSemaphoreGive(int mutex) { (void)mutex; }
static int session_state(void) { return STARTER_RUNTIME_CALL_ACTIVE; }
static uint32_t session_generation(void) { return 1; }
static bool session_incoming_pending(void) { return false; }
static void starter_tirtc_accept_h5(bool value) { (void)value; }
static uint32_t esp_random(void) { return 0; }
static uint32_t now_ms(void) { return clock_ms; }
static int aqua_contact_index(const char *id) { (void)id; return -1; }
static bool aqua_pending_matches(void) { return false; }
static bool platform_client_mqtt_connected(void) { return false; }
esp_err_t starter_runtime_call_hangup(void) { return ESP_OK; }
static bool s_call_video, s_call_wechat;
static char s_call_room_id[65], s_call_peer_id[65];
static uint32_t s_connection_generation;
#include "runtime_helpers.h"

bool starter_runtime_aquarium_snapshot(aquarium_view_t *view)
{
    *view = published;
    return published_available;
}
esp_err_t starter_runtime_aquarium_feed_at(uint16_t x, uint16_t y)
{
    (void)x;
    (void)y;
    feeds++;
    return ESP_OK;
}
esp_err_t starter_runtime_aquarium_decision(bool accept, uint32_t generation)
{
    assert(published_available && generation == published.approval_generation);
    if (accept) decisions++;
    else rejects++;
    assert(aquarium_decide(&s_aqua, accept));
    return ESP_OK;
}
static void on_action(lv_event_t *event);
static const lv_font_t *product_ui_font(void) { return &ui_font_cn_16; }
static const lv_font_t *product_button_font(void) { return &ui_font_cn_16; }
static const lv_font_t *product_symbol_font(void) { return LV_FONT_DEFAULT; }
static int64_t monotonic_ms(void) { return clock_ms; }
#include "product_helpers.h"
#ifdef XIAOTAI_LUA_VISUAL
#include "starter_script_app.h"
static bool visual_lua, s_has_frame;
static uint8_t visual_package[LUA_APP_PACKAGE_MAX];
static size_t visual_length;
static int32_t visual_message[2];
static unsigned s_front;
static lua_app_t visual_vm[2];
static lua_app_package_t s_program;
static lua_app_input_t s_input;
static const starter_script_channel_t *s_channel;
static unsigned accepted_by_lua, mic_by_lua;
static lua_app_frame_t s_frames[2];
static lv_obj_t *s_canvas;
typedef lua_app_shape_t app_shape_t;
typedef lua_app_frame_t app_frame_t;
#include "xiaotai_script_host.h"
#include "production_script_draw.h"

static uint64_t visual_clock(void *context)
{
    uint64_t *clock = context;
    return (*clock)++;
}
static uint64_t clocks[2], lua_us, draw_us[2];
static unsigned lua_frames, draw_frames[2];

static uint64_t elapsed_us(void)
{
    struct timespec now;
    assert(clock_gettime(CLOCK_MONOTONIC,&now) == 0);
    return (uint64_t)now.tv_sec*1000000 + now.tv_nsec/1000;
}
bool starter_runtime_aquarium_script_read(uint32_t g, const char id[6], int32_t *value)
{
    (void)id;
    *value = visual_message[1];
    return g != 0;
}
void starter_runtime_aquarium_script_write(uint32_t g, const char id[6], int32_t value)
{
    (void)g;
    (void)id;
    visual_message[0] = value;
}
bool starter_runtime_aquarium_contact_names(char names[8][32], unsigned *count)
{
    (void)names;
    *count = 0;
    return true;
}
esp_err_t starter_runtime_aquarium_set_mic(uint32_t generation, bool enabled)
{
    runtime_event_t event={.type=EVENT_AQUARIUM,.command=STARTER_AQUARIUM_MIC,
        .request_tag=generation,.generation=generation,.flag=enabled};
    return xQueueSend(queue,&event,0) ? ESP_OK : ESP_ERR_INVALID_STATE;
}
esp_err_t starter_runtime_aquarium_leave(uint32_t generation)
{
    aqua_action(&(runtime_event_t){.command=STARTER_AQUARIUM_RETURN,.request_tag=generation});
    return ESP_OK;
}
bool starter_script_touch(lv_event_t *event) { (void)event; return s_canvas != NULL; }
bool starter_script_attach(starter_script_route_t route, lv_obj_t *canvas,
                           const starter_script_channel_t *channel)
{
    (void)route;
    if (!visual_lua) return false;
    lua_app_package_t program;
    assert(lua_app_package(&program, visual_package, visual_length));
    s_canvas = canvas;
    s_channel = channel;
    s_program = program;
    s_input = (lua_app_input_t){0};
    for (unsigned i=0;i<2;++i) {
        lua_app_close(&visual_vm[i]);
        assert(lua_app_open(&visual_vm[i], &program, visual_clock, &clocks[i]) == LUA_APP_OK);
        visual_message[i] = -1;
    }
    return true;
}
bool starter_script_step(void)
{
    if (!visual_lua || !s_canvas) return false;
    bool connected = published.phase == AQUARIUM_ACTIVE;
    for (unsigned side=0;side<2;++side) {
        lua_app_input_t state={.ms=clock_ms,.x=-1,.y=-1,.online=connected,.can_send=true,
            .has_remote=connected && visual_message[side^1U]!=-1,
            .remote=visual_message[side^1U],.generation=published.visit_generation,
            .guest=published.remote_motion != (side != 0)};
        if (!side) {
            state.authorized=true;
            state.intent=s_input.intent;
            state.consent=s_input.consent;
            state.receipt=s_input.receipt;
            state.receipt_status=s_input.receipt_status;
            s_channel->session(&state);
        }
        lua_app_frame_t scratch;
        lua_app_frame_t *frame=side ? &scratch : &s_frames[0];
        const int32_t save[4]={0,0,state.guest?2:1,0};
        uint64_t started=elapsed_us();
        assert(lua_app_step(&visual_vm[side],&state,save,frame)==LUA_APP_OK);
        if (!side) {
            lua_us+=elapsed_us()-started;
            ++lua_frames;
            s_input.intent=LUA_APP_NO_ACTION;
            s_input.consent=0;
            s_input.receipt=frame->request.ticket;
            s_input.receipt_status=frame->request.ticket ? s_channel->control(&frame->request) : 0;
            if (frame->request.action==LUA_APP_ACCEPT && !s_input.receipt_status) ++accepted_by_lua;
            if (frame->request.action==LUA_APP_UNMUTE && !s_input.receipt_status) ++mic_by_lua;
        }
        if (frame->send) visual_message[side]=frame->message;
    }
    s_has_frame=true;
    lv_obj_invalidate(s_canvas);
    return true;
}
#endif
#include "starter_aquarium_ui.inc"

static void on_action(lv_event_t *event)
{
    product_action_t action = (product_action_t)(uintptr_t)lv_event_get_user_data(event);
    if (aqua_handle_decision(event, action)) return;
    if (action == ACTION_AQUARIUM_CLOSE)
        aqua_action(&(runtime_event_t){.command = STARTER_AQUARIUM_RETURN});
}

typedef struct {
    uint8_t packet[AQUARIUM_PACKET_MAX];
    size_t length;
} wire_t;
static wire_t local_wire, peer_wire;
static int send_packet(uint32_t command, const void *bytes, size_t length, void *context)
{
    wire_t *wire = context;
    assert(command == AQUARIUM_COMMAND && length <= sizeof(wire->packet));
    memcpy(wire->packet, bytes, length);
    wire->length = length;
    return (int)length;
}
static int call(aquarium_call_action_t action, const char *id, const char *room, void *ctx)
{
    (void)action;
    (void)id;
    (void)room;
    (void)ctx;
    return 0;
}
static void refresh(unsigned elapsed)
{
    clock_ms += elapsed;
    aquarium_view(&s_aqua, &published);
    if (s_aqua.phase == AQUARIUM_PENDING) published.approval_generation = 3;
    aqua_ui_timer(NULL);
    lv_obj_update_layout(lv_scr_act());
#ifdef XIAOTAI_LUA_VISUAL
    uint64_t started=elapsed_us();
#endif
    lv_refr_now(NULL);
#ifdef XIAOTAI_LUA_VISUAL
    draw_us[visual_lua]+=elapsed_us()-started;
    ++draw_frames[visual_lua];
#endif
}
static void drain(void)
{
    for (unsigned i = 0; i < queued; ++i) aqua_action(&queue[i]);
    queued = 0;
    refresh(33);
}

static lv_indev_data_t touch;
static lv_indev_t *pointer;
static void read_touch(lv_indev_drv_t *driver, lv_indev_data_t *sample)
{
    (void)driver;
    *sample = touch;
}
static void sample(int x, int y, lv_indev_state_t state)
{
    touch.point = (lv_point_t){x, y};
    touch.state = state;
    lv_indev_read_timer_cb(pointer->driver->read_timer);
}
static void gesture(int x, int y, int end_x, int end_y)
{
    sample(x, y, LV_INDEV_STATE_PRESSED);
    sample(end_x, end_y, LV_INDEV_STATE_RELEASED);
}
static void tap(int x, int y) { gesture(x, y, x, y); }
static bool shown(lv_obj_t *object) { return !lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN); }

#ifdef XIAOTAI_LUA_VISUAL
static void capture(const char *directory, const char *name);
#endif

static lv_obj_t *caption_row(unsigned index)
{
    assert(index < s_aqua_caption.count);
    return s_aqua_caption_rows[(s_aqua_caption.first + index) % AQUA_CAPTION_SLOTS];
}

static void advance_caption(unsigned ms)
{
    clock_ms += ms;
    aqua_ai_refresh(&ai_runtime, clock_ms);
    lv_obj_update_layout(lv_scr_act());
    lv_refr_now(NULL);
}

static void show_caption(uint32_t segment, const char *text)
{
    caption_segment = segment;
    caption_text = text;
    ++caption_revision;
    advance_caption(0);
}

static void test_ai_tap_and_captions(const char *capture_dir)
{
    const unsigned starts = ai_starts, stops = ai_stops;
    tap(109, 12);
    assert(shown(s_aqua_menu));
    assert(lv_obj_get_width(s_aqua_ai_button)==68 && lv_obj_get_height(s_aqua_ai_button)==28);
    gesture(90, 19, 90, 39);
    assert(ai_starts == starts);
    gesture(90, 19, 145, 42);
    assert(ai_starts == starts);
    ai_queue_full = true;
    tap(56, 1);
    refresh(33);
    assert(ai_starts == starts + 1 && shown(s_aqua_caption_window));
    ai_queue_full = false;
    tap(135, 38);
    ai_feedback = STARTER_AQUARIUM_AI_MUTED;
    refresh(33);
    assert(ai_starts == starts + 2 && shown(s_aqua_caption_window));
    assert(!strcmp(lv_label_get_text(caption_row(0)), XIAOTAI_AI_GLOBAL_MUTE_MESSAGE));

    tap(90, 19);
    ai_feedback = STARTER_AQUARIUM_AI_NONE;
    ai_owner = ai_runtime.session_generation = 25;
    ai_runtime.state = STARTER_RUNTIME_AI_CONNECTING;
    refresh(33);
    assert(ai_starts == starts + 3 && s_page == PAGE_AQUARIUM && shown(s_aqua_menu));
    assert(!strcmp(lv_label_get_text(lv_obj_get_child(s_aqua_ai_button, 0)), "结束"));
    assert(!shown(s_aqua_contacts));
    ai_runtime.state = STARTER_RUNTIME_AI_ACTIVE;
    const lv_coord_t height = lv_font_get_line_height(&ui_font_cn_16);
    show_caption(1, "你：今天");
    assert(lv_obj_get_y(caption_row(0)) == 3 * height);
    advance_caption(AQUA_CAPTION_ROW_MS);
    lv_obj_t *asr_row = caption_row(0);
    assert(lv_obj_get_y(asr_row) == 2 * height);
    show_caption(1, "你：今天天气怎么样？");
    assert(s_aqua_caption.count == 1 && caption_row(0) == asr_row);
    assert(!strcmp(lv_label_get_text(asr_row), caption_text));

    show_caption(2, "AI：第一行\n第二行\n第三行\n第四行");
    advance_caption(AQUA_CAPTION_ROW_MS);
    advance_caption(AQUA_CAPTION_ROW_MS);
    assert(s_aqua_caption.count == 4);
    assert(lv_obj_get_y(asr_row) == 0);
    lv_obj_t *incoming = caption_row(3);
    const char *line = lv_label_get_text(incoming);
    lv_obj_get_coords(s_aqua_caption_window, &caption_clip);
    /* LVGL includes a five-pixel guard in transformed invalidation bounds. */
    lv_area_increase(&caption_clip, 5, 5);
    check_caption_damage = true;
    flush_pixels = 0;
#ifdef XIAOTAI_LUA_VISUAL
    const uint64_t motion_started = elapsed_us();
#endif
    advance_caption(AQUA_CAPTION_ROW_MS / 2);
#ifdef XIAOTAI_LUA_VISUAL
    const uint64_t motion_us = elapsed_us() - motion_started;
#endif
    const unsigned motion_pixels = flush_pixels;
    assert(motion_pixels > 0 && motion_pixels <= lv_area_get_size(&caption_clip));
    flush_pixels = 0;
#ifdef XIAOTAI_LUA_VISUAL
    const uint64_t still_started = elapsed_us();
#endif
    advance_caption(0);
    assert(flush_pixels == 0);
#ifdef XIAOTAI_LUA_VISUAL
    printf("Host caption update only: Lua=%d stationary=%llu us moving=%llu us pixels=%u\n",
           visual_lua, (unsigned long long)(elapsed_us() - still_started),
           (unsigned long long)motion_us, motion_pixels);
#endif
    check_caption_damage = false;
    assert(lv_obj_get_y(asr_row) < 0 && lv_obj_get_y(asr_row) > -height);
    assert(lv_obj_get_y(incoming) < 3 * height && lv_obj_get_y(incoming) > 2 * height);
    assert(lv_label_get_text(incoming) == line);
#ifdef XIAOTAI_LUA_VISUAL
    if (capture_dir && visual_lua) capture(capture_dir, "lua-ai-scroll.ppm");
#endif
    advance_caption(AQUA_CAPTION_ROW_MS);
    assert(!shown(asr_row) || caption_row(3) == asr_row); /* Slot may be reused for line four. */
    advance_caption(AQUA_CAPTION_ROW_MS);
    assert(s_aqua_caption.count == 3);
    assert(!strcmp(lv_label_get_text(caption_row(0)), "第二行"));
    assert(!strcmp(lv_label_get_text(caption_row(2)), "第四行"));
    const int64_t hold = s_aqua_caption.hold_until;
    show_caption(2, "AI：第一行\n第二行\n第三行\n第四行");
    assert(s_aqua_caption.hold_until == hold);
    advance_caption(AQUA_CAPTION_HOLD_MS + AQUA_CAPTION_ROW_MS / 2);
    assert(shown(s_aqua_caption_window) && lv_obj_get_y(caption_row(0)) < 0);
    advance_caption(3 * AQUA_CAPTION_ROW_MS);
    assert(!shown(s_aqua_caption_window));

    show_caption(2, "AI：缩短后的修订");
    advance_caption(AQUA_CAPTION_ROW_MS);
    assert(s_aqua_caption.count == 1);
    assert(!strcmp(lv_label_get_text(caption_row(0)), caption_text));
    show_caption(2, "");
    assert(!shown(s_aqua_caption_window));
    const char *long_caption = "AI：鱼缸里的鱼儿正在游泳，水草随着水流轻轻摇摆。"
                               "如果你靠近，就能看到鱼身上的纹路和缓缓冒出的气泡。"
                               "轻点水面，给鱼儿喂一点食物。";
    assert(strlen(long_caption) < STARTER_AI_SUBTITLE_SIZE);
    show_caption(3, long_caption);
    char unpacked[STARTER_AI_SUBTITLE_SIZE] = "";
    unsigned lines = 0;
    while (s_aqua_caption.motion == AQUA_CAPTION_ENTER) {
        assert(++lines < 8);
        strcat(unpacked, lv_label_get_text(caption_row(s_aqua_caption.count - 1)));
        advance_caption(AQUA_CAPTION_ROW_MS);
    }
    assert(lines > 3 && !strcmp(unpacked, long_caption));
#ifdef XIAOTAI_LUA_VISUAL
    if (capture_dir) capture(capture_dir, visual_lua ? "lua-ai-caption.ppm" : "native-ai-caption.ppm");
#else
    (void)capture_dir;
#endif
    show_caption(4, "你：下一轮");
    advance_caption(AQUA_CAPTION_ROW_MS);
    lv_obj_t *revision_row = caption_row(s_aqua_caption.count - 1);
    show_caption(4, "你：修订后\n追加一行");
    assert(!strcmp(lv_label_get_text(revision_row), "你：修订后"));
    show_caption(4, "你：回来");
    assert(!strcmp(lv_label_get_text(revision_row), "你：回来"));
    s_aqua_standard_incoming = true;
    advance_caption(0);
    assert(!shown(s_aqua_caption_window));
    show_caption(5, "不可盖住来电");
    assert(!shown(s_aqua_caption_window));
    s_aqua_standard_incoming = false;
    advance_caption(0);
    assert(!shown(s_aqua_caption_window));
    show_caption(6, "AI：结束立即清屏");
    advance_caption(AQUA_CAPTION_ROW_MS);
    assert(shown(s_aqua_caption_window));

    tap(90, 19);
    assert(ai_stops == stops + 1 && s_page == PAGE_AQUARIUM);
    ai_runtime.state = STARTER_RUNTIME_WAITING;
    refresh(33);
    assert(shown(s_aqua_contacts) && !shown(s_aqua_caption_window));
    ai_owner = 0;
    s_aqua_menu_deadline = 0;
    aqua_menu_visibility();
}
static void expect_mutes(unsigned count)
{
    if (mutes != count)
        fprintf(stderr, "Collapsed tap produced %u mute intents, expected %u\n", mutes, count);
    assert(mutes == count);
}

static void activate(bool host, uint32_t generation)
{
    const aquarium_port_t local_port = {call, send_packet, aqua_mic, &local_wire};
    const aquarium_port_t peer_port = {call, send_packet, NULL, &peer_wire};
    aquarium_scene_t peer_scene;
    aquarium_default_scene(&peer_scene, "peer-fish", 2);
    aquarium_init(&s_aqua, NULL, &local_port);
    aquarium_init(&peer, &peer_scene, &peer_port);
    assert(aquarium_request(host ? &peer : &s_aqua, host ? "local" : "peer", "visit", true));
    assert(aquarium_incoming(host ? &s_aqua : &peer, host ? "peer" : "local", "visit", true));
    refresh(33);
    unsigned before = mutes + toggles, feed_before = feeds;
    tap(298, 19);
    if (host) {
        tap(160, 12);
        tap(250, 39);
        assert(feeds == feed_before && shown(s_aqua_popup) && !shown(s_aqua_menu_handle));
        tap(224, 143);
#ifdef XIAOTAI_LUA_VISUAL
        if (visual_lua) refresh(33);
#endif
    } else {
        assert(aquarium_decide(&peer, true));
    }
    assert(mutes + toggles == before);
    aquarium_connected(&s_aqua, generation);
    aquarium_connected(&peer, generation + 10);
    refresh(33);
    sample(298, 19, LV_INDEV_STATE_PRESSED);
    if (host) {
        assert(aquarium_receive(&s_aqua, generation, "peer", peer_wire.packet, peer_wire.length));
    } else {
        assert(aquarium_receive(&peer, generation + 10, "local", local_wire.packet, local_wire.length));
        assert(aquarium_receive(&s_aqua, generation, "peer", peer_wire.packet, peer_wire.length));
    }
    refresh(33);
    sample(298, 19, LV_INDEV_STATE_RELEASED);
    assert(mutes + toggles == before);
    assert(published.phase == AQUARIUM_ACTIVE && !published.mic_enabled);
    aqua_mic(false, NULL);
    uplink = true;
    assert(muted);
}

static void visit(bool host, uint32_t generation)
{
    activate(host, generation);
    unsigned before = mutes;
    tap(160, 12);
    assert(shown(s_aqua_menu));
    tap(298, 19);
    assert(!published.mic_enabled && muted);
    drain();
    assert(published.mic_enabled && !muted);
    refresh(AQUA_MENU_IDLE_MS);
    assert(!shown(s_aqua_menu) && shown(s_aqua_open_mic));
    lv_area_t appearance;
    lv_obj_get_coords(lv_obj_get_child(s_aqua_open_mic, 0), &appearance);
    assert(appearance.x1 == 286 && appearance.y1 == 4 &&
           appearance.x2 == 309 && appearance.y2 == 31);
    for (int y = 0; y < 240; ++y) {
        for (int x = 0; x < 320; ++x) {
            lv_point_t point = {x, y};
            assert((lv_indev_search_obj(lv_scr_act(), &point) == s_aqua_open_mic) ==
                   (x >= 250 && y < 39));
        }
    }
    gesture(250, 38, 250, 39);
    gesture(250, 39, 250, 38);
    gesture(250, 0, 249, 0);
    gesture(249, 0, 250, 0);
    gesture(160, 12, 298, 19);
    expect_mutes(before);
    assert(!shown(s_aqua_menu) && feeds == 0);
    s_queue = NULL;
    tap(298, 19);
    expect_mutes(before);
    assert(published.mic_enabled && !muted);
    s_queue = queue;
    tap(298, 19);
    tap(319, 0);
    tap(250, 38);
    expect_mutes(before + 3);
    assert(!shown(s_aqua_menu) && published.mic_enabled && !muted);
    drain();
    assert(!published.mic_enabled && muted && !shown(s_aqua_open_mic));
    tap(298, 19);
    expect_mutes(before + 3);
    tap(160, 12);
    tap(250, 38);
    drain();
    assert(published.mic_enabled && !muted);
    sample(319, 38, LV_INDEV_STATE_PRESSED);
    refresh(AQUA_MENU_IDLE_MS);
    assert(shown(s_aqua_menu));
    sample(319, 38, LV_INDEV_STATE_RELEASED);
    drain();
    assert(!published.mic_enabled && muted);
    tap(319, 38);
    drain();
    refresh(AQUA_MENU_IDLE_MS);
    sample(298, 19, LV_INDEV_STATE_PRESSED);
    aquarium_disconnected(&s_aqua, generation);
    refresh(33);
    sample(298, 19, LV_INDEV_STATE_RELEASED);
    expect_mutes(before + 3);
    assert(published.phase == AQUARIUM_HOME && !published.mic_enabled);
    assert(!shown(s_aqua_open_mic) && !s_aqua_mic_owned && !uplink);
    unsigned feed_before = feeds;
    tap(250, 39);
    assert(feeds == feed_before + 1);
    feeds = 0;
}

static void test_return_and_stale_action(void)
{
    activate(false, 13);
    tap(160, 12);
    tap(298, 19);
    drain();
    refresh(AQUA_MENU_IDLE_MS);
    tap(298, 19);  /* Leave a mute queued when the transport ends. */
    aquarium_disconnected(&s_aqua, 13);
    refresh(33);
    activate(false, 14);
    assert(aquarium_local_mic(&s_aqua, true));
    drain();
    assert(published.mic_enabled && !muted && uplink);
    tap(160, 12);
    tap(20, 19);
    refresh(33);
    assert(published.phase == AQUARIUM_HOME && !published.mic_enabled && !uplink);
}

static void test_stale_approval_recovery(void)
{
    assert(aquarium_incoming(&s_aqua, "peer", "old-popup", true));
    refresh(33);
    assert(shown(s_aqua_popup));
    sample(94, 143, LV_INDEV_STATE_PRESSED);
    aquarium_cancelled(&s_aqua, "peer", "old-popup");
    published_available = false;
    aquarium_view(&s_aqua, &published); /* Backend is now idle; UI has not refreshed. */
    sample(94, 143, LV_INDEV_STATE_RELEASED);
    assert(rejects == 0 && decisions == 1);
    refresh(33);
    assert(!shown(s_aqua_popup) && shown(s_aqua_menu_handle));
    tap(160, 12);
    tap(20, 19);
    assert(s_page == PAGE_MENU && rejects == 0 && decisions == 1);
    lv_obj_clean(lv_scr_act());
    s_page = PAGE_AQUARIUM;
    render_aquarium(lv_scr_act());
    assert(!shown(s_aqua_popup)); /* OPEN intent has not published a view. */
    published_available = true;
    refresh(33);
    assert(!shown(s_aqua_popup));

    assert(aquarium_incoming(&s_aqua, "peer", "new-popup", true));
    refresh(33);
    assert(shown(s_aqua_popup));
    sample(94, 143, LV_INDEV_STATE_PRESSED);
    published.approval_generation = 0; /* Page epoch changed before release. */
    sample(94, 143, LV_INDEV_STATE_RELEASED);
    assert(rejects == 0 && decisions == 1);
    aqua_ui_refresh();
    assert(!shown(s_aqua_popup));
    published.approval_generation = 4; /* A new approval is now current. */
    aqua_ui_refresh();
    tap(94, 143);
    assert(rejects == 1 && decisions == 1 && s_aqua.phase == AQUARIUM_HOME);
    refresh(33);
    assert(!shown(s_aqua_popup));

    assert(aquarium_incoming(&s_aqua, "peer", "cancelled-popup", true));
    refresh(33);
    assert(shown(s_aqua_popup));
    aquarium_cancelled(&s_aqua, "peer", "cancelled-popup");
    refresh(33); /* An idle, still-visible aquarium also removes its modal. */
    assert(published_available && published.phase == AQUARIUM_HOME);
    assert(!shown(s_aqua_popup) && shown(s_aqua_menu_handle) && rejects == 1);
}

#ifdef XIAOTAI_LUA_VISUAL
static unsigned char screen_rgb[320*240*3];

static void capture(const char *directory, const char *name)
{
    char path[1024];
    assert(snprintf(path,sizeof(path),"%s/%s",directory,name) < (int)sizeof(path));
    lv_obj_invalidate(lv_scr_act());
    lv_refr_now(NULL);
    FILE *out=fopen(path,"wb");
    assert(out);
    assert(fputs("P6\n320 240\n255\n",out)>=0);
    assert(fwrite(screen_rgb,1,sizeof(screen_rgb),out)==sizeof(screen_rgb));
    assert(fclose(out)==0);
}
#endif

#ifdef XIAOTAI_LUA_VISUAL
static void script_test_draw(lv_event_t *event) { assert(starter_script_draw(event)); }

static uint64_t thread_ns(void)
{
    struct timespec ts;
    assert(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts)==0);
    return (uint64_t)ts.tv_sec*1000000000+ts.tv_nsec;
}

static int sample_order(const void *left,const void *right)
{
    const uint64_t a=*(const uint64_t *)left,b=*(const uint64_t *)right;
    return (a>b)-(a<b);
}

static void report_samples(const char *name,unsigned stress,uint64_t *samples,unsigned count)
{
    qsort(samples,count,sizeof(*samples),sample_order);
    printf("damage %s stress=%u ns-p50=%llu ns-p95=%llu ns-max=%llu\n",name,stress,
           (unsigned long long)samples[(count+1)/2-1],
           (unsigned long long)samples[(count*95+99)/100-1],(unsigned long long)samples[count-1]);
}

static void damage_replay(void)
{
    static unsigned char incremental[sizeof(screen_rgb)];
    static const unsigned captured[]={3153,3266,3394,3529,3652,3775,3898,4016,4129};
    uint64_t full_frames=0;
    uint64_t pixels[2]={0};
    for (unsigned stress=0;stress<2;++stress) {
        lv_obj_clean(lv_scr_act());
        s_canvas=lv_obj_create(lv_scr_act());
        lv_obj_remove_style_all(s_canvas);
        lv_obj_set_pos(s_canvas,8,39);
        lv_obj_set_size(s_canvas,304,192);
        lv_obj_add_event_cb(s_canvas,script_test_draw,LV_EVENT_DRAW_MAIN,NULL);
        s_front=0;
        s_has_frame=true;
        lua_app_package_t pkg;
        assert(lua_app_package(&pkg,visual_package,visual_length));
        lua_app_t vm={0};
        uint64_t vm_clock=0;
        assert(lua_app_open(&vm,&pkg,visual_clock,&vm_clock)==LUA_APP_OK);
        int32_t saved[4]={0,41,0,0};
        const unsigned count=180U;
        uint64_t submit[180],render[180];
        unsigned rendered=0,full_pending=0,dirty_peak=0;
        for (unsigned i=0;i<=count;++i) {
            lua_app_input_t input={
                .ms=!i?0:i<=9?captured[i-1]:captured[8]+(i-9)*120,
                .x=i>9 && i%21==0?140:-1,.y=i>9 && i%21==0?110:-1,
                .remote=-1,.width=304,.height=192,.lifecycle=i?SCRIPT_RESUME:SCRIPT_START,
            };
            lua_app_frame_t *next=&s_frames[s_front^1U];
            assert(lua_app_step(&vm,&input,saved,next)==LUA_APP_OK);
            memcpy(saved,next->state,sizeof(saved));
            if (i==120) {
                next->text_count=1;
                next->texts[0].x=24; next->texts[0].y=12;
                next->texts[0].color=0xffffff;
                strcpy(next->texts[0].text,"Hello");
            }
            if (i) {
                const uint64_t start=thread_ns();
                invalidate_frame_diff(&s_frames[s_front],next);
                submit[i-1]=thread_ns()-start;
            }
            s_front^=1U;
            if (stress && i%3) continue;
            const lv_disp_t *display=lv_disp_get_default();
            if (i) {
                if (display->inv_p>dirty_peak) dirty_peak=display->inv_p;
                for (unsigned j=0;j<display->inv_p;++j)
                    if (lv_area_get_size(&display->inv_areas[j])==320*240) ++full_pending;
            }
            const uint64_t started=thread_ns();
            flush_pixels=0;
            lv_refr_now(NULL);
            const unsigned sent=flush_pixels;
            if (i) render[rendered++]=thread_ns()-started;
            memcpy(incremental,screen_rgb,sizeof(incremental));
            lv_obj_invalidate(lv_scr_act());
            lv_refr_now(NULL);
            assert(memcmp(incremental,screen_rgb,sizeof(incremental))==0);
            if (!i) continue;
            pixels[stress]+=sent;
            if (sent==320*240) ++full_frames;
            if (i<=9) printf("damage capture stress=%u ms=%d pixels=%u\n",stress,input.ms,sent);
        }
        lua_app_close(&vm);
        printf("damage stress=%u pixels=%llu avg=%llu dirty-peak=%u full-pending=%u\n",stress,
               (unsigned long long)pixels[stress],(unsigned long long)pixels[stress]/rendered,
               dirty_peak,full_pending);
        report_samples("submit",stress,submit,count);
        report_samples("render",stress,render,rendered);
    }
    printf("damage full=%llu\n",(unsigned long long)full_frames);
    fflush(stdout);
    assert(pixels[0] < 180U*40000 && pixels[1] < 60U*48000);
}
#endif

static void flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    flush_pixels+=lv_area_get_size(area);
    if (check_caption_damage) {
        if (area->x1 < caption_clip.x1 || area->x2 > caption_clip.x2 ||
            area->y1 < caption_clip.y1 || area->y2 > caption_clip.y2)
            fprintf(stderr, "flush=%d,%d,%d,%d bounds=%d,%d,%d,%d\n",
                    area->x1, area->y1, area->x2, area->y2,
                    caption_clip.x1, caption_clip.y1, caption_clip.x2, caption_clip.y2);
        assert(area->x1 >= caption_clip.x1 && area->x2 <= caption_clip.x2 &&
               area->y1 >= caption_clip.y1 && area->y2 <= caption_clip.y2);
    }
#ifdef XIAOTAI_LUA_VISUAL
    for (int y=area->y1;y<=area->y2;++y) {
        for (int x=area->x1;x<=area->x2;++x) {
            uint32_t rgb=lv_color_to32(*pixels++);
            unsigned at=(y*320+x)*3;
            screen_rgb[at]=(uint8_t)(rgb>>16);
            screen_rgb[at+1]=(uint8_t)(rgb>>8);
            screen_rgb[at+2]=(uint8_t)rgb;
        }
    }
#else
    (void)area;
    (void)pixels;
#endif
    lv_disp_flush_ready(driver);
}

int main(int argc, char **argv)
{
    lv_init();
    static lv_color_t pixels[320 * 240];
    static lv_disp_draw_buf_t buffer;
    lv_disp_draw_buf_init(&buffer, pixels, NULL, 320 * 240);
    static lv_disp_drv_t display;
    lv_disp_drv_init(&display);
    display.hor_res = 320;
    display.ver_res = 240;
    display.draw_buf = &buffer;
    display.flush_cb = flush;
    lv_disp_drv_register(&display);
    static lv_indev_drv_t input;
    lv_indev_drv_init(&input);
    input.type = LV_INDEV_TYPE_POINTER;
    input.read_cb = read_touch;
    pointer = lv_indev_drv_register(&input);
    lv_obj_clear_flag(lv_scr_act(), LV_OBJ_FLAG_SCROLLABLE);
    aquarium_init(&s_aqua, NULL, NULL);
    aquarium_view(&s_aqua, &published);
    render_aquarium(lv_scr_act());
    refresh(33);
    test_ai_tap_and_captions(argc > 1 ? argv[1] : NULL);
#ifdef XIAOTAI_LUA_VISUAL
    assert(argc==3);
    FILE *bundle=fopen(argv[2],"rb");
    assert(bundle);
    visual_length=fread(visual_package,1,sizeof(visual_package),bundle);
    fclose(bundle);
    capture(argv[1],"native-home.ppm");
    activate(true,11);
    for (unsigned i=0;i<25;++i) refresh(33);
    capture(argv[1],"native-host.ppm");
    activate(false,12);
    for (unsigned i=0;i<25;++i) refresh(33);
    capture(argv[1],"native-guest.ppm");
    visual_lua=true;
    lv_obj_clean(lv_scr_act());
    aquarium_init(&s_aqua,NULL,NULL);
    aquarium_view(&s_aqua,&published);
    render_aquarium(lv_scr_act());
    refresh(33);
    test_ai_tap_and_captions(argv[1]);
    capture(argv[1],"lua-home.ppm");
    activate(true,13);
    for (unsigned i=0;i<25;++i) refresh(33);
    capture(argv[1],"lua-host.ppm");
    assert(accepted_by_lua==1);
    tap(160,12);
    tap(298,19);
    refresh(33);
    assert(mic_by_lua==1 && !published.mic_enabled);
    drain();
    assert(published.mic_enabled && !muted);
    puts("Lua approved the real LVGL consent button; core AQV1 linked, then Lua queued microphone enable.");
    activate(false,14);
    for (unsigned i=0;i<25;++i) refresh(33);
    capture(argv[1],"lua-guest.ppm");
    for (unsigned i=0;i<2;++i) lua_app_close(&visual_vm[i]);
    printf("Host only: Lua mean %.1f us (%u); LVGL native mean %.1f us (%u); Lua LVGL mean %.1f us (%u)\n",
           (double)lua_us/lua_frames,lua_frames,(double)draw_us[0]/draw_frames[0],draw_frames[0],
           (double)draw_us[1]/draw_frames[1],draw_frames[1]);
    damage_replay();
    return 0;
#else
    (void)argc;
    (void)argv;
    visit(true, 11);
    visit(false, 12);
    test_return_and_stale_action();
    test_stale_approval_recovery();
    assert(decisions == 1);
    puts("LVGL 8.3.11: host and visitor mute, edges, stale modal cleanup and live reject passed");
#endif
}
