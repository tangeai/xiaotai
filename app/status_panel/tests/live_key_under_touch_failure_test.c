// SPDX-License-Identifier: MIT
/* Keys while the touch panel keeps failing, along the whole read path: the
 * real button adapter (three keys), hal/src/live_display.c and live_screen.c.
 * Pin levels, the panel and the UI contract are simulated; "the microphone" is
 * the ROOM_TALK / ROOM_LISTEN action the screen posts, no audio is captured.
 *
 * STANDALONE_TOUCH=0  the panel is read through display->read_touch
 * STANDALONE_TOUCH=1  the panel is xiaotai_hal_touch(0)
 *
 * Every order runs even after a failed one. An argument picks one by number. */
#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "live_screen.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/hal.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_contract.h"

void xiaotai_hal_live_test_stop(void);
void xiaotai_button_gpio_test_set_query(xiaotai_chip_query_t fn);

/* ---- board: a 480x320 touch panel and three active-low keys ---- */
enum { MAIN, VOL_UP, VOL_DOWN, KEYS };
static atomic_int s_touch_err = XIAOTAI_OK, s_finger, s_x, s_y, s_reads;
static bool s_held[KEYS], s_busy_once;
static const xiaotai_input_t *s_keys[KEYS];

/* The chip's GPIO capability: a pin handle is its entry in s_held. */
static xiaotai_err_t open_pin(uint32_t pin, uint32_t direction, uint32_t initial, uint32_t timeout_ms, xiaotai_gpio_t **out)
{
    (void)timeout_ms;
    assert(pin < KEYS && direction == XIAOTAI_GPIO_INPUT_PULL_UP && !initial);
    *out = (xiaotai_gpio_t *)&s_held[pin];
    return XIAOTAI_OK;
}
static xiaotai_err_t read_pin(xiaotai_gpio_t *pin, uint32_t *level, uint32_t timeout_ms)
{
    (void)timeout_ms;
    *level = !*(const bool *)pin;
    return XIAOTAI_OK;
}
static xiaotai_err_t close_pin(xiaotai_gpio_t *pin) { (void)pin; return XIAOTAI_OK; }
static const xiaotai_chip_cap_t *chip(uint32_t id)
{
    static const xiaotai_gpio_ops_t ops = {.open = open_pin, .read = read_pin, .close = close_pin};
    static const xiaotai_chip_cap_t cap = {.struct_size = sizeof cap, .id = XIAOTAI_CHIP_GPIO, .major = 1, .minor = 1,
                                           .features = XIAOTAI_GPIO_PULL, .ops_size = sizeof ops, .ops = &ops};
    return id == XIAOTAI_CHIP_GPIO ? &cap : NULL;
}

static xiaotai_err_t open_display(void *self, xiaotai_display_handles_t *out) { (void)self; (void)out; return XIAOTAI_OK; }
static xiaotai_err_t present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    (void)self; (void)pixels;
    if (!s_busy_once || !area->y) return XIAOTAI_OK;
    s_busy_once = false;
    return XIAOTAI_ERR_BUSY;
}
static xiaotai_err_t read_touch(void *self, xiaotai_touch_point_t *points, size_t capacity, size_t *count)
{
    (void)self;
    assert(capacity);
    const int err = s_touch_err;
    *count = 0;
    if (err == XIAOTAI_OK && s_finger) points[(*count)++] = (xiaotai_touch_point_t){.x = (uint16_t)s_x, .y = (uint16_t)s_y};
    ++s_reads;
    return err;
}
static const xiaotai_display_t s_display = {
    .desc = {.width = 480, .height = 320, .pixel = XIAOTAI_PIXEL_RGB565, .touch = !STANDALONE_TOUCH,
             .render = XIAOTAI_RENDER_PARTIAL, .buffer_align = 4, .transfer_pixels = 19200},
    .open = open_display, .present = present, .read_touch = STANDALONE_TOUCH ? NULL : read_touch};
static xiaotai_err_t init(void *ctx)
{
    (void)ctx;
    static const char *const roles[KEYS] = {"main", "vol_up", "vol_down"};
    xiaotai_button_gpio_test_set_query(chip);
    for (int i = 0; i < KEYS; ++i) {
        const xiaotai_button_gpio_config_t config = {.pin = i, .active_low = true, .pullup = true, .role = roles[i]};
        assert(xiaotai_button_gpio_create(&config, &s_keys[i]) == XIAOTAI_OK);
    }
    return XIAOTAI_OK;
}
static const xiaotai_display_t *display(void *ctx, size_t i) { (void)ctx; return i ? NULL : &s_display; }
static const xiaotai_input_t *input(void *ctx, size_t i) { (void)ctx; return i < KEYS ? s_keys[i] : NULL; }
#if STANDALONE_TOUCH
static xiaotai_err_t open_touch(void *self) { (void)self; return XIAOTAI_OK; }
static const xiaotai_touch_t s_touch = {.desc = {.width = 480, .height = 320, .max_points = 1}, .open = open_touch, .read = read_touch};
static const xiaotai_touch_t *touch(void *ctx, size_t i) { (void)ctx; return i ? NULL : &s_touch; }
#endif
static const xiaotai_board_ops_t s_board = {.init = init, .display = display, .input = input,
#if STANDALONE_TOUCH
                                            .touch = touch,
#endif
};
const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }

/* ---- UI contract: one contact, posted actions are counted ---- */
static xiaotai_ui_snapshot_t s_snap;
static unsigned s_posts[32], s_volume; /* s_volume: the last one asked for */
bool xiaotai_framework_active(void) { return false; }
xiaotai_err_t xiaotai_timer_start(uint32_t ms, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id) { (void)ms; (void)fn; (void)ctx; *id = 1; return XIAOTAI_OK; }
void xiaotai_timer_cancel(uint32_t id) { (void)id; }
xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    *out = s_snap;
    out->version = XIAOTAI_UI_CONTRACT_VERSION;
    out->size = sizeof *out;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_contact(uint64_t g, uint16_t i, xiaotai_ui_contact_t *out) { (void)g; *out = (xiaotai_ui_contact_t){.name = "A"}; return i ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_OK; }
xiaotai_err_t xiaotai_ui_find_device(uint64_t g, const xiaotai_ui_device_id_t *id, uint16_t *i) { (void)g; (void)id; (void)i; return XIAOTAI_ERR_NOT_FOUND; }
xiaotai_err_t xiaotai_ui_wechat_view(uint64_t r, xiaotai_ui_wechat_view_t *out) { (void)r; *out = (xiaotai_ui_wechat_view_t){0}; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_ui_video_view(uint64_t r, xiaotai_ui_video_view_t *out) { (void)r; *out = (xiaotai_ui_video_view_t){0}; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_ui_room_member(uint64_t r, uint16_t i, xiaotai_ui_room_member_t *out) { (void)r; (void)i; (void)out; return XIAOTAI_ERR_NOT_FOUND; }
xiaotai_err_t xiaotai_ui_room_password_local(uint64_t g, xiaotai_ui_room_password_t *out) { (void)g; (void)out; return XIAOTAI_ERR_NOT_FOUND; }
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request) {
    assert(request->action < 32);
    ++s_posts[request->action];
    if (request->action == XIAOTAI_UI_SET_OUTPUT) s_volume = request->value;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *request) { (void)request; return XIAOTAI_ERR_NOT_ALLOWED; }

/* ---- what poll() hands to the screen, recorded on the way ---- */
#define PRESS(key) (XIAOTAI_LIVE_KEY_PRESSED << (2 * (key)))
#define RELEASE(key) (XIAOTAI_LIVE_KEY_RELEASED << (2 * (key)))
_Static_assert(PRESS(VOL_UP) == XIAOTAI_LIVE_KEY_VOL_UP_PRESSED && RELEASE(VOL_UP) == XIAOTAI_LIVE_KEY_VOL_UP_RELEASED &&
               PRESS(VOL_DOWN) == XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED && RELEASE(VOL_DOWN) == XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, "key bits");
static xiaotai_err_t (*s_poll)(xiaotai_live_input_t *out);
static xiaotai_live_input_t s_key_sample; /* the last one with a key edge */
static unsigned s_key_samples, s_plain_samples, s_errors;
static bool s_out_kept = true;
static xiaotai_err_t record(xiaotai_live_input_t *out)
{
    const xiaotai_live_input_t before = *out;
    const xiaotai_err_t err = s_poll(out);
    if (err != XIAOTAI_OK) {
        ++s_errors;
        s_out_kept = s_out_kept && !memcmp(out, &before, sizeof before);
    } else if (out->keys) {
        ++s_key_samples;
        s_key_sample = *out;
    } else {
        ++s_plain_samples;
    }
    return err;
}

static xiaotai_live_screen_t s_screen;
static unsigned s_failed;
static const char *s_order;
static void check(bool ok, const char *what)
{
    if (ok) return;
    ++s_failed;
    printf("  FAILED %s: %s\n", s_order, what);
}
static void steps(int n) { while (n--) { (void)xiaotai_live_ui_step(&s_screen, NULL, NULL); xiaotai_delay_ms(5); } }
static void panel(xiaotai_err_t err, bool finger, int x, int y) /* returns once the screen has seen it */
{
    s_x = x; s_y = y; s_finger = finger; s_touch_err = err;
    for (const int from = s_reads; s_reads < from + 3;) xiaotai_delay_ms(2);
    steps(2);
}
static void forget_samples(void) { s_key_samples = s_plain_samples = s_errors = 0; s_key_sample = (xiaotai_live_input_t){0}; }
static void forget(void) { memset(s_posts, 0, sizeof s_posts); forget_samples(); }
/* Moves the keys and lets the driver debounce them (50 ms). */
static void keys(unsigned mask, bool held)
{
    for (int i = 0; i < KEYS; ++i) if (mask & (1U << i)) s_held[i] = held;
    steps(16);
}
/* The gestures count on while the panel fails: holding to talk takes 250 ms, a
 * click waits 320 ms for a second one, a volume key acts when it is let go. */
static void hold(void) { steps(80); }
/* Actions posted since the last call: dials, AI starts, talk, listen, volume
 * changes (to that value, 0: none), others. */
static void posted_volume(const char *what, unsigned dial, unsigned ai, unsigned talk, unsigned listen, unsigned volume)
{
    unsigned all = 0;
    for (unsigned i = 0; i < 32; ++i) all += s_posts[i];
    const unsigned d = s_posts[XIAOTAI_UI_WECHAT_VIDEO_DIAL], a = s_posts[XIAOTAI_UI_AI_START];
    const unsigned t = s_posts[XIAOTAI_UI_ROOM_TALK], l = s_posts[XIAOTAI_UI_ROOM_LISTEN], v = s_posts[XIAOTAI_UI_SET_OUTPUT];
    printf("  %s: dial %u, AI %u, talk %u, listen %u, volume %u to %u, others %u\n", what, d, a, t, l, v, v ? s_volume : 0,
           all - d - a - t - l - v);
    check(d == dial && a == ai && t == talk && l == listen && v == (volume != 0) && (!v || s_volume == volume) &&
          all == d + a + t + l + v, what);
    memset(s_posts, 0, sizeof s_posts);
}
static void posted(const char *what, unsigned dial, unsigned ai, unsigned talk, unsigned listen)
{
    posted_volume(what, dial, ai, talk, listen, 0);
}
/* Exactly one sample carried these edges, all at once, while the panel failed.
 * (That the error next to them is reported first: hal/tests/live_key_touch_error_test.c) */
static void edges_under_failure(const char *what, uint32_t bits, bool down)
{
    printf("  %s: %u key sample(s), keys 0x%x, down %d, at %u,%u\n", what, s_key_samples, (unsigned)s_key_sample.keys,
           s_key_sample.down, s_key_sample.x, s_key_sample.y);
    check(s_key_samples == 1 && s_key_sample.keys == bits, what);
    check(s_key_sample.down == down && s_key_sample.x >= 480 && s_key_sample.y >= 320, "touch state next to the key");
    check(s_errors && !s_plain_samples, "without a key edge the touch error is still returned");
    forget_samples();
}

static int s_cx, s_cy; /* the contact's video call button */
static void contact(bool finger) { panel(XIAOTAI_OK, finger, s_cx, s_cy); }
static void fail(void) { panel(XIAOTAI_ERR_TIMEOUT, s_finger, s_cx, s_cy); forget_samples(); }
static void home(void)
{
    for (int i = 0; i < KEYS; ++i) s_held[i] = false;
    contact(false);
    s_snap.room.state = 0;
    s_snap.actions = UINT64_C(1) << XIAOTAI_UI_WECHAT_VIDEO_DIAL;
    s_snap.call.end_reason = 0;
    ++s_snap.call.generation;
    ++s_snap.revision;
    steps(30);
    assert(s_screen.drawn && !s_screen.in_progress && !s_screen.dirty);
    forget();
}
static void room(void)
{
    s_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    s_snap.actions = 0;
    ++s_snap.room.generation;
    ++s_snap.revision;
    steps(30);
    forget();
}
/* A finger lands on the contact while the home page is half painted: the
 * screen keeps the call back until the page is complete. Then the panel fails. */
static void land_then_fail(void)
{
    ++s_snap.revision;
    ++s_snap.call.generation;
    s_snap.call.end_reason = XIAOTAI_UI_CLOUD_FAILED; /* the status line changes */
    s_busy_once = true;
    (void)xiaotai_live_ui_step(&s_screen, NULL, NULL);
    assert(s_screen.in_progress);
    s_x = s_cx; s_y = s_cy; s_finger = 1;
    for (const int from = s_reads; s_reads < from + 3;) xiaotai_delay_ms(2);
    (void)xiaotai_live_ui_step(&s_screen, NULL, NULL);
    assert(!s_screen.in_progress && s_screen.held_dial);
    /* No step() until the error is there, or the call would go out normally. */
    s_touch_err = XIAOTAI_ERR_TIMEOUT;
    for (const int from = s_reads; s_reads < from + 3;) xiaotai_delay_ms(2);
    forget_samples();
}

/* ---- the orders ---- */
static void released(void)
{
    room();
    keys(1U << MAIN, true);
    hold();
    posted("talk key held, panel fine", 0, 0, 1, 0);
    fail();
    keys(1U << MAIN, false);
    edges_under_failure("release", RELEASE(MAIN), false);
    posted("talk key let go, panel still failing", 0, 0, 0, 1);
    contact(false);
    posted("panel back", 0, 0, 0, 0);
}
static void pressed(void)
{
    home();
    land_then_fail();
    s_finger = 0; /* lifted while nobody can see it */
    keys(1U << MAIN, true);
    edges_under_failure("press", PRESS(MAIN), true);
    keys(1U << MAIN, false);
    edges_under_failure("release", RELEASE(MAIN), true);
    hold();
    posted("a click, panel failing, finger long gone", 0, 1, 0, 0);
    contact(false);
    posted("panel back", 0, 0, 0, 0);
}
static void pressed_and_released(void)
{
    room();
    fail();
    keys(1U << MAIN, true);
    edges_under_failure("press", PRESS(MAIN), false);
    hold();
    posted("key held", 0, 0, 1, 0);
    forget_samples();
    keys(1U << MAIN, false);
    edges_under_failure("release", RELEASE(MAIN), false);
    posted("key up, panel still failing", 0, 0, 0, 1);
    contact(false);
    posted("panel back", 0, 0, 0, 0);
}
static void pressed_then_recovered(void)
{
    room();
    fail();
    keys(1U << MAIN, true);
    edges_under_failure("press", PRESS(MAIN), false);
    contact(false);
    hold();
    posted("panel back, key still held", 0, 0, 1, 0);
    keys(1U << MAIN, false);
    posted("key up, panel fine", 0, 0, 0, 1);
}
static void finger_stays_key(void)
{
    home();
    contact(true);
    posted("finger down", 1, 0, 0, 0);
    fail();
    keys(1U << MAIN, true);
    edges_under_failure("press", PRESS(MAIN), true);
    keys(1U << MAIN, false);
    edges_under_failure("release", RELEASE(MAIN), true);
    hold();
    posted("a click, panel failing", 0, 1, 0, 0);
    contact(true);
    posted("panel back under the same finger", 0, 0, 0, 0);
    contact(false);
    contact(true);
    posted("a new press", 1, 0, 0, 0);
}
static void finger_stays_no_key(void)
{
    home();
    contact(true);
    posted("finger down", 1, 0, 0, 0);
    fail();
    steps(20);
    check(s_errors == 20 && !s_plain_samples && !s_key_samples, "without a key every poll returns the touch error");
    contact(true);
    posted("panel back under the same finger", 0, 0, 0, 0);
}
static void waiting_call_key(void)
{
    home();
    land_then_fail();
    keys(1U << MAIN, true);
    edges_under_failure("press", PRESS(MAIN), true);
    keys(1U << MAIN, false);
    edges_under_failure("release", RELEASE(MAIN), true);
    hold();
    posted("a click, finger still on the contact", 0, 1, 0, 0);
    contact(true);
    posted("panel back under the same finger", 0, 0, 0, 0);
    contact(false);
    contact(true);
    posted("a new press", 1, 0, 0, 0);
}
static void waiting_call_no_key(void)
{
    home();
    land_then_fail();
    steps(20);
    posted("panel failing", 0, 0, 0, 0);
    contact(true);
    posted("panel back under the same finger", 1, 0, 0, 0);
}
static void volume(void)
{
    home();
    contact(true);
    posted("finger down", 1, 0, 0, 0);
    fail();
    for (int key = VOL_UP; key <= VOL_DOWN; ++key) {
        keys(1U << key, true);
        edges_under_failure(key == VOL_UP ? "volume up press" : "volume down press", PRESS(key), true);
        posted("volume key down, panel failing", 0, 0, 0, 0);
        keys(1U << key, false);
        edges_under_failure(key == VOL_UP ? "volume up release" : "volume down release", RELEASE(key), true);
        posted_volume("volume key up, panel failing", 0, 0, 0, 0, key == VOL_UP ? 60 : 40);
    }
    contact(true);
    posted("panel back under the same finger", 0, 0, 0, 0);
    check(!s_key_samples, "no volume edge arrives twice");
}
static void two_keys(void)
{
    room();
    fail();
    keys(1U << MAIN | 1U << VOL_UP, true);
    edges_under_failure("main and volume up press", PRESS(MAIN) | PRESS(VOL_UP), false);
    hold();
    posted("both held", 0, 0, 1, 0);
    forget_samples();
    keys(1U << MAIN | 1U << VOL_UP, false);
    edges_under_failure("main and volume up release", RELEASE(MAIN) | RELEASE(VOL_UP), false);
    posted_volume("both up", 0, 0, 0, 1, 60);
    contact(false);
    posted("panel back", 0, 0, 0, 0);
    check(!s_key_samples, "no edge arrives twice");
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*run)(void); } orders[] = {
        {"released under failure", released},
        {"pressed under failure", pressed},
        {"pressed and released under failure", pressed_and_released},
        {"pressed under failure, released after", pressed_then_recovered},
        {"finger stays, key moves", finger_stays_key},
        {"finger stays, no key", finger_stays_no_key},
        {"call waits for the page, key moves", waiting_call_key},
        {"call waits for the page, no key", waiting_call_no_key},
        {"volume keys", volume},
        {"two keys at once", two_keys},
    };
    const int only = argc > 1 ? atoi(argv[1]) : 0;
    static uint16_t strip[480 * 24];
    uint32_t needs;
    xiaotai_live_display_t out;
    setvbuf(stdout, NULL, _IONBF, 0);
    s_snap = (xiaotai_ui_snapshot_t){.revision = 1, .online = 1, .resident = 1, .volume_percent = 50,
                                     .contacts_generation = 7, .device_count = 1};
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    s_poll = out.poll;
    out.poll = record;
    assert(xiaotai_live_ui_install(&out) == XIAOTAI_OK && xiaotai_live_ui_bind_screen(&s_screen, strip) == XIAOTAI_OK);
    while (!s_screen.drawn) steps(1);
    s_cx = 240;
    s_cy = s_screen.row_rect.y + s_screen.row_rect.height / 2;

    unsigned bad = 0;
    for (int i = 0; i < (int)(sizeof orders / sizeof orders[0]); ++i) {
        if (only && only != i + 1) continue;
        s_order = orders[i].name;
        s_failed = 0;
        printf("%d %s\n", i + 1, s_order);
        orders[i].run();
        check(s_out_kept, "an error leaves *out alone");
        printf("%d %s: %s\n", i + 1, s_order, s_failed ? "FAIL" : "PASS");
        bad += s_failed != 0;
        home();
    }
    xiaotai_hal_live_test_stop();
    printf("live_key_under_touch_failure (%s): %s\n", STANDALONE_TOUCH ? "standalone touch" : "display touch", bad ? "FAIL" : "PASS");
    return bad != 0;
}
