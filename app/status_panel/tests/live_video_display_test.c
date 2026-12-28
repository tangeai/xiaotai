// SPDX-License-Identifier: MIT
/* The panel stores a borrowed source for the companion renderer. It must
 * never request or release frames, even when the peer sends video. */
#undef NDEBUG
#include "live_screen.h"

#include <assert.h>
#include <string.h>

static bool mock_acquire(void *ctx, uint32_t last_seq, xiaotai_live_video_frame_t *out)
{
    (void)last_seq;
    (void)out;
    ++*(unsigned *)ctx;
    return false;
}

static void mock_release(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    (void)frame;
    ++*(unsigned *)ctx;
}

static void test_install_contract(void)
{
    xiaotai_live_ui_reset();
    xiaotai_live_video_source_t out = {0};
    assert(!xiaotai_live_video_ui_installed(&out));

    /* Partial callbacks rejected, leaving state unchanged. */
    xiaotai_live_video_source_t bad1 = {.ctx = (void *)1, .acquire = mock_acquire, .release = NULL};
    xiaotai_live_video_source_t bad2 = {.ctx = (void *)1, .acquire = NULL, .release = mock_release};
    assert(xiaotai_live_video_ui_install(&bad1) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_video_ui_install(&bad2) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_live_video_ui_installed(NULL));

    /* Valid install copied by value. */
    unsigned mock = 0;
    xiaotai_live_video_source_t good = {.ctx = &mock, .acquire = mock_acquire, .release = mock_release};
    assert(xiaotai_live_video_ui_install(&good) == XIAOTAI_OK);
    memset(&good, 0, sizeof(good));
    assert(xiaotai_live_video_ui_installed(&out));
    assert(out.ctx == &mock && out.acquire == mock_acquire && out.release == mock_release);

    /* Partial arg leaves already-installed source intact. */
    assert(xiaotai_live_video_ui_install(&bad1) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_video_ui_installed(&out) && out.ctx == &mock);

    /* Reject while framework is active. */
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){0}) == XIAOTAI_OK);
    assert(xiaotai_live_video_ui_install(NULL) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_video_ui_installed(NULL));
    xiaotai_framework_reset();

    /* Clear via NULL and via zeroed struct. */
    assert(xiaotai_live_video_ui_install(NULL) == XIAOTAI_OK);
    assert(!xiaotai_live_video_ui_installed(NULL));
    good = (xiaotai_live_video_source_t){.ctx = &mock, .acquire = mock_acquire, .release = mock_release};
    assert(xiaotai_live_video_ui_install(&good) == XIAOTAI_OK);
    xiaotai_live_video_source_t zero = {0};
    assert(xiaotai_live_video_ui_install(&zero) == XIAOTAI_OK);
    assert(!xiaotai_live_video_ui_installed(NULL));

    /* Reset after a partial start clears both copies. Empty reads must not
     * overwrite either caller's last successful snapshot. */
    xiaotai_live_display_t display = {.declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT};
    assert(xiaotai_live_ui_install(&display) == XIAOTAI_OK);
    assert(xiaotai_live_video_ui_install(&good) == XIAOTAI_OK);
    assert(xiaotai_live_ui_installed(NULL) && xiaotai_live_video_ui_installed(NULL));
    xiaotai_live_ui_reset();
    xiaotai_live_ui_reset();
    assert(!xiaotai_live_ui_installed(&display) && display.declared_keys == XIAOTAI_LIVE_KEY_CAPS_EXPLICIT);
    assert(!xiaotai_live_video_ui_installed(&out) && out.ctx == &mock);
    assert(xiaotai_live_ui_install(&display) == XIAOTAI_OK);
    xiaotai_live_ui_reset();
}

static unsigned presented;
static xiaotai_err_t result;

static xiaotai_err_t present(uint16_t x, uint16_t y, uint16_t width, uint16_t rows, const uint16_t *pixels)
{
    assert(!x && y == presented && rows && rows <= 8 && pixels);
    if (result != XIAOTAI_OK) return result;
    for (unsigned i = 0; i < width * rows; ++i) assert(!pixels[i] || pixels[i] == UINT16_MAX);
    presented += rows;
    return XIAOTAI_OK;
}

static void test_status_during_video_call(uint16_t width, uint16_t height)
{
    unsigned callbacks = 0;
    const xiaotai_live_video_source_t source = {.ctx = &callbacks, .acquire = mock_acquire, .release = mock_release};
    const xiaotai_live_display_t display = {.width = width, .height = height, .strip_rows = 8,
                                            .present = present, .swap_bytes = true};
    assert(xiaotai_live_ui_install(&display) == XIAOTAI_OK);
    assert(xiaotai_live_video_ui_install(&source) == XIAOTAI_OK);
    uint16_t strip[128 * 8];
    xiaotai_live_screen_t screen;
    assert(xiaotai_live_ui_bind_screen(&screen, strip) == XIAOTAI_OK);
    xiaotai_ui_snapshot_t snap = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap,
        .call = {.state = XIAOTAI_UI_CALL_TALKING, .generation = 1U, .video = 1U, .peer = "Kitchen"},
        .call_video_dir = XIAOTAI_UI_CALL_VIDEO_SENDRECV,
    };

    bool painted = true;
    presented = 0;
    result = XIAOTAI_ERR_BUSY;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_ERR_BUSY);
    assert(!painted && !presented && !callbacks);
    result = XIAOTAI_OK;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK);
    assert(painted && presented == height && !callbacks);
    assert(!strcmp(screen.shown.lines[0].text, "IN CALL"));
    assert(!strcmp(screen.shown.lines[1].text, "Kitchen"));

    snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    snap.call_video_rotation = 1U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK);
    assert(!painted && presented == height && !callbacks);
    presented = 0;
    snap.call.state = XIAOTAI_UI_CALL_CONNECTING;
    result = XIAOTAI_FAIL;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_FAIL);
    assert(!painted && !screen.drawn && !presented && !callbacks);
    result = XIAOTAI_OK;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK && painted);
    assert(presented == height && !callbacks);
    if (width == 61U) {
        assert(!strcmp(screen.shown.lines[0].text, "CALL CONNE"));
        assert(!strcmp(screen.shown.lines[1].text, "CTING"));
        assert(!strcmp(screen.shown.lines[2].text, "Kitchen"));
    }
    presented = 0;
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK);
    assert(painted && presented == height);
    xiaotai_live_video_source_t copy;
    assert(xiaotai_live_video_ui_installed(&copy) && copy.ctx == &callbacks && copy.acquire == mock_acquire);
    xiaotai_live_ui_reset();
    assert(!callbacks && !xiaotai_live_video_ui_installed(NULL));
}

static void test_colour_binding_only(void)
{
    unsigned callbacks = 0;
    const xiaotai_live_video_source_t source = {.ctx = &callbacks, .acquire = mock_acquire, .release = mock_release};
    xiaotai_live_display_t display = {.width = 320, .height = 240, .strip_rows = 8, .present = present};
    presented = 0;
    assert(xiaotai_live_ui_install(&display) == XIAOTAI_OK);
    assert(xiaotai_live_video_ui_install(&source) == XIAOTAI_OK);
    memset(&display, 0, sizeof display);
    uint16_t strip[320 * 8];
    xiaotai_live_screen_t screen = {0};
    assert(xiaotai_live_ui_bind_screen(&screen, strip) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_live_ui_installed(&display) && display.width == 320 && display.present == present);
    xiaotai_live_video_source_t copy;
    assert(xiaotai_live_video_ui_installed(&copy) && copy.ctx == &callbacks && copy.release == mock_release);
    xiaotai_live_ui_reset();
    assert(!presented && !callbacks && !xiaotai_live_ui_installed(NULL) && !xiaotai_live_video_ui_installed(NULL));
}

int main(void)
{
    test_install_contract();
    test_colour_binding_only();
    test_status_during_video_call(61, 64);
    test_status_during_video_call(128, 64);
    return 0;
}
