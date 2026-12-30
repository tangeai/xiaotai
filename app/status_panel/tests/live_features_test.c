// SPDX-License-Identifier: MIT
#include "live_screen.h"
#include <assert.h>
#include <string.h>

static xiaotai_ui_snapshot_t snap;
static unsigned posts;
static uint8_t last;
static uint32_t keys;

xiaotai_err_t xiaotai_ui_contact(uint64_t generation, uint16_t index, xiaotai_ui_contact_t *out)
{
    (void)generation;
    (void)index;
    (void)out;
    assert(0);
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t fixture_snapshot(xiaotai_ui_snapshot_t *out)
{
    *out = snap;
    return XIAOTAI_OK;
}

xiaotai_err_t fixture_post(const xiaotai_ui_request_t *req)
{
    ++posts;
    last = req->action;
    return XIAOTAI_OK;
}

static xiaotai_err_t present(const xiaotai_live_screen_area_t *area, const uint16_t *pixels, void *ctx)
{
    (void)ctx;
    assert(area && pixels);
    return XIAOTAI_OK;
}

static xiaotai_err_t poll_input(xiaotai_live_input_t *out)
{
    *out = (xiaotai_live_input_t){.keys = keys};
    return XIAOTAI_OK;
}

int main(void)
{
    static uint16_t strip[128];
    xiaotai_live_screen_t screen;
    assert(!xiaotai_live_screen_init(&screen, &(xiaotai_live_screen_config_t){
        .width = 128, .height = 64, .strip = strip, .strip_rows = 1, .present = present}));
    snap.binding.state = XIAOTAI_UI_BOUND;
    snap.resident = true;
    snap.call.ringing = true;
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    snap.call.generation = 12;
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, NULL));
    assert(screen.shown.call_visible == XIAOTAI_FEATURE_CALL);
    (void)xiaotai_live_screen_key(&screen);
    assert(posts == (XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_AI_TALK));
    if (posts) assert(last == (XIAOTAI_FEATURE_CALL ? XIAOTAI_UI_ANSWER : XIAOTAI_UI_AI_START));
    snap.call.video = true;
    assert(!xiaotai_live_screen_draw(&screen, NULL));
    assert(screen.shown.call_visible == XIAOTAI_FEATURE_VIDEO_CALL);
    snap.call.video = false;
    snap.call_is_wechat = true;
    assert(!xiaotai_live_screen_draw(&screen, NULL));
    assert(screen.shown.call_visible == XIAOTAI_FEATURE_WECHAT);
    snap.call = (xiaotai_ui_call_t){0};
    snap.call_is_wechat = false;
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.ai_phase = XIAOTAI_UI_AI_SPEAKING;
    snap.actions = UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT;
    assert(!xiaotai_live_screen_draw(&screen, NULL));
    assert(screen.shown.ai_visible == XIAOTAI_FEATURE_AI_TALK);
    posts = 0;
    (void)xiaotai_live_screen_key(&screen);
    assert(posts == XIAOTAI_FEATURE_AI_TALK && (!posts || last == XIAOTAI_UI_AI_INTERRUPT));
    /* A stale speaking phase cannot turn cancellation into an interrupt. */
    snap.ai.state = XIAOTAI_UI_SESSION_CONNECTING;
    posts = 0;
    (void)xiaotai_live_screen_key(&screen);
    assert(posts == XIAOTAI_FEATURE_AI_TALK && (!posts || last == XIAOTAI_UI_AI_STOP));
    snap.ai.state = XIAOTAI_UI_SESSION_ENDING;
    posts = 0;
    (void)xiaotai_live_screen_key(&screen);
    assert(!posts);
    snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.room.generation = 5;
    assert(!xiaotai_live_screen_draw(&screen, NULL));
    assert(!strcmp(screen.shown.lines[0].text, XIAOTAI_FEATURE_ROOM ? "ROOM" : "BOUND"));
    assert(!xiaotai_live_ui_install(&(xiaotai_live_display_t){.poll = poll_input}));
    posts = 0;
    keys = XIAOTAI_LIVE_KEY_PRESSED;
    bool acted = false;
    (void)xiaotai_live_ui_poll_input(&screen, NULL, &acted);
    assert(posts == (XIAOTAI_FEATURE_ROOM || XIAOTAI_FEATURE_AI_TALK));
    assert(acted == (posts != 0));
    if (posts) assert(last == (XIAOTAI_FEATURE_ROOM ? XIAOTAI_UI_ROOM_TALK : XIAOTAI_UI_AI_START));
    xiaotai_live_ui_reset();
    return 0;
}
