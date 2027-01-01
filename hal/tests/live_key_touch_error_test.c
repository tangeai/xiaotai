// SPDX-License-Identifier: MIT
/* xiaotai_live_display_t.poll() when a key edge and a touch error meet in one
 * read: that read returns the error and leaves *out alone, the next one hands
 * over the edge, whether or not the panel is back. Keys and panel are stubs;
 * like the real button driver, a key gives each edge up once.
 *
 *   STANDALONE_TOUCH=0  the panel is read through display->read_touch
 *   STANDALONE_TOUCH=1  the panel is xiaotai_hal_touch(0)
 *
 * Every case runs even after a failed one. */
#undef NDEBUG
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

void xiaotai_hal_live_test_stop(void);

enum { WIDTH = 320, HEIGHT = 240, MAIN = 0, VOL_UP, VOL_DOWN, KEYS };
#define PRESS(key) (XIAOTAI_LIVE_KEY_PRESSED << (2 * (key)))
#define RELEASE(key) (XIAOTAI_LIVE_KEY_RELEASED << (2 * (key)))
_Static_assert(PRESS(VOL_UP) == XIAOTAI_LIVE_KEY_VOL_UP_PRESSED && RELEASE(VOL_UP) == XIAOTAI_LIVE_KEY_VOL_UP_RELEASED &&
               PRESS(VOL_DOWN) == XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED && RELEASE(VOL_DOWN) == XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, "key bits");

/* ---- board ---- */
static atomic_int s_reads, s_err = XIAOTAI_OK;
static atomic_uint s_finger; /* 0: none, otherwise 1 + x + (y << 16) */
static uint32_t s_edges[KEYS];

static xiaotai_err_t open_display(void *self, xiaotai_display_handles_t *out) { (void)self; (void)out; return XIAOTAI_OK; }
static xiaotai_err_t present(void *self, const xiaotai_rect_t *area, const void *pixels) { (void)self; (void)area; (void)pixels; return XIAOTAI_OK; }
static xiaotai_err_t read_panel(void *self, xiaotai_touch_point_t *points, size_t capacity, size_t *count)
{
    (void)self;
    assert(capacity);
    const int err = atomic_load(&s_err);
    const unsigned finger = atomic_load(&s_finger);
    *count = err == XIAOTAI_OK && finger;
    if (*count) points[0] = (xiaotai_touch_point_t){.x = (uint16_t)(finger - 1U), .y = (uint16_t)(finger >> 16)};
    atomic_fetch_add(&s_reads, 1);
    return err;
}
static xiaotai_err_t open_part(void *self) { (void)self; return XIAOTAI_OK; }
static uint32_t poll_key(void *self)
{
    uint32_t *edge = self;
    const uint32_t bits = *edge;
    *edge = 0;
    return bits;
}
static const xiaotai_display_t s_display = {
    .desc = {.width = WIDTH, .height = HEIGHT, .pixel = XIAOTAI_PIXEL_RGB565, .touch = !STANDALONE_TOUCH,
             .render = XIAOTAI_RENDER_PARTIAL, .buffer_align = 4, .transfer_pixels = WIDTH * 24},
    .open = open_display, .present = present, .read_touch = STANDALONE_TOUCH ? NULL : read_panel};
#define KEY(i, name) {.desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = name, \
                               .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED}, \
                      .open = open_part, .poll = poll_key, .self = &s_edges[i]}
static const xiaotai_input_t s_keys[KEYS] = {KEY(MAIN, "main"), KEY(VOL_UP, "volume_up"), KEY(VOL_DOWN, "volume_down")};
static const xiaotai_display_t *display(void *ctx, size_t i) { (void)ctx; return i ? NULL : &s_display; }
static const xiaotai_input_t *input(void *ctx, size_t i) { (void)ctx; return i < KEYS ? &s_keys[i] : NULL; }
#if STANDALONE_TOUCH
static const xiaotai_touch_t s_touch = {.desc = {.width = WIDTH, .height = HEIGHT, .max_points = 1}, .open = open_part, .read = read_panel};
static const xiaotai_touch_t *touch(void *ctx, size_t i) { (void)ctx; return i ? NULL : &s_touch; }
#endif
static xiaotai_err_t init(void *ctx) { (void)ctx; return XIAOTAI_OK; }
static const xiaotai_board_ops_t s_board = {.init = init, .display = display, .input = input,
#if STANDALONE_TOUCH
                                            .touch = touch,
#endif
};
const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }

/* ---- driving it one read at a time ---- */
static xiaotai_live_display_t s_live;
static const char *s_case;
static unsigned s_failed;
static void check(bool ok, const char *what)
{
    if (ok) return;
    ++s_failed;
    printf("  FAILED %s: %s\n", s_case, what);
}
static void panel(xiaotai_err_t err, bool finger, unsigned x, unsigned y) /* returns once poll() can see it */
{
    atomic_store(&s_finger, finger ? 1U + x + (y << 16) : 0U);
    atomic_store(&s_err, err);
    const int from = atomic_load(&s_reads);
    const int64_t deadline = xiaotai_time_us() + 1000000;
    while (atomic_load(&s_reads) < from + 3) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(2);
    }
}
static void edge(int key, uint32_t raw) { s_edges[key] = raw; }

static const xiaotai_live_input_t s_mark = {.keys = 0x1357U, .x = 77, .y = 66, .down = true};
static void reports(xiaotai_err_t want, const char *what)
{
    xiaotai_live_input_t in;
    /* The byte comparison below also covers padding, which assignment need not copy. */
    memcpy(&in, &s_mark, sizeof in);
    const xiaotai_err_t err = s_live.poll(&in);
    printf("  read: err 0x%x%s\n", (unsigned)err, memcmp(&in, &s_mark, sizeof in) ? ", sample written" : "");
    check(err == want, what);
    check(!memcmp(&in, &s_mark, sizeof in), "an error leaves *out alone");
}
static void gives(uint32_t keys, bool down, unsigned x, unsigned y, const char *what)
{
    xiaotai_live_input_t in = s_mark;
    const xiaotai_err_t err = s_live.poll(&in);
    printf("  read: err 0x%x, keys 0x%x, down %d, at %u,%u\n", (unsigned)err, (unsigned)in.keys, in.down, in.x, in.y);
    check(err == XIAOTAI_OK && in.keys == keys, what);
    check(err != XIAOTAI_OK || (in.down == down && in.x == x && in.y == y), "touch state in the sample");
}
#define OFF UINT16_MAX, UINT16_MAX
#define FAILS XIAOTAI_ERR_TIMEOUT

/* ---- cases ---- */
static void one_edge(int key, uint32_t raw, uint32_t bits)
{
    panel(XIAOTAI_OK, false, 0, 0);
    gives(0, false, 0, 0, "quiet");
    panel(FAILS, false, 0, 0);
    edge(key, raw);
    reports(FAILS, "the read with both returns the error");
    gives(bits, false, OFF, "the next read has the edge, panel still failing");
    reports(FAILS, "then the error again");
    reports(FAILS, "and the edge only once");
}
static void press(void) { one_edge(MAIN, XIAOTAI_INPUT_PRESSED, PRESS(MAIN)); }
static void release(void) { one_edge(MAIN, XIAOTAI_INPUT_RELEASED, RELEASE(MAIN)); }
static void volume(void)
{
    for (int key = VOL_UP; key <= VOL_DOWN; ++key) {
        one_edge(key, XIAOTAI_INPUT_PRESSED, PRESS(key));
        one_edge(key, XIAOTAI_INPUT_RELEASED, RELEASE(key));
    }
}
static void three_keys(void)
{
    panel(FAILS, false, 0, 0);
    edge(MAIN, XIAOTAI_INPUT_RELEASED);
    edge(VOL_UP, XIAOTAI_INPUT_PRESSED);
    edge(VOL_DOWN, XIAOTAI_INPUT_RELEASED);
    reports(FAILS, "the read with all of them returns the error");
    gives(RELEASE(MAIN) | PRESS(VOL_UP) | RELEASE(VOL_DOWN), false, OFF, "all three come together");
    reports(FAILS, "then the error again");
}
static void long_failure(void)
{
    panel(FAILS, false, 0, 0);
    for (int i = 0; i < 300; ++i) {
        xiaotai_live_input_t in;
        memcpy(&in, &s_mark, sizeof in);
        if (s_live.poll(&in) == FAILS && !memcmp(&in, &s_mark, sizeof in)) continue;
        check(false, "300 failing reads without a key all return the error");
        break;
    }
    edge(MAIN, XIAOTAI_INPUT_RELEASED);
    reports(FAILS, "read 301, with the release");
    gives(RELEASE(MAIN), false, OFF, "read 302 has it");
    reports(FAILS, "read 303");
}
static void recovery(void)
{
    panel(XIAOTAI_OK, false, 0, 0);
    gives(0, false, 0, 0, "quiet");
    panel(FAILS, false, 0, 0);
    edge(MAIN, XIAOTAI_INPUT_RELEASED);
    reports(FAILS, "the last failing read");
    panel(XIAOTAI_OK, true, 123, 210);
    gives(RELEASE(MAIN), true, 123, 210, "first good read: the edge and the real finger");
    gives(0, true, 123, 210, "nothing twice");
    panel(FAILS, true, 123, 210);
    edge(MAIN, XIAOTAI_INPUT_PRESSED);
    reports(FAILS, "failing again, finger last seen down");
    gives(PRESS(MAIN), true, OFF, "down stays as last delivered, off the panel");
    panel(XIAOTAI_OK, false, 0, 0);
    edge(MAIN, XIAOTAI_INPUT_RELEASED);
    gives(RELEASE(MAIN), false, 0, 0, "an edge in the first good read is not delayed");
}
/* The panel fails for just the read that has the edge: nobody else would report it. */
static void short_failure(void)
{
    panel(XIAOTAI_OK, false, 0, 0);
    gives(0, false, 0, 0, "quiet");
    panel(FAILS, false, 0, 0);
    edge(MAIN, XIAOTAI_INPUT_RELEASED);
    reports(FAILS, "the only failing read says so");
    panel(XIAOTAI_OK, false, 0, 0);
    gives(RELEASE(MAIN), false, 0, 0, "the edge follows");
    gives(0, false, 0, 0, "quiet again");
}
/* A second edge is there while the first is still owed. */
static void press_then_release(void)
{
    panel(FAILS, false, 0, 0);
    edge(MAIN, XIAOTAI_INPUT_PRESSED);
    reports(FAILS, "with the press");
    edge(MAIN, XIAOTAI_INPUT_RELEASED);
    gives(PRESS(MAIN), false, OFF, "the press alone");
    reports(FAILS, "with the release");
    gives(RELEASE(MAIN), false, OFF, "the release alone");
    reports(FAILS, "then the error again");
}

int main(void)
{
    static const struct { const char *name; void (*run)(void); } cases[] = {
        {"press beside a touch error", press},
        {"release beside a touch error", release},
        {"volume keys beside a touch error", volume},
        {"three keys beside a touch error", three_keys},
        {"release in a long failure", long_failure},
        {"recovery", recovery},
        {"one failing read", short_failure},
        {"press then release", press_then_release},
    };
    unsigned bad = 0;
    uint32_t needs;
    setvbuf(stdout, NULL, _IONBF, 0);
    assert(xiaotai_hal_live_prepare(&needs, &s_live) == XIAOTAI_OK && s_live.poll);
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        s_case = cases[i].name;
        s_failed = 0;
        printf("%u %s\n", i + 1, s_case);
        cases[i].run();
        printf("%u %s: %s\n", i + 1, s_case, s_failed ? "FAIL" : "PASS");
        bad += s_failed != 0;
        /* Leave nothing behind for the next case. */
        memset(s_edges, 0, sizeof s_edges);
        panel(XIAOTAI_OK, false, 0, 0);
        for (int n = 0; n < 3; ++n) (void)s_live.poll(&(xiaotai_live_input_t){0});
    }
    xiaotai_hal_live_test_stop();
    printf("live_key_touch_error (%s): %s\n", STANDALONE_TOUCH ? "standalone touch" : "display touch", bad ? "FAIL" : "PASS");
    return bad != 0;
}
