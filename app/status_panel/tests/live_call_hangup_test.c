// SPDX-License-Identifier: MIT
/* From the finger to the business: an incoming call that was answered but does not talk yet must end when the user
 * hangs up. The real live business (core/desk), framework and live screen run together; only the cloud calls, the
 * panel and the input samples are fakes. The cloud never connects, so the call stays in setup. */
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "live_internal.h"
#include "live_screen.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/os.h"

static xiaotai_live_screen_t s_screen;
static uint16_t s_strip[320U * 8U];
static xiaotai_live_input_t s_input;
static atomic_uint s_hangups, s_rejects;
static char s_hangup_room[64];
static xiaotai_signal_t s_settled;

static xiaotai_err_t present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;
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
    (void)room;
    atomic_fetch_add(&s_rejects, 1U);
    return XIAOTAI_OK;
}

static xiaotai_err_t call_hangup(xiaotai_cloud_service_session *s, const char *room)
{
    (void)s;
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

static void boot(uint16_t width, uint16_t height, uint32_t declared_keys, uint32_t answer_ms)
{
    static const xiaotai_live_cloud_ops_t cloud = {
        .call_info = call_info, .call_reject = call_reject, .call_hangup = call_hangup, .rtc_start = rtc_start};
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
    s_input = (xiaotai_live_input_t){0};
    xiaotai_live_set_cloud((xiaotai_cloud_service_session *)(uintptr_t)1U, &cloud);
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
    assert(atomic_load(&s_hangups) == 1U && atomic_load(&s_rejects) == 0U && !strcmp(s_hangup_room, "room-a"));

    /* The line is free again: the next call rings and is not touched by the hang-up. */
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-b");
    assert(wait_state(XIAOTAI_UI_CALL_RINGING)->generation > generation);
    assert(atomic_load(&s_hangups) == 1U);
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

int main(void)
{
    const uint32_t no_key = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, main_key = no_key | XIAOTAI_LIVE_KEY_CAP_MAIN;
    assert(xiaotai_signal_init(&s_settled) == XIAOTAI_OK);
    hangs_up("touch only, panel button", 320U, 240U, no_key, TOUCH_PANEL);
    hangs_up("touch only, call page button", 320U, 240U, no_key, TOUCH_ROW);
    hangs_up("touch board, main key", 320U, 240U, main_key, MAIN_KEY);
    hangs_up("128x64 without touch, main key", 128U, 64U, main_key, MAIN_KEY);
    hangs_up("two round eyes, main key", 320U, 160U, main_key, MAIN_KEY);
    hangs_up("undeclared keys, main key", 320U, 240U, 0U, MAIN_KEY);
    next_call_survives("peer gives up, touch", no_key, true);
    next_call_survives("peer gives up, key held", main_key, true);
    next_call_survives("answer timeout, touch", no_key, false);
    next_call_survives("answer timeout, key held", main_key, false);
    xiaotai_framework_reset();
    xiaotai_live_reset();
    xiaotai_live_ui_reset();
    puts("live_call_hangup: OK");
    return 0;
}
