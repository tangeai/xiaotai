// SPDX-License-Identifier: MIT
/* Layer-1 live_screen host test: verifies RGB565 strip rendering purely from
 * ui_contract.h snapshots, local room password display only for active
 * locally created rooms, provisioning 48B address + SAVING/SAVE_FAILED/DONE
 * rendering, binding screen confirmation buttons, and touch/key input mapping
 * to xiaotai_ui_post() with exact generation echoing and zero polling. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/key_gesture.h"
#include "live_screen.h"
#include "status_panel_font.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_contract.h"

#if defined(TEST_OTA_SMALL)
#define W 320U
#define H 240U
#define ROWS 16U
#elif defined(TEST_OTA_ASCII)
#define W 800U
#define H 480U
#define ROWS 10U
#elif defined(TEST_PORTRAIT)
#define W 368U
#define H 448U
#define ROWS 16U
#else
#define W 480U
#define H 320U
#define ROWS 24U
#endif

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
void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    (void)kind;
    return calloc(count, size);
}
void xiaotai_mem_free(void *ptr) { free(ptr); }
static xiaotai_ui_snapshot_t g_snap;
#define ALLOW(action) (UINT64_C(1) << XIAOTAI_UI_##action)
static bool duplex;
static xiaotai_err_t g_snap_err;
static xiaotai_ui_contact_t g_contacts[4];
static char g_local_pw[5];
static bool g_has_local_pw;
static xiaotai_ui_request_t g_last_post;
static xiaotai_ui_request_t g_post_log[32];
static unsigned g_post_count;
static unsigned g_post_busy_left;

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

xiaotai_err_t xiaotai_ui_contact(uint64_t generation, uint16_t index, xiaotai_ui_contact_t *out)
{
    if (!out || !generation) return XIAOTAI_ERR_INVALID_ARG;
    if (generation != g_snap.contacts_generation) return XIAOTAI_ERR_INVALID_STATE;
    if (index >= g_snap.device_count || index >= 4U) return XIAOTAI_ERR_NOT_FOUND;
    *out = g_contacts[index];
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_find_device(uint64_t book_generation, const xiaotai_ui_device_id_t *id, uint16_t *out_index)
{
    (void)book_generation;
    (void)id;
    (void)out_index;
    return XIAOTAI_ERR_NOT_FOUND;
}

static uint8_t guide;

xiaotai_err_t xiaotai_ui_wechat_view(uint64_t revision, xiaotai_ui_wechat_view_t *out)
{
    assert(revision == g_snap.revision);
    out->guide = guide;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_video_view(uint64_t revision, xiaotai_ui_video_view_t *out)
{
    if (revision != g_snap.revision) return XIAOTAI_ERR_INVALID_STATE;
    *out = (xiaotai_ui_video_view_t){.up_mask = 4, .duplex_mask = duplex ? 4 : 0};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_room_member(uint64_t revision, uint16_t index, xiaotai_ui_room_member_t *out)
{
    (void)revision;
    (void)index;
    (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_room_password_local(uint64_t room_generation, xiaotai_ui_room_password_t *out)
{
    if (out) memset(out, 0, sizeof *out);
    if (!out || !room_generation) return XIAOTAI_ERR_INVALID_ARG;
    if (g_snap.room.state != XIAOTAI_UI_SESSION_ACTIVE || g_snap.room.generation != room_generation)
        return XIAOTAI_ERR_INVALID_STATE;
    if (!g_has_local_pw) return XIAOTAI_ERR_NOT_FOUND;
    memcpy(out->digits, g_local_pw, 5U);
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

xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *request)
{
    (void)request;
    return XIAOTAI_ERR_NOT_ALLOWED;
}

static uint16_t g_screen[H][W];
static uint16_t g_strip[W * ROWS];
static unsigned g_covered[H];
static xiaotai_live_input_t g_next_input;
static xiaotai_err_t g_poll_err;
static unsigned g_poll_calls;
static unsigned g_asm_present_calls;
static uint16_t g_strip10_screen[240U][320U];
static unsigned g_strip10_covered[240U];
static unsigned g_strip10_present_calls;
static unsigned g_strip10_busy_period;
static unsigned g_strip10_busy_once_at;
static bool g_strip10_busy_once_fired;
static int g_strip10_busy_once_y = -1;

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

    /* Touch landing edge hits YES on ringing overlay -> posts ANSWER once;
     * holding finger down does not re-trigger. */
    g_post_count = 0U;
    const uint16_t oy = (uint16_t)(wired.overlay_rect.y + 3U * wired.overlay_rect.height / 4U);
    const uint16_t ox_yes = (uint16_t)(wired.overlay_rect.x + wired.overlay_rect.width / 4U);
    g_next_input = (xiaotai_live_input_t){.x = ox_yes, .y = oy, .down = true};
    assert(xiaotai_live_ui_step(&wired, &painted, &acted) == XIAOTAI_OK && painted && acted);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ANSWER && g_last_post.generation == 102U);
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
    assert(rgb565 != NULL && x == 0U && w == 320U && h > 0U && h <= 10U && (unsigned)y + h <= 240U);
    ++g_strip10_present_calls;
    if (g_strip10_busy_once_y >= 0 && !g_strip10_busy_once_fired && (int)y == g_strip10_busy_once_y) {
        g_strip10_busy_once_fired = true;
        return XIAOTAI_ERR_BUSY;
    }
    if (g_strip10_busy_once_at != 0U && !g_strip10_busy_once_fired &&
        g_strip10_present_calls == g_strip10_busy_once_at) {
        g_strip10_busy_once_fired = true;
        return XIAOTAI_ERR_BUSY;
    }
    if (g_strip10_busy_period != 0U && (g_strip10_present_calls % g_strip10_busy_period) == 0U) {
        return XIAOTAI_ERR_BUSY;
    }
    for (unsigned r = 0U; r < h; ++r) {
        memcpy(g_strip10_screen[y + r], rgb565 + (size_t)r * 320U, 320U * sizeof(uint16_t));
        ++g_strip10_covered[y + r];
    }
    return XIAOTAI_OK;
}

static size_t count_strip10_non_black(void)
{
    size_t non_black = 0U;
    for (unsigned y = 0U; y < 240U; ++y) {
        for (unsigned x = 0U; x < 320U; ++x) {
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
        .width = 320U,
        .height = 240U,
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
    assert(g_strip10_present_calls == 24U);
    for (unsigned y = 0U; y < 240U; ++y) {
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
        .width = 320U,
        .height = 240U,
        .strip_rows = 10U,
        .swap_bytes = true,
        .present = strip10_present_cb,
        .poll = asm_poll_cb,
    };
    assert(xiaotai_live_ui_install(&disp) == XIAOTAI_OK);

    /* Direct screen test: 320x240, 10-row strips (24 strips), byte-swapped RGB565,
     * with periodic BUSY every 6th present call so a non-resumable restart-from-y=0
     * loop would livelock forever. */
    uint16_t strip10_buf[320U * 10U];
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
    for (unsigned y = 0U; y < 240U; ++y) {
        assert(g_strip10_covered[y] == 1U);
    }
    assert(count_strip10_non_black() > 0U);
    /* Verify byte-swapped RGB565 background pixel matches swapped rgb565(16,24,40)=0x10C5 -> 0xC510. */
    assert(g_strip10_screen[screen.lines_rect.y][319U] == 0xC510U);

    /* State update hitting BUSY mid-frame must NOT be lost on the next tick. */
    g_strip10_busy_period = 0U;
    g_strip10_busy_once_at = g_strip10_present_calls + 4U;
    g_strip10_busy_once_fired = false;
    g_snap.revision = 402U;
    g_snap.online = 0U;
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_ERR_BUSY && !painted);
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && painted && screen.draws == 2U);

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
    assert(g_strip10_covered[239U] == 0U);
    assert(g_last_timer_fn != NULL);
    g_last_timer_fn(g_last_timer_ctx);
    for (unsigned y = 0U; y < 240U; ++y) {
        assert(g_strip10_covered[y] >= 1U);
    }
    assert(count_strip10_non_black() > 0U);

    g_fw_active = false;
    g_poll_err = XIAOTAI_OK;
    xiaotai_live_ui_reset();
}

static void test_mid_frame_busy_blocks_stale_touch(void)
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

    const xiaotai_live_display_t disp = {
        .width = 320U,
        .height = 240U,
        .strip_rows = 10U,
        .swap_bytes = true,
        .present = strip10_present_cb,
        .poll = asm_poll_cb,
    };
    assert(xiaotai_live_ui_install(&disp) == XIAOTAI_OK);

    uint16_t strip10_buf[320U * 10U];
    xiaotai_live_screen_t screen;
    assert(xiaotai_live_ui_bind_screen(&screen, strip10_buf) == XIAOTAI_OK);

    /* Case 1: Settings -> Contacts page switch hits BUSY at y=220.
     * Tapping (280, 184) during mid-frame BUSY MUST NOT misfire Settings VIEW_OPEN! */
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 501U;
    g_snap.actions = ALLOW(DIAL) | ALLOW(WECHAT_VIDEO_DIAL) | ALLOW(VIEW_OPEN);
    g_snap.call.end_reason = XIAOTAI_UI_CLOUD_FAILED;
    g_snap.online = 1U;
    g_snap.resident = 1U;
    g_snap.volume_percent = 50U;
    g_snap.contacts_generation = 10U;
    g_snap.device_count = 2U;
    g_contacts[1] = (xiaotai_ui_contact_t){.name = "Carol"};
    g_contacts[0] = (xiaotai_ui_contact_t){.online_known = true, .online = true, .name = "Alice"};

    g_strip10_present_calls = 0U;
    g_strip10_busy_period = 0U;
    g_strip10_busy_once_at = 0U;
    g_strip10_busy_once_y = -1;
    g_strip10_busy_once_fired = false;

    xiaotai_live_screen_set_page(&screen, 3U); /* Settings */
    bool painted = false;
    bool acted = false;
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && painted && screen.drawn);

    /* Switch to Contacts and inject BUSY at y=220 (after row_rect y=166..202 already redrawn). */
    xiaotai_live_screen_set_page(&screen, 1U); /* Contacts */
    g_strip10_busy_once_y = 220;
    g_strip10_busy_once_fired = false;
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_ERR_BUSY && !painted);
    assert(g_strip10_busy_once_fired && screen.in_progress && screen.resume_y == 220U);

    /* Direct touch and poll_input at (280, 184) during mid-frame BUSY MUST emit ZERO actions. */
    g_post_count = 0U;
    bool hit = true;
    assert(xiaotai_live_screen_touch(&screen, 280U, 184U, &hit) == XIAOTAI_OK && !hit && g_post_count == 0U);

    g_strip10_busy_once_y = -1;
    g_next_input = (xiaotai_live_input_t){.x = 280U, .y = 184U, .down = true};
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && painted && !acted);
    assert(g_post_count == 0U && screen.drawn && !screen.in_progress);

    assert(strstr(xiaotai_live_screen_view(&screen)->lines[0].text, "失败"));
    /* Finger lift, then tap on completed Contacts page (slot 0: 呼叫 1) works normally. */
    g_next_input = (xiaotai_live_input_t){0};
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_OK && !acted);
    const uint16_t call_x = (uint16_t)(screen.row_rect.x + 20U);
    const uint16_t call_y = (uint16_t)(screen.row_rect.y + screen.row_rect.height / 2U);
    g_next_input = (xiaotai_live_input_t){.x = call_x, .y = call_y, .down = true};
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_DIAL && g_last_post.generation == 10U &&
           g_last_post.value == 0U);

    g_next_input = (xiaotai_live_input_t){0};
    assert(!xiaotai_live_ui_poll_input(&screen, NULL, &acted));
    g_next_input = (xiaotai_live_input_t){.x = 319, .y = screen.lines_rect.y + screen.line_height, .down = true};
    assert(!xiaotai_live_ui_poll_input(&screen, NULL, &acted) && acted);
    assert(g_last_post.action == XIAOTAI_UI_DIAL && g_last_post.value == 0 && g_last_post.generation == 10);
    assert(g_post_count == 2);
    assert(!xiaotai_live_screen_touch(&screen, 0, screen.lines_rect.y + 3 * screen.line_height - 1, &hit) && hit);
    assert(g_last_post.value == 1 && g_last_post.generation == 10);
    assert(!xiaotai_live_screen_touch(&screen, 0, screen.lines_rect.y + 3 * screen.line_height, &hit) && !hit);
    /* Release finger before Case 2. */
    g_next_input = (xiaotai_live_input_t){0};
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_OK && !acted);

    /* Case 2: Contacts Alice (gen 10) -> Bob (gen 11) hits BUSY at y=10 (screen still shows Alice).
     * Tapping call button during mid-frame BUSY MUST NOT dial Bob on stale screen! */
    g_snap.revision = 502U;
    g_snap.contacts_generation = 11U;
    g_contacts[0] = (xiaotai_ui_contact_t){.online_known = true, .online = true, .name = "Bob"};
    g_strip10_busy_once_y = 10;
    g_strip10_busy_once_fired = false;
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_ERR_BUSY && !painted);
    assert(g_strip10_busy_once_fired && screen.in_progress && screen.resume_y == 10U);

    /* Tapping call button during mid-frame BUSY posts ZERO commands; step finishes painting Bob. */
    g_post_count = 0U;
    hit = true;
    assert(!xiaotai_live_screen_touch(&screen, 0, screen.lines_rect.y + screen.line_height, &hit) && !hit);
    assert(xiaotai_live_screen_touch(&screen, call_x, call_y, &hit) == XIAOTAI_OK && !hit && g_post_count == 0U);
    g_strip10_busy_once_y = -1;
    g_next_input = (xiaotai_live_input_t){.x = call_x, .y = call_y, .down = true};
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && painted && !acted);
    assert(g_post_count == 0U && screen.drawn && !screen.in_progress);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[1].text, "Bob") != NULL);

    /* Finger lift, then tapping call button on completed Bob screen dials gen 11 normally. */
    g_next_input = (xiaotai_live_input_t){0};
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_OK && !acted);
    g_next_input = (xiaotai_live_input_t){.x = call_x, .y = call_y, .down = true};
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_DIAL && g_last_post.generation == 11U &&
           g_last_post.value == 0U);

    xiaotai_live_screen_set_page(&screen, 0);
    g_strip10_busy_once_y = 220;
    g_strip10_busy_once_fired = false;
    g_post_count = 0;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_ERR_BUSY);
    assert(!xiaotai_live_screen_touch(&screen, 160, call_y, &hit) && !hit && !g_post_count);
    g_strip10_busy_once_y = -1;
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    assert(!xiaotai_live_screen_touch(&screen, 160, call_y, &hit) && hit);
    assert(g_last_post.action == XIAOTAI_UI_WECHAT_VIDEO_DIAL && g_last_post.generation == 11);
    /* A held press during a status-only home redraw is handled once after paint. */
    g_next_input = (xiaotai_live_input_t){0};
    assert(!xiaotai_live_ui_poll_input(&screen, NULL, &acted) && !acted);
    ++g_snap.call.generation;
    g_snap.call.end_reason = XIAOTAI_UI_CLOUD_FAILED;
    g_strip10_busy_once_y = 10;
    g_strip10_busy_once_fired = false;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_ERR_BUSY);
    g_next_input = (xiaotai_live_input_t){.x = 160, .y = call_y, .down = true};
    assert(!xiaotai_live_ui_step(&screen, &painted, &acted) && painted && !acted);
    assert(!xiaotai_live_ui_poll_input(&screen, NULL, &acted) && acted);
    assert(!xiaotai_live_ui_poll_input(&screen, NULL, &acted) && !acted);
    assert(g_post_count == 2 && g_last_post.action == XIAOTAI_UI_WECHAT_VIDEO_DIAL);

    /* Identical buttons may now target a different first contact. */
    g_next_input.down = false;
    assert(!xiaotai_live_ui_poll_input(&screen, NULL, &acted) && !acted);
    ++g_snap.contacts_generation;
    g_strip10_busy_once_fired = false;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_ERR_BUSY);
    g_next_input.down = true;
    assert(!xiaotai_live_ui_step(&screen, &painted, &acted) && painted && !acted);
    assert(!xiaotai_live_ui_poll_input(&screen, NULL, &acted) && !acted && g_post_count == 2);
    xiaotai_live_ui_reset();
}

static xiaotai_err_t contacts_present(const xiaotai_live_screen_area_t *area, const uint16_t *pixels, void *ctx)
{
    if (*(bool *)ctx && area->y + area->height == H) return XIAOTAI_ERR_BUSY;
    return present_cb(area, pixels, NULL);
}

static void check_contacts_redraw(xiaotai_live_screen_t *screen, bool *pause)
{
    const uint16_t row = screen->lines_rect.y + 3U * screen->line_height / 2U;
    const uint16_t button = screen->row_rect.y + screen->row_rect.height / 2U;
    bool hit, painted;
    g_post_count = 0U;
    /* Both press and release miss their snapshot; then the final strip stalls. */
    g_snap_err = XIAOTAI_ERR_BUSY;
    assert(xiaotai_live_screen_draw(screen, &painted) == XIAOTAI_ERR_BUSY && !painted);
    assert(xiaotai_live_screen_draw(screen, &painted) == XIAOTAI_ERR_BUSY && !painted);
    g_snap_err = XIAOTAI_OK;
    assert(!xiaotai_live_screen_touch(screen, W / 2U, row, &hit) && !hit && !g_post_count);
    assert(!xiaotai_live_screen_touch(screen, W / 8U, button, &hit) && !hit && !g_post_count);
    assert(!xiaotai_live_screen_touch(screen, 7U * W / 8U, button, &hit) && !hit && !g_post_count);
    *pause = true;
    assert(xiaotai_live_screen_draw(screen, &painted) == XIAOTAI_ERR_BUSY && !painted);
    assert(screen->in_progress && screen->resume_y > 0U);
    assert(!xiaotai_live_screen_touch(screen, W / 2U, row, &hit) && !hit && !g_post_count);
    assert(!xiaotai_live_screen_touch(screen, W / 8U, button, &hit) && !hit && !g_post_count);
    *pause = false;
}

static void test_reg_contacts_pagination_reset_and_status_copy(void)
{
    xiaotai_live_screen_t screen;
    bool pause = false;
    const xiaotai_live_screen_config_t cfg = {
        .width = W,
        .height = H,
        .strip = g_strip,
        .strip_rows = ROWS,
        .present = contacts_present,
        .ctx = &pause,
    };
    assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_OK);
    xiaotai_live_screen_set_page(&screen, 1U);

    /* 0. Offline with contacts_generation==0 -> waiting for cloud online. */
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 599U;
    g_snap.online = 0U;
    g_snap.resident = 0U;
    g_snap.contacts_generation = 0U;
    bool painted = false;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[1].text, "未在线") != NULL);
    assert(screen.missing_shown == 0U);

    /* 1. Online & not yet resident with contacts_generation==0 -> loading message. */
    g_snap.revision = 600U;
    g_snap.online = 1U;
    g_snap.resident = 0U;
    g_snap.contacts_generation = 0U;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[1].text, "加载") != NULL);
    assert(screen.missing_shown == 0U);

    /* 2. Online & resident with contacts_generation==0 -> sync failure message. */
    g_snap.revision = 601U;
    g_snap.resident = 1U;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[1].text, "失败") != NULL);
    assert(screen.missing_shown == 0U);

    /* 3. Loaded book with 0 devices & 2 WeChat contacts -> no device contacts + WeChat count hint. */
    g_snap.revision = 602U;
    g_snap.contacts_generation = 50U;
    g_snap.device_count = 0U;
    g_snap.wechat_count = 2U;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[1].text, "暂无设备联系人") != NULL);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[2].text, "2") != NULL);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[5].text, "2") != NULL);
    assert(screen.missing_shown == 0U);

    /* 4. Pagination reset on contacts_generation change: page to offset 3 then shrink to 2 devices. */
    g_snap.revision = 603U;
    g_snap.actions = ALLOW(DIAL) | ALLOW(DEVICE_VIDEO_SENDONLY);
    g_snap.contacts_generation = 51U;
    g_snap.device_count = 4U;
    g_snap.wechat_count = 0U;
    g_contacts[0] = (xiaotai_ui_contact_t){.online_known = true, .online = true, .name = "DevA"};
    g_contacts[1] = (xiaotai_ui_contact_t){.online_known = true, .online = true, .name = "DevB"};
    g_contacts[2] = (xiaotai_ui_contact_t){.online_known = true, .online = true, .name = "DevC"};
    g_contacts[3] = (xiaotai_ui_contact_t){.online_known = true, .online = true, .name = "DevD"};
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    /* Tap BTN_MORE (slot 3 in row_rect) to advance contacts_from to 3. */
    const uint16_t more_x = (uint16_t)(screen.row_rect.x + 7U * screen.row_rect.width / 8U);
    const uint16_t more_y = (uint16_t)(screen.row_rect.y + screen.row_rect.height / 2U);
    bool hit = false;
    assert(xiaotai_live_screen_touch(&screen, more_x, more_y, &hit) == XIAOTAI_OK && hit);
    assert(screen.contacts_from == 3U);
    check_contacts_redraw(&screen, &pause);
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[1].text, "DevD") != NULL);
    const uint16_t first_y = screen.lines_rect.y + 3U * screen.line_height / 2U;
    assert(!xiaotai_live_screen_touch(&screen, W / 2U, first_y, &hit) && hit);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_DIAL &&
           g_last_post.generation == 51U && g_last_post.value == 3U);

    /* Last page wraps to the first contact in video mode. */
    assert(!xiaotai_live_screen_touch(&screen, more_x, more_y, &hit) && hit);
    check_contacts_redraw(&screen, &pause);
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    assert(strstr(screen.shown.lines[1].text, "DevA"));
    assert(!xiaotai_live_screen_touch(&screen, W / 8U, more_y, &hit) && hit);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_DEVICE_VIDEO_SENDONLY &&
           g_last_post.generation == 51U && g_last_post.value == 0U);

    assert(!xiaotai_live_screen_touch(&screen, more_x, more_y, &hit) && hit);
    assert(screen.contacts_from == 3U);
    check_contacts_redraw(&screen, &pause);

    /* Replace contacts book with new generation (52) and only 2 devices -> MUST reset contacts_from to 0! */
    g_snap.revision = 604U;
    g_snap.contacts_generation = 52U;
    g_snap.device_count = 2U;
    g_contacts[0] = (xiaotai_ui_contact_t){.online_known = true, .online = true, .name = "Fresh1"};
    g_contacts[1] = (xiaotai_ui_contact_t){.online_known = true, .online = true, .name = "Fresh2"};
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(screen.contacts_from == 0U);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[1].text, "Fresh1") != NULL);
    assert(!xiaotai_live_screen_touch(&screen, W / 2U, first_y, &hit) && hit);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_DEVICE_VIDEO_SENDONLY &&
           g_last_post.generation == 52U && g_last_post.value == 0U);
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
    xiaotai_live_screen_config_t cfg = {.width = 240, .height = 160, .strip_rows = 8,
                                        .strip = g_strip, .present = present_cb};
    assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_OK);
    assert(screen.tabbar_rect.height && screen.row_rect.height);
    cfg.width = 239;
    assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_ERR_INVALID_ARG);
    cfg.width = 128;
    cfg.height = 63;
    assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_ERR_INVALID_ARG);
    cfg.width = 127;
    cfg.height = 64;
    assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_ERR_INVALID_ARG);

    const xiaotai_live_display_t disp = {.width = 128, .height = 64, .strip_rows = 8,
                                         .present = compact_present, .poll = asm_poll_cb};
    assert(xiaotai_live_ui_install(&disp) == XIAOTAI_OK);
    assert(xiaotai_live_ui_bind_screen(&screen, strip) == XIAOTAI_OK);
    assert(!screen.tabbar_rect.height && !screen.row_rect.height);
    bool painted, acted;
    assert(xiaotai_live_ui_step(&screen, &painted, &acted) == XIAOTAI_OK && painted && !acted);
    for (unsigned y = 0; y < 64U; ++y) assert(g_covered[y] == 1U);
    for (unsigned y = 0; y < 64U; ++y)
        for (unsigned x = 0; x < 128U; ++x)
            assert(!g_screen[y][x] || g_screen[y][x] == UINT16_MAX);
    assert(!screen.missing_shown && !screen.cjk_shown);
    assert(strcmp(screen.shown.lines[1].text, "012345") == 0);
    /* All seven rows of each digit must survive strip boundaries, including the leading zero. */
    for (unsigned i = 0; i < 6U; ++i) {
        const uint8_t *digit = status_panel_font['0' + i - STATUS_PANEL_FIRST_CHAR];
        for (unsigned y = 0; y < 7U; ++y) {
            const uint16_t *row = g_screen[screen.lines_rect.y + screen.line_height + y];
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

static unsigned eye_pixels[2], eye_rows;

static xiaotai_err_t eye_present(const xiaotai_live_screen_area_t *area, const uint16_t *pixels, void *ctx)
{
    bool *busy = ctx;
    assert(area->width == 320 && area->y == eye_rows && area->y + area->height <= 160);
    if (*busy && area->y == 70) {
        *busy = false;
        return XIAOTAI_ERR_BUSY;
    }
    for (unsigned y = 0; y < area->height; ++y, pixels += 320) {
        for (unsigned x = 0; x < 320; ++x) {
            if (pixels[x] == pixels[0]) continue;
            assert(x < 156 || x >= 164);
            ++eye_pixels[x / 160];
        }
    }
    eye_rows += area->height;
    return XIAOTAI_OK;
}

static unsigned eye_frame(xiaotai_live_screen_t *screen)
{
    bool painted;
    eye_pixels[0] = eye_pixels[1] = 0;
    if (!screen->in_progress) eye_rows = 0;
    xiaotai_live_screen_invalidate(screen);
    assert(xiaotai_live_screen_draw_snapshot(screen, &g_snap, &painted) == XIAOTAI_OK && painted);
    assert(eye_rows == 160 && eye_pixels[0] && eye_pixels[1] && !screen->shown.tabs[0][0]);
    assert(!screen->missing_shown);
    return eye_pixels[0];
}

static void test_eye_display(void)
{
    static uint16_t strip[320 * 10];
    xiaotai_live_screen_t screen;
    const xiaotai_live_display_t display = {.width = 320, .height = 160, .strip_rows = 10, .present = asm_present_cb};
    assert(xiaotai_live_ui_install(&display) == XIAOTAI_OK);
    assert(xiaotai_live_ui_bind_screen(&screen, strip) == XIAOTAI_OK);
#if defined(XIAOTAI_DUAL_EYES) && XIAOTAI_DUAL_EYES
    assert(screen.config.dual_eyes);
#else
    assert(!screen.config.dual_eyes);
#endif
    xiaotai_live_ui_reset();
    bool busy = true, painted;
    const xiaotai_live_screen_config_t cfg = {.width = 320, .height = 160, .strip_rows = 10, .strip = strip,
        .swap_bytes = true, .present = eye_present, .ctx = &busy, .dual_eyes = true};
    assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_OK);
    assert(screen.config.dual_eyes);
    g_snap = (xiaotai_ui_snapshot_t){0};
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_ERR_BUSY);
    assert(screen.resume_y == 70);
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_OK && eye_rows == 160);
    unsigned idle = eye_frame(&screen);
    g_snap.ai.state = XIAOTAI_UI_SESSION_CONNECTING;
    unsigned thinking = eye_frame(&screen);
    assert(thinking != idle);
    g_snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    unsigned listening = eye_frame(&screen);
    assert(listening != idle);
    strcpy(g_snap.ai_text, "reply");
    unsigned reply = eye_frame(&screen);
    assert(reply != listening);
    strcpy(g_snap.ai_emotion, "unknown");
    assert(eye_frame(&screen) == reply);
    strcpy(g_snap.ai_emotion, "neutral");
    assert(eye_frame(&screen) == idle);
    strcpy(g_snap.ai_emotion, "thinking");
    assert(eye_frame(&screen) == thinking);
    g_snap.provisioning = XIAOTAI_UI_SETUP_WAITING;
    strcpy(g_snap.setup_name, "12345678901234567890123456789012");
    eye_frame(&screen);
    assert(screen.shown.lines[1].text[0] && screen.shown.lines[3].text[0]);
    g_snap.provisioning = XIAOTAI_UI_SETUP_OFF;
    g_snap.binding.state = XIAOTAI_UI_BIND_WAITING;
    strcpy(g_snap.binding.code, "123456");
    eye_frame(&screen);
    assert(!strcmp(screen.shown.lines[1].text, "123456"));
    g_snap.binding.state = XIAOTAI_UI_BOUND;
    g_snap.call.ringing = 1;
    eye_frame(&screen);
    assert(strstr(screen.shown.lines[3].text, "接听"));
    g_snap.call.ringing = 0;
    g_snap.call.state = XIAOTAI_UI_CALL_TALKING;
    g_snap.call.generation = 81;
    eye_frame(&screen);
    assert(strstr(screen.shown.lines[3].text, "挂断"));
    const xiaotai_live_display_t keyed = {.poll = asm_poll_cb};
    assert(xiaotai_live_ui_install(&keyed) == XIAOTAI_OK);
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED};
    bool acted;
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_last_post.action == XIAOTAI_UI_HANGUP && g_last_post.generation == 81);
    xiaotai_live_ui_reset();
}

static void test_default_bind_transition_no_confirm_residue(void)
{
    bool painted = false;

    /* 1. 320x240 full UI: WAITING -> SAVING -> BOUND (online+resident) without PENDING_CONFIRM. */
    xiaotai_live_screen_t full;
    const xiaotai_live_screen_config_t full_cfg = {
        .width = W,
        .height = H,
        .strip = g_strip,
        .strip_rows = ROWS,
        .present = present_cb,
    };
    assert(xiaotai_live_screen_init(&full, &full_cfg) == XIAOTAI_OK);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 301U;
    g_snap.binding.generation = 1U;
    g_snap.binding.state = XIAOTAI_UI_BIND_WAITING;
    snprintf(g_snap.binding.code, sizeof g_snap.binding.code, "048219");
    assert(xiaotai_live_screen_draw(&full, &painted) == XIAOTAI_OK && painted);
    assert(strcmp(xiaotai_live_screen_view(&full)->lines[2].text, "048219") == 0);

    g_snap.revision = 302U;
    g_snap.binding.state = XIAOTAI_UI_BIND_SAVING;
    g_snap.binding.code[0] = '\0';
    assert(xiaotai_live_screen_draw(&full, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&full)->lines[1].text, "正在保存") != NULL);
    assert(xiaotai_live_screen_view(&full)->lines[2].text[0] == '\0');
    assert(xiaotai_live_screen_view(&full)->buttons[0].action == 0U);

    /* Cancelled: the page stays and offers a new attempt. */
    g_snap.revision = 303U;
    g_snap.binding.state = XIAOTAI_UI_UNBOUND;
    g_snap.actions = UINT64_C(1) << XIAOTAI_UI_BIND_RETRY;
    assert(xiaotai_live_screen_draw(&full, &painted) == XIAOTAI_OK && painted);
    assert(strcmp(xiaotai_live_screen_view(&full)->lines[1].text, "已取消绑定") == 0);
    assert(strcmp(xiaotai_live_screen_view(&full)->buttons[0].label, "重试") == 0);
    assert(xiaotai_live_screen_view(&full)->buttons[0].action != 0U);
    bool hit = false;
    const uint16_t row_y = (uint16_t)(full.row_rect.y + full.row_rect.height / 2U);
    assert(xiaotai_live_screen_touch(&full, W / 4U, row_y, &hit) == XIAOTAI_OK && hit);
    assert(g_last_post.action == XIAOTAI_UI_BIND_RETRY && g_last_post.generation == 1U);

    g_snap.actions = 0U;
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&full, &painted) == XIAOTAI_OK && painted);
    assert(xiaotai_live_screen_view(&full)->buttons[0].action == 0U);

    g_snap.binding.generation = 0U;
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&full, &painted) == XIAOTAI_OK && painted);
    assert(strcmp(xiaotai_live_screen_view(&full)->lines[1].text, "已取消绑定") != 0);
    g_snap.binding.generation = 1U;
    ++g_snap.revision;
    g_snap.binding.state = XIAOTAI_UI_BOUND;
    g_snap.online = 1U;
    g_snap.resident = 1U;
    assert(xiaotai_live_screen_draw(&full, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&full)->title, "在线") != NULL);
    assert(strstr(xiaotai_live_screen_view(&full)->lines[1].text, "确认") == NULL);

    /* 2. 128x64 compact OLED: WAITING -> SAVING -> BOUND without "PRESS TO CONFIRM". */
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_next_input = (xiaotai_live_input_t){0};
    memset(g_covered, 0, sizeof g_covered);
    xiaotai_live_screen_t compact;
    uint16_t cstrip[128U * 8U];
    const xiaotai_live_display_t cdisp = {
        .width = 128U,
        .height = 64U,
        .strip_rows = 8U,
        .present = compact_present,
        .poll = asm_poll_cb,
    };
    assert(xiaotai_live_ui_install(&cdisp) == XIAOTAI_OK);
    assert(xiaotai_live_ui_bind_screen(&compact, cstrip) == XIAOTAI_OK);
    g_snap = (xiaotai_ui_snapshot_t){
        .revision = 304U,
        .binding = {.generation = 2U, .state = XIAOTAI_UI_BIND_WAITING, .code = "007123"},
    };
    assert(xiaotai_live_screen_draw(&compact, &painted) == XIAOTAI_OK && painted);
    assert(strcmp(xiaotai_live_screen_view(&compact)->lines[0].text, "BIND CODE") == 0);
    assert(strcmp(xiaotai_live_screen_view(&compact)->lines[1].text, "007123") == 0);

    g_snap.revision = 305U;
    g_snap.binding.state = XIAOTAI_UI_BIND_SAVING;
    g_snap.binding.code[0] = '\0';
    assert(xiaotai_live_screen_draw(&compact, &painted) == XIAOTAI_OK && painted);
    assert(strcmp(xiaotai_live_screen_view(&compact)->lines[0].text, "SAVING IDENTITY") == 0);
    assert(xiaotai_live_screen_view(&compact)->lines[1].text[0] == '\0');

    g_snap.revision = 311U;
    g_snap.binding.state = XIAOTAI_UI_UNBOUND;
    assert(xiaotai_live_screen_draw(&compact, &painted) == XIAOTAI_OK && painted);
    assert(strcmp(xiaotai_live_screen_view(&compact)->lines[0].text, "BIND CANCELLED") == 0);

    g_snap.revision = 306U;
    g_snap.binding.state = XIAOTAI_UI_BOUND;
    g_snap.online = 1U;
    g_snap.resident = 1U;
    assert(xiaotai_live_screen_draw(&compact, &painted) == XIAOTAI_OK && painted);
    assert(strcmp(xiaotai_live_screen_view(&compact)->lines[0].text, "BOUND") == 0);
    assert(strcmp(xiaotai_live_screen_view(&compact)->lines[1].text, "AI IDLE") == 0);
    xiaotai_live_ui_reset();

    /* 3. 320x160 dual_eyes: WAITING -> SAVING -> BOUND restores eyes without confirm prompt. */
    static uint16_t estrip[320U * 10U];
    bool busy = false;
    xiaotai_live_screen_t eyes;
    const xiaotai_live_screen_config_t eyes_cfg = {
        .width = 320U,
        .height = 160U,
        .strip = estrip,
        .strip_rows = 10U,
        .swap_bytes = true,
        .present = eye_present,
        .ctx = &busy,
        .dual_eyes = true,
    };
    assert(xiaotai_live_screen_init(&eyes, &eyes_cfg) == XIAOTAI_OK);
    g_snap = (xiaotai_ui_snapshot_t){
        .revision = 307U,
        .binding = {.generation = 3U, .state = XIAOTAI_UI_BIND_WAITING, .code = "123456"},
    };
    eye_frame(&eyes);
    assert(strcmp(eyes.shown.lines[1].text, "123456") == 0);

    g_snap.revision = 308U;
    g_snap.binding.state = XIAOTAI_UI_BIND_SAVING;
    g_snap.binding.code[0] = '\0';
    eye_frame(&eyes);
    assert(strstr(eyes.shown.lines[3].text, "正在保存") != NULL);
    assert(eyes.shown.lines[1].text[0] == '\0');

    g_snap.revision = 312U;
    g_snap.binding.state = XIAOTAI_UI_UNBOUND;
    eye_frame(&eyes);
    assert(strstr(eyes.shown.lines[3].text, "已取消绑定") != NULL);

    g_snap.revision = 309U;
    g_snap.binding.state = XIAOTAI_UI_BOUND;
    g_snap.online = 1U;
    g_snap.resident = 1U;
    eye_frame(&eyes);
    assert(eyes.shown.eye != 0U);
    assert(eyes.shown.lines[3].text[0] == '\0');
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

    /* 3. Idle main double-click fires ROOM_JOIN_ASSIGNED (never AI_START or ROOM_JOIN). */
    g_post_count = 0U;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(120U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_JOIN_ASSIGNED &&
           g_last_post.generation == 0U);
    advance_ms(400U);
    poll_keys_at(NULL, 0U, &acted);
    assert(!acted && g_post_count == 1U);

    /* 4. Active AI: short -> AI_SUBMIT, double -> AI_STOP, 700ms long -> AI_STOP. */
    g_snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.ai.generation = 41U;
    g_post_count = 0U;
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(340U);
    poll_keys_at(NULL, 0U, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_AI_SUBMIT &&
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
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_AI_STOP &&
           g_last_post.generation == 41U);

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

static void test_room_main_ptt_250ms_and_double_leave(void)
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

    /* 3. Quick double-click (< 250ms press, <= 320ms gap) leaves room without opening mic! */
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(80U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    advance_ms(120U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(80U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_RELEASED, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_LEAVE &&
           g_last_post.generation == 77U);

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

    /* 1. Independent ptt in IDLE: short press triggers ROOM_JOIN_ASSIGNED (never ROOM_JOIN). */
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PTT_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_PTT_RELEASED, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_JOIN_ASSIGNED &&
           g_last_post.generation == 0U);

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

    /* When independent ptt is declared, main hold in room does NOT open mic; main double-click leaves room. */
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
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_LEAVE &&
           g_last_post.generation == 91U);

    /* 3. Independent call key: IDLE short -> WECHAT_AUDIO_DIAL(contacts_generation). */
    g_snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_PRESSED, &acted);
    advance_ms(60U);
    poll_keys_at(NULL, XIAOTAI_LIVE_KEY_CALL_RELEASED, &acted);
    assert(acted && g_post_count == 1U && g_last_post.action == XIAOTAI_UI_WECHAT_AUDIO_DIAL &&
           g_last_post.generation == 88U);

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

static void test_panel_authorization(void)
{
    xiaotai_live_ui_reset();
    g_snap_err = XIAOTAI_OK;
    g_post_busy_left = 0;
    xiaotai_live_screen_t s;
    const xiaotai_live_screen_config_t cfg = {
        .width = W, .height = H, .strip_rows = ROWS, .strip = g_strip, .present = present_cb
    };
    assert(!xiaotai_live_screen_init(&s, &cfg));
    const uint16_t y = s.row_rect.y + s.row_rect.height / 2U;
    const uint16_t row = s.lines_rect.y + 3U * s.line_height / 2U;
    bool hit;
    static const struct {
        uint8_t page, slot, action;
        uint16_t x;
    } cases[] = {
        {0, 0, XIAOTAI_UI_AI_START, W / 6},
        {0, 1, XIAOTAI_UI_WECHAT_VIDEO_DIAL, W / 2},
        {0, 2, XIAOTAI_UI_WECHAT_AUDIO_DIAL, 5 * W / 6},
        {1, 0, XIAOTAI_UI_DIAL, W / 8},
        {1, 0, XIAOTAI_UI_DEVICE_VIDEO_SENDONLY, W / 8},
        {1, 0, XIAOTAI_UI_DEVICE_VIDEO_SENDRECV, W / 8},
        {2, 0, XIAOTAI_UI_ROOM_JOIN, W / 2},
        {3, 0, XIAOTAI_UI_SET_OUTPUT, W / 8},
        {3, 1, XIAOTAI_UI_SET_OUTPUT, 3 * W / 8},
        {3, 2, XIAOTAI_UI_SET_OUTPUT, 5 * W / 8},
        {3, 3, XIAOTAI_UI_VIEW_CLOSE, 7 * W / 8},
    };
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; ++i) {
        const uint8_t action = cases[i].action;
        const uint16_t x = cases[i].x;
        g_post_count = 0;
        g_snap = (xiaotai_ui_snapshot_t){.revision = 1, .contacts_generation = 9, .device_count = 1,
                                         .volume_percent = 50, .online = 1, .resident = 1};
        if (action == XIAOTAI_UI_VIEW_CLOSE) {
            g_snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
            g_snap.view.generation = 17;
        }
        xiaotai_live_screen_set_page(&s, cases[i].page);
        s.video_mode = cases[i].page == 1 && action != XIAOTAI_UI_DIAL;
        duplex = action == XIAOTAI_UI_DEVICE_VIDEO_SENDRECV;
        assert(!xiaotai_live_screen_draw(&s, NULL) && s.shown.buttons[cases[i].slot].disabled);
        assert(!xiaotai_live_screen_touch(&s, x, y, &hit) && !hit);
        if (cases[i].page == 1) {
            assert(s.shown.lines[1].ink == XIAOTAI_LIVE_INK_QUIET);
            assert(!xiaotai_live_screen_touch(&s, x, row, &hit) && !hit);
        }
        g_snap.actions = UINT64_C(1) << action;
        assert(!xiaotai_live_screen_draw(&s, NULL) && !s.shown.buttons[cases[i].slot].disabled);
        g_snap_err = XIAOTAI_ERR_BUSY;
        assert(xiaotai_live_screen_touch(&s, x, y, &hit) == XIAOTAI_ERR_BUSY && !hit);
        g_snap_err = XIAOTAI_OK;
        /* Same frame, only an unrelated action remains available. */
        g_snap.actions = action == XIAOTAI_UI_WECHAT_AUDIO_DIAL ? ALLOW(WECHAT_VIDEO_DIAL) :
                         action == XIAOTAI_UI_DEVICE_VIDEO_SENDONLY ? ALLOW(DEVICE_VIDEO_SENDRECV) :
                         action == XIAOTAI_UI_DEVICE_VIDEO_SENDRECV ? ALLOW(DEVICE_VIDEO_SENDONLY) :
                         ALLOW(WECHAT_AUDIO_DIAL);
        assert(xiaotai_live_screen_touch(&s, x, y, &hit) == XIAOTAI_ERR_INVALID_STATE);
        if (cases[i].page == 1)
            assert(xiaotai_live_screen_touch(&s, x, row, &hit) == XIAOTAI_ERR_INVALID_STATE);
        assert(!xiaotai_live_screen_draw(&s, NULL) && s.shown.buttons[cases[i].slot].disabled);
        g_snap.actions = UINT64_C(1) << action;
        assert(!xiaotai_live_screen_touch(&s, x, y, &hit) && !hit && !g_post_count);
        assert(!xiaotai_live_screen_draw(&s, NULL));
        if (cases[i].page == 1 || (cases[i].page == 0 && cases[i].slot)) {
            ++g_snap.contacts_generation;
            assert(xiaotai_live_screen_touch(&s, x, y, &hit) == XIAOTAI_ERR_INVALID_STATE);
            --g_snap.contacts_generation;
        }
        if (s.video_mode) {
            duplex = !duplex;
            g_snap.actions |= ALLOW(DEVICE_VIDEO_SENDONLY) | ALLOW(DEVICE_VIDEO_SENDRECV);
            assert(xiaotai_live_screen_touch(&s, x, row, &hit) == XIAOTAI_ERR_INVALID_STATE);
            duplex = !duplex;
        }
        if (action == XIAOTAI_UI_VIEW_CLOSE) {
            ++g_snap.view.generation;
            assert(xiaotai_live_screen_touch(&s, x, y, &hit) == XIAOTAI_ERR_INVALID_STATE);
            --g_snap.view.generation;
        }
        if (action == XIAOTAI_UI_SET_OUTPUT) {
            g_snap.muted = 1;
            assert(xiaotai_live_screen_touch(&s, x, y, &hit) == XIAOTAI_ERR_INVALID_STATE);
            g_snap.muted = 0;
        }
        if (action == XIAOTAI_UI_AI_START || action == XIAOTAI_UI_ROOM_JOIN) {
            g_snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
            g_snap.actions |= ALLOW(VIEW_CLOSE);
            assert(xiaotai_live_screen_touch(&s, x, y, &hit) == XIAOTAI_ERR_INVALID_STATE);
            g_snap.view.state = XIAOTAI_UI_SESSION_IDLE;
        }
        assert(!xiaotai_live_screen_touch(&s, x, y, &hit) && hit);
        assert(g_post_count == 1 && g_last_post.action == action);
        if (action == XIAOTAI_UI_VIEW_CLOSE) assert(g_last_post.generation == 17);
        if (cases[i].page == 1) {
            assert(!xiaotai_live_screen_touch(&s, x, row, &hit) && hit);
            assert(g_post_count == 2 && g_last_post.action == action && g_last_post.generation == 9);
        }
    }
    duplex = false;
    g_snap.view.state = XIAOTAI_UI_SESSION_IDLE;
    g_snap.actions = ALLOW(SET_OUTPUT) | ALLOW(VIEW_OPEN);
    g_snap.volume_percent = 0;
    assert(!xiaotai_live_screen_draw(&s, NULL) && s.shown.buttons[0].disabled && !s.shown.buttons[1].disabled);
    g_snap.volume_percent = 100;
    assert(!xiaotai_live_screen_draw(&s, NULL) && !s.shown.buttons[0].disabled && s.shown.buttons[1].disabled);
    g_snap.muted = 1;
    assert(!xiaotai_live_screen_draw(&s, NULL) && s.shown.buttons[0].disabled && s.shown.buttons[1].disabled);
    assert(!s.shown.buttons[2].disabled && s.shown.buttons[3].disabled);
    assert(!s.shown.buttons[3].label[0]);
    assert(!xiaotai_live_screen_touch(&s, 7 * W / 8, y, &hit) && !hit);
}

static void test_room_touch_actions(void)
{
    const uint64_t talk = UINT64_C(1) << XIAOTAI_UI_ROOM_TALK;
    const uint64_t listen = UINT64_C(1) << XIAOTAI_UI_ROOM_LISTEN;
    const uint64_t leave = UINT64_C(1) << XIAOTAI_UI_ROOM_LEAVE;
    xiaotai_live_ui_reset();
    g_snap_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0;
    g_snap = (xiaotai_ui_snapshot_t){.revision = 1, .resident = 1, .online = 1};
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 17;
    xiaotai_live_screen_t screen;
    const xiaotai_live_screen_config_t config = {
        .width = W, .height = H, .strip_rows = ROWS, .strip = g_strip, .present = present_cb
    };
    assert(!xiaotai_live_screen_init(&screen, &config));
    xiaotai_live_screen_set_page(&screen, 2U);
    bool painted, hit;
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    const uint16_t x = screen.row_rect.x + screen.row_rect.width / 4U;
    const uint16_t y = screen.row_rect.y + screen.row_rect.height / 2U;
    const uint16_t right = x + screen.row_rect.width / 2U;
    /* Leaving: the room is still ACTIVE, but both buttons are inert. */
    assert(screen.shown.buttons[0].disabled && screen.shown.buttons[1].disabled);
    assert(!xiaotai_live_screen_touch(&screen, x, y, &hit) && !hit);
    assert(!xiaotai_live_screen_touch(&screen, right, y, &hit) && !hit && !g_post_count);

    g_snap.actions = talk;
    ++g_snap.revision;
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    assert(!screen.shown.buttons[0].disabled && screen.shown.buttons[1].disabled);
    assert(!xiaotai_live_screen_touch(&screen, x, y, &hit) && hit);
    assert(g_post_count == 1 && g_last_post.action == XIAOTAI_UI_ROOM_TALK);
    g_snap.ptt = 1;
    ++g_snap.revision;
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    assert(screen.shown.buttons[0].disabled);
    g_snap.actions = listen | leave;
    ++g_snap.revision;
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    assert(!xiaotai_live_screen_touch(&screen, x, y, &hit) && hit);
    assert(g_post_count == 2 && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN);

    /* No repaint yet: recheck the exact gesture before posting or releasing the mic. */
    g_snap_err = XIAOTAI_ERR_BUSY;
    assert(xiaotai_live_screen_touch(&screen, x, y, &hit) == XIAOTAI_ERR_BUSY);
    g_snap_err = XIAOTAI_OK;
    g_snap.actions = 0;
    assert(xiaotai_live_screen_touch(&screen, right, y, &hit) == XIAOTAI_ERR_INVALID_STATE);
    g_snap.actions = talk | listen | leave;
    g_snap.ptt = 0;
    assert(xiaotai_live_screen_touch(&screen, x, y, &hit) == XIAOTAI_ERR_INVALID_STATE);
    g_snap.ptt = 1;
    g_snap.room.generation += UINT64_C(1) << 32;
    assert(xiaotai_live_screen_touch(&screen, x, y, &hit) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_screen_touch(&screen, right, y, &hit) == XIAOTAI_ERR_INVALID_STATE);
    assert(g_post_count == 2);

    g_snap.ptt = 0;
    g_snap.room.state = XIAOTAI_UI_SESSION_CONNECTING;
    g_snap.actions = leave;
    ++g_snap.revision;
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    assert(screen.shown.buttons[0].disabled && !screen.shown.buttons[1].disabled);
    assert(!xiaotai_live_screen_touch(&screen, right, y, &hit) && hit);
    assert(g_post_count == 3 && g_last_post.action == XIAOTAI_UI_ROOM_LEAVE &&
           g_last_post.generation == g_snap.room.generation);
    /* LEAVE alone must not also submit a disallowed LISTEN. */
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.ptt = 1;
    ++g_snap.revision;
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    assert(!xiaotai_live_screen_touch(&screen, right, y, &hit) && hit);
    assert(g_post_count == 4 && g_last_post.action == XIAOTAI_UI_ROOM_LEAVE);
}

static void test_touch_room_page_auto_release_mic(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    g_now_us = 7000000;

    const xiaotai_live_display_t full_disp = {
        .width = W,
        .height = H,
        .strip_rows = ROWS,
        .swap_bytes = false,
        .present = asm_present_cb,
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT,
    };
    assert(xiaotai_live_ui_install(&full_disp) == XIAOTAI_OK);
    xiaotai_live_screen_t screen;
    assert(xiaotai_live_ui_bind_screen(&screen, g_strip) == XIAOTAI_OK);

    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 801U;
    g_snap.actions = (UINT64_C(1) << XIAOTAI_UI_ROOM_TALK) | (UINT64_C(1) << XIAOTAI_UI_ROOM_LISTEN) |
                     (UINT64_C(1) << XIAOTAI_UI_ROOM_LEAVE);
    g_snap.online = 1U;
    g_snap.resident = 1U;
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 301U;
    snprintf(g_snap.room_code, sizeof g_snap.room_code, "654321");

    xiaotai_live_screen_set_page(&screen, 2U);
    bool painted = false, hit = false, acted = false;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);

    /* Tap BTN_ROOM_TALK (slot 0 of 2 buttons) to latch mic. */
    const uint16_t talk_x = (uint16_t)(screen.row_rect.x + screen.row_rect.width / 4U);
    const uint16_t talk_y = (uint16_t)(screen.row_rect.y + screen.row_rect.height / 2U);
    const uint16_t tab0_x = (uint16_t)(screen.tabbar_rect.x + screen.tabbar_rect.width / 8U);
    const uint16_t tab_y = (uint16_t)(screen.tabbar_rect.y + screen.tabbar_rect.height / 2U);

    /* 1. Latch mic then switch tab via touch -> MUST auto-post ROOM_LISTEN(301)! */
    g_post_count = 0U;
    assert(xiaotai_live_screen_touch(&screen, talk_x, talk_y, &hit) == XIAOTAI_OK && hit);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK && g_last_post.generation == 301U);
    g_snap.ptt = 1U;
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);

    assert(xiaotai_live_screen_touch(&screen, tab0_x, tab_y, &hit) == XIAOTAI_OK && hit);
    assert(screen.page == 0U);
    assert(g_post_count == 2U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 301U);
    g_snap.ptt = 0U;

    /* 2. Tab switch hitting BUSY MUST retry ROOM_LISTEN on next tick (with generation guard)! */
    xiaotai_live_screen_set_page(&screen, 2U);
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    g_post_count = 0U;
    assert(xiaotai_live_screen_touch(&screen, talk_x, talk_y, &hit) == XIAOTAI_OK && hit);
    g_snap.ptt = 1U;
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);

    g_post_busy_left = 1U;
    assert(xiaotai_live_screen_touch(&screen, tab0_x, tab_y, &hit) == XIAOTAI_ERR_BUSY && hit);
    assert(screen.page == 0U && g_post_count == 1U);
    g_next_input = (xiaotai_live_input_t){0};
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 2U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 301U);
    g_snap.ptt = 0U;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);

    /* 2b. Immediate tab switch after tapping TALK (before snapshot reflects ptt==1) still releases mic,
     * and generation change during BUSY retry drops stale pending release without closing new room! */
    xiaotai_live_screen_set_page(&screen, 2U);
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    g_post_count = 0U;
    assert(xiaotai_live_screen_touch(&screen, talk_x, talk_y, &hit) == XIAOTAI_OK && hit);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK);
    /* Intentionally keep g_snap.ptt == 0 (stale snapshot) and inject BUSY on tab leave. */
    g_post_busy_left = 1U;
    assert(xiaotai_live_screen_touch(&screen, tab0_x, tab_y, &hit) == XIAOTAI_ERR_BUSY && hit);
    assert(screen.page == 0U && g_post_count == 1U);
    /* Room generation changes to 305 before retry -> stale gen 301 release MUST NOT close gen 305! */
    g_snap.room.generation = 305U;
    g_snap.ptt = 1U;
    g_next_input = (xiaotai_live_input_t){0};
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_OK && !acted && g_post_count == 1U);
    g_snap.room.generation = 301U;
    g_snap.ptt = 0U;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);

    /* 3. Programmatic xiaotai_live_screen_set_page() off room page releases mic. */
    xiaotai_live_screen_set_page(&screen, 2U);
    g_snap.ptt = 1U;
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    g_post_count = 0U;
    xiaotai_live_screen_set_page(&screen, 3U);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 301U);
    g_snap.ptt = 0U;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);

    /* 4. Incoming call overlay ANSWER while on room page with mic latched releases mic before/with ANSWER. */
    xiaotai_live_screen_set_page(&screen, 2U);
    g_snap.ptt = 1U;
    g_snap.call.ringing = 1U;
    g_snap.call.state = XIAOTAI_UI_CALL_RINGING;
    g_snap.call.generation = 401U;
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    g_post_count = 0U;
    const uint16_t oy = (uint16_t)(screen.overlay_rect.y + 3U * screen.overlay_rect.height / 4U);
    const uint16_t ox_yes = (uint16_t)(screen.overlay_rect.x + screen.overlay_rect.width / 4U);
    assert(xiaotai_live_screen_touch(&screen, ox_yes, oy, &hit) == XIAOTAI_OK && hit);
    assert(g_post_count == 2U && g_post_log[0].action == XIAOTAI_UI_ROOM_LISTEN &&
           g_post_log[0].generation == 301U && g_post_log[1].action == XIAOTAI_UI_ANSWER &&
           g_post_log[1].generation == 401U);
    g_snap.call.ringing = 0U;
    g_snap.call.state = XIAOTAI_UI_CALL_IDLE;
    g_snap.ptt = 0U;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);

    /* 5. High-priority preemption (e.g. provisioning foreground) while room active & mic latched releases mic. */
    xiaotai_live_screen_set_page(&screen, 2U);
    g_snap.ptt = 1U;
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    g_post_count = 0U;
    g_snap.provisioning = XIAOTAI_UI_SETUP_WAITING;
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 301U);
    g_snap.provisioning = XIAOTAI_UI_SETUP_OFF;
    g_snap.ptt = 0U;

    /* 5b. Active room BTN_ROOM_LEAVE while mic latched releases mic + leaves room. */
    xiaotai_live_screen_set_page(&screen, 2U);
    g_snap.ptt = 1U;
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    g_post_count = 0U;
    const uint16_t leave_x = (uint16_t)(screen.row_rect.x + 3U * screen.row_rect.width / 4U);
    assert(xiaotai_live_screen_touch(&screen, leave_x, talk_y, &hit) == XIAOTAI_OK && hit);
    assert(g_post_count == 2U && g_post_log[0].action == XIAOTAI_UI_ROOM_LISTEN &&
           g_post_log[0].generation == 301U && g_post_log[1].action == XIAOTAI_UI_ROOM_LEAVE &&
           g_post_log[1].generation == 301U);
    g_snap.ptt = 0U;

    /* 6. live_ui_app_foreground(false) (screen off / background) releases mic with BUSY retry! */
    xiaotai_live_ui_reset();
    assert(xiaotai_live_ui_install(&full_disp) == XIAOTAI_OK);
    xiaotai_application_t app = {0};
    assert(xiaotai_live_ui_app(&app) == XIAOTAI_OK);
    assert(app.init() == XIAOTAI_OK);
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 302U;
    g_snap.ptt = 1U;
    ++g_snap.revision;
    g_fw_active = true;
    app.start();
    g_post_count = 0U;
    g_post_busy_left = 1U;
    app.foreground(false);
    assert(g_post_count == 0U);
    /* Next timer tick retries ROOM_LISTEN(302) and succeeds! */
    assert(g_last_timer_fn != NULL);
    g_last_timer_fn(g_last_timer_ctx);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN && g_last_post.generation == 302U);
    g_fw_active = false;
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
    const xiaotai_live_display_t touch_disp = {
        .width = W,
        .height = H,
        .strip_rows = ROWS,
        .swap_bytes = false,
        .present = asm_present_cb,
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN,
    };
    assert(xiaotai_live_ui_install(&touch_disp) == XIAOTAI_OK);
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

    /* 6. [P1-4] Combo key across UI page switch suppresses rescue timer. */
    g_fw_active = false;
    xiaotai_live_ui_reset();
    assert(xiaotai_live_ui_install(&touch_disp) == XIAOTAI_OK);
    xiaotai_live_screen_t screen;
    assert(xiaotai_live_ui_bind_screen(&screen, g_strip) == XIAOTAI_OK);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 950U;
    g_snap.online = 1U;
    g_snap.resident = 1U;
    g_snap.volume_percent = 50U;
    bool painted = false;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(&screen, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, &acted);
    xiaotai_live_screen_set_page(&screen, 1U);
    advance_ms(6000U);
    poll_keys_at(&screen, 0U, &acted);
    assert(!acted && g_post_count == 0U);
    advance_ms(40U);
    poll_keys_at(&screen, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, &acted);
    assert(!acted && g_post_count == 0U);

    xiaotai_live_ui_reset();
}

static void test_pr330_memo_fresh_snapshot_and_sub250ms_press_binding(void)
{
    xiaotai_live_ui_reset();
    g_fw_active = false;
    g_snap_err = g_poll_err = XIAOTAI_OK;
    g_post_busy_left = g_post_count = 0U;
    g_now_us = 12000000;

    const xiaotai_live_display_t touch_key_disp = {
        .width = W,
        .height = H,
        .strip_rows = ROWS,
        .swap_bytes = false,
        .present = asm_present_cb,
        .poll = asm_poll_cb,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                         XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN,
    };
    assert(xiaotai_live_ui_install(&touch_key_disp) == XIAOTAI_OK);
    xiaotai_live_screen_t screen;
    assert(xiaotai_live_ui_bind_screen(&screen, g_strip) == XIAOTAI_OK);

    /* Memo 1a (live_screen.c:1284): xiaotai_live_screen_set_page() off room page MUST check a FRESH
     * snapshot instead of stale screen->last_snapshot:
     *   - last_snapshot shows IDLE (not redrawn yet), while live g_snap is ACTIVE(901, ptt=1)
     *     -> set_page(0) MUST release gen 901! */
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 1001U;
    g_snap.online = 1U;
    g_snap.resident = 1U;
    g_snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    bool painted = false, acted = false;
    xiaotai_live_screen_set_page(&screen, 2U);
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    /* Backend enters room gen 901 with ptt=1 before UI redraws. */
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 901U;
    g_snap.ptt = 1U;
    ++g_snap.revision;
    g_post_count = 0U;
    xiaotai_live_screen_set_page(&screen, 0U);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN &&
           g_last_post.generation == 901U);

    /* Memo 1b (live_screen.c:1372): stale last_snapshot(IDLE) during set_page() MUST NOT wipe
     * an in-flight BUSY pending release for active live room gen 901! */
    xiaotai_live_screen_set_page(&screen, 2U);
    g_snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    g_snap.ptt = 0U;
    ++g_snap.revision;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK);
    /* Live room becomes ACTIVE(902) and key hold hits BUSY on release (arming pending release). */
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 902U;
    g_snap.ptt = 0U;
    g_post_count = 0U;
    advance_ms(40U);
    poll_keys_at(&screen, XIAOTAI_LIVE_KEY_PRESSED, &acted);
    advance_ms(250U);
    poll_keys_at(&screen, 0U, &acted);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_TALK && g_last_post.generation == 902U);
    g_post_busy_left = 2U;
    advance_ms(20U);
    g_next_input = (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_RELEASED};
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_ERR_BUSY);
    /* screen.last_snapshot is STILL IDLE! set_page(0) with BUSY post MUST preserve pending release(902). */
    xiaotai_live_screen_set_page(&screen, 0U);
    assert(g_post_count == 1U);
    g_next_input = (xiaotai_live_input_t){0};
    advance_ms(20U);
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 2U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN &&
           g_last_post.generation == 902U);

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
    assert(xiaotai_live_ui_install(&touch_key_disp) == XIAOTAI_OK);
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

    /* Memo 4 (P1-4, live_screen.c:1393-1419): Stale IDLE last_snapshot -> backend opens new room
     * with PTT -> leave hits snapshot BUSY with unknown room_gen (0) -> next fresh snapshot MUST
     * still post ROOM_LISTEN for that active room! */
    g_fw_active = false;
    xiaotai_live_ui_reset();
    assert(xiaotai_live_ui_install(&touch_key_disp) == XIAOTAI_OK);
    assert(xiaotai_live_ui_bind_screen(&screen, g_strip) == XIAOTAI_OK);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 1100U;
    g_snap.online = 1U;
    g_snap.resident = 1U;
    g_snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    xiaotai_live_screen_set_page(&screen, 2U);
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    /* Backend enters room gen 960 with ptt=1 before UI redraws; leave hits snapshot BUSY! */
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 960U;
    g_snap.ptt = 1U;
    ++g_snap.revision;
    g_post_count = 0U;
    g_snap_err = XIAOTAI_ERR_BUSY;
    xiaotai_live_screen_set_page(&screen, 0U);
    assert(g_post_count == 0U);
    /* Snapshot recovers -> next poll MUST emit ROOM_LISTEN(960)! */
    g_snap_err = XIAOTAI_OK;
    g_next_input = (xiaotai_live_input_t){0};
    advance_ms(20U);
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_OK && acted);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_ROOM_LISTEN &&
           g_last_post.generation == 960U);
    /* Verify unknown-gen BUSY leave when room is actually IDLE or ptt==0 emits NO spurious ROOM_LISTEN. */
    g_snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    g_snap.room.generation = 0U;
    g_snap.ptt = 0U;
    xiaotai_live_screen_set_page(&screen, 2U);
    g_post_count = 0U;
    g_snap_err = XIAOTAI_ERR_BUSY;
    xiaotai_live_screen_set_page(&screen, 0U);
    g_snap_err = XIAOTAI_OK;
    g_next_input = (xiaotai_live_input_t){0};
    advance_ms(20U);
    assert(xiaotai_live_ui_poll_input(&screen, NULL, &acted) == XIAOTAI_OK && !acted && g_post_count == 0U);

    g_fw_active = false;
    xiaotai_live_ui_reset();
}

/* An answered call keeps ringing set until it talks (ui_contract.h). Until then the answer is no longer open and
 * the only call action left is HANGUP, on every panel and key set. */
static xiaotai_err_t call_present(const xiaotai_live_screen_area_t *area, const uint16_t *pixels, void *ctx)
{
    (void)ctx;
    for (unsigned r = 0U; r < area->height; ++r)
        memcpy(g_screen[area->y + r], pixels + (size_t)r * area->width, area->width * sizeof *pixels);
    return XIAOTAI_OK;
}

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
    const xiaotai_live_screen_config_t cfg = {.width = width, .height = height, .strip = g_strip, .strip_rows = 8U,
                                              .present = call_present};
    assert(xiaotai_live_screen_init(screen, &cfg) == XIAOTAI_OK);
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
    assert(!screen->missing_shown);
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

/* Actions sent by one tap that stays down for three polls. */
static unsigned call_tap(xiaotai_live_screen_t *screen, unsigned x, unsigned y)
{
    const xiaotai_live_input_t down = {.x = (uint16_t)x, .y = (uint16_t)y, .down = true};
    unsigned sent = 0U;
    for (unsigned i = 0U; i < 3U; ++i) sent += call_poll(screen, down);
    return sent + call_poll(screen, (xiaotai_live_input_t){0});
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

static void test_answered_call_hangs_up_by_touch(void)
{
    static const uint16_t sizes[][2] = {{480U, 320U}, {320U, 240U}, {240U, 160U}};
    static const uint8_t setup[] = {XIAOTAI_UI_CALL_ANSWERING, XIAOTAI_UI_CALL_CONNECTING};
    static xiaotai_live_screen_t screen;
    for (unsigned size = 0U; size < 3U; ++size) {
        call_install(&screen, sizes[size][0], sizes[size][1], XIAOTAI_LIVE_KEY_CAPS_EXPLICIT);
        const xiaotai_live_screen_area_t *box = &screen.overlay_rect;
        const unsigned left = box->x + box->width / 4U, right = box->x + 3U * box->width / 4U;
        const unsigned buttons = box->y + 3U * box->height / 4U;
        /* The part of the action row that the panel leaves visible. */
        const unsigned row_x = sizes[size][0] / 2U, row_y = screen.row_rect.y + screen.row_rect.height - 1U;
        assert(row_y >= (unsigned)box->y + box->height);
        for (unsigned i = 0U; i < sizeof setup; ++i) {
            /* Ringing: answer left, reject right, nothing behind the panel. */
            xiaotai_live_screen_set_page(&screen, 0U);
            call_show(&screen, XIAOTAI_UI_CALL_RINGING, 1U, 61U);
            const uint16_t panel = g_screen[box->y][box->x];
            assert(screen.shown.overlay && strstr(screen.shown.overlay_text, "来电"));
            assert(!strcmp(screen.shown.overlay_yes, "接听") && !strcmp(screen.shown.overlay_no, "拒接"));
            assert(g_screen[buttons + 10U][box->x + 12U] != panel);
            assert(!call_tap(&screen, row_x, row_y));
            assert(call_tap(&screen, right, buttons) == 1U && call_sent(XIAOTAI_UI_REJECT, 61U));
            assert(call_tap(&screen, left, buttons) == 1U && call_sent(XIAOTAI_UI_ANSWER, 61U));

            /* Answered: says so, offers only 挂断. A second tap on the old answer button does nothing. */
            for (uint8_t page = 0U; page < XIAOTAI_LIVE_SCREEN_TABS; ++page) {
                xiaotai_live_screen_set_page(&screen, page);
                call_show(&screen, setup[i], 1U, 61U);
                assert(screen.shown.overlay && strstr(screen.shown.overlay_text, "正在接通"));
                assert(strstr(screen.shown.overlay_text, "Kitchen"));
                assert(!screen.shown.overlay_yes[0] && !strcmp(screen.shown.overlay_no, "挂断"));
                assert(g_screen[buttons + 10U][box->x + 12U] == panel);
                assert(!call_tap(&screen, left, buttons));
                assert(call_tap(&screen, right, buttons) == 1U && call_sent(XIAOTAI_UI_HANGUP, 61U));
                /* The call page's own button works where it shows; other pages stay blocked as while ringing. */
                const bool call_page = screen.shown.tab == 1U;
                assert(call_tap(&screen, row_x, row_y) == (call_page ? 1U : 0U));
                assert(call_sent(XIAOTAI_UI_HANGUP, 61U));
                assert(!call_tap(&screen, 7U * sizes[size][0] / 8U, sizes[size][1] - 2U) && screen.page == page);
            }

            /* The peer gave up and somebody else rings before the redraw: the tap still means the old call. */
            g_snap.call = (xiaotai_ui_call_t){.state = XIAOTAI_UI_CALL_RINGING, .ringing = 1U, .generation = 62U};
            assert(call_tap(&screen, right, buttons) == 1U && call_sent(XIAOTAI_UI_HANGUP, 61U));
            /* A finger that was already down when the new call appears neither answers nor ends it. */
            const xiaotai_live_input_t held = {.x = (uint16_t)right, .y = (uint16_t)buttons, .down = true};
            assert(call_poll(&screen, held) == 1U);
            call_show(&screen, XIAOTAI_UI_CALL_RINGING, 1U, 62U);
            assert(!call_poll(&screen, held) && !call_poll(&screen, (xiaotai_live_input_t){0}));
        }

        /* Connected, and an outgoing call from the first ring on: no panel, the call page's button. */
        static const uint8_t plain[] = {XIAOTAI_UI_CALL_DIALING, XIAOTAI_UI_CALL_ANSWERING,
                                        XIAOTAI_UI_CALL_CONNECTING, XIAOTAI_UI_CALL_TALKING};
        static const char *const words[] = {"呼叫中", "接听中", "连接中", "通话中"};
        xiaotai_live_screen_set_page(&screen, 1U);
        for (unsigned i = 0U; i < sizeof plain; ++i) {
            call_show(&screen, plain[i], 0U, 63U);
            assert(!screen.shown.overlay && strstr(screen.shown.lines[1].text, words[i]));
            assert(call_tap(&screen, row_x, row_y) == 1U && call_sent(XIAOTAI_UI_HANGUP, 63U));
        }
    }
    xiaotai_live_ui_reset();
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

static void test_answered_call_on_small_and_eye_displays(void)
{
    static xiaotai_live_screen_t screen;
    call_install(&screen, 128U, 64U, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);
    call_show(&screen, XIAOTAI_UI_CALL_RINGING, 1U, 91U);
    assert(!strcmp(screen.shown.lines[0].text, "INCOMING CALL"));
    assert(call_click(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED) == 1U && call_sent(XIAOTAI_UI_ANSWER, 91U));
    for (uint8_t state = XIAOTAI_UI_CALL_ANSWERING; state <= XIAOTAI_UI_CALL_CONNECTING; ++state) {
        call_show(&screen, state, 1U, 91U);
        assert(!strcmp(screen.shown.lines[0].text, "CALL CONNECTING") && !strcmp(screen.shown.lines[1].text, "Kitchen"));
        assert(!screen.shown.overlay && !screen.cjk_shown);
        assert(!call_poll(NULL, (xiaotai_live_input_t){0}));
        assert(call_click(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED) == 1U);
        assert(call_sent(XIAOTAI_UI_HANGUP, 91U));
    }

    call_install(&screen, 320U, 160U, 0U);
    screen.config.dual_eyes = true;
    call_show(&screen, XIAOTAI_UI_CALL_RINGING, 1U, 92U);
    assert(!strcmp(screen.shown.lines[0].text, "来电") && !strcmp(screen.shown.lines[3].text, "按键接听"));
    for (uint8_t state = XIAOTAI_UI_CALL_ANSWERING; state <= XIAOTAI_UI_CALL_CONNECTING; ++state) {
        call_show(&screen, state, 1U, 92U);
        assert(!strcmp(screen.shown.lines[0].text, "正在接通") && !strcmp(screen.shown.lines[3].text, "按键挂断"));
        assert(call_poll(&screen, (xiaotai_live_input_t){.keys = XIAOTAI_LIVE_KEY_PRESSED}) == 1U);
        assert(call_sent(XIAOTAI_UI_HANGUP, 92U));
    }
    for (uint8_t state = XIAOTAI_UI_CALL_DIALING; state <= XIAOTAI_UI_CALL_TALKING; ++state) {
        call_show(&screen, state, 0U, 93U);
        assert(!strcmp(screen.shown.lines[0].text, "通话中") && !strcmp(screen.shown.lines[3].text, "按键挂断"));
    }
    xiaotai_live_ui_reset();
}

static void test_issue_160_p1_2_ai_failure_hint(void)
{
    xiaotai_live_screen_t screen;
    const xiaotai_live_screen_config_t cfg = {
        .width = W, .height = H, .strip = g_strip, .strip_rows = ROWS, .present = present_cb,
    };
    assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_OK);
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.version = XIAOTAI_UI_CONTRACT_VERSION;
    g_snap.size = sizeof g_snap;
    g_snap.revision = 1U;
    g_snap.online = 1U;
    g_snap.resident = 1U;
    g_snap.binding.state = XIAOTAI_UI_BOUND;
    g_snap.ai.state = XIAOTAI_UI_SESSION_IDLE;

    bool painted = false;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_OK && painted);
    const xiaotai_live_screen_view_t *v = xiaotai_live_screen_view(&screen);
    assert(v->tab == 0U && v->lines[4].text[0] == '\0' && screen.missing_shown == 0U);

    /* 1. Network / general AI failure -> Tab 0 shows explicit failure count hint in INK_BAD. */
    g_snap.revision = 2U;
    g_snap.last_failures = 1U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_OK && painted);
    v = xiaotai_live_screen_view(&screen);
    assert(v->lines[4].ink == XIAOTAI_LIVE_INK_BAD);
    assert(strstr(v->lines[4].text, "会话失败次数 1") != NULL);
    assert(strstr(v->lines[4].text, "请检查网络") != NULL);
    assert(screen.missing_shown == 0U);

    /* 2. NO_MEMORY failure -> Tab 0 distinguishes memory failure clearly with zero missing CJK glyphs. */
    g_snap.revision = 3U;
    g_snap.last_failures = 2U;
    g_snap.no_memory = 1U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_OK && painted);
    v = xiaotai_live_screen_view(&screen);
    assert(v->lines[4].ink == XIAOTAI_LIVE_INK_BAD);
    assert(strstr(v->lines[4].text, "会话失败次数 2") != NULL);
    assert(strstr(v->lines[4].text, "内存不足") != NULL);
    assert(screen.missing_shown == 0U);

    /* 3. Subsequent successful AI session acknowledges prior failure count and clears hint on return to IDLE. */
    g_snap.revision = 4U;
    g_snap.no_memory = 0U;
    g_snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.ai.generation = 9U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_OK && painted);
    v = xiaotai_live_screen_view(&screen);
    assert(strstr(v->lines[4].text, "已对话") != NULL && screen.missing_shown == 0U);

    g_snap.revision = 5U;
    g_snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_OK && painted);
    v = xiaotai_live_screen_view(&screen);
    assert(v->lines[4].text[0] == '\0' && screen.missing_shown == 0U);

    /* 4. New failure after recovery displays updated count; pure no_memory without new count also warns. */
    g_snap.revision = 6U;
    g_snap.last_failures = 3U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_OK && painted);
    v = xiaotai_live_screen_view(&screen);
    assert(v->lines[4].ink == XIAOTAI_LIVE_INK_BAD && strstr(v->lines[4].text, "会话失败次数 3") != NULL);
    assert(screen.missing_shown == 0U);

    g_snap.revision = 7U;
    g_snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_OK && painted);
    g_snap.revision = 8U;
    g_snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    g_snap.no_memory = 1U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &g_snap, &painted) == XIAOTAI_OK && painted);
    v = xiaotai_live_screen_view(&screen);
    assert(v->lines[4].ink == XIAOTAI_LIVE_INK_BAD && strstr(v->lines[4].text, "内存不足") != NULL);
    assert(screen.missing_shown == 0U);
}

extern xiaotai_ui_ota_snapshot_t test_ota;
extern xiaotai_err_t test_ota_err;

static xiaotai_err_t ota_present(const xiaotai_live_screen_area_t *a, const uint16_t *pixels, void *ctx)
{
    unsigned *stalls = ctx;
    if (*stalls && a->y >= H / 2U) {
        --*stalls;
        return XIAOTAI_ERR_BUSY;
    }
    return present_cb(a, pixels, NULL);
}

static void test_ota_touch(void)
{
    unsigned stalls = 0;
    xiaotai_live_screen_t s;
    const xiaotai_live_screen_config_t cfg = {
        .width = W, .height = H, .strip = g_strip, .strip_rows = ROWS, .present = ota_present, .ctx = &stalls,
    };
    assert(!xiaotai_live_screen_init(&s, &cfg));
    const uint16_t entry = s.lines_rect.y + 3 * s.line_height + (H == 240 ? 32 : 2);
    const uint16_t row = s.row_rect.y + 10;
    bool hit, painted;
    g_snap = (xiaotai_ui_snapshot_t){.revision = 1};
    g_post_count = g_post_busy_left = 0;
    g_snap_err = XIAOTAI_OK;
    xiaotai_live_screen_set_page(&s, 3);
    assert(!xiaotai_live_screen_draw(&s, NULL));
    assert(!xiaotai_live_screen_touch(&s, 20, entry, &hit) && !hit);
    test_ota = (xiaotai_ui_ota_snapshot_t){
        .version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION, .size = sizeof test_ota, .revision = 1, .generation = 42,
        .current_version = "3.0.1", .current_build_number = 123, .actions = UINT64_C(1) << XIAOTAI_UI_OTA_CHECK,
    };
    test_ota_err = XIAOTAI_OK;
    assert(!xiaotai_live_screen_draw(&s, NULL) && !s.shown.lines[3].text[0]); /* no touch yet */
    assert(!xiaotai_live_screen_touch(&s, W - 20, H - 10, &hit) && hit);
    assert(!xiaotai_live_screen_draw(&s, NULL) && s.shown.lines[3].text[0]);
    assert(!xiaotai_live_screen_touch(&s, 20, entry, &hit) && hit);
    assert(!xiaotai_live_screen_draw(&s, NULL) && strstr(s.shown.lines[1].text, "3.0.1"));
    assert(!s.missing_shown && strstr(s.shown.lines[0].text, "123"));
    test_ota_err = XIAOTAI_ERR_BUSY;
    assert(xiaotai_live_screen_touch(&s, 20, row, &hit) == XIAOTAI_ERR_BUSY && hit);
    assert(!xiaotai_live_screen_draw(&s, NULL));
    assert(!xiaotai_live_screen_touch(&s, 20, row, &hit) && !hit);
    test_ota_err = XIAOTAI_OK;
    assert(!xiaotai_live_screen_draw(&s, NULL));
    g_post_busy_left = 1;
    assert(xiaotai_live_screen_touch(&s, 20, row, &hit) == XIAOTAI_ERR_BUSY && hit);
    assert(!xiaotai_live_screen_draw(&s, NULL) && s.shown.lines[5].text[0]);
    assert(!xiaotai_live_screen_touch(&s, 20, row, &hit) && hit);
    assert(g_last_post.action == XIAOTAI_UI_OTA_CHECK && g_last_post.generation == 42);
    assert(!xiaotai_live_screen_draw(&s, NULL));
    assert(!xiaotai_live_screen_touch(&s, 20, row, &hit) && !hit);
    test_ota.stage = XIAOTAI_UI_OTA_AVAILABLE;
    test_ota.actions = UINT64_C(1) << XIAOTAI_UI_OTA_CONFIRM_INSTALL;
    test_ota.candidate_build_number = UINT32_MAX;
    strcpy(test_ota.candidate_version, "3.0.2");
    ++test_ota.generation;
    ++test_ota.revision;
    stalls = 2;
    for (int i = 0; i < 2; ++i) {
        assert(xiaotai_live_screen_draw(&s, NULL) == XIAOTAI_ERR_BUSY);
        assert(!xiaotai_live_screen_touch(&s, W - 20, row, &hit) && !hit);
    }
    assert(!xiaotai_live_screen_draw(&s, &painted) && painted && strstr(s.shown.lines[3].text, "3.0.2"));
    assert(!s.missing_shown);
    assert(strstr(s.shown.lines[2].text, "4294967295"));
    assert(!xiaotai_live_screen_touch(&s, 20, row, &hit) && g_post_count == 1);
    ++test_ota.generation;
    ++test_ota.revision;
    assert(xiaotai_live_screen_touch(&s, W - 20, row, &hit) == XIAOTAI_ERR_INVALID_STATE && g_post_count == 1);
    assert(!xiaotai_live_screen_draw(&s, &painted) && painted);
    assert(!xiaotai_live_screen_touch(&s, W - 20, row, &hit) && hit);
    assert(g_post_count == 2 && g_last_post.action == XIAOTAI_UI_OTA_CONFIRM_INSTALL && g_last_post.generation == 44);
    test_ota.stage = XIAOTAI_UI_OTA_DOWNLOADING;
    test_ota.progress_percent = 85;
    test_ota.actions = UINT64_C(1) << XIAOTAI_UI_OTA_CANCEL;
    ++test_ota.generation;
    ++test_ota.revision;
    stalls = 1;
    assert(xiaotai_live_screen_draw(&s, NULL) == XIAOTAI_ERR_BUSY);
    test_ota.progress_percent = 100;
    ++test_ota.revision;
    assert(!xiaotai_live_screen_draw(&s, NULL) && strstr(s.shown.lines[4].text, "85%"));
    assert(!xiaotai_live_screen_draw(&s, NULL) && strstr(s.shown.lines[4].text, "100%"));
    assert(!xiaotai_live_screen_touch(&s, 20, row, &hit) && g_last_post.action == XIAOTAI_UI_OTA_CANCEL);
    test_ota.progress_percent = 0;
    for (unsigned stage = XIAOTAI_UI_OTA_VERIFYING; stage <= XIAOTAI_UI_OTA_TRIAL; ++stage) {
        test_ota.stage = stage;
        ++test_ota.generation;
        ++test_ota.revision;
        assert(!xiaotai_live_screen_draw(&s, NULL));
        assert(!xiaotai_live_screen_touch(&s, 20, row, &hit) && g_post_count == 3);
        assert(!strstr(s.shown.lines[4].text, "成功") && !strstr(s.shown.lines[4].text, "SUCCESS"));
    }
    test_ota.stage = XIAOTAI_UI_OTA_FAILED;
    test_ota.actions = UINT64_C(1) << XIAOTAI_UI_OTA_RECHECK;
    char previous[XIAOTAI_LIVE_SCREEN_TEXT_MAX] = "";
    for (unsigned i = 1; i <= XIAOTAI_UI_OTA_FAILURE_ROLLBACK; ++i) {
        test_ota.failure = i;
        ++test_ota.generation;
        ++test_ota.revision;
        assert(!xiaotai_live_screen_draw(&s, NULL) && strcmp(previous, s.shown.lines[4].text));
        strcpy(previous, s.shown.lines[4].text);
        assert(!s.missing_shown);
    }
    assert(!xiaotai_live_screen_touch(&s, 20, row, &hit) && g_last_post.action == XIAOTAI_UI_OTA_RECHECK);
    test_ota.actions = 0;
    test_ota.failure = 0;
    for (unsigned stage = 0; stage <= XIAOTAI_UI_OTA_CANCELLED; ++stage) {
        ++test_ota.generation;
        ++test_ota.revision;
        test_ota.stage = stage;
        assert(!xiaotai_live_screen_draw(&s, NULL) && !s.missing_shown && s.shown.lines[4].text[0]);
        assert(!xiaotai_live_screen_touch(&s, 20, row, &hit) && !hit);
        assert(!xiaotai_live_screen_touch(&s, W - 20, row, &hit) && !hit);
    }
    assert(!xiaotai_live_screen_touch(&s, W / 2, row, &hit) && hit);
    assert(!xiaotai_live_screen_draw(&s, NULL) && s.shown.lines[3].text[0]);
    assert(!xiaotai_live_screen_touch(&s, W - 20, row, &hit) && !hit && s.shown.buttons[3].disabled);
    g_snap.actions = ALLOW(VIEW_OPEN);
    assert(!xiaotai_live_screen_draw(&s, NULL));
    assert(!xiaotai_live_screen_touch(&s, W - 20, row, &hit) && !hit && !s.shown.buttons[3].label[0]);
    test_ota_err = XIAOTAI_ERR_NOT_SUPPORTED;
    assert(!xiaotai_live_screen_draw(&s, NULL) && !s.shown.lines[3].text[0]);
}

int main(void)
{
#if defined(TEST_OTA_ASCII) || defined(TEST_OTA_SMALL)
    test_ota_touch();
    return 0;
#endif
    xiaotai_live_screen_t screen;
    const xiaotai_live_screen_config_t cfg = {
        .width = W,
        .height = H,
        .strip = g_strip,
        .strip_rows = ROWS,
        .present = present_cb,
    };
    assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_OK);

    /* 1. AI active page renders full RGB565 strips and translates emotion. */
    memset(&g_snap, 0, sizeof g_snap);
    g_snap.revision = 1U;
    g_snap.resident = 1U;
    g_snap.online = 1U;
    g_snap.volume_percent = 60U;
    g_snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.ai.generation = 7U;
    g_snap.ai.elapsed_s = 65U;
    snprintf(g_snap.ai_emotion, sizeof g_snap.ai_emotion, "happy");
    snprintf(g_snap.ai_text, sizeof g_snap.ai_text, "你好，小钛已就绪。");

    bool painted = false;
    memset(g_covered, 0, sizeof g_covered);
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    for (unsigned y = 0; y < H; ++y) assert(g_covered[y] == 1U);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[0].text, "开心") != NULL);

    assert(!screen.shown.buttons[0].label[0] && !strcmp(screen.shown.buttons[1].label, "结束"));
    assert(!strstr(screen.shown.lines[5].text, "说完"));

    /* Every tag the platform's ten words map to is shown in Chinese. */
    static const char *const k_tags[] = {"neutral", "laughing", "relaxed", "loving", "thinking",
                                         "surprised", "confident", "sleepy", "confused", "happy"};
    for (size_t i = 0U; i < sizeof k_tags / sizeof k_tags[0]; ++i) {
        snprintf(g_snap.ai_emotion, sizeof g_snap.ai_emotion, "%s", k_tags[i]);
        assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
        assert(strstr(xiaotai_live_screen_view(&screen)->lines[0].text, "情绪：") != NULL);
        assert(strstr(xiaotai_live_screen_view(&screen)->lines[0].text, k_tags[i]) == NULL);
    }

    /* Unchanged draw paints nothing. */
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && !painted);

    /* Key press during active AI posts AI_SUBMIT echoing generation 7. */
    g_post_count = 0;
    assert(xiaotai_live_screen_key(&screen) == XIAOTAI_OK);
    assert(g_post_count == 1U && g_last_post.action == XIAOTAI_UI_AI_SUBMIT && g_last_post.generation == 7U);

    /* 2. Incoming call overlay: touching YES posts ANSWER echoing call.generation (zero polling). */
    g_snap.revision = 2U;
    g_snap.call.state = XIAOTAI_UI_CALL_RINGING;
    g_snap.call.ringing = 1U;
    g_snap.call.generation = 19U;
    snprintf(g_snap.call.peer, sizeof g_snap.call.peer, "Kitchen");
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(xiaotai_live_screen_view(&screen)->overlay);

    const uint16_t oy = (uint16_t)(screen.overlay_rect.y + 3U * screen.overlay_rect.height / 4U);
    const uint16_t ox_yes = (uint16_t)(screen.overlay_rect.x + screen.overlay_rect.width / 4U);
    bool hit = false;
    assert(xiaotai_live_screen_touch(&screen, ox_yes, oy, &hit) == XIAOTAI_OK && hit);
    assert(g_last_post.action == XIAOTAI_UI_ANSWER && g_last_post.generation == 19U);

    /* 3. Room page shows local password ONLY when room was created locally. */
    g_snap.revision = 3U;
    g_snap.call.ringing = 0U;
    g_snap.call.state = XIAOTAI_UI_CALL_IDLE;
    g_snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    g_snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    g_snap.room.generation = 25U;
    snprintf(g_snap.room_code, sizeof g_snap.room_code, "123456");
    g_has_local_pw = true;
    memcpy(g_local_pw, "0482", 5U);
    xiaotai_live_screen_set_page(&screen, 2U);
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[2].text, "0482") != NULL);

    /* Invite room (not created locally) must NOT show a password line. */
    g_has_local_pw = false;
    g_snap.revision = 4U;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(xiaotai_live_screen_view(&screen)->lines[2].text[0] == '\0');

    /* 4. Contacts page dials using contacts_generation + zero-based index. */
    g_snap.revision = 5U;
    g_snap.room.state = XIAOTAI_UI_SESSION_IDLE;
    g_snap.contacts_generation = 33U;
    g_snap.actions = ALLOW(DIAL) | ALLOW(WECHAT_VIDEO_DIAL) | ALLOW(WECHAT_AUDIO_DIAL);
    g_snap.device_count = 1U;
    g_contacts[0] = (xiaotai_ui_contact_t){.online_known = true, .online = true, .name = "LivingRoom"};
    xiaotai_live_screen_set_page(&screen, 1U);
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[1].text, "LivingRoom") != NULL);
    const uint16_t row_y = (uint16_t)(screen.row_rect.y + screen.row_rect.height / 2U);
    assert(xiaotai_live_screen_touch(&screen, W / 8U, row_y, &hit) == XIAOTAI_OK && hit);
    assert(g_last_post.action == XIAOTAI_UI_DIAL && g_last_post.generation == 33U && g_last_post.value == 0U);

    xiaotai_live_screen_set_page(&screen, 0U);
    guide = XIAOTAI_UI_WECHAT_SHOW_MINI_PROGRAM;
    g_snap.revision++;
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[3].text, "授权"));
    assert(!xiaotai_live_screen_touch(&screen, W / 2U, row_y, &hit) && hit);
    assert(g_last_post.action == XIAOTAI_UI_WECHAT_VIDEO_DIAL && g_last_post.generation == 33);
    assert(!xiaotai_live_screen_touch(&screen, 5 * W / 6U, row_y, &hit) && hit);
    assert(g_last_post.action == XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    guide = 0;
    ++g_snap.call.generation;
    g_snap.call.end_reason = XIAOTAI_UI_CLOUD_FAILED;
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    assert(!strcmp(screen.shown.lines[0].text, "呼叫失败，请稍后再拨"));
    ++g_snap.revision;
    assert(!xiaotai_live_screen_draw(&screen, &painted) && !painted);
    assert(!xiaotai_live_screen_touch(&screen, W / 2U, row_y, &hit) && hit);
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    assert(!strstr(screen.shown.lines[0].text, "失败"));
    g_post_busy_left = 1;
    assert(xiaotai_live_screen_touch(&screen, W / 2U, row_y, &hit) == XIAOTAI_ERR_BUSY && hit);
    assert(!xiaotai_live_screen_draw(&screen, &painted) && painted);
    assert(strstr(screen.shown.lines[0].text, "呼叫失败"));

    /* 5. Provisioning 48B address & SAVING / SAVE_FAILED / DONE states. */
    g_snap.revision = 6U;
    g_snap.provisioning = XIAOTAI_UI_SETUP_SAVING;
    snprintf(g_snap.setup_name, sizeof g_snap.setup_name, "XiaoTai-ABCD");
    snprintf(g_snap.setup_address, sizeof g_snap.setup_address, "http://192.168.4.1/portal-setup-address-123456");
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[4].text, "192.168.4.1/portal-setup-address-123456") != NULL);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[5].text, "正在保存") != NULL);

    g_snap.revision = 7U;
    g_snap.provisioning = XIAOTAI_UI_SETUP_SAVE_FAILED;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[5].text, "保存失败") != NULL);

    g_snap.revision = 8U;
    g_snap.provisioning = XIAOTAI_UI_SETUP_DONE;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(strstr(xiaotai_live_screen_view(&screen)->lines[5].text, "已保存") != NULL);

    /* 6. Binding PENDING_CONFIRM shows local confirm & cancel buttons echoing binding.generation. */
    g_snap.revision = 9U;
    g_snap.provisioning = XIAOTAI_UI_SETUP_OFF;
    g_snap.setup_address[0] = '\0';
    g_snap.binding.generation = 88U;
    g_snap.binding.state = XIAOTAI_UI_BIND_PENDING_CONFIRM;
    assert(xiaotai_live_screen_draw(&screen, &painted) == XIAOTAI_OK && painted);
    assert(xiaotai_live_screen_touch(&screen, W / 4U, row_y, &hit) == XIAOTAI_OK && hit);
    assert(g_last_post.action == XIAOTAI_UI_BIND_CONFIRM && g_last_post.generation == 88U);

    test_live_ui_install_and_modes();
    test_pending_key_release_on_busy_and_guards();
    test_pending_release_retries_while_poll_fails();
    test_live_ui_app_provider();
    test_poll_failure_does_not_block_first_frame();
    test_strip10_swap_bytes_busy_retry_first_frame();
    test_mid_frame_busy_blocks_stale_touch();
    test_reg_contacts_pagination_reset_and_status_copy();
    test_compact_key_display();
    test_volume_edges();
    test_eye_display();
    test_default_bind_transition_no_confirm_residue();
    test_declared_keys_validation_and_zero_response();
    test_gesture_short_double_long_and_debounce();
    test_room_main_ptt_250ms_and_double_leave();
    test_idle_3s_reprovision_and_10s_rescue_disambiguation();
    test_binding_page_keys();
    test_combo_vol_up_down_suppresses_single_keys_and_rescues();
    test_independent_ptt_and_call_keys();
    test_panel_authorization();
    test_room_touch_actions();
    test_touch_room_page_auto_release_mic();
    test_busy_release_preemption_cross_room_and_bg_retry();
    test_pr330_memo_fresh_snapshot_and_sub250ms_press_binding();
    test_answered_call_hangs_up_by_touch();
    test_answered_call_hangs_up_by_key();
    test_answered_call_on_small_and_eye_displays();
    test_issue_160_p1_2_ai_failure_hint();
    test_ota_touch();

    puts("live_screen: OK");
    return 0;
}
