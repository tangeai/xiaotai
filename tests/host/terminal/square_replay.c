// SPDX-License-Identifier: MIT
/* Drive the same surface, application factory and foreground loop as the
 * terminal. Only the business snapshots and the physical screen are fakes. */
#include "companion_terminal.h"
#include "render_context.h"
#include "xiaotai/view.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <stdatomic.h>
#include <string.h>

static xiaotai_ui_snapshot_t snapshot = {.revision = 1, .binding.state = XIAOTAI_UI_BOUND,
    .online = true, .actions = UINT64_MAX, .call = {.state = XIAOTAI_UI_CALL_TALKING,
        .generation = 8, .video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY},
    .call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY};
static uint64_t media = 100, previous;
static unsigned copies, polls, strips;
static xiaotai_err_t lookup_error, copy_error;
static bool clear;
static uint32_t screen[720][720];

xiaotai_err_t panel_choices_init(void) { return XIAOTAI_OK; }
void panel_choices_start(void) {}
xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *s) { *s = snapshot; return XIAOTAI_OK; }
static unsigned talks, listens;
static atomic_uint ai_starts;
static xiaotai_live_input_t touch;
static xiaotai_signal_t released;
static void after_release(void *ctx) { xiaotai_signal_give(ctx); }
static void ai_started(void *ctx) { (void)ctx; atomic_fetch_add(&ai_starts, 1); }

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *r)
{
    /* Match the real business dispatcher. Accepting the touch alone does
     * not prove that its follow-up job reached the owner queue. */
    if (r->action == XIAOTAI_UI_AI_START)
        return xiaotai_run(ai_started, NULL) ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
    if (r->action == XIAOTAI_UI_ROOM_TALK) ++talks;
    if (r->action == XIAOTAI_UI_ROOM_LISTEN) {
        assert(r->generation == 73);
        if (++listens == 1) {
            assert(!xiaotai_run(after_release, &released));
            return XIAOTAI_ERR_BUSY;
        }
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_contact(uint64_t generation, uint16_t index, xiaotai_ui_contact_t *out)
{
    (void)generation; (void)index; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_diag_view(uint64_t revision, xiaotai_ui_diag_view_t *out)
{
    (void)revision; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_network_view(uint64_t revision, xiaotai_ui_network_view_t *out)
{
    (void)revision; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_ota_snapshot(xiaotai_ui_ota_snapshot_t *out)
{
    (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_recent_call(uint64_t revision, uint16_t index, xiaotai_ui_recent_call_t *out)
{
    (void)revision; (void)index; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_room_member(uint64_t revision, uint16_t index, xiaotai_ui_room_member_t *out)
{
    (void)revision; (void)index; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_room_password_local(uint64_t room_generation, xiaotai_ui_room_password_t *out)
{
    (void)room_generation; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_settings_view(uint64_t revision, xiaotai_ui_settings_view_t *out)
{
    (void)revision; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_wechat_contact(uint64_t revision, uint16_t index, xiaotai_ui_wechat_contact_t *out)
{
    (void)revision; (void)index; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}

static xiaotai_err_t generation(uint64_t revision, bool view, uint64_t business, uint64_t *out)
{
    assert(xt_render_is_current() && revision == snapshot.revision);
    assert(view == (snapshot.view.state == XIAOTAI_UI_SESSION_ACTIVE));
    assert(business == (view ? snapshot.view.generation : snapshot.call.generation));
    if (lookup_error) return lookup_error;
    *out = media;
    return XIAOTAI_OK;
}

static xiaotai_err_t copy(uint64_t id, const xiaotai_ui_surface_buffer_t *b, uint8_t rotation,
                          bool cover, uint64_t *sequence, bool *visible)
{
    assert(xt_render_is_current() && id == media && cover);
    assert(rotation == (snapshot.view_video ? 0 : snapshot.call_video_rotation));
    assert(b->width == 720 && b->height == 512 && b->stride_bytes == 2880 && b->size_bytes == 512 * 2880);
    assert(b->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 && !((uintptr_t)b->pixels % 4));
    ++copies;
    previous = *sequence;
    if (copy_error) return copy_error;
    for (unsigned i = 0; i < 512 * 720; ++i)
        ((uint32_t *)b->pixels)[i] = clear ? 0 : 0x00120000 + i;
    *sequence = copies;
    *visible = !clear;
    return XIAOTAI_OK;
}

static xiaotai_err_t poll_input(xiaotai_live_input_t *sample)
{
    assert(xt_render_is_current());
    *sample = touch;
    touch.keys = 0; /* The final poll repeats a held point without MORE. */
    if (++polls <= XIAOTAI_UI_EXTERNAL_MAX_READS) sample->keys |= XIAOTAI_LIVE_INPUT_MORE;
    return XIAOTAI_OK;
}

static int present(void *ctx, const xiaotai_ui_surface_rect_t *r, const xiaotai_ui_surface_buffer_t *b)
{
    assert(xt_render_is_current() && ctx == screen && r->width && r->height && r->height <= 23);
    assert(r->x + r->width <= 720 && r->y + r->height <= 720);
    assert(b->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_XRGB8888);
    assert(b->stride_bytes == 4U * r->width && b->size_bytes == b->stride_bytes * r->height);
    for (unsigned y = 0; y < r->height; ++y)
        memcpy(&screen[r->y + y][r->x], (const uint8_t *)b->pixels + y * b->stride_bytes, b->stride_bytes);
    ++strips;
    return XIAOTAI_UI_SURFACE_OK;
}

static void step(void)
{
    unsigned before = copies;
    xiaotai_delay_ms(35);
    xt_live_present();
    assert(copies <= before + 1);
}

static void tap(unsigned x, unsigned y)
{
    touch = (xiaotai_live_input_t){.down = true, .x = x, .y = y};
    step();
    touch = (xiaotai_live_input_t){0};
    step();
    step();
}

static void swipe(int x, int dx, int y)
{
    for (int i = 0; i < 6; ++i) {
        touch = (xiaotai_live_input_t){.down = true, .x = x + i * dx, .y = y, .keys = XIAOTAI_LIVE_INPUT_MORE};
        step();
    }
    touch = (xiaotai_live_input_t){0};
    step();
    step();
}

static bool painted(void)
{
    return screen[360][360] == 0x00120000 + (360 - 82) * 720 + 360;
}

static bool acquire(void *ctx, uint32_t last, xiaotai_live_video_frame_t *frame)
{
    (void)ctx; (void)last; (void)frame;
    assert(0);
    return false;
}

static void release(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    (void)ctx; (void)frame;
    assert(0);
}

int main(void)
{
    const xiaotai_ui_surface_t d = {.version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(d),
        .width = 720, .height = 720, .phys_width = 720, .phys_height = 720, .strip_rows = 23,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888, .mode = XIAOTAI_UI_SURFACE_PARTIAL,
        .flags = XIAOTAI_UI_SURFACE_HAS_TOUCH, .ops.present = present, .ctx = screen};
    const xiaotai_live_video_source_t loan = {.acquire = acquire, .release = release};
    assert(!xiaotai_live_ui_install(&(xiaotai_live_display_t){.poll = poll_input,
        .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT}));
    assert(!xiaotai_live_video_ui_install(&loan));
    assert(xiaotai_live_ui_surface_install(&d, generation, copy) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_live_video_ui_install(NULL));
    assert(xiaotai_live_ui_surface_install(&d, NULL, copy) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_live_ui_surface_install(&d, generation, copy));
    assert(xiaotai_live_video_ui_install(&loan) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_application_t app;
    assert(!xiaotai_live_ui_app(&app));
    const xiaotai_application_t *apps[] = {&app};
    const xiaotai_module_t live = {.name = "live"};
    const xiaotai_module_t *mods[] = {&live};
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){.applications = apps, .application_count = 1,
        .modules = mods, .module_count = 1, .available_needs = UINT32_MAX}));
    assert(!xt_live_ui_begin());
    xiaotai_ui_info_t info;
    assert(!xiaotai_ui_inspect(0, &info) && info.ready && !strcmp(info.theme, "lcd480"));
    step();
    assert(polls == XIAOTAI_UI_EXTERNAL_MAX_READS);
    step();
    assert(polls == XIAOTAI_UI_EXTERNAL_MAX_READS + 1);
    assert(strips > 30 && copies && painted());
    assert(screen[82][360] == 0x00120000 + 360);
    assert(screen[593][360] == 0x00120000 + 511 * 720 + 360);
    assert(screen[81][360] != 0x00120000 + 360 && screen[594][360] != 0x00120000 + 512 * 720 + 360);
    copy_error = XIAOTAI_ERR_BUSY;
    step();
    assert(painted() && previous);
    ++media;
    step();
    assert(!painted() && !previous);
    copy_error = XIAOTAI_OK;
    step();
    assert(painted() && !previous);
    lookup_error = XIAOTAI_ERR_BUSY;
    step();
    assert(!painted());
    lookup_error = XIAOTAI_OK;
    step();
    assert(painted() && !previous);
    ++snapshot.revision;
    snapshot.call_video_rotation = 1;
    copy_error = XIAOTAI_ERR_BUSY;
    step();
    step();
    assert(!painted() && !previous);
    copy_error = XIAOTAI_OK;
    step();
    assert(painted());
    clear = true;
    step();
    assert(!painted());
    clear = false;
    step();
    assert(painted());
    copy_error = XIAOTAI_FAIL;
    step();
    assert(!painted());
    copy_error = XIAOTAI_OK;
    step();
    assert(painted());
    ++snapshot.revision;
    snapshot.call.video_dir = snapshot.call_video_dir = 0;
    step();
    step();
    assert(!painted());
    ++snapshot.revision;
    snapshot.call.state = XIAOTAI_UI_CALL_IDLE;
    snapshot.view.state = XIAOTAI_UI_SESSION_ACTIVE;
    snapshot.view.generation = 9;
    snapshot.view_video = true;
    step();
    step();
    assert(painted());
    snapshot.view.state = XIAOTAI_UI_SESSION_IDLE;
    snapshot.view_video = false;
    snapshot.room.state = XIAOTAI_UI_SESSION_ACTIVE;
    snapshot.room.generation = 73;
    const uint64_t revision = ++snapshot.revision;
    step();
    assert(!xiaotai_signal_init(&released));
    assert(!xiaotai_intent_post("companion.room.ptt", &(xiaotai_args_t){.text = XIAOTAI_ARG_PRESS}));
    assert(!xiaotai_intent_post("companion.room.ptt", &(xiaotai_args_t){.text = XIAOTAI_ARG_RELEASE}));
    assert(xiaotai_signal_take(&released, 2000) && talks == 1 && listens == 1);
    step();
    assert(listens == 2 && snapshot.revision == revision);
    step();
    assert(listens == 2);
    xiaotai_signal_deinit(&released);
    const unsigned count = copies;
    xiaotai_live_ui_surface_uninstall();
    xiaotai_live_ui_surface_uninstall();
    xt_live_present();
    assert(copies == count);
    xiaotai_framework_reset();
    /* Rebind without a provider. Previous callbacks must stay retired even
     * when the same display and business generation are reused. */
    assert(!xiaotai_live_ui_surface_install(&d, NULL, NULL));
    assert(!xiaotai_live_ui_app(&app));
    ++snapshot.revision;
    snapshot.view.state = XIAOTAI_UI_SESSION_IDLE;
    snapshot.view_video = false;
    snapshot.call.state = XIAOTAI_UI_CALL_TALKING;
    snapshot.call.video_dir = snapshot.call_video_dir = XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){.applications = apps, .application_count = 1,
        .modules = mods, .module_count = 1, .available_needs = UINT32_MAX}));
    assert(!xt_live_ui_begin());
    step();
    assert(copies == count && !painted());

    /* Drive the same pointer path as the panel. Either the face or its
     * visible start hint must post one action, never the menu or a swipe. */
    snapshot = (xiaotai_ui_snapshot_t){.revision = snapshot.revision + 1, .online = true,
        .binding.state = XIAOTAI_UI_BOUND, .actions = UINT64_MAX};
    step();
    step();
    tap(360, 360);
    assert(atomic_load(&ai_starts) == 1);
    tap(360, 704);
    assert(atomic_load(&ai_starts) == 2);
    swipe(560, -80, 640);
    assert(!xiaotai_ui_inspect(0, &info) && !strcmp(info.page, "clock"));
    assert(atomic_load(&ai_starts) == 2);
    xiaotai_delay_ms(400); /* Outside the double-swipe interval. */
    swipe(160, 80, 360);
    assert(!xiaotai_ui_inspect(0, &info) && !strcmp(info.page, "home"));
    tap(672, 51);
    assert(!xiaotai_ui_inspect(0, &info) && !strcmp(info.page, "menu"));
    assert(atomic_load(&ai_starts) == 2);
    xiaotai_live_ui_surface_uninstall();
    xiaotai_framework_reset();
    xiaotai_live_ui_reset();
    return 0;
}
