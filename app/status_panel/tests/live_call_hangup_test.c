// SPDX-License-Identifier: MIT
/* From the finger to the business: an incoming call that was answered but does not talk yet must end when the user
 * hangs up, and a hasty double press on 挂断 or 结束 must do no more than that. The real live business (core/desk), framework
 * and live screen run together; only the cloud calls, the panel and the input samples are fakes. The cloud never
 * connects, so the call stays in setup. */
#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "live_internal.h"
#include "live_screen.h"
#include "live_state.h"
#include "xiaotai/framework.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/port/os.h"

static xiaotai_live_screen_t s_screen;
static uint16_t s_strip[128U * 8U];
static xiaotai_live_input_t s_input;
static atomic_uint s_hangups, s_rejects, s_dials, s_wechat_dials;
static atomic_uint s_end_ms; /* how long the platform takes to end a call */
static atomic_uint s_ai_ms;  /* and to let 小钛 in */
static unsigned s_strip_ms;  /* how long the panel takes for one strip */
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

static void click(void)
{
    s_input.keys = XIAOTAI_LIVE_KEY_PRESSED;
    tick();
    xiaotai_delay_ms(60U);
    s_input.keys = XIAOTAI_LIVE_KEY_RELEASED;
    tick();
}

#define ANSWER_MS 15000U /* as the product sets it */

static const xiaotai_live_cloud_ops_t s_cloud = {
    .call_info = call_info, .call_reject = call_reject, .call_hangup = call_hangup, .rtc_start = rtc_start,
    .call_request = call_request, .call_cancel = call_cancel, .ai_access = ai_access,
    .voip_call = voip_call, .voip_cancel = voip_cancel};
static xiaotai_cloud_service_session *const s_session = (xiaotai_cloud_service_session *)(uintptr_t)1U;

static void boot(uint32_t declared_keys, uint32_t answer_ms)
{
    static const xiaotai_priority_t priorities[] = {{"call", 10}, {"ai", 5}, {"room", 4}, {"view", 3}, {NULL, 0}};
    const xiaotai_framework_config_t framework = {.priorities = priorities};
    const xiaotai_live_display_t display = {.width = 128U, .height = 64U, .strip_rows = 8U, .present = present,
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
    assert(xiaotai_framework_start(&framework) == XIAOTAI_OK);
    assert(xiaotai_live_register(&config) == XIAOTAI_OK);
    assert(xiaotai_live_set_resident(true) == XIAOTAI_OK && xiaotai_live_set_online(true, 1U) == XIAOTAI_OK);
}

/* Rings, answers the way this board does, and leaves the call waiting for the cloud. */
static uint64_t ring_and_answer(const char *room)
{
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, room);
    const uint64_t generation = wait_state(XIAOTAI_UI_CALL_RINGING)->generation;
    click();
    const xiaotai_ui_call_t *call = wait_state(XIAOTAI_UI_CALL_CONNECTING);
    assert(call->generation == generation && call->ringing && call->incoming);
    assert(!call->cloud_connected);
    return generation;
}

static void hangs_up(const char *name, uint32_t declared_keys)
{
    boot(declared_keys, ANSWER_MS);
    const uint64_t generation = ring_and_answer("room-a");
    assert(!strcmp(s_screen.shown.lines[0].text, "CALL CONNECTING"));
    xiaotai_delay_ms(400U); /* past the double click */
    click();
    const xiaotai_ui_call_t *call = wait_state(XIAOTAI_UI_CALL_IDLE);
    assert(call->generation == generation && !call->ringing && call->end_reason == XIAOTAI_UI_LOCAL_HANGUP);
    assert(!s_screen.shown.call_visible);
    /* Locally a hangup, but the peer still has an unanswered invitation. */
    assert(atomic_load(&s_hangups) == 1U && atomic_load(&s_rejects) == 0U && !strcmp(s_hangup_room, "room-a"));

    /* The line is free again: the next call rings and is not touched by the hang-up. */
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-b");
    assert(wait_state(XIAOTAI_UI_CALL_RINGING)->generation > generation);
    assert(atomic_load(&s_hangups) == 1U && atomic_load(&s_rejects) == 0U);
    printf("  [pass] %s\n", name);
}

/* The call ends by itself while the user reaches for 挂断, and another one rings. */
static void next_call_survives(const char *name, uint32_t declared_keys, bool peer)
{
    boot(declared_keys, peer ? ANSWER_MS : 2000U);
    const uint64_t generation = ring_and_answer("room-a");
    s_input.keys = XIAOTAI_LIVE_KEY_PRESSED;
    tick();
    if (peer) signal_call(XIAOTAI_CLOUD_SERVICE_CALL_CANCEL, "room-a");
    assert(wait_business(XIAOTAI_UI_CALL_IDLE) == generation);
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-b");
    const uint64_t next = wait_business(XIAOTAI_UI_CALL_RINGING);
    /* The panel still shows the old call. */
    assert(next > generation);
    assert(s_screen.last_snapshot.call.generation == generation);
    s_input.keys = XIAOTAI_LIVE_KEY_RELEASED;
    for (unsigned i = 0U; i < 40U; ++i) { /* longer than a double-click window */
        tick();
        xiaotai_delay_ms(10U);
    }
    const xiaotai_ui_call_t *call = &s_screen.last_snapshot.call;
    assert(call->state == XIAOTAI_UI_CALL_RINGING && call->generation == next);
    /* The timeout ends only the answered call. A platform cancel needs no reply. */
    if (atomic_load(&s_rejects) || atomic_load(&s_hangups) != (peer ? 0U : 1U) ||
        (!peer && strcmp(s_hangup_room, "room-a"))) abort();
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

static void slow_panel_changes_late(void)
{
    boot(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN, ANSWER_MS);
    answer_with(XIAOTAI_LIVE_KEY_PRESSED, "room-a");
    s_strip_ms = 45U;
    for (unsigned i = 0U; i < 2U; ++i) quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    s_strip_ms = 0U;
    run_ms(500U);
    assert(s_screen.last_snapshot.call.state == XIAOTAI_UI_CALL_IDLE);
    assert(!atomic_load(&s_dials) && !ai_started());
    puts("  [pass] slow panel, main key");
}

/* A panel that stops answering must not take the key with it. */
static void busy_panel_frees_the_key(void)
{
    boot(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN, ANSWER_MS);
    answer_with(XIAOTAI_LIVE_KEY_PRESSED, "room-a");
    s_panel_busy = true;
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(2800U);
    assert(s_screen.shown.call_visible && !ai_started());
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(500U);
    assert(ai_started());
    puts("  [pass] busy panel frees the key");
}

static void double_press_only_hangs_up(const char *name, uint32_t declared_keys, unsigned end_ms,
                                       unsigned presses)
{
    boot(declared_keys, ANSWER_MS);
    answer_with(XIAOTAI_LIVE_KEY_PRESSED, "room-a");
    atomic_store(&s_end_ms, end_ms);
    for (unsigned i = 0U; i < presses; ++i) quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(end_ms + 700U);
    assert(s_screen.last_snapshot.call.state == XIAOTAI_UI_CALL_IDLE && atomic_load(&s_hangups) == 1U);
    assert(atomic_load(&s_rejects) == 0U && !strcmp(s_hangup_room, "room-a"));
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
    boot(declared_keys, ANSWER_MS);
    answer_with(XIAOTAI_LIVE_KEY_PRESSED, "room-a");
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-b");
    const uint64_t next = wait_business(XIAOTAI_UI_CALL_RINGING);
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    assert(wait_state(XIAOTAI_UI_CALL_CONNECTING)->generation == next);
    assert(atomic_load(&s_hangups) == 1U && atomic_load(&s_rejects) == 0U && !strcmp(s_hangup_room, "room-a"));
    printf("  [pass] %s\n", name);
}

/* A board with its own call key: in standby that key calls the first WeChat contact. */
static void call_key_only_hangs_up(void)
{
    boot(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN | XIAOTAI_LIVE_KEY_CAP_CALL, ANSWER_MS);
    set_contacts();
    answer_with(XIAOTAI_LIVE_KEY_CALL_PRESSED, "room-a");
    quick_press(XIAOTAI_LIVE_KEY_CALL_PRESSED);
    quick_press(XIAOTAI_LIVE_KEY_CALL_PRESSED);
    run_ms(500U);
    assert(atomic_load(&s_hangups) == 1U && atomic_load(&s_wechat_dials) == 0U);
    assert(atomic_load(&s_rejects) == 0U && !strcmp(s_hangup_room, "room-a"));
    quick_press(XIAOTAI_LIVE_KEY_CALL_PRESSED);
    settle();
    assert(atomic_load(&s_wechat_dials) == 1U);
    puts("  [pass] double press on the call key only hangs up");
}

/* Two clicks reject; the third one of a hasty hand is not a wake-up. */
static void triple_press_only_rejects(void)
{
    boot(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN, ANSWER_MS);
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
    boot(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN, ANSWER_MS);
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
static uint64_t talk_to_ai(uint32_t declared_keys, bool connecting)
{
    boot(declared_keys, ANSWER_MS);
    set_contacts();
    if (connecting) atomic_store(&s_ai_ms, 2000U);
    else xiaotai_live_set_cloud(NULL, NULL);
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(400U);
    xiaotai_live_set_cloud(s_session, &s_cloud);
    const uint8_t state = connecting ? XIAOTAI_UI_SESSION_CONNECTING : XIAOTAI_UI_SESSION_ACTIVE;
    assert(s_screen.last_snapshot.ai.state == state && ai_started());
    return s_screen.last_snapshot.ai.generation;
}

static void hold_to_end_ai(void)
{
    s_input.keys = XIAOTAI_LIVE_KEY_PRESSED;
    run_ms(750U);
    s_input.keys = XIAOTAI_LIVE_KEY_RELEASED;
    run_ms(70U);
}

static void hasty_press_only_ends_ai(const char *name, uint32_t declared_keys, bool connecting)
{
    const uint64_t talk = talk_to_ai(declared_keys, connecting);
    if (connecting) quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    else hold_to_end_ai();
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

/* Only the key that ended the talk waits. */
static void others_act_at_once_after_ai(void)
{
    const uint32_t main_key = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN;
    const xiaotai_ui_snapshot_t *now = &s_screen.last_snapshot;
    talk_to_ai(main_key | XIAOTAI_LIVE_KEY_CAP_CALL, false);
    hold_to_end_ai();
    assert(now->ai.state == XIAOTAI_UI_SESSION_IDLE);
    quick_press(XIAOTAI_LIVE_KEY_CALL_PRESSED);
    settle();
    assert(atomic_load(&s_wechat_dials) == 1U);
    /* and right after the main key: the first press answers */
    talk_to_ai(main_key, false);
    hold_to_end_ai();
    signal_call(XIAOTAI_CLOUD_SERVICE_CALL_INCOMING, "room-b");
    const uint64_t next = wait_business(XIAOTAI_UI_CALL_RINGING);
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    assert(wait_state(XIAOTAI_UI_CALL_CONNECTING)->generation == next);
    puts("  [pass] everything else and a new call act at once after 结束");
}

enum { THE_MAIN_KEY = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN };

static void once(void)
{
    hangs_up("128x64, main key", THE_MAIN_KEY);
    hangs_up("undeclared keys, main key", 0U);
    next_call_survives("peer gives up, key held", THE_MAIN_KEY, true);
    next_call_survives("answer timeout, key held", THE_MAIN_KEY, false);
}

static void pressed_twice(void)
{
    double_press_only_hangs_up("double press, 128x64", THE_MAIN_KEY, 0U, 2U);
    double_press_only_hangs_up("double press, undeclared keys", 0U, 0U, 2U);
    double_press_only_hangs_up("double press, slow platform", THE_MAIN_KEY, 600U, 2U);
    slow_panel_changes_late();
    busy_panel_frees_the_key();
    call_key_only_hangs_up();
    triple_press_only_rejects();
    room_key_talks_after_reject();
    new_call_is_answered_at_once("new call, main key", THE_MAIN_KEY);
    new_call_is_answered_at_once("new call, undeclared keys", 0U);
}

static void empty_book_keeps_ai_active(void)
{
    const uint64_t talk = talk_to_ai(THE_MAIN_KEY, false);
    const xiaotai_cloud_service_contact_stats empty = {0};
    assert(!xiaotai_live_set_book(NULL, 0, &empty));
    tick();
    assert(!s_screen.last_snapshot.wechat_count && !s_screen.last_snapshot.device_count);
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    quick_press(XIAOTAI_LIVE_KEY_PRESSED);
    run_ms(400U);
    assert(s_screen.last_snapshot.ai.state == XIAOTAI_UI_SESSION_ACTIVE);
    assert(s_screen.last_snapshot.ai.generation == talk);
    assert(!atomic_load(&s_dials) && !atomic_load(&s_wechat_dials));
}

static void ai_ended_twice(void)
{
    empty_book_keeps_ai_active();
    hasty_press_only_ends_ai("press after long exit, 128x64", THE_MAIN_KEY, false);
    hasty_press_only_ends_ai("second press while it connects, main key", THE_MAIN_KEY, true);
    hasty_press_only_ends_ai("second press while it connects, undeclared keys", 0U, true);
    others_act_at_once_after_ai();
}

int main(int argc, char **argv)
{
    const char *part = argc > 1 ? argv[1] : "once";
    assert(xiaotai_signal_init(&s_settled) == XIAOTAI_OK);
    if (!strcmp(part, "once")) once();
    else if (!strcmp(part, "key")) pressed_twice();
    else if (!strcmp(part, "ai")) ai_ended_twice();
    else assert(!"which part");
    xiaotai_framework_reset();
    xiaotai_live_reset();
    xiaotai_live_ui_reset();
    printf("live_call_hangup %s: OK\n", part);
    return 0;
}
