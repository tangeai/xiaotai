#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "xiaotai_aquarium.h"
#include "starter_speech_envelope.h"

#if LVGL_VERSION_MAJOR != 8 || LVGL_VERSION_MINOR != 3 || LVGL_VERSION_PATCH != 11
#error Replay requires LVGL 8.3.11 as pinned by the ESP project
#endif
#define CONFIG_IDF_TARGET_ESP32S3 1
#define CONFIG_STARTER_AQUARIUM 1
#define ESP_LOGI(...) ((void)0)
#define ESP_OK 0
#define ESP_ERR_TIMEOUT 1
#define ESP_ERR_NO_MEM 2
#define ESP_ERR_INVALID_ARG 3
#include "starter_runtime.h"
enum { PAGE_AQUARIUM, PAGE_MENU };
static int s_page = PAGE_AQUARIUM;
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
    uint32_t request_tag;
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
static bool session_incoming_pending(void) { return false; }
static void starter_tirtc_accept_h5(bool value) { (void)value; }
static uint32_t esp_random(void) { return 0; }
static uint32_t now_ms(void) { return clock_ms; }
static int aqua_contact_index(const char *id) { (void)id; return -1; }
static bool aqua_pending_matches(void) { return false; }
static bool platform_client_mqtt_connected(void) { return false; }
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
static const lv_font_t *product_ui_font(void) { return LV_FONT_DEFAULT; }
static const lv_font_t *product_button_font(void) { return LV_FONT_DEFAULT; }
static const lv_font_t *product_symbol_font(void) { return LV_FONT_DEFAULT; }
static int64_t monotonic_ms(void) { return clock_ms; }
#include "product_helpers.h"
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
    aqua_ui_refresh();
    lv_obj_update_layout(lv_scr_act());
    lv_refr_now(NULL);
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

static void flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_disp_flush_ready(driver);
}

int main(void)
{
    lv_init();
    static lv_color_t pixels[320 * 16];
    static lv_disp_draw_buf_t buffer;
    lv_disp_draw_buf_init(&buffer, pixels, NULL, 320 * 16);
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
    visit(true, 11);
    visit(false, 12);
    test_return_and_stale_action();
    test_stale_approval_recovery();
    assert(decisions == 1);
    puts("LVGL 8.3.11: host and visitor mute, edges, stale modal cleanup and live reject passed");
}
