// SPDX-License-Identifier: MIT
/* From the finger to the business: an incoming call that was answered but does not talk yet must end when the user
 * hangs up, and a hasty double press on 挂断 or 结束 must do no more than that. The real live business (core/desk), framework
 * and live screen run together; only the cloud calls, the panel and the input samples are fakes. The cloud never
 * connects, so the call stays in setup. */
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "live_internal.h"
#include "live_screen.h"
#include "live_state.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/os.h"

static xiaotai_live_screen_t s_screen;
static uint16_t s_strip[368U * 8U];
static xiaotai_live_input_t s_input;
static atomic_uint s_hangups, s_rejects, s_dials, s_wechat_dials;
static atomic_uint s_end_ms; /* how long the platform takes to end a call */
static atomic_uint s_ai_ms;  /* and to let 小钛 in */
static unsigned s_strip_ms;  /* how long the panel takes for one strip, 30 of them on a 240-row panel */
static bool s_panel_busy;
static unsigned s_acted;
static char s_hangup_room[64], s_reject_room[64], s_dialed[64];
static xiaotai_signal_t s_settled;

static xiaotai_err_t present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    if (s_panel_busy) return XIAOTAI_ERR_BUSY;
    if (s_strip_ms) xiaotai_delay_ms(s_strip_ms);
    return pixels ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}

static xiaotai_err_t poll_input(xiaotai_live_input_t *out)
{
    *out = s_input;
    s_input.keys = 0U; /* edges are reported once */
    return XIAOTAI_OK;
}

static xiaotai_err_t call_info(xiaotai_cloud_service_session *s, const char *peer, const char *room,
                               xiaotai_cloud_service_access *out)
{
    (void)s;
    (void)peer;
    (void)room;
    memset(out, 0, sizeof *out);
    return XIAOTAI_OK;
}

static xiaotai_err_t call_reject(xiaotai_cloud_service_session *s, const char *room)
{
    (void)s;
    xiaotai_delay_ms(atomic_load(&s_end_ms));
    snprintf(s_reject_room, sizeof s_reject_room, "%s", room);
    atomic_fetch_add(&s_rejects, 1U);
    return XIAOTAI_OK;
}

static xiaotai_err_t call_request(xiaotai_cloud_service_session *s, const char *peer, bool video, char *room,
                                  size_t cap)
{
    (void)s;
    (void)video;
    snprintf(s_dialed, sizeof s_dialed, "%s", peer);
    snprintf(room, cap, "room-out-%u", atomic_fetch_add(&s_dials, 1U) + 1U);
    return XIAOTAI_OK;
}

static xiaotai_err_t call_cancel(xiaotai_cloud_service_session *s, const char *room)
{
    (void)s;
    (void)room;
    xiaotai_delay_ms(atomic_load(&s_end_ms));
    return XIAOTAI_OK;
}

static xiaotai_err_t voip_call(xiaotai_cloud_service_session *s, const xiaotai_cloud_service_voip_contact *contact,
                               uint8_t dir, uint64_t attempt)
{
    (void)s;
    (void)contact;
    (void)dir;
    (void)attempt;
    atomic_fetch_add(&s_wechat_dials, 1U);
    return XIAOTAI_OK;
}

static xiaotai_err_t voip_cancel(xiaotai_cloud_service_session *s, uint64_t attempt)
{
    (void)s;
    (void)attempt;
    return XIAOTAI_OK;
}

static xiaotai_err_t ai_access(xiaotai_cloud_service_session *s, xiaotai_cloud_service_access *out)
{
    (void)s;
    (void)out;
    xiaotai_delay_ms(atomic_load(&s_ai_ms));
    return XIAOTAI_ERR_TIMEOUT;
}

static xiaotai_err_t call_hangup(xiaotai_cloud_service_session *s, const char *room)
{
    (void)s;
    xiaotai_delay_ms(atomic_load(&s_end_ms));
    snprintf(s_hangup_room, sizeof s_hangup_room, "%s", room);
    atomic_fetch_add(&s_hangups, 1U);
    return XIAOTAI_OK;
}

static xiaotai_err_t rtc_start(xiaotai_cloud_service_session *s, xiaotai_cloud_service_rtc_mode mode,
                               uint64_t generation)
{
    (void)s;
    (void)mode;
    (void)generation;
    return XIAOTAI_OK;
}

static void on_settled(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&s_settled);
}

/* Lets the owner finish what is queued. */
static void settle(void)
{
    for (unsigned i = 0U; i < 4U; ++i) {
        assert(xiaotai_run(on_settled, NULL) == XIAOTAI_OK && xiaotai_signal_take(&s_settled, 2000U));
        assert(xiaotai_live_wait_workers_idle(2000U) == XIAOTAI_OK);
    }
}

/* Then polls the input and redraws, as the device's timer does. */
static void tick(void)
{
    settle();
    (void)xiaotai_live_ui_step(&s_screen, NULL, NULL);
}

/* The generation once the business reaches the state, without a poll or a redraw. */
static uint64_t wait_business(uint8_t state)
{
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const int64_t deadline = xiaotai_time_us() + 5000000LL;
    do {
        settle();
        if (xiaotai_ui_snapshot(&snap) == XIAOTAI_OK && snap.call.state == state) return snap.call.generation;
        xiaotai_delay_ms(5U);
    } while (xiaotai_time_us() < deadline);
    assert(!"business state");
    return 0U;
}

static const xiaotai_ui_call_t *wait_state(uint8_t state)
{
    const int64_t deadline = xiaotai_time_us() + 3000000LL;
    do {
        tick();
        if (s_screen.last_snapshot.call.state == state) return &s_screen.last_snapshot.call;
        xiaotai_delay_ms(5U);
    } while (xiaotai_time_us() < deadline);
    printf("call state %u, wanted %u\n", s_screen.last_snapshot.call.state, state);
    assert(!"call state");
    return NULL;
}

static void signal_call(xiaotai_cloud_service_signal_kind kind, const char *room)
{
    xiaotai_cloud_service_call_signal signal = {.online_generation = 1U, .kind = kind, .caller_id = "peer-1"};
    snprintf(signal.room_id, sizeof signal.room_id, "%s", room);
    assert(xiaotai_live_feed_call_signal(&signal) == XIAOTAI_OK);
}

static void tap(unsigned x, unsigned y)
{
    s_input = (xiaotai_live_input_t){.x = (uint16_t)x, .y = (uint16_t)y, .down = true};
    tick();
    tick();
    s_input = (xiaotai_live_input_t){0};
    tick();
}

static void click(void)
{
    s_input.keys = XIAOTAI_LIVE_KEY_PRESSED;
    tick();
    xiaotai_delay_ms(60U);
    s_input.keys = XIAOTAI_LIVE_KEY_RELEASED;
    tick();
}

#define ANSWER_MS 15000U /* as the product sets it */

typedef enum { TOUCH_PANEL, TOUCH_ROW, MAIN_KEY } way_t;

static const xiaotai_live_cloud_ops_t s_cloud = {
    .call_info = call_info, .call_reject = call_reject, .call_hangup = call_hangup, .rtc_start = rtc_start,
    .call_request = call_request, .call_cancel = call_cancel, .ai_access = ai_access,
    .voip_call = voip_call, .voip_cancel = voip_cancel};
static xiaotai_cloud_service_session *const s_session = (xiaotai_cloud_service_session *)(uintptr_t)1U;

static void boot(uint16_t width, uint16_t height, uint32_t declared_keys, uint32_t answer_ms)
{
    static const xiaotai_priority_t priorities[] = {{"call", 10}, {"ai", 5}, {"room", 4}, {"view", 3}, {NULL, 0}};
    const xiaotai_framework_config_t framework = {.priorities = priorities};
    const xiaotai_live_display_t display = {.width = width, .height = height, .strip_rows = 8U, .present = present,
                                            .poll = poll_input, .declared_keys = declared_keys};
    const xiaotai_live_config_t config = {.version = XIAOTAI_LIVE_CONFIG_VERSION, .size = sizeof config,
                                          .ring_timeout_ms = 30000U, .answer_timeout_ms = answer_ms};
    xiaotai_framework_reset();
    xiaotai_live_reset();
    xiaotai_live_ui_reset();
    atomic_store(&s_hangups, 0U);
    atomic_store(&s_rejects, 0U);
    atomic_store(&s_dials, 0U);
    atomic_store(&s_wechat_dials, 0U);
    atomic_store(&s_end_ms, 0U);
    atomic_store(&s_ai_ms, 0U);
    s_strip_ms = 0U;
    s_panel_busy = false;
    s_input = (xiaotai_live_input_t){0};
    xiaotai_live_set_cloud(s_session, &s_cloud);
    assert(xiaotai_live_ui_install(&display) == XIAOTAI_OK);
    assert(xiaotai_live_ui_bind_screen(&s_screen, s_strip) == XIAOTAI_OK);
    s_screen.config.dual_eyes = height == 160U; /* what a build with XIAOTAI_DUAL_EYES binds */
    assert(xiaotai_framework_start(&framework) == XIAOTAI_OK);
    assert(xiaotai_live_register(&config) == XIAOTAI_OK);
    assert(xiaotai_live_set_resident(true) == XIAOTAI_OK && xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
}

/* Rings, answers the way this board does, and leaves the call waiting for the cloud. */
static uint64_t ring_and_answer(const char *room, bool by_key)
{
    const xiaotai_live_screen_area_t *box = &s_screen.overlay_rect;
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, room);
    const uint64_t generation = wait_state(XIAOTAI_UI_CALL_RINGING)->generation;
    if (by_key) click();
    else tap(box->x + box->width / 4U, box->y + 3U * box->height / 4U);
    const xiaotai_ui_call_t *call = wait_state(XIAOTAI_UI_CALL_CONNECTING);
    assert(call->generation == generation && call->ringing && call->incoming);
    assert(!call->cloud_connected);
    return generation;
}

static void hangs_up(const char *name, uint16_t width, uint16_t height, uint32_t declared_keys, way_t way)
{
    boot(width, height, declared_keys, ANSWER_MS);
    const bool touch = way != MAIN_KEY;
    const uint64_t generation = ring_and_answer("room-a", !touch);
    const xiaotai_live_screen_area_t *box = &s_screen.overlay_rect, *row = &s_screen.row_rect;
    const xiaotai_live_screen_view_t *view = &s_screen.shown;
    const char *says = height == 240U ? view->overlay_text : view->lines[0].text;
    assert(strstr(says, height == 64U ? "CALL CONNECTING" : "正在接通") && !view->overlay_yes[0]);
    if (touch) {
        /* An impatient second tap on the answer button leaves the call alone. */
        tap(box->x + box->width / 4U, box->y + 3U * box->height / 4U);
        assert(wait_state(XIAOTAI_UI_CALL_CONNECTING)->generation == generation);
    } else {
        xiaotai_delay_ms(400U); /* past the double click */
    }
    if (way == TOUCH_PANEL) tap(box->x + 3U * box->width / 4U, box->y + 3U * box->height / 4U);
    else if (way == TOUCH_ROW) tap(width / 2U, row->y + row->height - 1U);
    else click();
    const xiaotai_ui_call_t *call = wait_state(XIAOTAI_UI_CALL_IDLE);
    assert(call->generation == generation && !call->ringing && call->end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    assert(!s_screen.shown.overlay);
    /* Locally a hangup, but the peer still has an unanswered invitation. */
    assert(atomic_load(&s_hangups) == 0U && atomic_load(&s_rejects) == 1U && !strcmp(s_reject_room, "room-a"));

    /* The line is free again: the next call rings and is not touched by the hang-up. */
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-b");
    assert(wait_state(XIAOTAI_UI_CALL_RINGING)->generation > generation);
    assert(atomic_load(&s_hangups) == 0U && atomic_load(&s_rejects) == 1U);
    printf("  [pass] %s\n", name);
}

/* The call ends by itself while the user reaches for 挂断, and another one rings. */
static void next_call_survives(const char *name, uint32_t declared_keys, bool peer)
{
    const bool by_key = declared_keys != XIAOTAI_LIVE_KEY_CAPS_EXPLICIT;
    boot(320U, 240U, declared_keys, peer ? ANSWER_MS : 2000U);
    const uint64_t generation = ring_and_answer("room-a", by_key);
    const xiaotai_live_screen_area_t *box = &s_screen.overlay_rect;
    if (by_key) {
        s_input.keys = XIAOTAI_LIVE_KEY_PRESSED;
        tick();
    }
    if (peer) signal_call(XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, "room-a");
    assert(wait_business(XIAOTAI_UI_CALL_IDLE) == generation);
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-b");
    const uint64_t next = wait_business(XIAOTAI_UI_CALL_RINGING);
    /* The panel still shows the old call. */
    assert(next > generation);
    assert(s_screen.last_snapshot.call.generation == generation);
    if (by_key) s_input.keys = XIAOTAI_LIVE_KEY_RELEASED;
    else tap(box->x + 3U * box->width / 4U, box->y + 3U * box->height / 4U);
    for (unsigned i = 0U; i < 40U; ++i) { /* longer than a double-click window */
        tick();
        xiaotai_delay_ms(10U);
    }
    const xiaotai_ui_call_t *call = &s_screen.last_snapshot.call;
    assert(call->state == XIAOTAI_UI_CALL_RINGING && call->generation == next);
    assert(atomic_load(&s_hangups) == 0U && atomic_load(&s_rejects) == 0U);
    printf("  [pass] %s\n", name);
}

/* As on the device: the panel is polled on its own beat, while the business and the platform take their time. */
static void run_ms(unsigned ms)
{
    const int64_t end = xiaotai_time_us() + (int64_t)ms * 1000LL;
    do {
        bool acted = false;
        (void)xiaotai_live_ui_step(&s_screen, NULL, &acted);
        if (acted) ++s_acted;
        xiaotai_delay_ms(10U);
    } while (xiaotai_time_us() < end);
}

static void quick_tap(unsigned x, unsigned y)
{
    s_input = (xiaotai_live_input_t){.x = (uint16_t)x, .y = (uint16_t)y, .down = true};
    run_ms(50U);
    s_input = (xiaotai_live_input_t){0};
    run_ms(70U);
}

static void quick_press(uint32_t pressed)
{
    s_input.keys = pressed;
    run_ms(50U);
    s_input.keys = pressed << 1U; /* the released edge of the same key */
    run_ms(70U);
}

static void set_contacts(void)
{
    xiaotai_cloud_service_contact book[4] = {0};
    for (unsigned i = 0U; i < 3U; ++i) {
        book[i].source = XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE;
        snprintf(book[i].id, sizeof book[i].id, "device-%u", i + 1U);
        snprintf(book[i].name, sizeof book[i].name, "设备%u", i + 1U);
    }
    book[3].source = XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT;
    snprintf(book[3].id, sizeof book[3].id, "wx-1");
    snprintf(book[3].name, sizeof book[3].name, "妈妈");
    const xiaotai_cloud_service_contact_stats stats = {
        .count = 4U, .devices = 3U, .wechat = 1U, .has_first_wechat = true,
        .first_wechat = {.wx_app_id = "app", .wx_model_id = "model", .wx_user_openid = "wx-1", .name = "妈妈"}};
    assert(xiaotai_live_set_book(book, 4U, &stats) == XIAOTAI_OK);
    tick();
}

static void open_tab(unsigned i)
{
    const xiaotai_live_screen_area_t *bar = &s_screen.tabbar_rect;
    tap(bar->x + (2U * i + 1U) * bar->width / 8U, bar->y + bar->height / 2U);
    assert(s_screen.page == i);
}

/* Dials the second device from the contacts page. 挂断 then takes the whole row, so 呼叫 2 sits under the finger. */
static void dial_second(unsigned *x, unsigned *y)
{
    boot(320U, 240U, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, ANSWER_MS);
    set_contacts();
    open_tab(1U);
    const xiaotai_live_screen_area_t *row = &s_screen.row_rect;
    *x = row->x + 3U * row->width / 8U;
    *y = row->y + row->height / 2U;
    assert(!strcmp(s_screen.shown.buttons[1].label, "呼叫 2"));
    tap(*x, *y);
    wait_state(XIAOTAI_UI_CALL_DIALING);
    assert(atomic_load(&s_dials) == 1U && !strcmp(s_dialed, "device-2"));
    assert(!strcmp(s_screen.shown.buttons[0].label, "挂断"));
}

static void answer_with(uint32_t key, const char *room)
{
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, room);
    wait_state(XIAOTAI_UI_CALL_RINGING);
    quick_press(key);
    wait_state(XIAOTAI_UI_CALL_CONNECTING);
    run_ms(400U); /* past the double click */
    assert(!s_screen.last_snapshot.call.cloud_connected);
}

static bool ai_started(void) { return s_screen.last_snapshot.ai.generation != 0U; }

static void double_tap_only_hangs_up(const char *name, unsigned end_ms, unsigned taps)
{
    unsigned x, y;
    dial_second(&x, &y);
    atomic_store(&s_end_ms, end_ms);
    for (unsigned i = 0U; i < taps; ++i) quick_tap(x, y);
    run_ms(end_ms + 400U);
    assert(atomic_load(&s_dials) == 1U && s_screen.last_snapshot.call.state == XIAOTAI_UI_CALL_IDLE);
    /* Once the double press is over the same place dials again. */
    quick_tap(x, y);
    assert(wait_business(XIAOTAI_UI_CALL_DIALING) && atomic_load(&s_dials) == 2U);
    printf("  [pass] %s\n", name);
}

/* A slow platform changes the page late: a tap right then still means 挂断. */
static void tap_as_the_page_changes(void)
{
    unsigned x, y;
    dial_second(&x, &y);
    atomic_store(&s_end_ms, 2400U);
    quick_tap(x, y);
    for (unsigned i = 0U; i < 400U && s_screen.last_snapshot.call.state != XIAOTAI_UI_CALL_IDLE; ++i) run_ms(1U);
    quick_tap(x, y);
    run_ms(200U);
    assert(atomic_load(&s_dials) == 1U && s_screen.last_snapshot.call.state == XIAOTAI_UI_CALL_IDLE);
    puts("  [pass] tap as the page changes, slow platform");
}

/* The panel takes 0.36 s to draw a page: the user goes on until the new one is out, and once more right then. */
static void slow_panel_changes_late(bool by_key)
{
    unsigned x = 0U, y = 0U;
    if (by_key) {
        boot(320U, 240U, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN, ANSWER_MS);
        answer_with(XIAOTAI_LIVE_KEY_PRESSED, "room-a");
    } else {
        dial_second(&x, &y);
    }
    s_strip_ms = 12U;
    for (unsigned i = 0U; i < (by_key ? 2U : 3U); ++i) { /* a third press would make it a double click */
        if (by_key) quick_press(XIAOTAI_LIVE_KEY_PRESSED);
        else quick_tap(x, y);
    }
    s_strip_ms = 0U;
    run_ms(500U);
    assert(s_screen.last_snapshot.call.state == XIAOTAI_UI_CALL_IDLE);
    assert(atomic_load(&s_dials) == (by_key ? 0U : 1U) && !ai_started());
    printf("  [pass] slow panel, %s\n", by_key ? "main key" : "touch");
}

/* A panel that stops answering must not take the key with it. */
static void busy_panel_frees_the_key(void)
{
    boot(320U, 240U, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN, ANSWER_MS);
    answer_with(XIAOTAI_LIVE_KEY_PRESSED, "room-a");
    s_panel_busy = true;
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(2800U);
    assert(s_screen.shown.overlay && !ai_started());
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(500U);
    assert(ai_started());
    puts("  [pass] busy panel frees the key");
}

/* Only the place of 挂断 waits: other places and a new call act at once. */
static void other_taps_act_at_once(void)
{
    unsigned x, y;
    const xiaotai_live_screen_area_t *lines = &s_screen.lines_rect, *row = &s_screen.row_rect;
    const xiaotai_live_screen_area_t *box = &s_screen.overlay_rect;
    dial_second(&x, &y);
    quick_tap(x, y);
    quick_tap(lines->x + lines->width / 4U, lines->y + s_screen.line_height + s_screen.line_height / 2U);
    assert(wait_business(XIAOTAI_UI_CALL_DIALING) && atomic_load(&s_dials) == 2U && !strcmp(s_dialed, "device-1"));

    dial_second(&x, &y);
    quick_tap(x, y);
    quick_tap(s_screen.tabbar_rect.width - 20U, s_screen.tabbar_rect.y + s_screen.tabbar_rect.height / 2U);
    assert(s_screen.last_snapshot.call.state == XIAOTAI_UI_CALL_IDLE && s_screen.page == 3U);

    dial_second(&x, &y);
    quick_tap(x, y);
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-new");
    const uint64_t next = wait_business(XIAOTAI_UI_CALL_RINGING);
    run_ms(20U);
    /* 接听 of the new call reaches into the row where 挂断 was. */
    const unsigned ax = box->x + box->width / 4U, ay = row->y + 2U;
    assert(s_screen.shown.overlay && ay < (unsigned)box->y + box->height - 6U);
    quick_tap(ax, ay);
    const xiaotai_ui_call_t *call = &s_screen.last_snapshot.call;
    assert(call->generation == next && call->state > XIAOTAI_UI_CALL_RINGING && atomic_load(&s_dials) == 1U);
    puts("  [pass] other places and a new call act at once");
}

/* On the contacts page 拒接 reaches into the row below it, and on an upright panel over the third contact: either way
 * a contact comes out under the finger. */
static void double_tap_only_rejects(bool upright)
{
    boot(upright ? 368U : 320U, upright ? 448U : 240U, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, ANSWER_MS);
    set_contacts();
    open_tab(1U);
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-a");
    wait_state(XIAOTAI_UI_CALL_RINGING);
    const xiaotai_live_screen_area_t *box = &s_screen.overlay_rect, *row = &s_screen.row_rect;
    const unsigned x = row->x + 5U * row->width / 8U;
    const unsigned y = upright ? box->y + box->height / 2U + 6U : row->y + 2U;
    assert(x > (unsigned)box->x + box->width / 2U + 4U);
    assert(!upright || (y - s_screen.lines_rect.y) / s_screen.line_height == 3U);
    quick_tap(x, y);
    quick_tap(x, y);
    run_ms(200U);
    assert(atomic_load(&s_rejects) == 1U && atomic_load(&s_dials) == 0U);
    printf("  [pass] double tap on reject only rejects%s\n", upright ? ", upright panel" : "");
}

static void double_press_only_hangs_up(const char *name, uint16_t height, uint32_t declared_keys, unsigned end_ms,
                                       unsigned presses)
{
    boot(height == 64U ? 128U : 320U, height, declared_keys, ANSWER_MS);
    answer_with(XIAOTAI_LIVE_KEY_PRESSED, "room-a");
    atomic_store(&s_end_ms, end_ms);
    for (unsigned i = 0U; i < presses; ++i) quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(end_ms + 700U);
    assert(s_screen.last_snapshot.call.state == XIAOTAI_UI_CALL_IDLE && atomic_load(&s_hangups) == 0U);
    assert(atomic_load(&s_rejects) == 1U && !strcmp(s_reject_room, "room-a"));
    assert(!ai_started());
    /* Once the double press is over the key starts 小钛 again. */
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(500U);
    assert(ai_started());
    printf("  [pass] %s\n", name);
}

/* The same key press answers a call that rings right after the hang-up. */
static void new_call_is_answered_at_once(const char *name, uint32_t declared_keys)
{
    boot(320U, 240U, declared_keys, ANSWER_MS);
    answer_with(XIAOTAI_LIVE_KEY_PRESSED, "room-a");
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-b");
    const uint64_t next = wait_business(XIAOTAI_UI_CALL_RINGING);
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    assert(wait_state(XIAOTAI_UI_CALL_CONNECTING)->generation == next);
    assert(atomic_load(&s_hangups) == 0U && atomic_load(&s_rejects) == 1U && !strcmp(s_reject_room, "room-a"));
    printf("  [pass] %s\n", name);
}

/* A board with its own call key: in standby that key calls the first WeChat contact. */
static void call_key_only_hangs_up(void)
{
    boot(320U, 240U, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN | XIAOTAI_LIVE_KEY_CAP_CALL, ANSWER_MS);
    set_contacts();
    answer_with(XIAOTAI_LIVE_KEY_CALL_PRESSED, "room-a");
    quick_press(XIAOTAI_LIVE_KEY_CALL_PRESSED);
    quick_press(XIAOTAI_LIVE_KEY_CALL_PRESSED);
    run_ms(500U);
    assert(atomic_load(&s_hangups) == 0U && atomic_load(&s_wechat_dials) == 0U);
    assert(atomic_load(&s_rejects) == 1U && !strcmp(s_reject_room, "room-a"));
    quick_press(XIAOTAI_LIVE_KEY_CALL_PRESSED);
    settle();
    assert(atomic_load(&s_wechat_dials) == 1U);
    puts("  [pass] double press on the call key only hangs up");
}

/* Two clicks reject; the third one of a hasty hand is not a wake-up. */
static void triple_press_only_rejects(void)
{
    boot(320U, 240U, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN, ANSWER_MS);
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-a");
    wait_state(XIAOTAI_UI_CALL_RINGING);
    for (unsigned i = 0U; i < 3U; ++i) quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(600U);
    assert(atomic_load(&s_rejects) == 1U && !ai_started());
    puts("  [pass] triple press on the main key only rejects");
}

/* In a room the main key is the microphone: speaking right after a rejected call must not lose the first words. */
static void room_key_talks_after_reject(void)
{
    boot(320U, 240U, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN, ANSWER_MS);
    live_lock_acquire();
    live_view_set_room_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
    live_view_set_room_generation_locked(77U);
    live_publish_locked();
    live_lock_release();
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-a");
    wait_state(XIAOTAI_UI_CALL_RINGING);
    for (unsigned i = 0U; i < 2U; ++i) quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(100U);
    assert(atomic_load(&s_rejects) == 1U && s_screen.last_snapshot.call.state == XIAOTAI_UI_CALL_IDLE);
    assert(s_screen.last_snapshot.room.state == XIAOTAI_UI_SESSION_ACTIVE);
    s_acted = 0U;
    s_input.keys = XIAOTAI_LIVE_KEY_PRESSED;
    run_ms(600U);
    assert(s_acted == 1U);
    s_input.keys = XIAOTAI_LIVE_KEY_RELEASED;
    run_ms(50U);
    puts("  [pass] the room key talks right after a rejected call");
}

/* Without a cloud a talk with 小钛 starts at once; else it keeps connecting for a while. Returns its generation. */
static uint64_t talk_to_ai(uint32_t declared_keys, uint16_t height, bool connecting)
{
    boot(height == 64U ? 128U : 320U, height, declared_keys, ANSWER_MS);
    set_contacts();
    const xiaotai_live_screen_area_t *row = &s_screen.row_rect;
    if (connecting) atomic_store(&s_ai_ms, 2000U);
    else xiaotai_live_set_cloud(NULL, NULL);
    if (declared_keys == XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) quick_tap(row->x + 20U, row->y + row->height / 2U);
    else quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(400U);
    xiaotai_live_set_cloud(s_session, &s_cloud);
    const uint8_t state = connecting ? XIAOTAI_UI_SESSION_CONNECTING : XIAOTAI_UI_SESSION_ACTIVE;
    assert(s_screen.last_snapshot.ai.state == state && ai_started());
    return s_screen.last_snapshot.ai.generation;
}

/* 结束 takes the right half of the row: 微信语音 comes out under the finger. */
static void double_tap_only_ends_ai(unsigned taps, unsigned strip_ms)
{
    const xiaotai_live_screen_area_t *row = &s_screen.row_rect;
    talk_to_ai(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, 240U, false);
    const unsigned x = row->x + 7U * row->width / 8U, y = row->y + row->height / 2U;
    assert(!strcmp(s_screen.shown.buttons[1].label, "结束"));
    s_strip_ms = strip_ms;
    for (unsigned i = 0U; i < taps; ++i) quick_tap(x, y);
    s_strip_ms = 0U;
    run_ms(400U);
    assert(s_screen.last_snapshot.ai.state == XIAOTAI_UI_SESSION_IDLE && atomic_load(&s_wechat_dials) == 0U);
    assert(!strcmp(s_screen.shown.buttons[2].label, "微信语音"));
    quick_tap(x, y);
    settle();
    assert(atomic_load(&s_wechat_dials) == 1U);
    printf("  [pass] %u taps on 结束 only end the talk%s\n", taps, strip_ms ? ", slow panel" : "");
}

/* Two clicks end the talk, or one while it connects; the next one does not start another. */
static void hasty_press_only_ends_ai(const char *name, uint16_t height, uint32_t declared_keys, unsigned clicks)
{
    const uint64_t talk = talk_to_ai(declared_keys, height, clicks == 1U);
    for (unsigned i = 0U; i < clicks; ++i) quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    /* A single click counts only when no second one follows. */
    for (unsigned i = 0U; i < 50U && s_screen.last_snapshot.ai.state != XIAOTAI_UI_SESSION_IDLE; ++i) run_ms(1U);
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(600U);
    const xiaotai_ui_session_t *ai = &s_screen.last_snapshot.ai;
    assert(ai->state == XIAOTAI_UI_SESSION_IDLE && ai->generation == talk);
    /* Once the hasty presses are over the key starts 小钛 again. */
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(500U);
    assert(ai->generation > talk);
    printf("  [pass] %s\n", name);
}

/* Only the button or key that ended the talk waits. */
static void others_act_at_once_after_ai(void)
{
    const uint32_t main_key = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN;
    const xiaotai_live_screen_area_t *row = &s_screen.row_rect, *bar = &s_screen.tabbar_rect;
    const xiaotai_ui_snapshot_t *now = &s_screen.last_snapshot;
    /* 开始对话 after 结束, and 结束 again */
    const uint64_t talk = talk_to_ai(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, 240U, false);
    const unsigned x = row->x + 7U * row->width / 8U, y = row->y + row->height / 2U;
    quick_tap(x, y);
    assert(now->ai.state == XIAOTAI_UI_SESSION_IDLE);
    atomic_store(&s_ai_ms, 900U);
    quick_tap(row->x + 20U, y);
    assert(now->ai.generation > talk && now->ai.state != XIAOTAI_UI_SESSION_IDLE);
    quick_tap(x, y);
    assert(now->ai.state == XIAOTAI_UI_SESSION_IDLE);
    /* another page after 结束 */
    talk_to_ai(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, 240U, false);
    quick_tap(x, y);
    quick_tap(bar->width - 20U, bar->y + bar->height / 2U);
    assert(now->ai.state == XIAOTAI_UI_SESSION_IDLE && s_screen.page == 3U);
    /* 微信语音 or the call key after the main key */
    for (unsigned by_key = 0U; by_key < 2U; ++by_key) {
        talk_to_ai(main_key | XIAOTAI_LIVE_KEY_CAP_CALL, 240U, false);
        for (unsigned i = 0U; i < 2U; ++i) quick_press(XIAOTAI_LIVE_KEY_PRESSED);
        assert(now->ai.state == XIAOTAI_UI_SESSION_IDLE);
        if (by_key) quick_press(XIAOTAI_LIVE_KEY_CALL_PRESSED);
        else quick_tap(x, y);
        settle();
        assert(atomic_load(&s_wechat_dials) == 1U);
    }
    /* a call that rings right after 结束: 拒接 reaches into its place */
    talk_to_ai(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, 240U, false);
    quick_tap(x, y);
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-a");
    wait_business(XIAOTAI_UI_CALL_RINGING);
    run_ms(20U);
    quick_tap(row->x + 5U * row->width / 8U, row->y + 2U);
    settle();
    assert(atomic_load(&s_rejects) == 1U);
    /* and right after the main key: the first press answers */
    talk_to_ai(main_key, 240U, false);
    for (unsigned i = 0U; i < 2U; ++i) quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-b");
    const uint64_t next = wait_business(XIAOTAI_UI_CALL_RINGING);
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    assert(wait_state(XIAOTAI_UI_CALL_CONNECTING)->generation == next);
    puts("  [pass] everything else and a new call act at once after 结束");
}

enum { NO_KEY = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, THE_MAIN_KEY = NO_KEY | XIAOTAI_LIVE_KEY_CAP_MAIN };

static void once(void)
{
    hangs_up("touch only, panel button", 320U, 240U, NO_KEY, TOUCH_PANEL);
    hangs_up("touch only, call page button", 320U, 240U, NO_KEY, TOUCH_ROW);
    hangs_up("touch board, main key", 320U, 240U, THE_MAIN_KEY, MAIN_KEY);
    hangs_up("128x64 without touch, main key", 128U, 64U, THE_MAIN_KEY, MAIN_KEY);
    hangs_up("two round eyes, main key", 320U, 160U, THE_MAIN_KEY, MAIN_KEY);
    hangs_up("undeclared keys, main key", 320U, 240U, 0U, MAIN_KEY);
    next_call_survives("peer gives up, touch", NO_KEY, true);
    next_call_survives("peer gives up, key held", THE_MAIN_KEY, true);
    next_call_survives("answer timeout, touch", NO_KEY, false);
    next_call_survives("answer timeout, key held", THE_MAIN_KEY, false);
}

static void touched_twice(void)
{
    double_tap_only_hangs_up("double tap", 0U, 2U);
    double_tap_only_hangs_up("double tap, slow platform", 600U, 2U);
    double_tap_only_hangs_up("tapping on and on, slow platform", 600U, 12U);
    tap_as_the_page_changes();
    slow_panel_changes_late(false);
    double_tap_only_rejects(false);
    double_tap_only_rejects(true);
    other_taps_act_at_once();
}

static void pressed_twice(void)
{
    double_press_only_hangs_up("double press, touch board", 240U, THE_MAIN_KEY, 0U, 2U);
    double_press_only_hangs_up("double press, 128x64", 64U, THE_MAIN_KEY, 0U, 2U);
    double_press_only_hangs_up("double press, two round eyes", 160U, THE_MAIN_KEY, 0U, 2U);
    double_press_only_hangs_up("double press, undeclared keys", 240U, 0U, 0U, 2U);
    double_press_only_hangs_up("double press, slow platform", 240U, THE_MAIN_KEY, 600U, 2U);
    slow_panel_changes_late(true);
    busy_panel_frees_the_key();
    call_key_only_hangs_up();
    triple_press_only_rejects();
    room_key_talks_after_reject();
    new_call_is_answered_at_once("new call, main key", THE_MAIN_KEY);
    new_call_is_answered_at_once("new call, undeclared keys", 0U);
}

static void ai_ended_twice(void)
{
    double_tap_only_ends_ai(2U, 0U);
    double_tap_only_ends_ai(8U, 0U);
    double_tap_only_ends_ai(3U, 12U);
    hasty_press_only_ends_ai("triple press ends the talk, touch board", 240U, THE_MAIN_KEY, 2U);
    hasty_press_only_ends_ai("triple press ends the talk, 128x64", 64U, THE_MAIN_KEY, 2U);
    hasty_press_only_ends_ai("triple press ends the talk, two round eyes", 160U, THE_MAIN_KEY, 2U);
    hasty_press_only_ends_ai("second press while it connects, touch board", 240U, THE_MAIN_KEY, 1U);
    hasty_press_only_ends_ai("second press while it connects, undeclared keys", 240U, 0U, 1U);
    others_act_at_once_after_ai();
}

int main(int argc, char **argv)
{
    const char *part = argc > 1 ? argv[1] : "once";
    assert(xiaotai_signal_init(&s_settled) == XIAOTAI_OK);
    if (!strcmp(part, "once")) once();
    else if (!strcmp(part, "touch")) touched_twice();
    else if (!strcmp(part, "key")) pressed_twice();
    else if (!strcmp(part, "ai")) ai_ended_twice();
    else assert(!"which part");
    xiaotai_framework_reset();
    xiaotai_live_reset();
    xiaotai_live_ui_reset();
    printf("live_call_hangup %s: OK\n", part);
    return 0;
}
