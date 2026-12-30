// SPDX-License-Identifier: MIT
/* Monochrome output, shared bindings, key gestures and framework lifecycle. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/key_gesture.h"
#include "live_screen.h"
#include "branding_fixture.h"
#undef g_xiaotai_product_policy
#include "../../../firmware/linux/xiaotai-linux-sample/generated/xiaotai_product_policy_gen.h"
#include "status_panel_font.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/ui_contract.h"

#define W 128U
#define H 64U
#define ROWS 8U

/* Test stub state implementing ui_contract.h and framework timer/active queries
 * for pure Layer-1 verification. */
static bool g_fw_active;
static xiaotai_timer_fn_t g_last_timer_fn;
static void *g_last_timer_ctx;
static uint32_t g_last_timer_ms;
static uint32_t g_timer_starts;
static uint32_t g_timer_cancels;
static uint32_t g_next_timer_id = 1U;
static xiaotai_err_t g_timer_start_err;
static unsigned g_log_err_checks;
static unsigned g_log_warn_checks;
static unsigned g_log_info_checks;
static int64_t g_now_us;
int64_t xiaotai_time_us(void) { return g_now_us; }
static void advance_ms(uint32_t ms) { g_now_us += (int64_t)ms * 1000; }
bool xiaotai_framework_active(void) { return g_fw_active; }
bool xiaotai_log_enabled(uint8_t level, const char *tag)
{
    (void)tag;
    if (level == XIAOTAI_LOG_LEVEL_ERROR) ++g_log_err_checks;
    else if (level == XIAOTAI_LOG_LEVEL_WARN) ++g_log_warn_checks;
    else if (level == XIAOTAI_LOG_LEVEL_INFO) ++g_log_info_checks;
    return false;
}
xiaotai_err_t xiaotai_timer_start(uint32_t delay_ms, xiaotai_timer_fn_t handler, void *ctx, uint32_t *id)
{
    if (!handler || !id) return XIAOTAI_ERR_INVALID_ARG;
    if (g_timer_start_err != XIAOTAI_OK) return g_timer_start_err;
    g_last_timer_ms = delay_ms;
    g_last_timer_fn = handler;
    g_last_timer_ctx = ctx;
    ++g_timer_starts;
    *id = g_next_timer_id++;
    return XIAOTAI_OK;
}
void xiaotai_timer_cancel(uint32_t id)
{
    if (id != 0U) ++g_timer_cancels;
}
static uint16_t g_app_strip[W * H];
static bool g_allocated;
void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    (void)kind;
    assert(!g_allocated && size == sizeof(uint16_t) && count <= W * H);
    g_allocated = true;
    memset(g_app_strip, 0, count * size);
    return g_app_strip;
}
void xiaotai_mem_free(void *ptr)
{
    assert(g_allocated && ptr == g_app_strip);
    g_allocated = false;
}
static xiaotai_ui_snapshot_t g_snap;
static xiaotai_err_t g_snap_err;
static xiaotai_ui_request_t g_last_post;
static xiaotai_ui_request_t g_post_log[32];
static unsigned g_post_count;
static unsigned g_post_busy_left;

xiaotai_err_t xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    (void)name; (void)args; (void)data; (void)size;
    assert(0);
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_ui_contact(uint64_t gen, uint16_t index, xiaotai_ui_contact_t *out)
{
    assert(gen == g_snap.contacts_generation && index < g_snap.device_count);
    *out = (xiaotai_ui_contact_t){.online_known = 1, .online = index != 0};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (out->size != sizeof *out) return XIAOTAI_ERR_INVALID_SIZE;
    if (g_snap_err != XIAOTAI_OK) return g_snap_err;
    *out = g_snap;
    out->version = XIAOTAI_UI_CONTRACT_VERSION;
    out->size = sizeof *out;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request)
{
    if (!request) return XIAOTAI_ERR_INVALID_ARG;
    if (request->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (request->size != sizeof *request) return XIAOTAI_ERR_INVALID_SIZE;
    if (g_post_busy_left > 0U) {
        --g_post_busy_left;
        return XIAOTAI_ERR_BUSY;
    }
    g_last_post = *request;
    if (g_post_count < (unsigned)(sizeof g_post_log / sizeof g_post_log[0])) {
        g_post_log[g_post_count] = *request;
    }
    ++g_post_count;
    return XIAOTAI_OK;
}

static uint16_t g_screen[H][W];
static uint16_t g_strip[W * ROWS];
static unsigned g_covered[H];
static xiaotai_live_input_t g_next_input;
static xiaotai_err_t g_poll_err;
static unsigned g_poll_calls;
static unsigned g_asm_present_calls;
static uint16_t g_strip10_screen[H][W];
static unsigned g_strip10_covered[H];
static unsigned g_strip10_present_calls;
static unsigned g_strip10_busy_period;
static unsigned g_strip10_busy_once_at;
static bool g_strip10_busy_once_fired;

static xiaotai_err_t present_cb(const xiaotai_live_screen_area_t *area, const uint16_t *pixels, void *ctx)
{
    (void)ctx;
    assert(area->x == 0 && area->width == W && area->y + area->height <= H);
    for (unsigned r = 0; r < area->height; ++r) {
        memcpy(g_screen[area->y + r], pixels + (size_t)r * W, W * sizeof(uint16_t));
        ++g_covered[area->y + r];
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t asm_present_cb(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *rgb565)
{
    assert(rgb565 != NULL && x == 0U && w == W && h > 0U && h <= ROWS && (unsigned)y + h <= H);
    ++g_asm_present_calls;
    for (unsigned r = 0U; r < h; ++r) {
        memcpy(g_screen[y + r], rgb565 + (size_t)r * W, W * sizeof(uint16_t));
        ++g_covered[y + r];
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t asm_poll_cb(xiaotai_live_input_t *out)
{
    ++g_poll_calls;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (g_poll_err != XIAOTAI_OK) return g_poll_err;
    *out = g_next_input;
    return XIAOTAI_OK;
}

static void test_live_ui_install_and_modes(void)
{
    /* 1. Validation: NULL and inconsistent geometry/callbacks MUST fail without installing. */
    xiaotai_live_ui_reset();
    g_fw_active = false;
    assert(!xiaotai_live_ui_installed(NULL));
    assert(xiaotai_live_ui_install(NULL) == XIAOTAI_ERR_INVALID_ARG);

    /* present == NULL requires all geometry fields zeroed. */
    xiaotai_live_display_t bad = {.width = 320U, .height = 240U, .strip_rows = 16U, .present = NULL, .poll = asm_poll_cb};
    assert(xiaotai_live_ui_install(&bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_live_display_t){.swap_bytes = true, .present = NULL, .poll = NULL};
    assert(xiaotai_live_ui_install(&bad) == XIAOTAI_ERR_INVALID_ARG);

    /* present != NULL requires positive geometry with 1 <= strip_rows <= height. */
    bad = (xiaotai_live_display_t){.width = 0U, .height = H, .strip_rows = ROWS, .present = asm_present_cb};
    assert(xiaotai_live_ui_install(&bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_live_display_t){.width = W, .height = 0U, .strip_rows = ROWS, .present = asm_present_cb};
    assert(xiaotai_live_ui_install(&bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_live_display_t){.width = W, .height = H, .strip_rows = 0U, .present = asm_present_cb};
    assert(xiaotai_live_ui_install(&bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = (xiaotai_live_display_t){.width = W, .height = H, .strip_rows = H + 1U, .present = asm_present_cb};
    assert(xiaotai_live_ui_install(&bad) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_live_ui_installed(NULL));

    /* Refused after framework startup. */
    g_fw_active = true;
    const xiaotai_live_display_t zero_disp = {0};
    assert(xiaotai_live_ui_install(&zero_disp) == XIAOTAI_ERR_INVALID_STATE);
    g_fw_active = false;

    /* 2. Completely headless (present == NULL && poll == NULL): valid safe degradation. */
    assert(xiaotai_live_ui_install(&zero_disp) == XIAOTAI_OK);
    assert(xiaotai_live_ui_install(&zero_disp) == XIAOTAI_ERR_INVALID_STATE); /* single-shot! */
    xiaotai_live_display_t copied = {.width = 1U};
    assert(xiaotai_live_ui_installed(&copied) && copied.present == NULL && copied.poll == NULL && copied.width == 0U);
    bool painted = true, acted = true;
    assert(xiaotai_live_ui_step(NULL, &painted, &acted) == XIAOTAI_OK && !painted && !acted);

    /* 3. Keyed headless (present == NULL && poll != NULL): allowed, neutral key edges work! */
    xiaotai_live_ui_reset();
    xiaotai_live_display_t keyed = {.poll = asm_poll_cb};
    assert(xiaotai_live_ui_install(&keyed) == XIAOTAI_OK);
    /* Wipe caller struct to prove value copy (no retained caller pointer). */
    memset(&keyed, 0, sizeof keyed);
    assert(xiaotai_live_ui_install(&zero_disp) == XIAOTAI_ERR_INVALID_STATE);

    g_poll_err = XIAOTAI_OK;
    g_poll_calls = 0U;
    g_post_count = 0U;
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 10U;
    g_snap.resident = 1U;
    g_snap.call.ringing = 1U;
    g_snap.call.state = XIAOTAI_UI_CALL_RINGING;
    g_snap.call.generation = 55U;

    /* XIAOTAI_LIVE_KEY_PRESSED answers incoming call (never touches NULL present!). */
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED};
    assert(xiaotai_live_ui_step(NULL, &painted, &acted) == XIAOTAI_OK && !painted && acted);
    assert(g_poll_calls == 1U && g_post_count == 1U);
    assert(g_last_post.action == XIAOTAI_UI_ANSWER && g_last_post.generation == 55U);

    /* Active room: KEY_PRESSED -> ROOM_TALK, KEY_RELEASED -> ROOM_LISTEN. */
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 11U;
    g_snap.resident = 1U;
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 77U;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_last_post.action == XIAOTAI_UI_ROOM_TALK && g_last_post.generation == 77U);

    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 77U);

    /* Binding PENDING_CONFIRM: KEY_PRESSED -> local BIND_CONFIRM. */
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 12U;
    g_snap.binding.state = XIAOTAI_UI_BIND_PENDING_CONFIRM;
    g_snap.binding.generation = 91U;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_last_post.action == XIAOTAI_UI_BIND_CONFIRM && g_last_post.generation == 91U);

    /* 4. Full display + input via xiaotai_live_ui_install + bind_screen + step. */
    xiaotai_live_ui_reset();
    xiaotai_live_display_t full = {
        .width = W,
        .height = H,
        .strip_rows = ROWS,
        .swap_bytes = false,
        .present = asm_present_cb,
        .poll = asm_poll_cb,
    };
    assert(xiaotai_live_ui_install(&full) == XIAOTAI_OK);
    memset(&full, 0, sizeof full);

    xiaotai_live_screen_t wired;
    assert(xiaotai_live_ui_bind_screen(&wired, g_strip) == XIAOTAI_OK);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 13U;
    g_snap.resident = 1U;
    g_snap.online = 1U;
    g_snap.call.ringing = 1U;
    g_snap.call.state = XIAOTAI_UI_CALL_RINGING;
    g_snap.call.generation = 102U;
    g_next_input = (xiaotai_live_input_t){0};
    g_asm_present_calls = 0U;
    memset(g_covered, 0, sizeof g_covered);
    assert(xiaotai_live_ui_step(&wired, &painted, &acted) == XIAOTAI_OK && painted && !acted);
    assert(g_asm_present_calls > 0U);
    for (unsigned y = 0U; y < H; ++y) assert(g_covered[y] == 1U);

    /* A touch sample is still observable but has no fallback action. */
    g_post_count = 0U;
    g_next_input = (xiaotai_live_input_t){.x = 32, .y = 40, .down = true};
    xiaotai_live_input_t sample = {0};
    assert(xiaotai_live_ui_poll_input(&wired, &sample, &acted) == XIAOTAI_OK && !acted);
    assert(sample.down && sample.x == 32 && sample.y == 40 && !g_post_count);
    g_next_input.keys = XIAOTAI_LIVE_KEY_PRESSED;
    assert(xiaotai_live_ui_step(&wired, &painted, &acted) == XIAOTAI_OK && !painted && acted);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ANSWER && g_last_post.generation == 102U);
    g_next_input.keys = 0;
    assert(xiaotai_live_ui_step(&wired, &painted, &acted) == XIAOTAI_OK && !painted && !acted && g_post_count == 1U);
    xiaotai_live_ui_reset();
}

static void test_pending_key_release_on_busy_and_guards(void)
{
    bool acted = false;
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_poll_err = XIAOTAI_OK;
    g_snap_err = XIAOTAI_OK;
    g_post_busy_left = 0U;

    const xiaotai_live_display_t keyed = {.poll = asm_poll_cb};
    assert(xiaotai_live_ui_install(&keyed) == XIAOTAI_OK);

    /* Case 1: Snapshot returns BUSY on KEY_RELEASED while in room TALK ->
     * subsequent keys==0 poll MUST automatically retry and deliver ROOM_LISTEN! */
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 20U;
    g_snap.resident = 1U;
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 201U;
    g_snap.ptt = 0U;
    g_post_count = 0U;

    /* Press enters TALK and records original room generation 201. */
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK && g_last_post.generation == 201U);
    g_snap.ptt = 1U;

    /* Release arrives while snapshot read returns BUSY. */
    g_snap_err = XIAOTAI_ERR_BUSY;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY);
    assert(g_post_count == 1U);

    /* Snapshot recovers; next poll has keys==0 (no new edge) -> MUST emit ROOM_LISTEN(201)! */
    g_snap_err = XIAOTAI_OK;
    g_next_input = (xiaotai_live_input_t){.keys = 0U};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 2U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 201U);
    g_snap.ptt = 0U;

    /* Further keys==0 poll does NOT duplicate ROOM_LISTEN. */
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && !acted && g_post_count == 2U);

    /* Case 2: Post returns BUSY multiple consecutive times on KEY_RELEASED ->
     * subsequent keys==0 polls keep retrying until ROOM_LISTEN succeeds! */
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 3U && g_last_post.action == XIAOTAI_UI_ROOM_TALK && g_last_post.generation == 201U);
    g_snap.ptt = 1U;

    g_post_busy_left = 2U;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && g_post_count == 3U);

    /* First keys==0 retry still sees BUSY -> stays pending. */
    g_next_input = (xiaotai_live_input_t){.keys = 0U};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && g_post_count == 3U);

    /* Second keys==0 retry succeeds -> delivers ROOM_LISTEN(201) and clears pending. */
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 4U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 201U);
    g_snap.ptt = 0U;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && !acted && g_post_count == 4U);

    /* Case 3: Generation-change guard -> if room changes generation while release
     * is pending, next keys==0 poll clears pending and NEVER posts LISTEN to new gen! */
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 5U && g_last_post.generation == 201U);
    g_snap.ptt = 1U;

    g_post_busy_left = 1U;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && g_post_count == 5U);

    /* Room moved to generation 202 before retry! */
    g_snap.room.generation = 202U;
    g_snap.ptt = 1U;
    g_next_input = (xiaotai_live_input_t){.keys = 0U};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && !acted);
    assert(g_post_count == 5U); /* MUST NOT post ROOM_LISTEN to new gen 202! */

    /* Case 4: Same-generation rapid double press-release FIFO race:
     * TALK1 active (ptt==1) -> LISTEN1 queued -> TALK2 queued (snapshot still
     * reflects old ptt==1!) -> second KEY_RELEASED (LISTEN2) hits BUSY ->
     * owner executes LISTEN1 so snapshot transiently shows ptt==0 while TALK2
     * is still queued behind it -> next keys==0 poll MUST STILL deliver
     * ROOM_LISTEN(202) so FIFO closes the mic after TALK2! */
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 202U;
    g_snap.ptt = 1U; /* TALK1 active */

    /* LISTEN1 queued while snapshot still shows ptt==1. */
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 6U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 202U);

    /* TALK2 queued while snapshot still shows old ptt==1 (owner has not drained LISTEN1 yet). */
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 7U && g_last_post.action == XIAOTAI_UI_ROOM_TALK && g_last_post.generation == 202U);

    /* Second release (LISTEN2) hits BUSY while snapshot still shows old ptt==1. */
    g_post_busy_left = 1U;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && g_post_count == 7U);

    /* Owner now executes LISTEN1 -> snapshot transiently becomes ptt==0 while TALK2 is still queued! */
    g_snap.ptt = 0U;
    g_next_input = (xiaotai_live_input_t){.keys = 0U};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 8U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 202U);

    /* Once LISTEN2 succeeds, further keys==0 polls do NOT repeat ROOM_LISTEN. */
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && !acted && g_post_count == 8U);

    /* Case 4b: Room exit (state != ACTIVE) clears pending release cleanly without posting LISTEN. */
    g_snap.ptt = 1U;
    g_post_busy_left = 1U;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && g_post_count == 8U);
    g_snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    g_snap.ptt = 0U;
    g_next_input = (xiaotai_live_input_t){.keys = 0U};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && !acted && g_post_count == 8U);

    /* Case 5: New KEY_PRESSED cancels stale pending release and posts TALK normally. */
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 202U;
    g_snap.ptt = 1U;
    g_post_busy_left = 1U;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && g_post_count == 8U);

    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 9U && g_last_post.action == XIAOTAI_UI_ROOM_TALK && g_last_post.generation == 202U);

    /* Next keys==0 poll MUST NOT fire the canceled old pending release! */
    g_next_input = (xiaotai_live_input_t){.keys = 0U};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && !acted && g_post_count == 9U);

    xiaotai_live_ui_reset();
}

/* A release that found the UI busy waits for the next poll. When the panel fails from then on, that wait must
 * still end: nothing else closes the microphone. One release stays one ROOM_LISTEN, also after the panel is back. */
static void test_pending_release_retries_while_poll_fails(void)
{
    static const xiaotai_live_input_t none = {0}, press = {.keys = XIAOTAI_LIVE_KEY_PRESSED},
                                      release = {.keys = XIAOTAI_LIVE_KEY_RELEASED};
    const xiaotai_live_display_t keyed = {.poll = asm_poll_cb};
    bool acted = false;
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_poll_err = g_snap_err = XIAOTAI_OK;
    g_post_busy_left = 0U;
    assert(xiaotai_live_ui_install(&keyed) == XIAOTAI_OK);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 30U;
    g_snap.resident = 1U;
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 301U;

    /* Case 1: the snapshot (0) or the queue (1) is busy at the release and once more after the panel fails. */
    for (unsigned queue = 0U; queue < 2U; ++queue) {
        g_post_count = 0U;
        g_next_input = press;
        assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
        assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK);
        if (queue) g_post_busy_left = 2U;
        else g_snap_err = XIAOTAI_ERR_BUSY;
        g_next_input = release;
        assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && !acted && g_post_count == 1U);

        g_next_input = none;
        g_poll_err = XIAOTAI_ERR_TIMEOUT;
        assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_TIMEOUT && !acted && g_post_count == 1U);
        g_snap_err = XIAOTAI_OK;
        /* The UI is free, the panel still fails: the release goes out, the caller still gets the touch error. */
        assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_TIMEOUT && acted);
        assert(g_post_count == 2U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 301U);

        for (unsigned i = 0U; i < 100U; ++i) { /* 50 more failing polls, then 50 good ones */
            if (i == 50U) g_poll_err = XIAOTAI_OK;
            assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == g_poll_err && !acted && g_post_count == 2U);
        }
    }

    /* Case 2: nothing waits. Failing polls post nothing, and the release read between two of them goes out once. */
    g_post_count = 0U;
    g_next_input = press;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted && g_post_count == 1U);
    g_poll_err = XIAOTAI_ERR_TIMEOUT;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_TIMEOUT && !acted && g_post_count == 1U);
    g_poll_err = XIAOTAI_OK;
    g_next_input = release;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 2U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN);
    g_poll_err = XIAOTAI_ERR_TIMEOUT;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_TIMEOUT && !acted && g_post_count == 2U);

    /* Case 3: a new press takes over from the waiting release. The key is down, so failing polls must not close
     * the microphone under it. */
    g_poll_err = XIAOTAI_OK;
    g_post_busy_left = 1U;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && g_post_count == 2U);
    g_next_input = press;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 3U && g_last_post.action == XIAOTAI_UI_ROOM_TALK);
    g_poll_err = XIAOTAI_ERR_TIMEOUT;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_TIMEOUT && !acted && g_post_count == 3U);

    /* Case 4: the room changed while the release waited. It is dropped, not sent to the new room. */
    g_poll_err = XIAOTAI_OK;
    g_post_busy_left = 1U;
    g_next_input = release;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && g_post_count == 3U);
    g_snap.room.generation = 302U;
    g_poll_err = XIAOTAI_ERR_TIMEOUT;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_TIMEOUT && !acted && g_post_count == 3U);
    g_poll_err = XIAOTAI_OK;
    g_next_input = none;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && !acted && g_post_count == 3U);

    xiaotai_live_ui_reset();
}

static void test_live_ui_app_provider(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_timer_starts = 0U;
    g_timer_cancels = 0U;
    g_last_timer_fn = NULL;
    g_snap_err = XIAOTAI_OK;
    g_post_busy_left = 0U;
    g_post_count = 0U;
    g_asm_present_calls = 0U;
    g_poll_calls = 0U;

    /* NULL out -> INVALID_ARG */
    assert(xiaotai_live_ui_app(NULL) == XIAOTAI_ERR_INVALID_ARG);

    /* Active framework -> INVALID_STATE, leaves *out untouched */
    xiaotai_application_t sentinel;
    memset(&sentinel, 0x5A, sizeof(sentinel));
    xiaotai_application_t app = sentinel;
    g_fw_active = true;
    assert(xiaotai_live_ui_app(&app) == XIAOTAI_ERR_INVALID_STATE);
    assert(memcmp(&app, &sentinel, sizeof(app)) == 0);
    g_fw_active = false;

    /* Normal descriptor fill by value */
    assert(xiaotai_live_ui_app(&app) == XIAOTAI_OK);
    assert(app.name != NULL && strcmp(app.name, "live_ui") == 0);
    assert(app.init != NULL && app.start != NULL && app.foreground != NULL);

    /* init() before xiaotai_live_ui_install() -> INVALID_STATE */
    assert(app.init() == XIAOTAI_ERR_INVALID_STATE);

    /* 1. Display + input mode: init allocates strip & binds screen, start steps + arms timer */
    const xiaotai_live_display_t full_disp = {
        .width = W,
        .height = H,
        .strip_rows = ROWS,
        .swap_bytes = false,
        .present = asm_present_cb,
        .poll = asm_poll_cb,
    };
    assert(xiaotai_live_ui_install(&full_disp) == XIAOTAI_OK);
    assert(app.init() == XIAOTAI_OK);

    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 101U;
    g_snap.online = 1U;
    g_snap.resident = 1U;
    g_next_input = (xiaotai_live_input_t){0};

    g_fw_active = true;
    app.start();
    assert(g_asm_present_calls > 0U);
    assert(g_poll_calls == 1U);
    assert(g_timer_starts == 1U && g_last_timer_fn != NULL && g_last_timer_ms > 0U);

    /* Foreground notification invalidates and next timer tick repaints + polls */
    const unsigned presents_before = g_asm_present_calls;
    app.foreground(true);
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED};
    g_last_timer_fn(g_last_timer_ctx);
    assert(g_asm_present_calls > presents_before);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_AI_START);
    assert(g_timer_starts == 2U);

    g_fw_active = false;
    xiaotai_live_ui_reset();

    /* Even extreme colour geometry must not allocate a strip or start a display-only timer. */
    const xiaotai_live_display_t colour = {
        .width = UINT16_MAX, .height = UINT16_MAX, .strip_rows = UINT16_MAX, .present = asm_present_cb,
    };
    assert(xiaotai_live_ui_install(&colour) == XIAOTAI_OK);
    assert(app.init() == XIAOTAI_OK && !g_allocated);
    g_timer_starts = 0U;
    g_fw_active = true;
    app.start();
    assert(!g_timer_starts);
    g_fw_active = false;
    xiaotai_live_ui_reset();

    /* 2. Keyed headless mode (present == NULL, poll != NULL): succeeds without strip allocation */
    const xiaotai_live_display_t headless_key = {
        .width = 0U,
        .height = 0U,
        .strip_rows = 0U,
        .swap_bytes = false,
        .present = NULL,
        .poll = asm_poll_cb,
    };
    assert(xiaotai_live_ui_install(&headless_key) == XIAOTAI_OK);
    assert(app.init() == XIAOTAI_OK);
    g_poll_calls = 0U;
    g_timer_starts = 0U;
    g_fw_active = true;
    g_next_input = (xiaotai_live_input_t){0};
    app.start();
    assert(g_poll_calls == 1U && g_timer_starts == 1U);
    g_fw_active = false;
    xiaotai_live_ui_reset();

    /* 3. No display, no input (present == NULL, poll == NULL): safe degradation */
    const xiaotai_live_display_t headless_none = {0};
    assert(xiaotai_live_ui_install(&headless_none) == XIAOTAI_OK);
    assert(app.init() == XIAOTAI_OK);
    g_timer_starts = 0U;
    g_fw_active = true;
    app.start();
    assert(g_timer_starts == 0U);
    g_fw_active = false;
    xiaotai_live_ui_reset();
}

static xiaotai_err_t strip10_present_cb(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *rgb565)
{
    assert(rgb565 != NULL && x == 0U && w == W && h > 0U && h <= 10U && (unsigned)y + h <= H);
    ++g_strip10_present_calls;
    if (g_strip10_busy_once_at != 0U && !g_strip10_busy_once_fired &&
        g_strip10_present_calls == g_strip10_busy_once_at) {
        g_strip10_busy_once_fired = true;
        return XIAOTAI_ERR_BUSY;
    }
    if (g_strip10_busy_period != 0U && (g_strip10_present_calls % g_strip10_busy_period) == 0U) {
        return XIAOTAI_ERR_BUSY;
    }
    for (unsigned r = 0U; r < h; ++r) {
        memcpy(g_strip10_screen[y + r], rgb565 + (size_t)r * W, W * sizeof(uint16_t));
        ++g_strip10_covered[y + r];
    }
    return XIAOTAI_OK;
}

static size_t count_strip10_non_black(void)
{
    size_t non_black = 0U;
    for (unsigned y = 0U; y < H; ++y) {
        for (unsigned x = 0U; x < W; ++x) {
            if (g_strip10_screen[y][x] != 0U) ++non_black;
        }
    }
    return non_black;
}

static void test_poll_failure_does_not_block_first_frame(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_timer_starts = 0U;
    g_timer_cancels = 0U;
    g_timer_start_err = XIAOTAI_OK;
    g_last_timer_fn = NULL;
    g_snap_err = XIAOTAI_OK;
    g_post_busy_left = 0U;
    g_post_count = 0U;
    g_poll_calls = 0U;
    g_poll_err = XIAOTAI_FAIL;
    g_strip10_present_calls = 0U;
    g_strip10_busy_period = 0U;
    g_strip10_busy_once_at = 0U;
    g_strip10_busy_once_fired = false;
    g_log_err_checks = 0U;
    g_log_warn_checks = 0U;
    g_log_info_checks = 0U;
    memset(g_strip10_screen, 0, sizeof g_strip10_screen);
    memset(g_strip10_covered, 0, sizeof g_strip10_covered);

    const xiaotai_live_display_t disp = {
        .width = W,
        .height = H,
        .strip_rows = 10U,
        .swap_bytes = true,
        .present = strip10_present_cb,
        .poll = asm_poll_cb,
    };
    assert(xiaotai_live_ui_install(&disp) == XIAOTAI_OK);

    xiaotai_application_t app = {0};
    assert(xiaotai_live_ui_app(&app) == XIAOTAI_OK);
    assert(app.init() == XIAOTAI_OK);

    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 301U;
    g_snap.online = 1U;
    g_snap.resident = 1U;

    /* Continuous poll failure MUST NOT prevent first frame from painting. */
    g_fw_active = true;
    app.start();
    assert(g_poll_calls == 1U);
    assert(g_strip10_present_calls == 7U);
    for (unsigned y = 0U; y < H; ++y) {
        assert(g_strip10_covered[y] == 1U);
    }
    assert(count_strip10_non_black() > 0U);
    assert(g_post_count == 0U);
    /* First poll error logged once (WARN). */
    assert(g_log_warn_checks == 1U);

    /* Subsequent ticks with persistent poll errors stay rate-limited (no per-frame spam). */
    for (unsigned i = 0U; i < 10U; ++i) {
        assert(g_last_timer_fn != NULL);
        g_last_timer_fn(g_last_timer_ctx);
    }
    assert(g_poll_calls == 11U);
    assert(g_post_count == 0U);
    assert(g_log_warn_checks == 1U);

    /* Once poll recovers, key input works normally again. */
    g_poll_err = XIAOTAI_OK;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED};
    g_last_timer_fn(g_last_timer_ctx);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_AI_START);

    /* Timer start failure is logged (not silently dropped). */
    g_timer_start_err = XIAOTAI_ERR_NO_MEM;
    g_next_input = (xiaotai_live_input_t){0};
    const unsigned errs_before = g_log_err_checks;
    g_last_timer_fn(g_last_timer_ctx);
    assert(g_log_err_checks == errs_before + 1U);
    g_timer_start_err = XIAOTAI_OK;

    g_fw_active = false;
    xiaotai_live_ui_reset();
}

static void test_strip10_swap_bytes_busy_retry_first_frame(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_timer_starts = 0U;
    g_timer_cancels = 0U;
    g_timer_start_err = XIAOTAI_OK;
    g_last_timer_fn = NULL;
    g_snap_err = XIAOTAI_OK;
    g_post_busy_left = 0U;
    g_post_count = 0U;
    g_poll_calls = 0U;
    g_poll_err = XIAOTAI_OK;
    g_next_input = (xiaotai_live_input_t){0};
    g_log_warn_checks = 0U;

    const xiaotai_live_display_t disp = {
        .width = W,
        .height = H,
        .strip_rows = 10U,
        .swap_bytes = true,
        .present = strip10_present_cb,
        .poll = asm_poll_cb,
    };
    assert(xiaotai_live_ui_install(&disp) == XIAOTAI_OK);

    /* Periodic BUSY on a partial strip frame must not restart at row zero forever. */
    uint16_t strip10_buf[W * 10U];
    xiaotai_live_screen_t screen;
    assert(xiaotai_live_ui_bind_screen(&screen, strip10_buf) == XIAOTAI_OK);

    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 401U;
    g_snap.online = 1U;
    g_snap.resident = 1U;
    memset(g_strip10_screen, 0, sizeof g_strip10_screen);
    memset(g_strip10_covered, 0, sizeof g_strip10_covered);
    g_strip10_present_calls = 0U;
    g_strip10_busy_once_at = 0U;
    g_strip10_busy_once_fired = false;
    g_strip10_busy_period = 6U;

    bool painted = false;
    bool acted = false;
    xiaotai_err_t err = XIAOTAI_ERR_BUSY;
    unsigned ticks = 0U;
    for (; ticks < 12U && !painted; ++ticks) {
        err = xiaotai_live_ui_step(&screen, &painted, &acted);
        if (!painted) {
            assert(err == XIAOTAI_ERR_BUSY);
            assert(!screen.drawn && screen.draws == 0U);
        }
    }
    assert(err == XIAOTAI_OK && painted && screen.drawn && screen.draws == 1U);
    assert(ticks > 1U && ticks <= 8U);
    /* Repeated BUSY warnings are rate-limited to first occurrence. */
    assert(g_log_warn_checks == 1U);
    for (unsigned y = 0U; y < H; ++y) {
        assert(g_strip10_covered[y] == 1U);
    }
    assert(count_strip10_non_black() > 0U);

    /* State update hitting BUSY mid-frame must NOT be lost on the next tick. */
    g_strip10_busy_period = 0U;
    g_strip10_busy_once_at = g_strip10_present_calls + 4U;
    g_strip10_busy_once_fired = false;
    g_snap.revision = 402U;
    g_snap.online = 0U;
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_ERR_BUSY && !painted);
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && painted && screen.draws == 2U);

    /* A changed view cannot resume halfway through an older frame. */
    g_strip10_busy_once_at = g_strip10_present_calls + 3U;
    g_strip10_busy_once_fired = false;
    g_snap.online = 1U;
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_ERR_BUSY && screen.resume_y == 20U);
    g_snap.online = 0U;
    memset(g_strip10_covered, 0, sizeof g_strip10_covered);
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && painted);
    for (unsigned y = 0; y < H; ++y) assert(g_strip10_covered[y] == 1U);

    /* App lifecycle with BUSY on first frame + poll BUSY completes on next timer tick. */
    xiaotai_live_ui_reset();
    assert(xiaotai_live_ui_install(&disp) == XIAOTAI_OK);
    xiaotai_application_t app = {0};
    assert(xiaotai_live_ui_app(&app) == XIAOTAI_OK);
    assert(app.init() == XIAOTAI_OK);

    memset(g_strip10_screen, 0, sizeof g_strip10_screen);
    memset(g_strip10_covered, 0, sizeof g_strip10_covered);
    g_strip10_present_calls = 0U;
    g_strip10_busy_period = 0U;
    g_strip10_busy_once_at = 5U;
    g_strip10_busy_once_fired = false;
    g_poll_err = XIAOTAI_ERR_BUSY;

    g_fw_active = true;
    app.start();
    assert(g_strip10_busy_once_fired);
    assert(g_strip10_covered[H - 1U] == 0U);
    assert(g_last_timer_fn != NULL);
    g_last_timer_fn(g_last_timer_ctx);
    for (unsigned y = 0U; y < H; ++y) {
        assert(g_strip10_covered[y] >= 1U);
    }
    assert(count_strip10_non_black() > 0U);

    g_fw_active = false;
    g_poll_err = XIAOTAI_OK;
    xiaotai_live_ui_reset();
}

static xiaotai_err_t compact_present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels)
{
    assert(x == 0U && w == 128U && h == 8U && y % 8U == 0U && y + h <= 64U);
    for (unsigned r = 0; r < h; ++r) {
        memcpy(g_screen[y + r], pixels + r * w, w * sizeof *pixels);
        ++g_covered[y + r];
    }
    return XIAOTAI_OK;
}

static void test_compact_key_display(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_next_input = (xiaotai_live_input_t){0};
    g_snap = (xiaotai_ui_snapshot_t){.binding = {.state = XIAOTAI_UI_BIND_WAITING, .code = "012345"}};
    memset(g_covered, 0, sizeof g_covered);
    xiaotai_live_screen_t screen;
    uint16_t strip[128U * 8U];
    const xiaotai_live_display_t disp = {.width = 128, .height = 64, .strip_rows = 8,
                                         .present = compact_present, .poll = asm_poll_cb};
    assert(xiaotai_live_ui_install(&disp) == XIAOTAI_OK);
    assert(xiaotai_live_ui_bind_screen(&screen, strip) == XIAOTAI_OK);
    bool painted, acted;
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && painted && !acted);
    for (unsigned y = 0; y < 64U; ++y) assert(g_covered[y] == 1U);
    for (unsigned y = 0; y < 64U; ++y)
        for (unsigned x = 0; x < 128U; ++x)
            assert(!g_screen[y][x] || g_screen[y][x] == UINT16_MAX);
    assert(strcmp(screen.shown.lines[1].text, "012345") == 0);
    /* All seven rows of each digit must survive strip boundaries, including the leading zero. */
    for (unsigned i = 0; i < 6U; ++i) {
        const uint8_t *digit = status_panel_font['0' + i - STATUS_PANEL_FIRST_CHAR];
        for (unsigned y = 0; y < 7U; ++y) {
            const uint16_t *row = g_screen[19U + y];
            for (unsigned x = 0; x < 5U; ++x)
                assert((row[4U + i * 6U + x] != row[0]) == !!(digit[y] & (16U >> x)));
        }
    }
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && !painted);
    g_snap.binding.state = XIAOTAI_UI_BIND_PENDING_CONFIRM;
    g_snap.binding.generation = 73U;
    g_next_input.keys = XIAOTAI_LIVE_KEY_PRESSED;
    g_post_count = 0;
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && painted && acted);
    assert(g_post_count == 1 && g_last_post.action == XIAOTAI_UI_BIND_CONFIRM && g_last_post.generation == 73U);
    assert(!screen.shown.lines[1].text[0]);
    g_next_input.keys = XIAOTAI_LIVE_KEY_RELEASED;
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && !acted && g_post_count == 1);
    g_snap = (xiaotai_ui_snapshot_t){.resident = 1, .call = {.ringing = 1, .generation = 81}};
    g_next_input.keys = XIAOTAI_LIVE_KEY_PRESSED;
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && painted && acted);
    assert(g_last_post.action == XIAOTAI_UI_ANSWER && g_last_post.generation == 81U);
    xiaotai_live_ui_reset();
}

static void test_volume_edges(void)
{
    xiaotai_live_ui_reset();
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0;
    const xiaotai_live_display_t keyed = {.poll = asm_poll_cb};
    assert(xiaotai_live_ui_install(&keyed) == XIAOTAI_OK);
    bool acted = false;
    g_snap = (xiaotai_ui_snapshot_t){.volume_percent = 50};
    const uint32_t up = XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, down = XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED;
    g_next_input = (xiaotai_live_input_t){.keys = up};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_last_post.action == XIAOTAI_UI_SET_OUTPUT && g_last_post.value == 60);
    g_next_input.keys = down;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && g_last_post.value == 40);
    g_snap.volume_percent = 5;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && g_last_post.value == 0);
    g_snap.volume_percent = 95;
    g_next_input.keys = up;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && g_last_post.value == 100);
    g_next_input.keys = up | down;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && !acted);
    g_next_input.keys = XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && !acted);
    g_snap.muted = 1;
    g_next_input.keys = down;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && !acted && g_post_count == 4);
    g_snap.muted = 0;
    g_post_busy_left = 1;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && !acted);
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 901;
    g_post_busy_left = 1;
    g_next_input.keys = XIAOTAI_LIVE_KEY_RELEASED | up;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY);
    g_next_input.keys = 0;
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 901);
    xiaotai_live_ui_reset();
}

static void poll_keys_at(xiaotai_live_screen_t *screen, uint32_t keys, bool *acted_out)
{
    bool acted = false;
    g_next_input = (xiaotai_live_input_t){.keys = keys};
    assert(xiaotai_live_ui_poll_input(screen, NULL, &acted) == XIAOTAI_OK);
    if (acted_out) *acted_out = acted;
}

static void test_declared_keys_validation_and_zero_response(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    g_now_us = 1000000;

    /* Invalid: CAP_* declared with poll == NULL must fail with INVALID_ARG. */
    xiaotai_live_display_t bad = {
        .present = NULL,
        .poll = NULL,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN,
    };
    assert(xiaotai_live_ui_install(&bad) == XIAOTAI_ERR_INVALID_ARG);
    /* Invalid: CAP_* without EXPLICIT bit must fail with INVALID_ARG. */
    bad = (xiaotai_live_display_t){
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAP_MAIN,
    };
    assert(xiaotai_live_ui_install(&bad) == XIAOTAI_ERR_INVALID_ARG);
    /* Invalid: unknown bits above bit 7 must fail with INVALID_ARG. */
    bad = (xiaotai_live_display_t){
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | (1U << 8),
    };
    assert(xiaotai_live_ui_install(&bad) == XIAOTAI_ERR_INVALID_ARG);

    /* Valid: headless keyless board with EXPLICIT alone (keys: []) and poll == NULL. */
    const xiaotai_live_display_t keyless_no_poll = {
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT,
    };
    assert(xiaotai_live_ui_install(&keyless_no_poll) == XIAOTAI_OK);
    xiaotai_live_ui_reset();

    /* Explicit keyless board (EXPLICIT alone, poll != NULL): ALL key edges ignored. */
    const xiaotai_live_display_t keyless = {
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT,
    };
    assert(xiaotai_live_ui_install(&keyless) == XIAOTAI_OK);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.resident = 1U;
    g_snap.online = 1U;
    g_snap.volume_percent = 50U;
    g_snap.contacts_generation = 12U;
    bool acted = true;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_VOL_UP_PRESSED |
                           XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED | XIAOTAI_LIVE_KEY_PTT_PRESSED |
                           XIAOTAI_LIVE_KEY_CALL_PRESSED | XIAOTAI_LIVE_KEY_AUX1_PRESSED |
                           XIAOTAI_LIVE_KEY_AUX2_PRESSED, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED | XIAOTAI_LIVE_KEY_VOL_UP_RELEASED |
                           XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED | XIAOTAI_LIVE_KEY_PTT_RELEASED |
                           XIAOTAI_LIVE_KEY_CALL_RELEASED | XIAOTAI_LIVE_KEY_AUX1_RELEASED |
                           XIAOTAI_LIVE_KEY_AUX2_RELEASED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    xiaotai_live_ui_reset();

    /* Declared only main + aux1 + aux2: aux1/aux2 and undeclared ptt/call/vol_* produce zero response. */
    const xiaotai_live_display_t main_and_aux = {
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_AUX1 | XIAOTAI_LIVE_KEY_CAP_AUX2,
    };
    assert(xiaotai_live_ui_install(&main_and_aux) == XIAOTAI_OK);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED |
                           XIAOTAI_LIVE_KEY_PTT_PRESSED | XIAOTAI_LIVE_KEY_CALL_PRESSED |
                           XIAOTAI_LIVE_KEY_AUX1_PRESSED | XIAOTAI_LIVE_KEY_AUX2_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED |
                           XIAOTAI_LIVE_KEY_PTT_RELEASED | XIAOTAI_LIVE_KEY_CALL_RELEASED |
                           XIAOTAI_LIVE_KEY_AUX1_RELEASED | XIAOTAI_LIVE_KEY_AUX2_RELEASED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    xiaotai_live_ui_reset();
}

static void test_gesture_short_double_long_and_debounce(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    g_now_us = 2000000;

    const xiaotai_live_display_t single_key = {
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN,
    };
    assert(xiaotai_live_ui_install(&single_key) == XIAOTAI_OK);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.resident = 1U;
    g_snap.online = 1U;

    /* 1. Sub-debounce glitch (< 20ms) and unpaired leading RELEASED are ignored. */
    bool acted = false;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(10U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);

    /* 2. Idle main short press fires AI_START only after 320ms double-click window expires. */
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(300U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(40U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_AI_START);

    /* 3. Without a CALL key, an unsynced shortcut must not fall through to room join. */
    g_post_count = 0U;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(120U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);

    /* 4. Active AI: short -> AI_INTERRUPT, empty-book double -> no action, 700ms long -> AI_STOP. */
    g_snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.ai.generation = 41U;
    g_snap.ai_phase = XIAOTAI_UI_AI_SPEAKING;
    g_snap.actions = UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT;
    g_post_count = 0U;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(340U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_AI_INTERRUPT &&
           g_last_post.generation == 41U);

    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(100U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);

    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(680U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(20U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_AI_STOP &&
           g_last_post.generation == 41U);
    advance_ms(100U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 1U);

    /* 5. Ringing call: double-click rejects without answering; 0.7s long rejects; short answers. */
    g_snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    g_snap.call.ringing = 1U;
    g_snap.call.state = XIAOTAI_UI_CALL_RINGING;
    g_snap.call.generation = 52U;
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(100U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_REJECT &&
           g_last_post.generation == 52U);

    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(700U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_REJECT);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 1U);

    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(340U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ANSWER &&
           g_last_post.generation == 52U);

    /* 6. In-call short press hangs up on release (all layouts). */
    g_snap.call.ringing = 0U;
    g_snap.call.state = XIAOTAI_UI_CALL_TALKING;
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_HANGUP &&
           g_last_post.generation == 52U);

    xiaotai_live_ui_reset();
}

static void test_room_unconfigured_ptt_and_no_leave(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    g_now_us = 3000000;

    const xiaotai_live_display_t single_key = {
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN,
    };
    assert(xiaotai_live_ui_install(&single_key) == XIAOTAI_OK);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.resident = 1U;
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 77U;

    /* 1. Holding main < 250ms does NOT open mic; releasing does not post LISTEN. */
    bool acted = false;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(240U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(340U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);

    /* 2. Holding main >= 250ms opens mic (ROOM_TALK), releasing closes mic (ROOM_LISTEN) with BUSY retry. */
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(250U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK &&
           g_last_post.generation == 77U);
    g_snap.ptt = 1U;

    g_post_busy_left = 1U;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && !acted && g_post_count == 1U);

    advance_ms(20U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 2U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN &&
           g_last_post.generation == 77U);
    g_snap.ptt = 0U;

    /* 2b. Snapshot BUSY on room main release still retries ROOM_LISTEN and allows next press! */
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(250U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 3U && g_last_post.action == XIAOTAI_UI_ROOM_TALK);
    g_snap.ptt = 1U;
    g_snap_err = XIAOTAI_ERR_BUSY;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && !acted);
    g_snap_err = XIAOTAI_OK;
    advance_ms(20U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 4U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN &&
           g_last_post.generation == 77U);
    g_snap.ptt = 0U;

    /* 3. Quick double-click (< 250ms press, <= 320ms gap) neither leaves nor opens the mic. */
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(80U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(120U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(80U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 0U && g_snap.room.generation == 77U);

    xiaotai_live_ui_reset();
}

static void test_idle_3s_reprovision_and_10s_rescue_disambiguation(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    g_now_us = 4000000;
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.resident = 1U;
    g_snap.online = 1U;

    /* --- A. Single-key board (no vol_up) --- */
    const xiaotai_live_display_t single_key = {
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN,
    };
    assert(xiaotai_live_ui_install(&single_key) == XIAOTAI_OK);
    bool acted = false;

    /* A1. Hold 0.7s..2.99s and release -> NO action (no 0.7s room join, no short press, no reprovision). */
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(2980U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);

    /* A2. Hold >= 3s and < 10s -> does NOT fire at 3s while held; fires REPROVISION on release! */
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(3000U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(2000U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_REPROVISION &&
           g_last_post.generation == 0U);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 1U);

    /* A3. Hold continuously to 10s -> NEVER fires REPROVISION at 3s; fires FACTORY_RESET immediately at 10s;
     * subsequent release emits NOTHING! */
    g_post_count = 0U;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(3000U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(6980U); /* t = 9980ms */
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(20U); /* t = 10000ms */
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_FACTORY_RESET &&
           g_last_post.generation == 0U);
    advance_ms(500U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 1U);
    xiaotai_live_ui_reset();

    /* --- B. Multi-key board (has vol_up + vol_down) --- */
    const xiaotai_live_display_t multi_key = {
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN,
    };
    assert(xiaotai_live_ui_install(&multi_key) == XIAOTAI_OK);
    g_snap.volume_percent = 50U;

    /* B1. Multi-key: vol_up hold 3s in IDLE triggers REPROVISION (and never bumps volume on release). */
    g_post_count = 0U;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, &acted);
    advance_ms(2980U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(20U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_REPROVISION);
    advance_ms(200U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, &acted);
    assert(!acted && g_post_count == 1U);

    /* B2. Multi-key: main hold 3s..9.9s and release does NOT trigger REPROVISION! */
    g_post_count = 0U;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(4000U);
    poll_keys_at(NULL, 0U, &acted);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);

    /* B3. Multi-key: main hold 10s triggers FACTORY_RESET and suppresses release. */
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(10000U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_FACTORY_RESET);
    advance_ms(200U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 1U);

    /* B4. Non-idle (e.g. in call): vol_up hold 3s does NOT trigger REPROVISION. */
    g_snap.call.state = XIAOTAI_UI_CALL_TALKING;
    g_snap.call.generation = 66U;
    g_post_count = 0U;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, &acted);
    advance_ms(3200U);
    poll_keys_at(NULL, 0U, &acted);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);

    xiaotai_live_ui_reset();
}

static void hold_main(uint32_t ms, bool *acted)
{
    bool now = false;
    *acted = false;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &now);
    *acted |= now;
    for (uint32_t t = 0U; t < ms; t += 20U) {
        advance_ms(20U);
        poll_keys_at(NULL, 0U, &now);
        *acted |= now;
    }
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &now);
    *acted |= now;
    advance_ms(400U); /* past the double-click window */
    poll_keys_at(NULL, 0U, &now);
    *acted |= now;
}

/* A board with one key and no touch: every binding page has a way out by key. */
static void test_binding_page_keys(void)
{
    static const xiaotai_live_display_t single_key = {
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN,
    };
    static const struct {
        uint8_t state, provisioning;
        unsigned click, hold_3s, hold_10s; /* expected action, 0 for none */
    } cases[] = {
        {XIAOTAI_UI_UNBOUND, XIAOTAI_UI_SETUP_OFF, XIAOTAI_UI_BIND_RETRY, XIAOTAI_UI_REPROVISION,
         XIAOTAI_UI_FACTORY_RESET}, /* cancelled */
        {XIAOTAI_UI_UNBOUND, XIAOTAI_UI_SETUP_OFF, 0U, XIAOTAI_UI_REPROVISION,
         XIAOTAI_UI_FACTORY_RESET}, /* cancelled, retry temporarily disabled */
        {XIAOTAI_UI_BIND_FAILED, XIAOTAI_UI_SETUP_OFF, XIAOTAI_UI_BIND_RETRY, XIAOTAI_UI_REPROVISION,
         XIAOTAI_UI_FACTORY_RESET},
        {XIAOTAI_UI_BIND_SAVE_FAILED, XIAOTAI_UI_SETUP_OFF, XIAOTAI_UI_BIND_RETRY, XIAOTAI_UI_REPROVISION,
         XIAOTAI_UI_FACTORY_RESET},
        /* A click does not cancel a valid code. */
        {XIAOTAI_UI_BIND_WAITING, XIAOTAI_UI_SETUP_OFF, 0U, XIAOTAI_UI_REPROVISION, XIAOTAI_UI_FACTORY_RESET},
        /* Not while the identity is written, nor while Wi-Fi is being set up. */
        {XIAOTAI_UI_BIND_SAVING, XIAOTAI_UI_SETUP_OFF, 0U, 0U, 0U},
        {XIAOTAI_UI_BIND_FAILED, XIAOTAI_UI_SETUP_WAITING, 0U, 0U, 0U},
    };
    for (size_t i = 0U; i < sizeof cases / sizeof cases[0]; ++i) {
        const unsigned want[] = {cases[i].click, cases[i].hold_3s, cases[i].hold_10s};
        const uint32_t held[] = {100U, 3500U, 10200U};
        for (size_t k = 0U; k < 3U; ++k) {
            xiaotai_live_ui_reset();
            g_fw_active = false;
            g_snap_err = g_poll_err = XIAOTAI_OK;
            g_post_busy_left = g_post_count = 0U;
            g_now_us = 4000000;
            memset(&g_snap, 0, sizeof g_snap);
            g_snap.binding.generation = 9U;
            g_snap.binding.state = cases[i].state;
            if (cases[i].click == XIAOTAI_UI_BIND_RETRY) g_snap.actions = UINT64_C(1) << XIAOTAI_UI_BIND_RETRY;
            g_snap.provisioning = cases[i].provisioning;
            assert(xiaotai_live_ui_install(&single_key) == XIAOTAI_OK);
            bool acted = false;
            hold_main(held[k], &acted);
            assert(acted == (want[k] != 0U) && g_post_count == (want[k] ? 1U : 0U));
            if (want[k]) {
                assert(g_last_post.action == want[k]);
                assert(g_last_post.generation == (want[k] == XIAOTAI_UI_BIND_RETRY ? 9U : 0U));
            }
        }
    }
    xiaotai_live_ui_reset();

    /* The other keys keep to the standby holds and start nothing here. */
    static const xiaotai_live_display_t keys = {
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN | XIAOTAI_LIVE_KEY_CAP_PTT |
                         XIAOTAI_LIVE_KEY_CAP_CALL | XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN,
    };
    g_post_count = 0U;
    g_snap.provisioning = XIAOTAI_UI_SETUP_OFF;
    g_snap.contacts_generation = 5U;
    assert(xiaotai_live_ui_install(&keys) == XIAOTAI_OK);
    bool acted = false;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PTT_PRESSED, &acted);
    advance_ms(100U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PTT_RELEASED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_PRESSED, &acted);
    advance_ms(100U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_RELEASED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(g_post_count == 0U);

    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, &acted);
    advance_ms(3000U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_REPROVISION);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);

    g_post_count = 0U;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, &acted);
    advance_ms(5000U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_FACTORY_RESET);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, &acted);
    xiaotai_live_ui_reset();
}

static void test_combo_vol_up_down_suppresses_single_keys_and_rescues(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    g_now_us = 5000000;
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.resident = 1U;
    g_snap.volume_percent = 50U;

    const xiaotai_live_display_t multi_key = {
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN,
    };
    assert(xiaotai_live_ui_install(&multi_key) == XIAOTAI_OK);
    bool acted = false;

    /* 1. Staggered vol_up + vol_down held 3.5s (past 3s vol_up reprovision!) then released one-by-one:
     * MUST NOT fire volume change, MUST NOT fire REPROVISION, MUST NOT fire FACTORY_RESET (< 5s). */
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, &acted);
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, &acted);
    advance_ms(3500U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, &acted);
    advance_ms(200U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);

    /* 2. After both released, single vol_up short press works immediately on release. */
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_SET_OUTPUT &&
           g_last_post.value == 60U);

    /* 3. vol_up + vol_down held >= 5s in IDLE fires FACTORY_RESET once and suppresses all releases. */
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, &acted);
    advance_ms(3000U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(1980U); /* 4980ms */
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(20U); /* 5000ms */
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_FACTORY_RESET);
    advance_ms(100U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, &acted);
    advance_ms(100U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, &acted);
    assert(!acted && g_post_count == 1U);

    xiaotai_live_ui_reset();
}

static void test_independent_ptt_and_call_keys(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    g_now_us = 6000000;

    const xiaotai_live_display_t full_keys = {
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN |
                         XIAOTAI_LIVE_KEY_CAP_PTT | XIAOTAI_LIVE_KEY_CAP_CALL,
    };
    assert(xiaotai_live_ui_install(&full_keys) == XIAOTAI_OK);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.resident = 1U;
    g_snap.online = 1U;
    g_snap.contacts_generation = 88U;
    bool acted = false;

    /* 1. Independent ptt in IDLE: short press never joins a room. */
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PTT_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PTT_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);

    /* 2. Independent ptt in active room: 0ms latency ROOM_TALK on press, immediate ROOM_LISTEN on release (with BUSY retry). */
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 91U;
    g_post_count = 0U;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PTT_PRESSED, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK &&
           g_last_post.generation == 91U);
    g_snap.ptt = 1U;

    g_post_busy_left = 1U;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PTT_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && !acted);
    advance_ms(20U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 2U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN &&
           g_last_post.generation == 91U);
    g_snap.ptt = 0U;

    /* When independent ptt is declared, main hold in room does NOT open mic; unconfigured double-click stays inert. */
    g_post_count = 0U;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(100U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 0U && g_snap.room.generation == 91U);

    /* Without a shortcut policy a key must not place a call. */
    g_snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);

    /* 4. Independent call key: RINGING double -> REJECT, 0.7s long -> REJECT, short -> ANSWER. */
    g_snap.call.ringing = 1U;
    g_snap.call.state = XIAOTAI_UI_CALL_RINGING;
    g_snap.call.generation = 95U;
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_RELEASED, &acted);
    advance_ms(100U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_RELEASED, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_REJECT &&
           g_last_post.generation == 95U);

    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_PRESSED, &acted);
    advance_ms(700U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_REJECT);
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_RELEASED, &acted);
    assert(!acted && g_post_count == 1U);

    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_RELEASED, &acted);
    advance_ms(340U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ANSWER &&
           g_last_post.generation == 95U);

    /* 5. Independent call key: IN_CALL short -> HANGUP. */
    g_snap.call.ringing = 0U;
    g_snap.call.state = XIAOTAI_UI_CALL_TALKING;
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_RELEASED, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_HANGUP &&
           g_last_post.generation == 95U);

    xiaotai_live_ui_reset();
}

static void test_busy_release_preemption_cross_room_and_bg_retry(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    g_now_us = 8000000;

    const xiaotai_live_display_t single_key = {
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN,
    };
    assert(xiaotai_live_ui_install(&single_key) == XIAOTAI_OK);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.resident = 1U;
    g_snap.online = 1U;
    bool acted = false;

    /* 1. [P0-1a] IDLE short press whose RELEASED lands on snapshot BUSY:
     * resting for 11s afterwards MUST NEVER fire FACTORY_RESET, REPROVISION, or ROOM_TALK! */
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(60U);
    g_snap_err = XIAOTAI_ERR_BUSY;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && !acted);
    g_snap_err = XIAOTAI_OK;
    for (unsigned step_i = 0U; step_i < 22U; ++step_i) {
        advance_ms(500U);
        poll_keys_at(NULL, 0U, &acted);
        assert(!acted && g_post_count == 0U);
    }

    /* 2. [P0-1a] ROOM_ACTIVE short press whose RELEASED lands on snapshot BUSY:
     * resting for 11s afterwards MUST NEVER open mic (ROOM_TALK)! */
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 501U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    g_snap_err = XIAOTAI_ERR_BUSY;
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && !acted);
    g_snap_err = XIAOTAI_OK;
    advance_ms(300U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(10700U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);

    /* 3. [P0-1b] Incoming call preemption while holding room PTT MUST immediately post ROOM_LISTEN
     * (with BUSY retry), and subsequent key release MUST NOT answer the call or double-post. */
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(250U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK &&
           g_last_post.generation == 501U);
    g_snap.ptt = 1U;
    g_snap.call.ringing = 1U;
    g_snap.call.state = XIAOTAI_UI_CALL_RINGING;
    g_snap.call.generation = 601U;
    g_post_busy_left = 1U;
    advance_ms(20U);
    g_next_input = (xiaotai_live_input_t){0};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && !acted && g_post_count == 1U);
    advance_ms(20U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 2U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN &&
           g_last_post.generation == 501U);
    g_snap.ptt = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 2U);
    g_snap.call.ringing = 0U;
    g_snap.call.state = XIAOTAI_UI_CALL_IDLE;

    /* 4. [P1-1] Cross-room generation switch while holding PTT MUST NOT release new room's mic! */
    g_post_count = 0U;
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 701U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(250U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK &&
           g_last_post.generation == 701U);
    /* Room switches directly to gen 702 (with ptt=1 in new room) before user releases old hold. */
    g_snap.room.generation = 702U;
    g_snap.ptt = 1U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 1U);
    advance_ms(40U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 1U);

    /* 4b. [P1-1] Snapshot BUSY during release of gen 702 hold, then room switches to gen 703 ->
     * pending release MUST stay bound to gen 702 and MUST NOT release gen 703! */
    g_post_count = 0U;
    g_snap.ptt = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(250U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK &&
           g_last_post.generation == 702U);
    g_snap_err = XIAOTAI_ERR_BUSY;
    advance_ms(40U);
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && !acted);
    g_snap_err = XIAOTAI_OK;
    g_snap.room.generation = 703U;
    g_snap.ptt = 1U;
    advance_ms(20U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 1U);

    /* 5. [P1-2] live_ui_app_foreground(false) MUST preserve pending unconfirmed BUSY release retry
     * even when snap.ptt has not echoed 1 yet! */
    xiaotai_live_ui_reset();
    const xiaotai_live_display_t key_disp = {
        .width = W,
        .height = H,
        .strip_rows = ROWS,
        .swap_bytes = false,
        .present = asm_present_cb,
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN,
    };
    assert(xiaotai_live_ui_install(&key_disp) == XIAOTAI_OK);
    xiaotai_application_t app = {0};
    assert(xiaotai_live_ui_app(&app) == XIAOTAI_OK);
    assert(app.init() == XIAOTAI_OK);

    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 901U;
    g_snap.online = 1U;
    g_snap.resident = 1U;
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 801U;
    g_snap.ptt = 0U; /* TALK queued in FIFO, not echoed in snapshot yet */
    g_fw_active = true;
    app.start();

    /* Arm pending BUSY release via physical main hold + BUSY release while snap.ptt == 0. */
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(250U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK &&
           g_last_post.generation == 801U);
    g_post_busy_left = 2U;
    advance_ms(20U);
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && !acted && g_post_count == 1U);

    /* Background/screen-off fires while snap.ptt is STILL 0 and queue is STILL BUSY (1 left).
     * MUST NOT drop pending release! */
    app.foreground(false);
    assert(g_post_count == 1U);
    /* Next timer tick retries and delivers ROOM_LISTEN(801)! */
    assert(g_last_timer_fn != NULL);
    g_next_input = (xiaotai_live_input_t){0};
    advance_ms(20U);
    g_last_timer_fn(g_last_timer_ctx);
    assert(g_post_count == 2U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 801U);

    g_fw_active = false;
    xiaotai_live_ui_reset();
}

static void test_room_press_generation_and_background(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    g_now_us = 12000000;

    const xiaotai_live_display_t key_disp = {
        .width = W,
        .height = H,
        .strip_rows = ROWS,
        .swap_bytes = false,
        .present = asm_present_cb,
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN,
    };
    assert(xiaotai_live_ui_install(&key_disp) == XIAOTAI_OK);
    xiaotai_live_screen_t screen;
    assert(xiaotai_live_ui_bind_screen(&screen, g_strip) == XIAOTAI_OK);

    bool acted;
    g_snap = (xiaotai_ui_snapshot_t){.online = 1, .resident = 1};
    /* Memo 2a: Cross-room generation switch while main is held <250ms MUST NOT trigger ROOM_TALK
     * in the new room! */
    g_post_count = 0U;
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 910U;
    g_snap.ptt = 0U;
    advance_ms(40U);
    poll_keys_at(&screen, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(100U); /* < 250ms: hold_active is still false */
    g_snap.room.generation = 911U;
    poll_keys_at(&screen, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(200U); /* total 300ms >= 250ms */
    poll_keys_at(&screen, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(40U);
    poll_keys_at(&screen, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);
    /* Fresh press in gen 911 still works normally. */
    advance_ms(40U);
    poll_keys_at(&screen, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(250U);
    poll_keys_at(&screen, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK &&
           g_last_post.generation == 911U);
    advance_ms(40U);
    poll_keys_at(&screen, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(acted && g_post_count == 2U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN &&
           g_last_post.generation == 911U);

    /* Memo 2b: Background/screen-off while main is held <250ms MUST NOT trigger ROOM_TALK
     * while backgrounded OR after returning to foreground! */
    xiaotai_live_ui_reset();
    assert(xiaotai_live_ui_install(&key_disp) == XIAOTAI_OK);
    xiaotai_application_t app = {0};
    assert(xiaotai_live_ui_app(&app) == XIAOTAI_OK);
    assert(app.init() == XIAOTAI_OK);
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 920U;
    g_snap.ptt = 0U;
    g_fw_active = true;
    app.start();
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(100U); /* < 250ms */
    app.foreground(false);
    advance_ms(160U); /* 260ms total while backgrounded */
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    app.foreground(true);
    advance_ms(100U); /* 360ms total after returning foreground */
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);

    /* Memo 3 (live_screen integration): Transient no-edge snapshot BUSY during IDLE vol_up+vol_down
     * combo MUST preserve the 5s rescue timer and still post XIAOTAI_UI_FACTORY_RESET! */
    g_snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    g_snap.room.generation = 0U;
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(2000U);
    g_snap_err = XIAOTAI_ERR_BUSY;
    g_next_input = (xiaotai_live_input_t){0};
    assert(xiaotai_live_ui_poll_input(NULL, NULL, &acted) == XIAOTAI_ERR_BUSY && !acted);
    g_snap_err = XIAOTAI_OK;
    advance_ms(3000U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_FACTORY_RESET &&
           g_last_post.generation == 0U);
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, &acted);
    assert(!acted && g_post_count == 1U);

    g_fw_active = false;
    xiaotai_live_ui_reset();
}

/* An answered call keeps ringing set until it talks (ui_contract.h). Until then the answer is no longer open and
 * the only call action left is HANGUP, on every panel and key set. */
static void call_install(xiaotai_live_screen_t *screen, uint16_t width, uint16_t height, uint32_t declared_keys)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    const xiaotai_live_display_t disp = {.width = width, .height = height, .strip_rows = 8U,
                                         .present = asm_present_cb, .poll = asm_poll_cb,
                                         .declared_keys = declared_keys};
    assert(xiaotai_live_ui_install(&disp) == XIAOTAI_OK);
    assert(xiaotai_live_ui_bind_screen(screen, g_strip) == XIAOTAI_OK);
}

static void call_show(xiaotai_live_screen_t *screen, uint8_t state, uint8_t ringing, uint64_t generation)
{
    const uint64_t revision = g_snap.revision + 1U;
    g_snap = (xiaotai_ui_snapshot_t){.revision = revision, .resident = 1U, .online = 1U, .volume_percent = 50U,
        .call = {.state = state, .ringing = ringing, .incoming = ringing, .generation = generation,
                 .peer = "Kitchen"}};
    if (!screen) return;
    bool painted;
    assert(xiaotai_live_screen_draw(screen, &painted) == XIAOTAI_OK);
}

/* Actions sent by one poll. */
static unsigned call_poll(xiaotai_live_screen_t *screen, xiaotai_live_input_t input)
{
    const unsigned before = g_post_count;
    bool acted = false;
    g_next_input = input;
    assert(xiaotai_live_ui_poll_input(screen, NULL, &acted) == XIAOTAI_OK);
    assert(acted == (g_post_count != before));
    return g_post_count - before;
}

/* Actions sent by one short click, up to the end of the double-click window. */
static unsigned call_click(uint32_t pressed, uint32_t released)
{
    advance_ms(400U);
    unsigned sent = call_poll(NULL, (xiaotai_live_input_t){.keys = pressed});
    advance_ms(60U);
    sent += call_poll(NULL, (xiaotai_live_input_t){.keys = released});
    advance_ms(XIAOTAI_KEY_DOUBLE_WINDOW_MS);
    return sent + call_poll(NULL, (xiaotai_live_input_t){0});
}

static bool call_sent(uint8_t action, uint64_t generation)
{
    return g_last_post.action == action && g_last_post.generation == generation && !g_last_post.value;
}

static unsigned main_double_click(void)
{
    const unsigned before = g_post_count;
    for (unsigned i = 0; i < 2; ++i) {
        advance_ms(100U);
        assert(!call_poll(NULL, (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED}));
        advance_ms(60U);
        const unsigned sent = call_poll(NULL, (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED});
        assert(sent <= i);
    }
    advance_ms(XIAOTAI_KEY_DOUBLE_WINDOW_MS);
    assert(!call_poll(NULL, (xiaotai_live_input_t){0}));
    return g_post_count - before;
}

static void test_ai_main_double_click(void)
{
    const xiaotai_product_policy_t *saved = fixture_policy;
    const uint32_t keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN;
    xiaotai_live_screen_t screen;
    g_snap = (xiaotai_ui_snapshot_t){
        .resident = true, .online = true, .contacts_generation = 88U,
        .ai = {.state = XIAOTAI_UI_SESSION_ACTIVE, .generation = 41U},
        .ai_phase = XIAOTAI_UI_AI_SPEAKING, .wechat_count = XIAOTAI_FEATURE_WECHAT, .device_count = 2,
        .actions = (UINT64_C(1) << XIAOTAI_UI_AI_STOP) | (UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT) |
                   (UINT64_C(1) << XIAOTAI_UI_DIAL) | (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL) |
                   (UINT64_C(1) << XIAOTAI_UI_VIDEO_DIAL) | (UINT64_C(1) << XIAOTAI_UI_WECHAT_VIDEO_DIAL),
    };
    fixture_policy = &g_xiaotai_product_policy;
    call_install(&screen, W, H, keys);
    if (XIAOTAI_FEATURE_WECHAT) {
        assert(main_double_click() == 1 && call_sent(XIAOTAI_UI_WECHAT_AUDIO_DIAL, 88U));
        g_snap.actions &= ~(UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    }
    g_snap.ai_phase = XIAOTAI_UI_AI_THINKING;
    assert(main_double_click() == 1 && g_last_post.action == XIAOTAI_UI_DIAL);
    assert(g_last_post.value == 1 && g_last_post.generation == 88U);
    g_snap.wechat_count = 0;
    g_snap.actions &= ~(UINT64_C(1) << XIAOTAI_UI_DIAL);
    assert(!main_double_click());
    g_snap.actions |= (UINT64_C(1) << XIAOTAI_UI_DIAL) | (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    g_snap.ai_phase = XIAOTAI_UI_AI_LISTENING;
    g_snap.device_count = 1; /* Only the offline device remains. */
    assert(!main_double_click());
    g_snap.device_count = 0;
    assert(!main_double_click());
    g_snap.device_count = 2;
    g_snap.ai.state = XIAOTAI_UI_SESSION_ENDING;
    assert(!main_double_click());
    g_snap.ai.state = XIAOTAI_UI_SESSION_CONNECTING;
    assert(main_double_click() == 1 && call_sent(XIAOTAI_UI_AI_STOP, 41U));
    xiaotai_live_ui_reset();
    fixture_policy = saved;
    call_install(&screen, W, H, keys);
    g_snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    assert(!main_double_click());
    xiaotai_live_ui_reset();
}

static void test_idle_main_double_click(void)
{
    const xiaotai_product_policy_t *saved = fixture_policy;
    fixture_policy = &g_xiaotai_product_policy;
    const uint32_t keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                          XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN;
    for (unsigned has_call = 0; has_call < 2; ++has_call) {
        xiaotai_live_screen_t screen;
        call_install(&screen, W, H, keys | (has_call ? XIAOTAI_LIVE_KEY_CAP_CALL | XIAOTAI_LIVE_KEY_CAP_PTT : 0U));
        g_snap = (xiaotai_ui_snapshot_t){.resident = true, .online = true, .contacts_generation = 88U,
            .actions = (UINT64_C(1) << XIAOTAI_UI_DIAL) | (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL)};
        for (unsigned click = 0; click < 2; ++click) {
            advance_ms(120U);
            assert(!call_poll(NULL, (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED}));
            advance_ms(60U);
            call_poll(NULL, (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED});
        }
        assert(g_post_count == XIAOTAI_FEATURE_WECHAT);
        if (XIAOTAI_FEATURE_WECHAT) assert(call_sent(XIAOTAI_UI_WECHAT_AUDIO_DIAL, 88U));
        g_snap.device_count = 2;
        g_snap.wechat_count = XIAOTAI_FEATURE_WECHAT;
        for (unsigned n = 0; n < 2; ++n) {
            for (unsigned click = 0; click < 2; ++click) {
                advance_ms(120U);
                assert(!call_poll(NULL, (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED}));
                advance_ms(60U);
                assert(call_poll(NULL, (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED}) == click);
            }
            assert(g_last_post.action == (g_snap.wechat_count ? XIAOTAI_UI_WECHAT_AUDIO_DIAL : XIAOTAI_UI_DIAL));
            assert(g_last_post.generation == 88U && g_last_post.value == !g_snap.wechat_count);
            g_snap.wechat_count = 0;
        }
        advance_ms(XIAOTAI_KEY_DOUBLE_WINDOW_MS);
        assert(!call_poll(NULL, (xiaotai_live_input_t){0}));
        if (has_call) {
            assert(call_click(XIAOTAI_LIVE_KEY_CALL_PRESSED, XIAOTAI_LIVE_KEY_CALL_RELEASED) == 1);
            assert(g_last_post.action == XIAOTAI_UI_DIAL && g_last_post.value == 1);
            assert(call_click(XIAOTAI_LIVE_KEY_PTT_PRESSED, XIAOTAI_LIVE_KEY_PTT_RELEASED) == 0);
        }
        if (XIAOTAI_FEATURE_ROOM) {
            g_snap.room = (xiaotai_ui_session_t){.state = XIAOTAI_UI_SESSION_ACTIVE, .generation = 92};
            g_snap.actions = (UINT64_C(1) << XIAOTAI_UI_ROOM_TALK) | (UINT64_C(1) << XIAOTAI_UI_ROOM_LISTEN);
            for (unsigned click = 0; click < 2; ++click) {
                advance_ms(80);
                assert(call_poll(NULL, (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED}) == 1);
                assert(call_sent(XIAOTAI_UI_ROOM_TALK, 92));
                advance_ms(40);
                assert(call_poll(NULL, (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED}) == 1);
                assert(call_sent(XIAOTAI_UI_ROOM_LISTEN, 92));
            }
        }
        xiaotai_live_ui_reset();
    }
    fixture_policy = saved;
}

static void test_answered_call_hangs_up_by_key(void)
{
    static const uint32_t keys[][2] = {{XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED},
                                       {XIAOTAI_LIVE_KEY_CALL_PRESSED, XIAOTAI_LIVE_KEY_CALL_RELEASED}};
    static const uint8_t setup[] = {XIAOTAI_UI_CALL_ANSWERING, XIAOTAI_UI_CALL_CONNECTING};
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    const xiaotai_live_display_t disp = {.poll = asm_poll_cb, .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT |
                                         XIAOTAI_LIVE_KEY_CAP_MAIN | XIAOTAI_LIVE_KEY_CAP_CALL};
    assert(xiaotai_live_ui_install(&disp) == XIAOTAI_OK);
    const xiaotai_live_input_t none = {0};
    for (unsigned k = 0U; k < 2U; ++k) {
        const uint32_t press = keys[k][0], release = keys[k][1];
        for (unsigned i = 0U; i < sizeof setup; ++i) {
            call_show(NULL, XIAOTAI_UI_CALL_RINGING, 1U, 71U);
            assert(call_click(press, release) == 1U && call_sent(XIAOTAI_UI_ANSWER, 71U));
            call_show(NULL, setup[i], 1U, 71U);
            assert(!call_poll(NULL, none));
            assert(call_click(press, release) == 1U && call_sent(XIAOTAI_UI_HANGUP, 71U));

            /* The key went down before the answer took effect: letting go must not end the call. */
            call_show(NULL, XIAOTAI_UI_CALL_RINGING, 1U, 72U);
            advance_ms(400U);
            assert(!call_poll(NULL, (xiaotai_live_input_t){.keys = press}));
            call_show(NULL, setup[i], 1U, 72U);
            advance_ms(60U);
            assert(!call_poll(NULL, (xiaotai_live_input_t){.keys = release}));

            /* The call ends under the finger (peer, failure or timeout), then another one rings: untouched. */
            for (unsigned idle = 0U; idle < 2U; ++idle) {
                call_show(NULL, setup[i], 1U, 73U);
                advance_ms(400U);
                assert(!call_poll(NULL, none) && !call_poll(NULL, (xiaotai_live_input_t){.keys = press}));
                advance_ms(40U);
                if (idle) {
                    call_show(NULL, XIAOTAI_UI_CALL_IDLE, 0U, 73U);
                    assert(!call_poll(NULL, none));
                }
                call_show(NULL, XIAOTAI_UI_CALL_RINGING, 1U, 74U);
                advance_ms(20U);
                assert(!call_poll(NULL, (xiaotai_live_input_t){.keys = release}));
                advance_ms(XIAOTAI_KEY_DOUBLE_WINDOW_MS);
                assert(!call_poll(NULL, none));
            }
        }
    }

    /* Callers without declared keys act on the press itself. The rest of a double click stays harmless. */
    xiaotai_live_ui_reset();
    const xiaotai_live_display_t legacy = {.poll = asm_poll_cb};
    assert(xiaotai_live_ui_install(&legacy) == XIAOTAI_OK);
    const xiaotai_live_input_t press = {.keys = XIAOTAI_LIVE_KEY_PRESSED}, release = {.keys = XIAOTAI_LIVE_KEY_RELEASED};
    for (unsigned i = 0U; i < sizeof setup; ++i) {
        const uint64_t generation = 81U + i;
        call_show(NULL, XIAOTAI_UI_CALL_RINGING, 1U, generation);
        assert(call_poll(NULL, press) == 1U && call_sent(XIAOTAI_UI_ANSWER, generation));
        assert(!call_poll(NULL, release));
        call_show(NULL, setup[i], 1U, generation);
        for (unsigned again = 0U; again < 4U; ++again) {
            advance_ms(150U);
            assert(!call_poll(NULL, press) && !call_poll(NULL, release));
        }
        advance_ms(XIAOTAI_KEY_DOUBLE_WINDOW_MS);
        assert(call_poll(NULL, press) == 1U && call_sent(XIAOTAI_UI_HANGUP, generation));
        assert(!call_poll(NULL, release));
        /* Answered elsewhere: the first press here already hangs up. */
        call_show(NULL, setup[i], 1U, generation + 10U);
        assert(call_poll(NULL, press) == 1U && call_sent(XIAOTAI_UI_HANGUP, generation + 10U));
        assert(!call_poll(NULL, release));
    }
    xiaotai_live_ui_reset();
}

static void test_start_notice(void)
{
    static xiaotai_live_screen_t screen;
    call_install(&screen, W, H, 0);
    g_snap = (xiaotai_ui_snapshot_t){.binding.state = XIAOTAI_UI_BOUND, .resident = 1,
        .actions = UINT64_MAX, .ai_start_error = XIAOTAI_UI_AI_START_ERROR_TIMEOUT, .ai_start_error_seq = 254};
    const char *first = screen.shown.lines[0].text;
    assert(!xiaotai_live_screen_draw(&screen, NULL) && !strcmp(first, "BOUND"));
    g_now_us = ((int64_t)UINT32_MAX - 2000) * 1000;
    g_snap.ai_start_error_seq = 255;
    g_snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_NO_MEMORY;
    assert(!xiaotai_live_screen_draw(&screen, NULL) && !strcmp(first, "AI FAILED"));
    assert(!strcmp(screen.shown.lines[1].text, "LOW MEMORY"));
    advance_ms(3999);
    bool painted;
    assert(!xiaotai_live_screen_draw(&screen, &painted) && !painted && !strcmp(first, "AI FAILED"));
    advance_ms(1);
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted && !strcmp(first, "BOUND"));
    assert(!xiaotai_live_screen_draw(&screen, &painted) && !painted);
    g_snap.ai_start_error_seq = 1;
    assert(!xiaotai_live_screen_draw(&screen, NULL) && !strcmp(first, "AI FAILED"));
    assert(call_poll(&screen, (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED}) == 1);
    assert(call_sent(XIAOTAI_UI_AI_START, 0));
    assert(!xiaotai_live_screen_draw(&screen, NULL) && !strcmp(first, "BOUND"));
    ++g_snap.ai_start_error_seq;
    assert(!xiaotai_live_screen_draw(&screen, NULL) && !strcmp(first, "AI FAILED"));
    g_snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_NONE;
    assert(!xiaotai_live_screen_draw(&screen, NULL) && !strcmp(first, "BOUND"));
    ++g_snap.ai_start_error_seq;
    g_snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_OFFLINE;
    assert(!xiaotai_live_screen_draw(&screen, NULL) && !strcmp(screen.shown.lines[1].text, "OFFLINE"));
    g_snap.call = (xiaotai_ui_call_t){.state = XIAOTAI_UI_CALL_RINGING, .ringing = 1, .generation = 99};
    assert(!xiaotai_live_screen_draw(&screen, NULL) && !strcmp(first, "INCOMING CALL"));
    assert(!xiaotai_live_screen_key(&screen) && call_sent(XIAOTAI_UI_ANSWER, 99));
    g_snap.call = (xiaotai_ui_call_t){0};
    assert(!xiaotai_live_screen_draw(&screen, NULL) && !strcmp(first, "BOUND"));
    static const struct {
        uint8_t reason;
        const char *text;
    } cases[] = {
        {XIAOTAI_UI_AI_START_ERROR_CONNECT, "NO LINK"},
        {XIAOTAI_UI_AI_START_ERROR_TIMEOUT, "TIMEOUT"},
        {XIAOTAI_UI_AI_START_ERROR_MEDIA, "AUDIO FAIL"},
        {XIAOTAI_UI_AI_START_ERROR_RESOURCE, "BUSY"},
        {XIAOTAI_UI_AI_START_ERROR_OTHER, "TRY AGAIN"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        ++g_snap.ai_start_error_seq;
        g_snap.ai_start_error = cases[i].reason;
        assert(!xiaotai_live_screen_draw(&screen, NULL));
        assert(!strcmp(screen.shown.lines[1].text, cases[i].text));
    }
    assert(!call_poll(&screen, (xiaotai_live_input_t){.down = true}));
    assert(!xiaotai_live_screen_draw(&screen, NULL) && !strcmp(first, "BOUND"));
    xiaotai_live_ui_reset();
}

static void test_answered_call_on_small_display(void)
{
    static xiaotai_live_screen_t screen;
    call_install(&screen, 128U, 64U, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);
    call_show(&screen, XIAOTAI_UI_CALL_RINGING, 1U, 91U);
    assert(!strcmp(screen.shown.lines[0].text, "INCOMING CALL"));
    assert(call_click(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED) == 1U && call_sent(XIAOTAI_UI_ANSWER, 91U));
    for (uint8_t state = XIAOTAI_UI_CALL_ANSWERING; state <= XIAOTAI_UI_CALL_CONNECTING; ++state) {
        call_show(&screen, state, 1U, 91U);
        assert(!strcmp(screen.shown.lines[0].text, "CALL CONNECTING") && !strcmp(screen.shown.lines[1].text, "Kitchen"));
        assert(!call_poll(NULL, (xiaotai_live_input_t){0}));
        assert(call_click(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED) == 1U);
        assert(call_sent(XIAOTAI_UI_HANGUP, 91U));
    }

    call_install(&screen, W, H, 0U);
    call_show(&screen, XIAOTAI_UI_CALL_TALKING, 0U, 92U);
    assert(xiaotai_live_screen_key(&screen) == XIAOTAI_OK && call_sent(XIAOTAI_UI_HANGUP, 92U));
    assert(call_poll(&screen, (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED}) == 1U);
    assert(call_sent(XIAOTAI_UI_HANGUP, 92U));
    xiaotai_live_ui_reset();
}

static void test_fallback_bounds(void)
{
    const xiaotai_live_screen_config_t valid = {
        .width = W, .height = H, .strip_rows = ROWS, .strip = g_strip, .present = present_cb,
    };
    xiaotai_live_screen_t screen = {0};
    bool painted = true;
    assert(xiaotai_live_screen_init(NULL, &valid) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_screen_init(&screen, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_screen_draw_snapshot(NULL, &g_snap, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_ERR_INVALID_ARG && !painted);
    assert(xiaotai_live_screen_init(&screen, &valid) == XIAOTAI_OK);
    assert(xiaotai_live_screen_draw_snapshot(&screen, NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_OK && painted);
    const uint32_t presents = screen.presents;
    const struct {
        uint16_t width, height;
        bool eyes;
        xiaotai_err_t error;
    } cases[] = {
        {60, 64, false, XIAOTAI_ERR_INVALID_ARG}, {129, 63, false, XIAOTAI_ERR_INVALID_ARG},
        {60, 65, true, XIAOTAI_ERR_INVALID_ARG}, {129, 64, false, XIAOTAI_ERR_NOT_SUPPORTED},
        {128, 65, false, XIAOTAI_ERR_NOT_SUPPORTED}, {320, 160, true, XIAOTAI_ERR_NOT_SUPPORTED},
        {128, 64, true, XIAOTAI_ERR_NOT_SUPPORTED}, {UINT16_MAX, UINT16_MAX, false, XIAOTAI_ERR_NOT_SUPPORTED},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        xiaotai_live_screen_config_t cfg = valid;
        cfg.width = cases[i].width;
        cfg.height = cases[i].height;
        cfg.dual_eyes = cases[i].eyes;
        assert(xiaotai_live_screen_init(&screen, &cfg) == cases[i].error);
        screen.config = cfg;
        painted = true;
        assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == cases[i].error);
        assert(!painted && screen.presents == presents);
    }
    for (unsigned i = 0; i < 3; ++i) {
        xiaotai_live_screen_config_t cfg = valid;
        if (!i) cfg.present = NULL;
        else if (i == 1) cfg.strip = NULL;
        else cfg.strip_rows = 0;
        assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_ERR_INVALID_ARG);
        screen.config = cfg;
        assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, NULL) == XIAOTAI_ERR_INVALID_ARG);
        assert(screen.presents == presents);
    }
}

static void test_compact_status_priority(void)
{
    xiaotai_live_screen_t screen;
    const xiaotai_live_screen_config_t cfg = {
        .width = W, .height = H, .strip_rows = ROWS, .strip = g_strip, .present = present_cb,
    };
    assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_OK);
    g_snap = (xiaotai_ui_snapshot_t){
        .resident = 1, .online = 1, .binding = {.state = XIAOTAI_UI_BIND_WAITING, .code = "012345"},
        .provisioning = XIAOTAI_UI_SETUP_WAITING, .setup_name = "Test",
        .setup_address = "12345678901234567890123456789012345678901234567",
        .room = {.state = XIAOTAI_UI_SESSION_ACTIVE}, .room_code = "0901", .ptt = 1,
        .ai = {.state = XIAOTAI_UI_SESSION_ACTIVE, .generation = 7}, .ai_text = "Hi",
    };
    const xiaotai_live_screen_line_t *lines = screen.shown.lines;
    const char *const setup[] = {"WI-FI SETUP", "WI-FI CONNECTING", "CHECK WI-FI SETTINGS",
                                 "SAVING WI-FI", "SAVE FAILED - RETRY", "SAVED - RESTARTING"};
    for (unsigned i = 0; i < sizeof setup / sizeof setup[0]; ++i) {
        g_snap.provisioning = XIAOTAI_UI_SETUP_WAITING + i;
        assert(xiaotai_live_screen_draw(&screen, NULL) == XIAOTAI_OK);
        assert(!strcmp(lines[0].text, setup[i]) && !strcmp(lines[1].text, "Test"));
        assert(!strcmp(lines[5].text, "1234567"));
    }
    g_snap.provisioning = XIAOTAI_UI_SETUP_OFF;
    assert(xiaotai_live_screen_draw(&screen, NULL) == XIAOTAI_OK && !strcmp(lines[1].text, "012345"));
    g_snap.binding.state = XIAOTAI_UI_BOUND;
    assert(xiaotai_live_screen_draw(&screen, NULL) == XIAOTAI_OK && !strcmp(lines[0].text, "ROOM TALK"));
    assert(!strcmp(lines[1].text, "0901"));
    g_snap.ptt = 0;
    assert(xiaotai_live_screen_draw(&screen, NULL) == XIAOTAI_OK && !strcmp(lines[0].text, "ROOM"));
    g_snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    assert(xiaotai_live_screen_draw(&screen, NULL) == XIAOTAI_OK && !strcmp(lines[0].text, "AI ACTIVE"));
    assert(!strcmp(lines[1].text, "Hi"));
    g_snap.ai_phase = XIAOTAI_UI_AI_SPEAKING;
    g_snap.actions = UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT;
    assert(xiaotai_live_screen_key(&screen) == XIAOTAI_OK && call_sent(XIAOTAI_UI_AI_INTERRUPT, 7));
    g_snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    assert(xiaotai_live_screen_draw(&screen, NULL) == XIAOTAI_OK && !strcmp(lines[0].text, "BOUND"));
    assert(!strcmp(lines[1].text, "AI IDLE") && strstr(screen.shown.title, "ONLINE"));
}

static xiaotai_err_t capture_binding(const xiaotai_live_screen_area_t *area, const uint16_t *pixels, void *ctx)
{
    assert(!area->x && area->width == *(const uint16_t *)ctx && area->y + area->height <= H);
    for (unsigned r = 0; r < area->height; ++r)
        memcpy(g_screen[area->y + r], pixels + r * area->width, area->width * sizeof *pixels);
    return XIAOTAI_OK;
}

static const xiaotai_product_policy_t omitted;
const xiaotai_product_policy_t *fixture_policy = &omitted;

static const xiaotai_product_policy_t companion = {.branding = {
    .display_name = "小钛", .ap_ssid_prefix = "XiaoTai-", .bind_base_url = "https://xiaotai.chat"}};

static uint32_t binding_pixel_hash(unsigned width, unsigned side)
{
    assert(side <= width && width <= W && side <= H);
    uint32_t hash = 2166136261U;
    for (unsigned y = H - side; y < H; ++y)
        for (unsigned x = 0; x < side; ++x)
            hash = (hash ^ !g_screen[y][(width - side) / 2 + x]) * 16777619U;
    return hash;
}

static void test_remote_binding_screen(void)
{
    fixture_policy = &companion;
    for (uint16_t w = 61; w <= W; ++w) {
        xiaotai_live_screen_t screen;
        const xiaotai_live_screen_config_t cfg = {
            .width = w, .height = H, .strip_rows = 1, .strip = g_strip, .present = capture_binding, .ctx = &w,
        };
        assert(!xiaotai_live_screen_init(&screen, &cfg));
        xiaotai_ui_snapshot_t state = {
            .bind_reason = XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND, .actions = UINT64_C(1) << XIAOTAI_UI_BIND_RETRY,
            .call = {.state = XIAOTAI_UI_CALL_RINGING, .ringing = 1},
        };
        const xiaotai_live_screen_line_t *lines = screen.shown.lines;
        g_strip[w] = 1234;
        assert(!xiaotai_live_screen_draw_snapshot(&screen, &state, NULL));
        assert(!screen.shown.call_visible && !strcmp(lines[0].text, "设备已解绑，"));
        assert(!strcmp(lines[1].text, "正在获取") && !strcmp(lines[2].text, "绑定码"));
        for (unsigned line = 0; line < 3; ++line) {
            unsigned ink = 0;
            for (unsigned y = 13 + line * 16; y < 25 + line * 16; ++y)
                for (unsigned x = 0; x < w; ++x) ink += g_screen[y][x] != 0;
            assert(ink > 80); /* Not a blank band or 5x7 replacement characters. */
        }
        state.binding.generation = 7;
        state.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
        assert(!xiaotai_live_screen_draw_snapshot(&screen, &state, NULL));
        assert(!strncmp(lines[0].text, "BIND CANCE", 10));
        state.binding = (xiaotai_ui_binding_t){.state = XIAOTAI_UI_BIND_WAITING, .code = "004219"};
        state.actions = 0; /* no speech provider */
        state.bind_expiry_known = 1;
        state.bind_remaining_s = 190;
        assert(!xiaotai_live_screen_draw_snapshot(&screen, &state, NULL));
        assert(!strcmp(lines[1].text, "004219") && !strcmp(lines[2].text, "190 S"));
        const unsigned left = (w - 36U) / 2U;
        for (unsigned i = 0; i < 6; ++i) {
            const uint8_t *digit = status_panel_font_glyph(state.binding.code[i]);
            for (unsigned y = 0; y < 7; ++y)
                for (unsigned x = 0; x < 5; ++x)
                    assert(!!g_screen[9+y][left+i*6+x] == !!(digit[y] & (16U >> x)));
        }
        /* Reference QR v3-L, mask 0, byte URL https://xiaotai.chat/bind/qr/open?code=004219 including quiet zone. */
        assert(binding_pixel_hash(w, 37) == UINT32_C(0xbe185819));
        strcpy(state.binding.code, "123456");
        assert(!xiaotai_live_screen_draw_snapshot(&screen, &state, NULL));
        assert(binding_pixel_hash(w, 37) == UINT32_C(0x1e2fde39));
        --state.bind_remaining_s;
        assert(!xiaotai_live_screen_draw_snapshot(&screen, &state, NULL));
        assert(!strcmp(lines[2].text, "189 S") && g_strip[w] == 1234);
    }
    fixture_policy = &omitted;
}

static void test_remote_binding_headless(void)
{
    for (unsigned explicit = 0; explicit < 2; ++explicit) {
        xiaotai_live_ui_reset();
        g_fw_active = false;
        g_snap_err = g_poll_err = XIAOTAI_OK;
        const xiaotai_live_display_t d = {.poll = asm_poll_cb,
            .declared_keys = explicit ? XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN : 0};
        assert(!xiaotai_live_ui_install(&d));
        g_snap = (xiaotai_ui_snapshot_t){.resident = 1, .bind_reason = XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND,
                                        .actions = UINT64_C(1) << XIAOTAI_UI_BIND_RETRY};
        assert(!call_click(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED));
        g_snap.binding.generation = 7;
        assert(!call_click(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED));
        g_snap.binding = (xiaotai_ui_binding_t){.state = XIAOTAI_UI_BIND_WAITING, .code = "004219"};
        g_snap.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
        assert(!call_click(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED));
        assert(!g_allocated);
    }
    xiaotai_live_ui_reset();
}

static void test_branding(void)
{
    /* Independent byte-mode, low ECC, mask 0 pixel references, with quiet zones. */
    static const struct {
        xiaotai_product_policy_t policy;
        unsigned width;
        uint32_t hash;
    } cases[] = {
        {{.branding = {.display_name = "Doorbell", .bind_base_url = "https://d.test///"}}, 37, 0x1f428d7b},
        {{.branding.bind_base_url = "https://doorbell.example.org/"}, 37, 0xd5c1e6d1},
        {{.branding.bind_base_url = "https://care.example.org/01234567890123456789"}, 41, 0x1909629b},
        {{.branding.bind_base_url = "https://care.example.org/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"},
         45, 0x52c79ef3},
        {{.branding.bind_base_url = "https://care.example.org/"
          "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}, 0, 0},
        {{.branding.bind_base_url = "https://d.test/bind"}, 37, 0x1f428d7b},
        {{.branding.bind_base_url = "https://d.test/bind/"}, 37, 0x1f428d7b},
        {{.branding.bind_base_url = "https://d.test/bind/qr"}, 37, 0x1f428d7b},
        {{.branding.bind_base_url = "https://d.test/bind/qr/open"}, 37, 0x1f428d7b},
        {{.branding.bind_base_url = "https://d.test/bind/qr/open/"}, 37, 0x1f428d7b},
        {{.branding.bind_base_url = "https://care.example.org/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}, 45, 0x490cc77f},
        {{.branding.bind_base_url = "https://care.example.org/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}, 0, 0},
        {{.branding.bind_base_url = "https://d.test/binding"}, 37, 0x5614be59},
        {{.branding.bind_base_url = "https://d.test/bind-foo"}, 37, 0xd68f5c59},
        {{.branding.bind_base_url = "https://d.test/bind/qr2"}, 37, 0xde0c7b71},
        {{.branding.bind_base_url = "https://d.test/bind/qr/opening"}, 41, 0x96cc2ec7},
        {{.branding.bind_base_url = "https://d.test/app/bind"}, 37, 0x10c126ab},
        {{.branding.bind_base_url = "https://d.test/app/bind/qr/open"}, 37, 0x10c126ab},
        {{.branding.bind_base_url = "https://bind"}, 37, 0x3fbcfedd},
        {{.branding.bind_base_url = "https://bind/"}, 37, 0x3fbcfedd},
        {{.branding.bind_base_url = "https://bind/qr"}, 37, 0x3fbcfedd},
        {{.branding.bind_base_url = "https://bind/qr/open"}, 37, 0x3fbcfedd},
        {{.branding.bind_base_url = "https://d.test//path"}, 0, 0},
        {{.branding.bind_base_url = "http://d.test"}, 0, 0},
        {{.branding.bind_base_url = NULL}, 0, 0},
        {{.branding.bind_base_url = ""}, 0, 0},
        {{.branding = {.display_name = "小钛", .bind_base_url = "https://xiaotai.chat"}}, 37, 0xbe185819},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        fixture_policy = &cases[i].policy;
        xiaotai_live_screen_t screen;
        uint16_t width = W;
        const xiaotai_live_screen_config_t cfg = {
            .width = W, .height = H, .strip_rows = 1, .strip = g_strip, .present = capture_binding, .ctx = &width,
        };
        assert(!xiaotai_live_screen_init(&screen, &cfg));
        xiaotai_ui_snapshot_t state = {.binding = {.state = XIAOTAI_UI_BIND_WAITING, .code = "004219"}};
        assert(!xiaotai_live_screen_draw_snapshot(&screen, &state, NULL));
        assert(!strcmp(screen.shown.lines[1].text, "004219"));
        const unsigned side = cases[i].width;
        if (!side) {
            assert(!screen.shown.binding_code);
            continue;
        }
        assert(screen.shown.binding_code);
        assert(binding_pixel_hash(W, side) == cases[i].hash);
        if (!i) {
            assert(!strcmp(screen.shown.title, "Doorbell  OFFLINE"));
            static const char *const invalid[] = {"", "12345", "1234567", "12a456", "１２"};
            for (size_t j = 0; j < sizeof invalid / sizeof *invalid; ++j) {
                strcpy(state.binding.code, invalid[j]);
                assert(!xiaotai_live_screen_draw_snapshot(&screen, &state, NULL));
                assert(!screen.shown.binding_code);
            }
        }
    }
    fixture_policy = &omitted;
}

static void test_title_width(void)
{
    for (uint16_t width = 61; width <= W; ++width) {
        const xiaotai_live_screen_config_t cfg = {
            .width = width, .height = H, .strip_rows = 1, .strip = g_strip, .present = capture_binding, .ctx = &width,
        };
        xiaotai_live_screen_t screen;
        xiaotai_ui_snapshot_t state = {.online = true};
        assert(!xiaotai_live_screen_init(&screen, &cfg));
        assert(!xiaotai_live_screen_draw_snapshot(&screen, &state, NULL));
        assert(!strcmp(screen.shown.title, width < 120U ? "ONLINE" : "XIAOTAI 3.0  ONLINE"));
        static uint16_t reference[H][W];
        memcpy(reference, g_screen, sizeof reference);
        fixture_policy = &companion;
        assert(!xiaotai_live_screen_init(&screen, &cfg));
        assert(!xiaotai_live_screen_draw_snapshot(&screen, &state, NULL));
        assert(!memcmp(reference, g_screen, sizeof reference));
        fixture_policy = &omitted;
    }
}

static uint8_t minute = 37;
static bool clock_error;
int64_t xiaotai_clock_unix_ms(void) { return 1; }
xiaotai_err_t xiaotai_clock_local(int64_t ms, xiaotai_clock_fields_t *out)
{
    assert(ms == 1);
    if (clock_error) return XIAOTAI_ERR_INVALID_STATE;
    *out = (xiaotai_clock_fields_t){.year = 2026, .month = 12, .day = 30, .hour = 13, .minute = minute};
    return XIAOTAI_OK;
}

/* FNV-1a over the entire 128x16 band, including the centered label's margins.
 * Golden values use the original CJK16 glyphs in display order (MSB first). */
static uint32_t label_pixels(unsigned top)
{
    uint32_t hash = 2166136261U;
    for (unsigned y = top; y < top + 16; ++y)
        for (unsigned x = 0; x < W; ++x)
            hash = (hash ^ (g_screen[y][x] != 0)) * 16777619U;
    return hash;
}

static void assert_text_pixels(unsigned top, unsigned left, const char *text, unsigned scale)
{
    const unsigned len = (unsigned)strlen(text);
    for (unsigned y = 0; y < 7 * scale; ++y) {
        for (unsigned x = 0; x < W; ++x) {
            const unsigned col = (x - left) / scale;
            bool lit = false;
            if (x >= left && col / 6 < len && col % 6 < 5) {
                const uint8_t *glyph = status_panel_font_glyph((unsigned char)text[col / 6]);
                lit = (glyph[y / scale] & (16U >> (col % 6))) != 0;
            }
            assert(g_screen[top + y][x] == (lit ? UINT16_MAX : 0));
        }
    }
}

static void test_classic_pixels(void)
{
    const xiaotai_live_screen_config_t cfg = {
        .width = W, .height = H, .strip_rows = ROWS, .strip = g_strip, .present = present_cb,
    };
    xiaotai_live_screen_t screen;
    xiaotai_ui_snapshot_t snap = {.online = true, .binding.state = XIAOTAI_UI_BOUND};
    bool painted;
    assert(!xiaotai_live_screen_init(&screen, &cfg));
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && painted);
    for (unsigned i = 0; i < 2; ++i) {
        snap.online = i != 0;
        assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && painted);
        const unsigned right = W - 2U - (snap.online ? 6U : 7U) * 6U;
        for (unsigned y = 0; y < 13; ++y) {
            for (unsigned x = 0; x < 3; ++x)
                assert(!g_screen[y][x] && !g_screen[y][W - 1 - x]);
            for (unsigned x = 3 + 11 * 6; x < right; ++x) assert(!g_screen[y][x]);
        }
        assert(g_screen[3][3] && g_screen[3][right + 1] && g_screen[3][W - 4]);
    }
    for (unsigned x = 0; x < W; ++x) assert(g_screen[13][x] == UINT16_MAX);
    assert(!strcmp(screen.shown.lines[2].text, "--:--"));
    assert(label_pixels(48) == 0xdd66ea2fU); /* 已绑定 */
    snap.resident = true;
    snap.time_synced = 1;
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && painted);
    assert(!strcmp(screen.shown.lines[2].text, "13:37"));
    assert(!strcmp(screen.shown.lines[3].text, "2026-12-30"));
    assert_text_pixels(20, 34, "13:37", 2);
    assert_text_pixels(38, 34, "2026-12-30", 1);
    assert(label_pixels(48) == 0x8df102ffU); /* 待机 */
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && !painted);
    ++minute;
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && painted);
    --minute;
    clock_error = true;
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && painted);
    assert(!strcmp(screen.shown.lines[2].text, "--:--") && !screen.shown.lines[3].text[0]);
    assert_text_pixels(20, 34, "--:--", 2);
    assert_text_pixels(38, 34, "", 1);
    clock_error = false;
    snap.resident = false;
#if PANEL_PHONE
    snap.call.state = XIAOTAI_UI_CALL_TALKING;
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && painted);
    assert(!strcmp(screen.shown.lines[0].text, "IN CALL"));
    assert(label_pixels(26) == 0xa3b212a2U); /* 通话中 */
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
#endif
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.ai_phase = XIAOTAI_UI_AI_LISTENING;
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && painted);
    assert(g_screen[52][50] && !g_screen[59][30]);
    assert(label_pixels(24) == 0x51c81a64U); /* 请说话 */
    snap.ai_phase = XIAOTAI_UI_AI_SPEAKING;
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && painted);
    assert(!g_screen[52][50] && g_screen[59][30]);
    assert(label_pixels(24) == 0x08601932U); /* 正在回答 */
    snap.provisioning = XIAOTAI_UI_SETUP_WAITING;
    strcpy(snap.setup_name, "Studio");
    strcpy(snap.setup_address, "192.168.4.1");
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && painted);
    assert(!screen.shown.ai_visible && !g_screen[59][30]);
    assert(!strcmp(screen.shown.lines[1].text, "Studio") && !strcmp(screen.shown.lines[3].text, "192.168.4.1"));
    assert(g_screen[53][33] && g_screen[59][32]);
    assert(label_pixels(17) == 0x64fb2a0aU); /* 手机连接热点 */
    snap.provisioning = XIAOTAI_UI_SETUP_REJECTED;
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && painted);
    assert(!strcmp(screen.shown.lines[0].text, "CHECK WI-FI SETTINGS"));
    assert(label_pixels(17) == 0x92d0337eU); /* 连接失败请重试 */

    const xiaotai_product_policy_t spaced = {.branding.display_name = "A  B"};
    fixture_policy = &spaced;
    assert(!xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) && painted);
    for (unsigned y = 0; y < 7; ++y)
        for (unsigned x = 0; x < 5; ++x)
            assert(!!g_screen[3 + y][21 + x] == !!(status_panel_font_glyph('B')[y] & (16U >> x)));
    fixture_policy = &omitted;
}

int main(void)
{
    test_start_notice();
    test_classic_pixels();
    test_idle_main_double_click();
    test_ai_main_double_click();
    /* The remaining replays require the full product feature set. */
    if (!XIAOTAI_FEATURE_WECHAT || !XIAOTAI_FEATURE_ROOM) return 0;
    test_branding();
    test_title_width();
    test_remote_binding_headless();
    test_remote_binding_screen();
    test_fallback_bounds();
    test_compact_status_priority();
    test_live_ui_install_and_modes();
    test_pending_key_release_on_busy_and_guards();
    test_pending_release_retries_while_poll_fails();
    test_live_ui_app_provider();
    test_poll_failure_does_not_block_first_frame();
    test_strip10_swap_bytes_busy_retry_first_frame();
    test_compact_key_display();
    test_volume_edges();
    test_declared_keys_validation_and_zero_response();
    fixture_policy = &g_xiaotai_product_policy;
    test_gesture_short_double_long_and_debounce();
    fixture_policy = &omitted;
    test_room_unconfigured_ptt_and_no_leave();
    test_idle_3s_reprovision_and_10s_rescue_disambiguation();
    test_binding_page_keys();
    test_combo_vol_up_down_suppresses_single_keys_and_rescues();
    test_independent_ptt_and_call_keys();
    test_busy_release_preemption_cross_room_and_bg_retry();
    test_room_press_generation_and_background();
    test_answered_call_hangs_up_by_key();
    test_answered_call_on_small_display();
    assert(!g_allocated);

    puts("live_screen: OK");
    return 0;
}
