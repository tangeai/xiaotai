// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include "headless_key.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai_product_policy_gen.h"

#define MAIN (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN)
#define DOWN XIAOTAI_LIVE_KEY_PRESSED
#define UP XIAOTAI_LIVE_KEY_RELEASED

static headless_key_t key;
static xiaotai_ui_snapshot_t ui;
static xiaotai_ui_request_t last;
static xiaotai_err_t read_error, post_error;
static unsigned posts, polls;
static xiaotai_err_t input_error;
static uint32_t pending_edges;

static xiaotai_err_t poll_input(xiaotai_live_input_t *out)
{
    ++polls;
    if (input_error) return input_error;
    *out = (xiaotai_live_input_t){.keys = pending_edges};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    assert(out->version == XIAOTAI_UI_CONTRACT_VERSION && out->size == sizeof(*out));
    if (read_error) return read_error;
    *out = ui;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request)
{
    assert(request->version == XIAOTAI_UI_CONTRACT_VERSION && request->size == sizeof(*request));
    assert(request->value == 0 && request->muted == 0);
    ++posts;
    last = *request;
    return post_error;
}

static void reset(void)
{
    key = (headless_key_t){0};
    ui = (xiaotai_ui_snapshot_t){.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(ui),
                                 .actions = UINT64_MAX};
    posts = polls = 0;
    input_error = XIAOTAI_OK;
    read_error = post_error = XIAOTAI_OK;
}

static xiaotai_err_t step(uint32_t t, uint32_t caps, uint32_t edges, bool wake)
{
    const xiaotai_live_display_t input = {.declared_keys = caps, .poll = poll_input};
    pending_edges = edges;
    return headless_key_poll(&key, &g_xiaotai_product_policy.interaction, &input, t, wake);
}

static void tick(uint32_t t, uint32_t edges)
{
    xiaotai_err_t err = step(t, MAIN, edges, false);
    assert(err == XIAOTAI_OK);
}

static void click(uint32_t release)
{
    tick(release - 40, DOWN);
    tick(release, UP);
}

static void expect(unsigned n, unsigned action, uint64_t generation)
{
    assert(posts == n && last.action == action && last.generation == generation);
}

static void test_input_boundary(void)
{
    reset();
    tick(2999, DOWN);
    assert(polls == 0);
    tick(3000, 0);
    assert(polls == 1);
    tick(3060, UP);
    tick(3500, 0);
    assert(!posts);
    click(3600);
    input_error = XIAOTAI_ERR_TIMEOUT;
    xiaotai_err_t err = step(3700, MAIN, 0, false);
    assert(err == XIAOTAI_ERR_TIMEOUT);
    input_error = XIAOTAI_OK;
    tick(4000, 0);
    assert(!posts);

    click(4200);
    err = step(4300, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, 0, false);
    assert(err == XIAOTAI_OK);
    tick(4600, 0);
    assert(!posts);
    tick(5000, DOWN);
    tick(5700, 0);
    tick(5750, UP);
    tick(6100, 0);
    assert(!posts);
    click(6200);
    tick(6521, 0);
    expect(1, XIAOTAI_UI_AI_START, 0);
}

static void test_startup(void)
{
    reset();
    click(3600);
    tick(3920, 0);
    assert(!posts);
    tick(3921, 0);
    tick(4100, 0);
    expect(1, XIAOTAI_UI_AI_START, 0);

    reset();
    click(UINT32_MAX - 100);
    tick(219, 0);
    assert(!posts);
    tick(220, 0);
    expect(1, XIAOTAI_UI_AI_START, 0);
}

static void ringing(void)
{
    reset();
    ui.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    ui.ai.generation = 11;
    ui.call.state = XIAOTAI_UI_CALL_RINGING;
    ui.call_is_wechat = 1;
    ui.call.generation = UINT64_C(0x100000003);
}

static void test_incoming(void)
{
    for (unsigned gap = 319; gap <= 321; ++gap) {
        ringing();
        click(4000);
        tick(4280, DOWN);
        tick(4000 + gap, UP);
        if (gap <= 320) {
            expect(1, XIAOTAI_UI_REJECT, ui.call.generation);
            tick(4800, 0);
            expect(1, XIAOTAI_UI_REJECT, ui.call.generation);
        } else {
            assert(!posts);
            tick(4642, 0);
            expect(1, XIAOTAI_UI_ANSWER, ui.call.generation);
        }
    }
    ringing();
    click(4000);
    tick(4320, 0);
    assert(!posts);
    tick(4321, 0);
    expect(1, XIAOTAI_UI_ANSWER, ui.call.generation);
    for (int state = XIAOTAI_UI_CALL_DIALING; state <= XIAOTAI_UI_CALL_TALKING; ++state) {
        ringing();
        ui.call.state = state;
        click(4000);
        click(4320);
        tick(4700, 0);
        assert(!posts);
        click(5000);
        tick(5321, 0);
        expect(1, XIAOTAI_UI_HANGUP, ui.call.generation);
    }
}

static void test_voice_and_ai(void)
{
    reset();
    click(4000);
    click(4320);
    tick(5000, 0);
    assert(!posts);
    ui.mic_muted = 1;
    xiaotai_err_t err = step(5100, MAIN, 0, true);
    assert(!err && !posts);
    ui.mic_muted = 0;
    click(5200);
    err = step(5300, MAIN, 0, true);
    assert(!err);
    tick(5600, 0);
    expect(1, XIAOTAI_UI_AI_START, 0);
    ui.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    ui.ai.generation = 81;
    err = step(5700, MAIN, 0, true);
    assert(!err);
    click(6000);
    click(6320);
    tick(7000, DOWN);
    tick(7700, UP);
    tick(8100, 0);
    expect(1, XIAOTAI_UI_AI_START, 0);
    click(8200);
    tick(8521, 0);
    expect(2, XIAOTAI_UI_AI_STOP, 81);
}

static void test_loaded_book_does_not_authorize_dial(void)
{
    reset();
    ui.contacts_generation = 7;
    ui.wechat_count = 1;
    ui.device_count = 1;
    click(4000);
    click(4190);
    tick(4600, 0);
    assert(!posts);

    ui.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    ui.ai.generation = 90;
    click(5000);
    ++ui.contacts_generation;
    click(5320);
    tick(5700, 0);
    assert(!posts);
}

static void test_isolation(void)
{
    ringing();
    click(4000);
    ++ui.call.generation;
    tick(4321, 0);
    assert(!posts);
    tick(4400, DOWN);
    ui.call.state = XIAOTAI_UI_CALL_IDLE;
    tick(4500, UP);
    tick(5000, 0);
    assert(!posts);
    click(5100);
    ++ui.ai.generation;
    tick(5500, 0);
    assert(!posts);

    ringing();
    ui.call_is_wechat = 0;
    click(4000);
    tick(4400, 0);
    ui.call_is_wechat = 1;
    ui.call.video = 1;
    click(4600);
    tick(5000, 0);
    ui.call.video = 0;
    click(5300);
    ui.actions &= ~(UINT64_C(1) << XIAOTAI_UI_ANSWER);
    tick(5700, 0);
    assert(!posts);
}

static void test_failures(void)
{
    ringing();
    xiaotai_err_t err = step(3800, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, DOWN, false);
    assert(!err);
    tick(3900, UP);
    tick(4300, 0);
    tick(4400, DOWN | UP);
    tick(4800, 0);
    assert(!posts);
    click(5000);
    read_error = XIAOTAI_ERR_BUSY;
    err = step(5321, MAIN, 0, false);
    assert(err == XIAOTAI_ERR_BUSY);
    read_error = XIAOTAI_OK;
    tick(5400, 0);
    assert(!posts);
    click(5500);
    post_error = XIAOTAI_ERR_BUSY;
    err = step(5821, MAIN, 0, false);
    assert(err == XIAOTAI_ERR_BUSY);
    post_error = XIAOTAI_OK;
    tick(6000, 0);
    expect(1, XIAOTAI_UI_ANSWER, ui.call.generation);
}

int main(void)
{
    assert(g_xiaotai_product_policy.call_policy.ring_timeout_s == 45);
    assert(g_xiaotai_product_policy.application_count == 1);
    assert(g_xiaotai_product_policy.display_content == XIAOTAI_DISPLAY_CONTENT_NONE);
    assert(g_xiaotai_product_policy.layout == XIAOTAI_LAYOUT_NONE);
    test_input_boundary();
    test_startup();
    test_incoming();
    test_voice_and_ai();
    test_loaded_book_does_not_authorize_dial();
    test_isolation();
    test_failures();
    return 0;
}
