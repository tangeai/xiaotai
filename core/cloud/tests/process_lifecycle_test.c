// SPDX-License-Identifier: MIT
#include "xiaotai/app_start.h"
#include "xiaotai/cloud_live.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai/at.h"
#include "xiaotai/port/os.h"
#include "local.h"
#include "live_surface_io.h"
#undef NDEBUG
#include <assert.h>
#include <string.h>

static char trace[64];
static unsigned count;
static int64_t now;
static xiaotai_err_t startup;
static enum { NORMAL, SOFTWARE, OPEN_FAIL, INSTALL_FAIL, START_FAIL, SNAP_FAIL, BUSY_ONCE, UNPUBLISHED, TIMEOUT, LOOP_FAIL } mode;
static void record(char c) { assert(count + 1 < sizeof(trace)); trace[count++] = c; trace[count] = 0; }
static int fill(void *ctx, const xiaotai_ui_surface_buffer_t *dst,
                const xiaotai_ui_surface_rect_t *rect, uint32_t color)
{
    assert(ctx == &count && !dst && !rect && !color);
    return 0;
}
static int open_surface(xiaotai_ui_surface_t *out)
{
    record('O');
    if (mode == OPEN_FAIL) return -1;
    out->ctx = &count;
    if (mode != SOFTWARE) out->accel.fill = fill;
    return 0;
}
static xiaotai_err_t install(const xiaotai_ui_surface_t *s, xiaotai_live_video_generation_fn gen,
                             xiaotai_live_video_copy_fn copy)
{
    record('I');
    assert(s->ctx == &count && !s->accel.blit && !gen && !copy);
    if (mode == SOFTWARE) assert(!s->accel.fill);
    else assert(s->accel.fill && !s->accel.fill(s->ctx, NULL, NULL, 0));
    return mode == INSTALL_FAIL ? XIAOTAI_FAIL : XIAOTAI_OK;
}
static void uninstall(void) { record('U'); }
static void close_surface(void) { record('C'); }
static xiaotai_err_t generation(uint64_t revision, bool view, uint64_t business, uint64_t *out)
{
    (void)revision; (void)view; (void)business; (void)out;
    assert(false);
    return XIAOTAI_FAIL;
}
static xiaotai_err_t copy_video(uint64_t gen, const xiaotai_ui_surface_buffer_t *dst,
                                uint8_t turns, bool cover, uint64_t *sequence, bool *visible)
{
    (void)gen; (void)dst; (void)turns; (void)cover; (void)sequence; (void)visible;
    assert(false);
    return XIAOTAI_FAIL;
}
static bool window, active;
bool cloud_surface_window(void) { return window; }
bool xiaotai_framework_active(void) { return active; }
void xiaotai_app_start(const char *url, void (*boot)(void))
{
    static const xiaotai_cloud_live_surface_t io = {
        .open = open_surface, .install = install, .uninstall = uninstall, .close = close_surface,
    };
    assert(!boot);
    assert(!url || !strcmp(url, "test"));
    record(url ? 'A' : 'a');
    assert(xiaotai_cloud_live_surface(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_cloud_live_surface(&(xiaotai_cloud_live_surface_t){0}) == XIAOTAI_ERR_INVALID_ARG);
    if (url) assert(xiaotai_cloud_live_surface(&io) == XIAOTAI_ERR_INVALID_STATE);
    window = true;
    xiaotai_cloud_live_surface_t partial = io;
    partial.generation = generation;
    assert(xiaotai_cloud_live_surface(&partial) == XIAOTAI_ERR_INVALID_ARG);
    partial.generation = NULL;
    partial.copy = copy_video;
    assert(xiaotai_cloud_live_surface(&partial) == XIAOTAI_ERR_INVALID_ARG);
    if (url) {
        active = true;
        assert(xiaotai_cloud_live_surface(&io) == XIAOTAI_ERR_INVALID_STATE);
        active = false;
    }
    assert(!cloud_surface_held());
    startup = xiaotai_cloud_live_surface(&io);
    assert(cloud_surface_held() == (url && mode != OPEN_FAIL));
    if (url)
        assert(xiaotai_cloud_live_surface(&io) == XIAOTAI_ERR_INVALID_STATE);
    window = false;
    if (mode == START_FAIL) startup = XIAOTAI_FAIL;
}
xiaotai_err_t xiaotai_live_start_last_error(void) { return startup; }
int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms) { (void)ms; assert(false); }
static bool signaled;
xiaotai_err_t xiaotai_signal_init(xiaotai_signal_t *sig) { assert(sig); return XIAOTAI_OK; }
void xiaotai_signal_deinit(xiaotai_signal_t *sig) { assert(sig && trace[count - 1] == 'F'); }
void xiaotai_signal_give(xiaotai_signal_t *sig) { assert(sig); signaled = true; }
bool xiaotai_signal_take(xiaotai_signal_t *sig, uint32_t ms)
{
    assert(sig);
    const bool received = signaled;
    signaled = false;
    if (!received) now += ms * 1000;
    return received;
}
xiaotai_err_t xiaotai_run(void (*fn)(void *), void *ctx)
{
    if (mode != TIMEOUT) fn(ctx);
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    record('S');
    if (mode == UNPUBLISHED) {
        if (count <= 6) return XIAOTAI_OK;
        assert(now >= 1000);
    }
    if (mode == TIMEOUT || (mode == BUSY_ONCE && count == 5)) return XIAOTAI_ERR_BUSY;
    if (mode == SNAP_FAIL) return XIAOTAI_FAIL;
    out->revision = 1;
    return XIAOTAI_OK;
}
void live_local_layout(bool portrait) { assert(portrait); record('L'); }
void live_local_tick(void) { record('T'); }
void live_local_shutdown(void) { record('Q'); }
void xiaotai_framework_reset(void) { record('F'); }
void xiaotai_live_start_reset(void) { record('R'); }
static void station_close(void) { record('N'); }
void xiaotai_at_reset(void) { record('X'); }
static int run(const void *context, void (*tick)(void))
{
    assert(context == &count);
    assert(tick == live_local_tick);
    tick();
    return mode == LOOP_FAIL;
}
static void check(xiaotai_app_process_t hooks, int rc, const char *expected)
{
    count = 0;
    trace[0] = 0;
    assert(xiaotai_app_run_process(&hooks) == rc);
    assert(!strcmp(trace, expected));
    assert(!cloud_surface_held());
}
int main(void)
{
    xiaotai_app_process_t hooks = {.url = "test", .portrait = true, .context = &count};
    assert(xiaotai_app_run_process(NULL) == 78 && !count);
    check(hooks, 78, "");
    hooks.station_close = station_close;
    check(hooks, 78, "");
    hooks.probe = true;
    check(hooks, 0, "LaSQFRNX");
    hooks.probe = false;
    hooks.offline = true;
    hooks.foreground = run;
    check(hooks, 0, "LaSTQFRNX");
    hooks.offline = false;
    check(hooks, 0, "LAOISTQUCFRNX");
    /* A probe after an interactive run must not reuse the closed surface. */
    check((xiaotai_app_process_t){
        .url = hooks.url, .probe = true, .portrait = true, .station_close = station_close,
    }, 0, "LaSQFRNX");
    mode = SOFTWARE;
    check(hooks, 0, "LAOISTQUCFRNX");
    mode = OPEN_FAIL;
    check(hooks, 75, "LAOQFRNX");
    mode = INSTALL_FAIL;
    check(hooks, 75, "LAOIQCFRNX");
    mode = START_FAIL;
    check(hooks, 75, "LAOIQUCFRNX");
    mode = SNAP_FAIL;
    check(hooks, 75, "LAOISQUCFRNX");
    mode = BUSY_ONCE;
    check(hooks, 0, "LAOISSTQUCFRNX");
    mode = UNPUBLISHED;
    now = 0;
    check(hooks, 0, "LAOISSSTQUCFRNX");
    mode = TIMEOUT;
    check(hooks, 75, "LAOISQUCFRNX");
    mode = LOOP_FAIL;
    check(hooks, 75, "LAOISTQUCFRNX");
    return 0;
}
