// SPDX-License-Identifier: MIT
/* Drive the actual local console and display adapter using by-value fixtures. */
#include "companion_console.h"
#include "foreground.h"
#include "xiaotai/ui_live.h"
#include "panel_private.h"
#include "render_context.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static AppUiSnapshot view;
static char output[8192];
static xiaotai_ui_request_t last;
static unsigned posts;
static bool busy;

int panel_companion_read(const AppUiRead *q)
{
    if (!q->state) return -EAGAIN;
    *q->state = view;
    return 0;
}
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *r)
{
    assert(r && r->version == XIAOTAI_UI_CONTRACT_VERSION && r->size == sizeof(*r));
    ++posts;
    last = *r;
    return busy ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}
xiaotai_err_t panel_contact_meta(uint64_t gen, uint16_t row, AppUiContactMeta *out)
{
    assert(gen == view.live.contacts_generation && row < 2);
    *out = (AppUiContactMeta){.index=0, .wechat=row==1, .online=1, .token=gen};
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_contact(uint64_t gen, uint16_t index, xiaotai_ui_contact_t *out)
{
    assert(gen == view.live.contacts_generation && !index);
    *out = (xiaotai_ui_contact_t){.online_known=1, .online=1};
    strcpy(out->name, gen==11 ? "Alice" : "Bob");
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_wechat_contact(uint64_t rev, uint16_t index, xiaotai_ui_wechat_contact_t *out)
{
    assert(rev == view.live.wechat_contacts_revision && !index);
    *out = (xiaotai_ui_wechat_contact_t){.name="WX", .video_capable=1};
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_room_member(uint64_t rev,uint16_t index,xiaotai_ui_room_member_t *out)
{
    (void)rev; (void)index; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}
xiaotai_err_t panel_room_member_meta(uint64_t rev,uint16_t index,AppUiMemberMeta *out)
{
    (void)rev; (void)index; (void)out;
    return XIAOTAI_ERR_NOT_FOUND;
}
int panel_recognition_result(uint64_t revision, unsigned index, AppRecognitionResult *out)
{
    (void)revision; (void)index; (void)out;
    return -ENOENT;
}

int panel_decide_other_ring(const XtActionScope *s, bool answer) { (void)s; (void)answer; abort(); }
int panel_change_assignment(uint64_t g, const char *c, const xiaotai_ui_room_invite_t *i)
{ (void)g; (void)c; (void)i; abort(); }
int panel_room_page(bool show) { (void)show; abort(); }
int panel_monitor(AppMonitorControl c, int value) { (void)c; (void)value; abort(); }
int panel_interrupt(const XtActionScope *s) { (void)s; abort(); }
int panel_ai_camera(const XtActionScope *s, bool on) { (void)s; (void)on; abort(); }
int panel_set_privacy(const XtActionScope *s, uint64_t gen, bool camera, bool muted)
{ (void)s; (void)gen; (void)camera; (void)muted; abort(); }
int panel_reconnect(void) { abort(); }
void panel_request_exit(void) { abort(); }

static void cmd(const char *line, int error)
{
    unsigned before = posts;
    assert(xt_console_request(line, 7, output, sizeof(output)) > 0);
    if (error) {
        char expected[64];
        snprintf(expected, sizeof(expected), "\"error_code\":%d", error);
        assert(strstr(output, expected));
        if (error != -EAGAIN) assert(before == posts);
    } else if (strcmp(line, "status")) assert(strstr(output, "\"accepted\":true"));
}
static void controls(void)
{
    view.live.online = 1;
    view.contact_count = 2;
    view.live.contacts_generation = 11;
    view.live.wechat_contacts_revision = 5;
    cmd("contacts", 0);
    assert(strstr(output, "Alice") && strstr(output, "\"contacts_generation\":\"11\""));
    view.live.contacts_generation = UINT64_MAX;
    cmd("call 0 audio", -ESTALE);
    cmd("call 0 audio 11", -ESTALE);
    cmd("call 0 audio 18446744073709551616", -EINVAL);
    cmd("contacts", 0);
    assert(strstr(output, "Bob") && !strstr(output, "Alice") && !posts);
    cmd("call 0 audio 18446744073709551615", 0);
    assert(posts == 1 && last.generation == UINT64_MAX && last.action == XIAOTAI_UI_DIAL);
    cmd("wxcontacts", 0);
    assert(strstr(output, "\"contacts_generation\":\"18446744073709551615\""));
    cmd("wxcall 0 video 11", -ESTALE);
    cmd("wxcall 0 video 18446744073709551615", 0);
    assert(posts == 2 && last.generation == UINT64_MAX && last.action == XIAOTAI_UI_WECHAT_VIDEO_DIAL);
    view.incoming = view.incoming_count = 1;
    view.ringing[0].scope.ticket_generation = 22;
    cmd("status", 0);
    assert(strstr(output, "\"ticket\":\"22\"") && !strstr(output, "\"frames\""));
    assert(strstr(output, "\"vision\":{\"available\":false"));
    view.ringing[0].scope.ticket_generation = UINT64_C(4294967297);
    cmd("accept", -ESTALE);
    cmd("accept 22", -ESTALE);
    cmd("reject 22", -ESTALE);
    cmd("reject 1", -ESTALE);
    cmd("accept 4294967297", 0);
    assert(posts == 3 && last.action == XIAOTAI_UI_ANSWER && last.generation == UINT64_C(4294967297));
    view.incoming = view.incoming_count = 0;
    view.action_scope.generation = 33;
    view.session = APP_UI_CALL;
    cmd("hangup", -ESTALE);
    cmd("hangup 32", -ESTALE);
    cmd("camera off 32", -ESTALE);
    cmd("microphone off 32", -ESTALE);
    busy = true;
    cmd("hangup 33", -EAGAIN);
    assert(posts == 4 && last.action == XIAOTAI_UI_HANGUP && last.generation == 33);
}

bool xiaotai_framework_active(void) { return false; }
xiaotai_err_t panel_choices_init(void) { abort(); }
void panel_choices_start(void) { abort(); }
static unsigned starts, stops;
bool terminal_stop(void) { assert(starts == stops + 1); ++stops; return true; }
unsigned terminal_tick(void) { abort(); }
xiaotai_err_t terminal_prepare(xiaotai_application_t *app, const xiaotai_ui_surface_t *s,
                               const xiaotai_live_display_t *d, bool video)
{
    assert(app && video);
    assert(s && s->ops.present && d && !d->present && !d->poll && starts == stops);
    return XIAOTAI_OK;
}
xiaotai_err_t terminal_start(void)
{
    ++starts;
    return 0;
}
static int present(void *c, const xiaotai_ui_surface_rect_t *r, const xiaotai_ui_surface_buffer_t *b)
{ (void)c; (void)r; (void)b; abort(); }
static uint64_t media = 6, seen;
static bool query_busy, copy_busy;
static xiaotai_err_t query(uint64_t r, bool viewing, uint64_t business, uint64_t *out)
{
    assert(!viewing && r == 9 && business == 12);
    if (query_busy) return XIAOTAI_ERR_BUSY;
    *out = media;
    return XIAOTAI_OK;
}
static xiaotai_err_t copy(uint64_t g, const xiaotai_ui_surface_buffer_t *buf, uint8_t rot,
                         bool cover, uint64_t *seq, bool *visible)
{
    assert(g == media && !rot && cover && buf);
    seen = *seq;
    if (copy_busy) return XIAOTAI_ERR_BUSY;
    *visible = true;
    *seq = 42;
    return XIAOTAI_OK;
}
static xiaotai_err_t strip(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels)
{
    (void)x; (void)y; (void)w; (void)h; (void)pixels;
    abort();
}
static xiaotai_err_t poll_input(xiaotai_live_input_t *out) { (void)out; abort(); }

static void validate_input(void)
{
    const xiaotai_live_display_t bad[] = {
        {.width = 1}, {.height = 1}, {.strip_rows = 1}, {.swap_bytes = true},
        {.present = strip, .height = 1, .strip_rows = 1},
        {.present = strip, .width = 1, .height = 1},
        {.present = strip, .width = 1, .height = 1, .strip_rows = 2},
        {.declared_keys = XIAOTAI_LIVE_KEY_CAP_MAIN, .poll = poll_input},
        {.declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN},
        {.declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | (UINT32_C(1) << 31), .poll = poll_input},
    };
    assert(xiaotai_live_ui_install(NULL) == XIAOTAI_ERR_INVALID_ARG);
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i)
        assert(xiaotai_live_ui_install(&bad[i]) == XIAOTAI_ERR_INVALID_ARG);
}

static void rebind(void)
{
    xiaotai_ui_surface_t s = {.version=XIAOTAI_UI_SURFACE_VERSION, .size=sizeof(s),
        .width=32, .height=32, .phys_width=32, .phys_height=32, .strip_rows=4,
        .mode=XIAOTAI_UI_SURFACE_PARTIAL, .pixel_format=XIAOTAI_UI_SURFACE_PIXEL_XRGB8888,
        .ops.present=present};
    validate_input();
    assert(!xiaotai_live_ui_install(&(xiaotai_live_display_t){0}));
    validate_input();
    xiaotai_live_ui_surface_uninstall();
    assert(!xiaotai_live_ui_surface_install(&s, query, copy));
    xiaotai_live_ui_surface_uninstall();
    xiaotai_live_ui_surface_uninstall();
    assert(!starts && !stops);
    assert(xiaotai_live_ui_install(&(xiaotai_live_display_t){0}) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_ui_surface_t bad = s;
    bad.size++;
    assert(xiaotai_live_ui_surface_install(&bad, NULL, NULL) == XIAOTAI_ERR_INVALID_SIZE);
    bad = s;
    bad.rotation = 4;
    assert(xiaotai_live_ui_surface_install(&bad, NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    bad.rotation = 1;
    assert(xiaotai_live_ui_surface_install(&bad, NULL, NULL) == XIAOTAI_ERR_NOT_SUPPORTED);
    bad = s;
    bad.flags = XIAOTAI_UI_SURFACE_HAS_TOUCH;
    assert(xiaotai_live_ui_surface_install(&bad, NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    bad = s;
    bad.width = bad.height = bad.strip_rows = UINT16_MAX;
    assert(xiaotai_live_ui_surface_install(&bad, NULL, NULL) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!xiaotai_live_ui_surface_install(&s, query, copy));
    xiaotai_application_t app;
    assert(!xiaotai_live_ui_app(&app));
    assert(!xt_live_ui_begin());
    xiaotai_ui_snapshot_t state = {.revision=9, .call={.generation=12,.state=XIAOTAI_UI_CALL_TALKING}};
    terminal_video_t f = { .generation=12, .buffer={.width=32,.height=32}};
    assert(!panel_video(&state, &f) && f.visible && f.sequence == 42 && seen == 0);
    copy_busy = true;
    assert(panel_video(&state, &f) == -EAGAIN && f.visible && seen == 42);
    query_busy = true;
    assert(!panel_video(&state, &f) && !f.visible && !f.sequence);
    query_busy = false;
    ++media;
    assert(!panel_video(&state, &f) && !f.visible && seen == 0);
    copy_busy = false;
    assert(!panel_video(&state, &f) && f.visible && seen == 0);
    xiaotai_live_ui_surface_uninstall();
    xiaotai_live_ui_surface_uninstall();
    assert(starts == 1 && stops == 1);
    assert(!xiaotai_live_ui_surface_install(&s, query, copy));
    assert(!panel_video(&state, &f) && f.visible && seen == 0);
    xiaotai_live_ui_surface_uninstall();
    assert(!panel_video(&state, &f) && !f.visible && !f.sequence && stops == 1);
    xiaotai_live_ui_reset();
    xiaotai_live_ui_reset();
    assert(xiaotai_live_ui_surface_install(&s, query, copy) == XIAOTAI_ERR_INVALID_STATE);
    assert(!xiaotai_live_ui_install(&(xiaotai_live_display_t){0}));
    xiaotai_live_ui_reset();
}
static unsigned ticks, disconnects;
static int listen_error;
static int listen_local(int (*command)(const char *, int32_t, char *, size_t))
{
    assert(command == xt_console_request);
    return listen_error;
}
static void quit_local(void) { ++disconnects; }
static bool done(void) { return ticks != 0; }
bool xt_live_ui_exit_requested(void) { return false; }
static void tick(void) { abort(); }
static void station_tick(bool online, bool active) { assert(online && !active); ++ticks; }
xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *s)
{
    assert(s && s->version == XIAOTAI_UI_CONTRACT_VERSION && s->size == sizeof(*s));
    s->online = 1;
    return XIAOTAI_OK;
}
static void foreground(void)
{
    xt_foreground_t hooks = {.listen=listen_local, .quit=done, .disconnect=quit_local,
                            .station_tick=station_tick};
    listen_error = -EADDRINUSE;
    assert(xt_live_foreground(&hooks, tick) == -EADDRINUSE && !ticks && !disconnects);
    listen_error = 0;
    assert(!xt_live_foreground(&hooks, tick) && ticks == 1 && disconnects == 1);
}

int main(void)
{
    foreground();
    controls();
    rebind();
    return 0;
}
