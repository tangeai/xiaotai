// SPDX-License-Identifier: MIT
/* Exercise the real provider, projector, key routes, LVGL and RGB565 strip
 * delivery. Only the contract snapshot, action sink and owner timer are fake. */
#include "lvgl.h"
#include "xiaotai/companion_ui.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/ui_theme.h"
#include "xiaotai_mem_host.h"
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); abort(); } \
} while (0)

extern const xiaotai_theme_t xiaotai_theme_dual_eye;

enum { WIDTH = 320, HEIGHT = 160, ROWS = 6 };
static uint16_t panel[HEIGHT][WIDTH];
static xiaotai_mutex_t lock;
static xiaotai_signal_t done;
static xiaotai_ui_snapshot_t snap;
static xiaotai_ui_request_t last;
static unsigned presents, posts;
static xiaotai_timer_fn_t poll_tick;
static uint32_t pending_keys;
static xiaotai_ui_surface_t surface;

/* Observe the actual registered surface without competing for selection. */
static int observe_surface(const xiaotai_ui_surface_t *display)
{
    surface = *display;
    return 0;
}

static xiaotai_err_t register_observer(void)
{
    static xiaotai_theme_t observer;
    observer = xiaotai_theme_dual_eye;
    observer.name = "observer";
    observer.match = observe_surface;
    return xiaotai_ui_theme_register(&observer);
}

xiaotai_err_t replay_snapshot(xiaotai_ui_snapshot_t *out)
{
    *out = snap;
    return XIAOTAI_OK;
}

xiaotai_err_t replay_post(const xiaotai_ui_request_t *request)
{
    last = *request;
    ++posts;
    return XIAOTAI_OK;
}

xiaotai_err_t replay_timer(uint32_t delay, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    assert(delay && fn && !ctx);
    poll_tick = fn;
    *id = 1;
    return XIAOTAI_OK;
}

static xiaotai_err_t poll_keys(xiaotai_live_input_t *input)
{
    *input = (xiaotai_live_input_t){.keys = pending_keys};
    pending_keys = 0;
    return XIAOTAI_OK;
}

static xiaotai_err_t present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels)
{
    assert(w && h && h <= ROWS && x + w <= WIDTH && y + h <= HEIGHT && pixels);
    assert(xiaotai_mutex_lock(&lock, XIAOTAI_WAIT_FOREVER));
    for (int i = 0; i < h; ++i)
        memcpy(&panel[y + i][x], pixels + i * w, w * sizeof(*pixels));
    ++presents;
    xiaotai_mutex_unlock(&lock);
    return XIAOTAI_OK;
}

static void owner(void *arg)
{
    if (arg) xiaotai_view_show(arg);
    else assert(!xiaotai_companion_ui_sync());
    xiaotai_signal_give(&done);
}

static void run(xiaotai_timer_fn_t fn, void *arg)
{
    assert(!xiaotai_run(fn, arg));
    assert(xiaotai_signal_take(&done, 5000));
}

static uint32_t frame_min(unsigned min_lit)
{
    /* Capture is a fence for pending views. Check the actual panel as well,
     * including pixels outside the rectangles refreshed on the last step. */
    xiaotai_ui_capture_t cap;
    assert(!xiaotai_ui_capture(0, &cap, 5000));
    assert(cap.width == WIDTH && cap.height == HEIGHT && cap.size == sizeof panel);
    assert(cap.pixel == XIAOTAI_UI_SURFACE_PIXEL_RGB565);
    assert(xiaotai_mutex_lock(&lock, XIAOTAI_WAIT_FOREVER));
    assert(presents);
    unsigned lit[2] = {0};
    uint32_t hash = 0;
    for (int y = 0; y < HEIGHT; ++y) {
        for (int x = 0; x < WIDTH; ++x) {
            const int dx = x % 160 - 80, dy = y - 80;
            const size_t i = 2 * (y * WIDTH + x);
            if (panel[y][x] || cap.pixels[i] || cap.pixels[i + 1])
                CHECK(dx * dx + dy * dy <= 72 * 72);
            /* A pair of empty, dark backplates cannot pass as content. */
            if (panel[y][x] >= 0x3000) ++lit[x / 160];
            hash = hash * 31U + panel[y][x];
        }
    }
    assert(lit[0] > min_lit && lit[1] > min_lit);
    xiaotai_mutex_unlock(&lock);
    xiaotai_ui_capture_free(&cap);
    return hash;
}

static uint32_t frame(void)
{
    return frame_min(50);
}

static uint32_t project(const char *id)
{
    ++snap.revision;
    run(owner, NULL);
    const uint32_t hash = frame();
    xiaotai_ui_info_t info;
    assert(!xiaotai_ui_inspect(0, &info) && !info.present_errors);
    assert(!strcmp(info.overlay[0] ? info.overlay : info.page, id));
    return hash;
}

static uint32_t animated(uint8_t phase)
{
    snap.ai_phase = phase;
    const uint32_t first = project("ai.talk");
    for (unsigned i = 0; i < 20; ++i) {
        xiaotai_delay_ms(50);
        if (frame() != first) return first;
    }
    assert(0 && "no animation without a new snapshot");
    return first;
}

static void press(void *arg)
{
    const uint32_t *edges = arg;
    static uint32_t now;
    if (snap.call.state == XIAOTAI_UI_CALL_IDLE) {
        /* Feed all three home keys through the live poller, then advance
         * debounce and click deadlines without sleeping on the owner. */
        pending_keys = edges[0];
        assert(poll_tick);
        poll_tick(NULL);
        assert(!pending_keys);
        now = (uint32_t)(xiaotai_time_us() / 1000);
    } else {
        now += 1500;
        assert(!xiaotai_companion_ui_poll_keys(edges[0], now, NULL));
    }
    if (edges[2]) assert(!xiaotai_companion_ui_poll_keys(0, now + 750, NULL));
    assert(!xiaotai_companion_ui_poll_keys(edges[1], now + (edges[2] ? 800 : 60), NULL));
    assert(!xiaotai_companion_ui_poll_keys(0, now + 1200, NULL));
    xiaotai_signal_give(&done);
}

static void key(uint32_t down, uint32_t up, uint8_t action)
{
    const unsigned before = posts;
    run(press, (uint32_t[]){down, up, action == XIAOTAI_UI_REJECT});
    assert(posts == before + 1 && last.action == action);
}

static uint32_t region_hash(int x0, int y0, int x1, int y1)
{
    uint32_t hash = 0;
    assert(xiaotai_mutex_lock(&lock, XIAOTAI_WAIT_FOREVER));
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
            hash = hash * 31U + panel[y][x];
    xiaotai_mutex_unlock(&lock);
    return hash;
}

/* BLUE and WHITE both have blue=255. Compare the actual glyphs against
 * a centred white reference, ignoring the other two colour channels. */
static uint32_t glyphs(int cx, int cy)
{
    uint32_t hash = 0;
    CHECK(xiaotai_mutex_lock(&lock, XIAOTAI_WAIT_FOREVER));
    for (int y = cy - 8; y < cy + 8; ++y)
        for (int x = cx - 48; x < cx + 48; ++x)
            hash = hash * 31U + (panel[y][x] & 31U);
    xiaotai_mutex_unlock(&lock);
    return hash;
}

static void live_view(uint32_t home)
{
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_NOTICE, .title = "Live view", .text = "In call"});
    frame();
    const uint32_t in_call = glyphs(240, 80);
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_NOTICE, .title = "Live view", .text = "Connecting"});
    const uint32_t connecting = frame();
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_NOTICE, .title = "Live view", .text = "Streaming"});
    const uint32_t streaming = frame();
    CHECK(connecting != streaming);
    snap.view_video = true;
    snap.view.generation = 4;
    snap.view.state = XIAOTAI_UI_SESSION_CONNECTING;
    CHECK(project("live.view") == connecting);
    snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
    CHECK(project("live.view") == streaming);
    snap.view.state = XIAOTAI_UI_SESSION_IDLE;
    snap.view_video = false;
    CHECK(project("home") == home);
    snap.call.state = XIAOTAI_UI_CALL_TALKING;
    ++snap.call.generation;
    const uint32_t voice = project("call.active");
    CHECK(voice != streaming && glyphs(80, 68) == in_call);
    snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    CHECK(project("call.active") == voice && glyphs(80, 68) == in_call);
    snap.call_video_dir = snap.call.video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    CHECK(project("home") == home);
}

static void long_text_clipping(void)
{
    static const char long_notice[] =
        "This is a very long ASCII notification body designed to wrap onto many lines and exceed the circular R72 boundary.";
    run(owner, &(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_NOTICE,
        .title = "LongNoticeTitleExceedingWidthAndMultipleLines",
        .text = long_notice,
    });
    frame();

    /* Long CALL contact name must clip inside row 1 without bleeding onto row 2 ("Vol - / +"). */
    run(owner, &(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_CALL,
        .subtitle = "Alice",
        .title = "Voice",
        .text = "Audio",
    });
    frame();
    const uint32_t short_call_bottom = region_hash(180, 84, 300, 112);

    run(owner, &(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_CALL,
        .subtitle = "VeryLongContactNameThatWouldWrapOntoMultipleLinesAndOverflowTheCircle",
        .title = "VeryLongCallTitleLineThatMustStayClipped",
        .text = "VeryLongCallRightBottomLineThatMustStayClipped",
    });
    frame();
    assert(region_hash(180, 84, 300, 112) == short_call_bottom);

    /* Long LIST label. */
    const xiaotai_view_item_t long_items[] = {
        {.label = "VeryLongSelectableListItemLabelExceedingInscribedRectangleWidthAndHeight"},
    };
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_LIST, .items = long_items, .item_count = 1});
    frame();

    /* Long non-QR CODE text (>16 chars) and long detail. */
    const xiaotai_view_item_t long_code_detail[] = {
        {.detail = "VeryLongCodeDetailHeadingExceedingTheLeftCircleWidth"},
    };
    run(owner, &(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_CODE,
        .text = "LONG-ALPHANUMERIC-BINDING-CODE-0123456789-ABCDEFGHIJKLMNOPQRSTUVWXYZ",
        .items = long_code_detail,
        .item_count = 1,
    });
    frame();

#if LV_USE_QRCODE
    /* Valid QR Version 5 payload (~64 bytes) still renders as a QR bitmap. */
    const xiaotai_view_item_t qr_detail[] = {{.detail = "Bind device"}};
    run(owner, &(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_CODE,
        .flags = XIAOTAI_VIEW_QR,
        .text = "https://xiaotai.example/bind?code=0123456789abcdef0123456789abcd",
        .items = qr_detail,
        .item_count = 1,
    });
    frame();
    assert(xiaotai_mutex_lock(&lock, XIAOTAI_WAIT_FOREVER));
    assert(panel[32][192] == 0xffff);
    xiaotai_mutex_unlock(&lock);
#endif

    /* Oversized URL exceeds QR Version 5 capacity and falls back to clipped text inside R72. */
    static const char huge_url[] =
        "https://xiaotai.example/bind/very-long-url-exceeding-qr-version-five-medium-ecc-byte-capacity?"
        "token=0123456789abcdef0123456789abcdef0123456789abcdef";
    run(owner, &(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_CODE,
        .flags = XIAOTAI_VIEW_QR,
        .text = huge_url,
        .items = long_code_detail,
        .item_count = 1,
    });
    frame();
#if LV_USE_QRCODE
    assert(xiaotai_mutex_lock(&lock, XIAOTAI_WAIT_FOREVER));
    assert(panel[32][192] != 0xffff);
    xiaotai_mutex_unlock(&lock);
#endif
}

static void non_ascii_fallback(void)
{
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_NOTICE, .title = "Notice", .text = "Info"});
    const uint32_t notice_default = frame();
    run(owner, &(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_NOTICE,
        .title = "\xe7\xbd\x91\xe7\xbb\x9c\xe6\x8f\x90\xe7\xa4\xba",
        .text = "\xe8\xaf\xb7\xe6\xa3\x80\xe6\x9f\xa5\xe8\xbf\x9e\xe6\x8e\xa5",
        .status = "\xe5\xbc\x82\xe5\xb8\xb8",
    });
    assert(frame() == notice_default);

    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_CALL, .subtitle = "Call"});
    const uint32_t call_default = frame();
    run(owner, &(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_CALL,
        .subtitle = "\xe6\xb5\x8b\xe8\xaf\x95\xe8\x81\x94\xe7\xb3\xbb\xe4\xba\xba",
    });
    assert(frame() == call_default);

    const xiaotai_view_item_t ascii_item[] = {{.label = "List"}};
    const xiaotai_view_item_t utf8_item[] = {{.label = "\xe8\x81\x94\xe7\xb3\xbb\xe4\xba\xba"}};
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_LIST, .items = ascii_item, .item_count = 1});
    const uint32_t list_default = frame();
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_LIST, .items = utf8_item, .item_count = 1});
    assert(frame() == list_default);

    const xiaotai_view_field_t ascii_field[] = {{.label = "Settings"}};
    const xiaotai_view_field_t utf8_field[] = {{.label = "\xe9\x9f\xb3\xe9\x87\x8f"}};
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_FORM, .fields = ascii_field, .field_count = 1});
    const uint32_t form_default = frame();
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_FORM, .fields = utf8_field, .field_count = 1});
    assert(frame() == form_default);

    const xiaotai_view_item_t utf8_detail[] = {{.detail = "\xe7\xbb\x91\xe5\xae\x9a\xe7\xa0\x81"}};
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_CODE, .text = "------"});
    const uint32_t code_default = frame_min(16);
    run(owner, &(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_CODE,
        .text = "\xe4\xb8\xad\xe6\x96\x87\xe7\xa0\x81",
        .items = utf8_detail,
        .item_count = 1,
    });
    assert(frame_min(16) == code_default);
}

static void views_and_indicators(void)
{
    /* PROGRESS: percent vs indeterminate fallback vs custom text. */
    run(owner, &(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_PROGRESS, .title = "Update", .flags = XIAOTAI_VIEW_PERCENT, .progress = 25,
    });
    const uint32_t p25 = frame();
    run(owner, &(xiaotai_view_t){
        .kind = XIAOTAI_VIEW_PROGRESS, .title = "Update", .flags = XIAOTAI_VIEW_PERCENT, .progress = 75,
    });
    const uint32_t p75 = frame();
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_PROGRESS});
    const uint32_t pwait = frame();
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_PROGRESS, .title = "Sync", .text = "Working"});
    const uint32_t ptext = frame();
    assert(p25 != p75 && p25 != pwait && pwait != ptext);

    /* CLOCK view (unsynced "--:--") then FORM (clears clock_due), then synced CLOCK ("HH:MM"). */
    uint32_t unsynced_clock = 0;
    const bool need_clock_sync = !xiaotai_clock_synced();
    if (need_clock_sync) {
        run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_CLOCK, .id = "clock.unsynced"});
        unsynced_clock = frame_min(16);
    }

    /* FORM view: empty vs populated with focus. */
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_FORM});
    const uint32_t form_empty = frame();
    const xiaotai_view_field_t fields[] = {{.label = "Volume"}, {.label = "Screen"}};
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_FORM, .fields = fields, .field_count = 2, .focus = 2});
    assert(frame() != form_empty);

    if (need_clock_sync) {
        static const char *const servers[] = {"time.example"};
        const xiaotai_clock_config_t cfg = {.servers = servers, .server_count = 1};
        assert(xiaotai_clock_init(&cfg) == XIAOTAI_OK);
        assert(xiaotai_clock_set_unix_ms(1735675200000LL) == XIAOTAI_OK);
    }
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_CLOCK, .id = "clock.synced"});
    const uint32_t synced_clock = frame();
    if (need_clock_sync) assert(synced_clock != unsynced_clock);

    /* SLEEPY emotion and HOME indicators (No Wi-Fi, Vol, Muted, Mic off). */
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_HOME});
    const uint32_t plain_home = frame();
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_HOME, .emotion = XIAOTAI_EMOTION_SLEEPY});
    const uint32_t sleepy_home = frame();
    assert(sleepy_home != plain_home);

    const xiaotai_view_indicator_t ind_nowifi[] = {{.icon = XIAOTAI_ICON_WIFI, .level = -1}};
    const xiaotai_view_indicator_t ind_vol[] = {{.icon = XIAOTAI_ICON_VOLUME, .level = 65}};
    const xiaotai_view_indicator_t ind_muted[] = {{.icon = XIAOTAI_ICON_SPEAKER_OFF}};
    const xiaotai_view_indicator_t ind_micoff[] = {{.icon = XIAOTAI_ICON_MIC_OFF}};
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_HOME, .indicators = ind_nowifi, .indicator_count = 1});
    const uint32_t h_nowifi = frame();
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_HOME, .indicators = ind_vol, .indicator_count = 1});
    const uint32_t h_vol = frame();
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_HOME, .indicators = ind_muted, .indicator_count = 1});
    const uint32_t h_muted = frame();
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_HOME, .indicators = ind_micoff, .indicator_count = 1});
    const uint32_t h_micoff = frame();
    assert(h_nowifi != plain_home && h_vol != plain_home && h_muted != h_vol && h_micoff != h_muted);

    /* Direct theme null-pointer guards and default stack budget. */
    assert(xiaotai_theme_dual_eye.stack_bytes >= 8192U);
    const xiaotai_ui_scene_t empty_scene = {0};
    xiaotai_theme_dual_eye.render(NULL, NULL);
    xiaotai_theme_dual_eye.render(NULL, &empty_scene);
    assert(xiaotai_theme_dual_eye.tick(NULL, 0) == 0);
    xiaotai_theme_dual_eye.stop(NULL);
}

static void sleeping_capture(void)
{
    const xiaotai_view_item_t items[] = {{.label = "First"}, {.label = "Second"}};
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_LIST, .items = items, .item_count = 2, .focus = 2});
    const uint32_t list = frame();
    xiaotai_ui_capture_t before;
    assert(!xiaotai_ui_capture(0, &before, 5000));
    assert(!xiaotai_ui_sleep(0) && !xiaotai_ui_awake(0));
    /* Fence each update separately so both scene arenas are reused while
     * the theme is asleep. A diagnostic redraw must retain the last list. */
    const char *messages[] = {"First update", "Second update overwrites the list item storage in the old arena"};
    for (size_t i = 0; i < 2; ++i) {
        run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_NOTICE, .title = "Updated", .text = messages[i]});
        xiaotai_ui_capture_t asleep;
        assert(!xiaotai_ui_capture(0, &asleep, 5000) && !xiaotai_ui_awake(0));
        assert(before.size == asleep.size && !memcmp(before.pixels, asleep.pixels, before.size));
        xiaotai_ui_capture_free(&asleep);
    }
    xiaotai_ui_capture_free(&before);
    assert(!xiaotai_ui_wake(0) && xiaotai_ui_awake(0));
    assert(frame() != list);
}

/* NOTICE renders one centred mint title and one white value. Compare all
 * four strings against those glyphs, independent of the AP layout code. */
static uint32_t text_hash(int x, int y)
{
    return region_hash(x - 55, y - 10, x + 55, y + 10);
}

static void check_ap(uint32_t waiting)
{
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_NOTICE, .title = "Wi-Fi AP", .text = "XiaoTai-A1B2"});
    frame();
    const uint32_t wifi = text_hash(80, 80), ssid = text_hash(240, 80);
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_NOTICE, .title = "Browser", .text = "192.168.6.1"});
    frame();
    const uint32_t browser = text_hash(80, 80), ip = text_hash(240, 80);

    strcpy(snap.setup_name, "XiaoTai-A1B2");
    strcpy(snap.setup_address, "http://192.168.6.1");
    const uint32_t ap = project("setup.ap");
    CHECK(ap != waiting);
    CHECK(text_hash(80, 66) == wifi && text_hash(80, 94) == ssid);
    CHECK(text_hash(240, 66) == browser && text_hash(240, 94) == ip);
    CHECK(xiaotai_mutex_lock(&lock, XIAOTAI_WAIT_FOREVER));
    CHECK(panel[32][192] != 0xffff);
    xiaotai_mutex_unlock(&lock);

    strcpy(snap.setup_address, "192.168.6.1");
    CHECK(project("setup.ap") == ap);
    strcpy(snap.setup_address, "192.168.4.1");
    CHECK(project("setup.ap") != ap);
    CHECK(text_hash(80, 94) == ssid && text_hash(240, 94) != ip);
}

static void replay(bool no_touch, const xiaotai_companion_ui_config_t *config)
{
    const uint32_t keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                          XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN;
    const xiaotai_live_display_t display = {.width = WIDTH, .height = HEIGHT, .strip_rows = ROWS,
        .declared_keys = keys, .present = present, .poll = poll_keys, .no_touch = no_touch};
    if (config) assert(!xiaotai_companion_ui_configure(config));
    assert(!xiaotai_live_ui_install(&display));
    xiaotai_live_ui_provider_t provider;
    assert(!xiaotai_live_ui_companion_bind(NULL, NULL, &provider));
    const bool touch = !no_touch && (!config || config->has_touch);
    xiaotai_companion_ui_info_t ui;
    assert(!xiaotai_companion_ui_inspect(&ui) && ui.has_touch == touch);
    xiaotai_application_t app;
    assert(!provider.options.ui_app(&app));
    const xiaotai_application_t observer = {.name = "observer", .init = register_observer};
    const xiaotai_application_t *apps[] = {&app, &observer};
    snap = (xiaotai_ui_snapshot_t){.revision = 1, .actions = UINT64_MAX, .volume_percent = 50,
                                   .provisioning = XIAOTAI_UI_SETUP_WAITING};
    memset(panel, 0xff, sizeof panel);
    presents = 0;
    poll_tick = NULL;
    surface = (xiaotai_ui_surface_t){0};
    assert(!xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = provider.options.modules, .module_count = provider.options.module_count,
        .applications = apps, .application_count = 2}));
    assert(!!(surface.flags & XIAOTAI_UI_SURFACE_HAS_TOUCH) == touch);
    assert(xiaotai_theme_dual_eye.match(&surface) == (touch ? 0 : 100));
    assert(!xiaotai_companion_ui_inspect(&ui) && ui.has_touch == touch);
    xiaotai_ui_info_t info;
    assert(!xiaotai_ui_inspect(0, &info));
    if (touch) {
        assert(strcmp(info.theme, "dual_eye"));
        goto cleanup;
    }
    assert(info.ready && !strcmp(info.theme, "dual_eye"));
    const uint32_t waiting = frame();
    assert(project("setup.progress") == waiting);
    check_ap(waiting);
    snap.provisioning = XIAOTAI_UI_SETUP_OFF;
    snap.net_fault = XIAOTAI_LIVE_NET_FAULT_NO_LINK;
    snap.actions = 0;
    assert(project("net.fault") != waiting);
    snap.net_fault = 0;
    snap.actions = UINT64_MAX;
    snap.binding.state = XIAOTAI_UI_BIND_WAITING;
    strcpy(snap.binding.code, "012345");
    const uint32_t code = project("bind.code");
    strcpy(snap.binding.code, "012346");
    assert(project("bind.code") != code);
    strcpy(snap.binding.code, "1234567890123456");
    const uint32_t long_code = project("bind.code");
    snap.binding.code[15] = '7';
    assert(project("bind.code") != long_code);
    snap.binding.state = XIAOTAI_UI_BIND_PENDING_CONFIRM;
    project("bind.confirm");
    snap.binding.state = XIAOTAI_UI_BOUND;
    snap.online = true;
    const uint32_t home = project("home");
    snap.online = false;
    assert(project("home") != home);
    snap.online = true;
    assert(project("home") == home);
    snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_NO_MEMORY;
    snap.ai_start_error_seq = 255;
    const uint32_t memory = project("home");
    assert(memory != home && project("home") == memory);
    snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_TIMEOUT;
    snap.ai_start_error_seq = 1;
    const uint32_t timeout = project("home");
    assert(timeout != home && timeout != memory);
    key(XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, XIAOTAI_UI_SETTING_SET);
    assert(last.value == 60);
    key(XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, XIAOTAI_UI_SETTING_SET);
    assert(last.value == 40 && frame() == timeout);
    key(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED, XIAOTAI_UI_AI_START);
    assert(frame() == home && project("home") == home);
    snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
    snap.ai.generation = 1;
    const uint32_t listening = animated(XIAOTAI_UI_AI_LISTENING);
    const uint32_t thinking = animated(XIAOTAI_UI_AI_THINKING);
    const uint32_t speaking = animated(XIAOTAI_UI_AI_SPEAKING);
    assert(listening != thinking && thinking != speaking && listening != speaking);
    strcpy(snap.ai_emotion, "happy");
    assert(project("ai.talk") != speaking);
    snap.call.generation = 2;
    snap.call.state = XIAOTAI_UI_CALL_RINGING;
    const uint32_t incoming = project("call.incoming");
    key(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED, XIAOTAI_UI_REJECT);
    ++snap.call.generation;
    project("call.incoming");
    key(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED, XIAOTAI_UI_ANSWER);
    snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
    snap.call.state = XIAOTAI_UI_CALL_DIALING;
    const uint32_t dialing = project("call.active");
    snap.call.state = XIAOTAI_UI_CALL_TALKING;
    const uint32_t active = project("call.active");
    assert(incoming != dialing && active != dialing && incoming != active);
    key(XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED, XIAOTAI_UI_HANGUP);
    snap.call.state = XIAOTAI_UI_CALL_IDLE;
    assert(project("home") == home);
    live_view(home);
    long_text_clipping();
    non_ascii_fallback();
    views_and_indicators();
    sleeping_capture();
    run(owner, &(xiaotai_view_t){.kind = XIAOTAI_VIEW_NOTICE, .title = "Alert", .text = "Check connection"});
    frame();
    snap.binding.state = XIAOTAI_UI_BIND_WAITING;
    strcpy(snap.binding.code, "012345");
    assert(project("bind.code") == code);
cleanup:
    xiaotai_framework_reset();
    provider.cleanup();
    xiaotai_live_ui_reset();
}

int main(void)
{
    assert(!xiaotai_mutex_init(&lock));
    assert(!xiaotai_signal_init(&done));
    replay(true, NULL);
    const int64_t baseline = xiaotai_mem_host_outstanding();
    replay(false, NULL);
    replay(true, &(xiaotai_companion_ui_config_t){.full_ui_capable = true, .has_touch = true});
    replay(false, &(xiaotai_companion_ui_config_t){.full_ui_capable = true, .has_touch = false});
    assert(xiaotai_mem_host_outstanding() == baseline);
    xiaotai_signal_deinit(&done);
    xiaotai_mutex_deinit(&lock);
    return 0;
}
