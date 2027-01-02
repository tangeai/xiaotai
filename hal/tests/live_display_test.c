// SPDX-License-Identifier: MIT
/* Host regression tests for xiaotai_hal_live_prepare() and the L5 handle-less
 * display/input callbacks (xiaotai/hal_live.h).
 *
 * Built in multiple modes so each board profile runs in a fresh process:
 *   LIVE_DISPLAY_MODE=0  headed (display + touch + key, SWAP_BYTES, EVEN_AREAS|EVEN_ROWS)
 *   LIVE_DISPLAY_MODE=1  headed without SWAP_BYTES / touch / backlight (SSD1306 class)
 *   LIVE_DISPLAY_MODE=2  keyed headless (no display, main key present)
 *   LIVE_DISPLAY_MODE=3  headless without user keys (0 inputs, non-user only, ptt-only)
 *   LIVE_DISPLAY_MODE=4  staged failure rollback (incl. touch task & invalid key) and clean retry
 *   LIVE_DISPLAY_MODE=5  board->init() failure
 *   LIVE_DISPLAY_MODE=6  standalone xiaotai_hal_touch(0) decoupled from display->present()
 *   LIVE_DISPLAY_MODE=7  no-touch multi-key (3-key, full 7-key bits 5..18, declared_keys, dedup/non-user)
 *   LIVE_DISPLAY_MODE=8  display rotation 1/2/3 (90/180/270), touch inverse, OOB/OOM, ST7701 e2e backlight
 */
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"
#include "xiaotai_mem_host.h"
#if LIVE_DISPLAY_MODE == 8
#include "xiaotai/drivers/display_st7701.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/pwm.h"
#endif

#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef LIVE_DISPLAY_MODE
#define LIVE_DISPLAY_MODE 0
#endif

/* Internal test-only teardown compiled into xiaotai_hal when XIAOTAI_HOST_TESTS=ON. */
void xiaotai_hal_live_test_stop(void);

static uint32_t s_needs_sentinel = 0xDEADBEEFu;

static xiaotai_err_t sentinel_present(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                      const uint16_t *rgb565)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)rgb565;
    abort();
}

static xiaotai_err_t sentinel_poll(xiaotai_live_input_t *out)
{
    (void)out;
    abort();
}

static xiaotai_live_display_t make_display_sentinel(void)
{
    /* Use valid, nonzero values even for bool and function pointers. */
    return (xiaotai_live_display_t){
        .width = 0x5A5A,
        .height = 0x5A5A,
        .strip_rows = 0x5A5A,
        .swap_bytes = true,
        .present = sentinel_present,
        .poll = sentinel_poll,
        .declared_keys = 0x5A5A5A5AU,
        .no_touch = true,
    };
}

#if LIVE_DISPLAY_MODE != 3
static bool display_equals(const xiaotai_live_display_t *a, const xiaotai_live_display_t *b)
{
    /* Structure assignment need not preserve padding between or after members. */
    return a->width == b->width && a->height == b->height && a->strip_rows == b->strip_rows &&
           a->swap_bytes == b->swap_bytes && a->present == b->present && a->poll == b->poll &&
           a->declared_keys == b->declared_keys && a->no_touch == b->no_touch;
}
#endif

#if LIVE_DISPLAY_MODE == 3
static bool display_is_explicit_keyless(const xiaotai_live_display_t *d)
{
    return d->width == 0U && d->height == 0U && d->strip_rows == 0U && !d->swap_bytes &&
           d->present == NULL && d->poll == NULL && d->declared_keys == XIAOTAI_LIVE_KEY_CAPS_EXPLICIT;
}
#endif

/* ----------------------------------------------------------- shared stub state */

typedef enum {
    SEQ_BOARD_INIT = 1,
    SEQ_DISPLAY_OPEN,
    SEQ_DISPLAY_CLEAR,
    SEQ_BACKLIGHT_ON,
    SEQ_BACKLIGHT_OFF,
    SEQ_KEY_OPEN,
    SEQ_KEY_POLL,
} seq_event_t;

static struct {
    int board_init_calls;
    xiaotai_err_t board_init_err;

    int display_open_calls;
    xiaotai_err_t display_open_err;
    bool reenter_prepare_in_display_open;
    xiaotai_err_t reenter_prepare_err;

    int present_calls;
    int clear_calls;
    int fail_present_on_call;
    xiaotai_err_t present_err;
    bool reenter_present;
    xiaotai_err_t (*live_present_cb)(uint16_t, uint16_t, uint16_t, uint16_t, const uint16_t *);
    xiaotai_err_t reenter_present_err;
    const void *last_pixels_ptr;
    xiaotai_rect_t last_rect;
    uint16_t captured[32 * 24];
    size_t captured_pixels;

    int backlight_calls;
    uint8_t last_backlight;
    int backlight_off_calls;
    xiaotai_err_t backlight_on_err;

    /* Accessed concurrently by touch_sampler_task and main test thread. */
    atomic_bool in_display_op;
    atomic_int touch_calls;
    atomic_int touch_err;
    atomic_bool touch_down;
    atomic_uint touch_x;
    atomic_uint touch_y;
    atomic_bool touch_block;
    xiaotai_signal_t touch_entered;
    xiaotai_signal_t touch_release;
    bool touch_signals_ready;

    int key_open_calls;
    xiaotai_err_t key_open_err;
    int key_poll_calls;
    uint32_t next_key_raw;
    int selftest_fault_poll;
    uint32_t selftest_fault_bits;
    bool reenter_poll_in_key;
    xiaotai_err_t (*live_poll_cb)(xiaotai_live_input_t *);
    xiaotai_err_t reenter_poll_err;

#if LIVE_DISPLAY_MODE == 3
    const xiaotai_input_t *const *mode3_inputs;
    size_t mode3_input_count;
    int non_user_open_calls;
    int non_user_poll_calls;
    int ptt_open_calls;
    int ptt_poll_calls;
    uint32_t next_ptt_raw;
#endif
#if LIVE_DISPLAY_MODE == 6
    bool touch_only;
    int standalone_touch_open_calls;
    int standalone_touch_close_calls;
    xiaotai_err_t standalone_touch_open_err;
#endif
#if LIVE_DISPLAY_MODE == 7
    const xiaotai_input_t *const *mode7_inputs;
    size_t mode7_input_count;
    int vol_up_open_calls;
    int vol_up_poll_calls;
    uint32_t next_vol_up_raw;
    int vol_down_open_calls;
    int vol_down_poll_calls;
    uint32_t next_vol_down_raw;
    int ptt_open_calls;
    int ptt_poll_calls;
    uint32_t next_ptt_raw;
    int call_open_calls;
    int call_poll_calls;
    uint32_t next_call_raw;
    int aux1_open_calls;
    int aux1_poll_calls;
    uint32_t next_aux1_raw;
    int aux2_open_calls;
    int aux2_poll_calls;
    uint32_t next_aux2_raw;
    int aux2_selftest_fault_poll;
    uint32_t aux2_selftest_fault_bits;
    int ignored_open_calls;
    int ignored_poll_calls;
#endif

#if LIVE_DISPLAY_MODE == 8
    const xiaotai_display_t *mode8_display;
    uint16_t mode8_native_w;
    uint16_t mode8_native_h;
    uint16_t mode8_fb[800U * 480U];
    unsigned mode8_submit_count;
    int mode8_pwm_live;
    int mode8_bl_gpio_live;
    int mode8_bl_pin_level;
    uint32_t mode8_last_ppm;
    xiaotai_err_t mode8_wait_err;
    xiaotai_err_t mode8_cancel_err;
    const uint8_t *mode8_last_submit_ptr;
    size_t mode8_last_submit_bytes;
#endif

    seq_event_t seq[64];
    size_t seq_len;
} g;

static void record_seq(seq_event_t ev)
{
    if (g.seq_len < sizeof(g.seq) / sizeof(g.seq[0])) g.seq[g.seq_len++] = ev;
}

static xiaotai_err_t stub_board_init(void *ctx)
{
    (void)ctx;
    ++g.board_init_calls;
    record_seq(SEQ_BOARD_INIT);
    return g.board_init_err;
}

#if LIVE_DISPLAY_MODE != 2 && LIVE_DISPLAY_MODE != 3
static xiaotai_err_t stub_display_open(void *self, xiaotai_display_handles_t *handles)
{
    (void)self;
    if (handles) memset(handles, 0, sizeof(*handles));
    ++g.display_open_calls;
    record_seq(SEQ_DISPLAY_OPEN);
    if (g.reenter_prepare_in_display_open) {
        g.reenter_prepare_in_display_open = false;
        uint32_t re_needs = s_needs_sentinel;
        xiaotai_live_display_t re_out = make_display_sentinel();
        const xiaotai_live_display_t expected = re_out;
        g.reenter_prepare_err = xiaotai_hal_live_prepare(&re_needs, &re_out);
        assert(re_needs == s_needs_sentinel);
        assert(display_equals(&re_out, &expected));
    }
    return g.display_open_err;
}

#if LIVE_DISPLAY_MODE != 1
static xiaotai_err_t stub_display_set_backlight(void *self, uint8_t percent)
{
    (void)self;
    ++g.backlight_calls;
    g.last_backlight = percent;
    if (percent == 0U) {
        ++g.backlight_off_calls;
        record_seq(SEQ_BACKLIGHT_OFF);
        return XIAOTAI_OK;
    }
    record_seq(SEQ_BACKLIGHT_ON);
    return g.backlight_on_err;
}
#endif

#if LIVE_DISPLAY_MODE == 0
/* Step the first three sampler waits across a real live.present() call.
 * Check requested delays, not the host scheduler's wall time. */
static uint32_t sampler_wait_ms;
static bool collide_with_sampler;
bool __real_xiaotai_task_wait_notify(uint32_t timeout_ms);
bool __wrap_xiaotai_task_wait_notify(uint32_t timeout_ms);
bool __wrap_xiaotai_task_wait_notify(uint32_t timeout_ms)
{
    static unsigned step;
    if (step >= 3U) return __real_xiaotai_task_wait_notify(timeout_ms);
    ++step;
    sampler_wait_ms = timeout_ms;
    xiaotai_signal_give(&g.touch_entered);
    assert(xiaotai_signal_take(&g.touch_release, 2000U));
    return false;
}
#endif

#if LIVE_DISPLAY_MODE != 8
static xiaotai_err_t stub_display_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    (void)self;
    assert(!atomic_exchange_explicit(&g.in_display_op, true, memory_order_acq_rel));
#if LIVE_DISPLAY_MODE == 0
    if (collide_with_sampler) {
        collide_with_sampler = false;
        xiaotai_signal_give(&g.touch_release);
        assert(xiaotai_signal_take(&g.touch_entered, 1000U));
        assert(atomic_load(&g.touch_calls) == 1);
        assert(sampler_wait_ms > 0U && sampler_wait_ms <= 5U);
    }
#endif
    ++g.present_calls;
    g.last_pixels_ptr = pixels;
    g.last_rect = *area;
    const size_t count = (size_t)area->width * (size_t)area->height;
    const uint16_t *src = pixels;
    bool all_zero = true;
    for (size_t i = 0; i < count; ++i) {
        if (src[i] != 0U) {
            all_zero = false;
            break;
        }
    }
    if (all_zero && g.backlight_calls == 0) {
        ++g.clear_calls;
        if (g.clear_calls == 1) record_seq(SEQ_DISPLAY_CLEAR);
    }
    if (count <= sizeof(g.captured) / sizeof(g.captured[0])) {
        memcpy(g.captured, src, count * sizeof(uint16_t));
        g.captured_pixels = count;
    }
    if (g.reenter_present && g.live_present_cb) {
        g.reenter_present = false;
        const uint16_t dummy[4] = {1, 2, 3, 4};
        g.reenter_present_err = g.live_present_cb(0, 0, 2, 2, dummy);
    }
    xiaotai_err_t res = XIAOTAI_OK;
    if (g.fail_present_on_call && g.present_calls == g.fail_present_on_call) {
        res = g.present_err ? g.present_err : XIAOTAI_ERR_TIMEOUT;
    } else if (g.present_err && !g.fail_present_on_call) {
        res = g.present_err;
    }
    atomic_store_explicit(&g.in_display_op, false, memory_order_release);
    return res;
}
#endif

#if LIVE_DISPLAY_MODE != 1 && LIVE_DISPLAY_MODE != 6 && LIVE_DISPLAY_MODE != 7 && LIVE_DISPLAY_MODE != 8
static xiaotai_err_t stub_display_read_touch(void *self, xiaotai_touch_point_t *points, size_t capacity, size_t *count)
{
    (void)self;
    assert(!atomic_exchange_explicit(&g.in_display_op, true, memory_order_acq_rel));
    atomic_fetch_add_explicit(&g.touch_calls, 1, memory_order_release);
    if (atomic_load_explicit(&g.touch_block, memory_order_acquire) && g.touch_signals_ready) {
        xiaotai_signal_give(&g.touch_entered);
        (void)xiaotai_signal_take(&g.touch_release, 1000U);
    }
    const xiaotai_err_t err = (xiaotai_err_t)atomic_load_explicit(&g.touch_err, memory_order_acquire);
    if (err != XIAOTAI_OK) {
        atomic_store_explicit(&g.in_display_op, false, memory_order_release);
        return err;
    }
    if (atomic_load_explicit(&g.touch_down, memory_order_acquire) && capacity > 0U && points) {
        points[0].x = (uint16_t)atomic_load_explicit(&g.touch_x, memory_order_relaxed);
        points[0].y = (uint16_t)atomic_load_explicit(&g.touch_y, memory_order_relaxed);
        *count = 1U;
    } else {
        *count = 0U;
    }
    atomic_store_explicit(&g.in_display_op, false, memory_order_release);
    return XIAOTAI_OK;
}
#endif

#if LIVE_DISPLAY_MODE == 6
static xiaotai_err_t stub_legacy_read_touch_forbidden(void *self, xiaotai_touch_point_t *points,
                                                      size_t capacity, size_t *count)
{
    (void)self;
    (void)points;
    (void)capacity;
    (void)count;
    assert(false && "legacy display->read_touch must not run when xiaotai_hal_touch(0) is present");
    return XIAOTAI_FAIL;
}

static xiaotai_err_t stub_standalone_touch_open(void *self)
{
    (void)self;
    ++g.standalone_touch_open_calls;
    return g.standalone_touch_open_err;
}

static xiaotai_err_t stub_standalone_touch_read(void *self, xiaotai_touch_point_t *points,
                                                size_t capacity, size_t *count)
{
    (void)self;
    atomic_fetch_add_explicit(&g.touch_calls, 1, memory_order_release);
    if (atomic_load_explicit(&g.touch_block, memory_order_acquire) && g.touch_signals_ready) {
        xiaotai_signal_give(&g.touch_entered);
        (void)xiaotai_signal_take(&g.touch_release, 1000U);
    }
    const xiaotai_err_t err = (xiaotai_err_t)atomic_load_explicit(&g.touch_err, memory_order_acquire);
    if (err != XIAOTAI_OK) return err;
    if (atomic_load_explicit(&g.touch_down, memory_order_acquire) && capacity > 0U && points) {
        points[0].x = (uint16_t)atomic_load_explicit(&g.touch_x, memory_order_relaxed);
        points[0].y = (uint16_t)atomic_load_explicit(&g.touch_y, memory_order_relaxed);
        *count = 1U;
    } else {
        *count = 0U;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t stub_standalone_touch_close(void *self)
{
    (void)self;
    ++g.standalone_touch_close_calls;
    return XIAOTAI_OK;
}

static xiaotai_touch_t s_standalone_touch = {
    .desc = {.width = 320, .height = 240, .max_points = 1},
    .open = stub_standalone_touch_open,
    .read = stub_standalone_touch_read,
    .close = stub_standalone_touch_close,
    .self = &g,
};
#endif

#if LIVE_DISPLAY_MODE == 8
static xiaotai_err_t stub_rot_display_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    (void)self;
    assert(area && pixels && area->width > 0U && area->height > 0U);
    assert((uint32_t)area->x + (uint32_t)area->width <= (uint32_t)g.mode8_native_w);
    assert((uint32_t)area->y + (uint32_t)area->height <= (uint32_t)g.mode8_native_h);
    ++g.present_calls;
    g.last_pixels_ptr = pixels;
    g.last_rect = *area;
    const uint16_t *src = (const uint16_t *)pixels;
    for (uint16_t dy = 0U; dy < area->height; ++dy) {
        uint16_t *dst_row = g.mode8_fb + (size_t)(area->y + dy) * g.mode8_native_w + area->x;
        memcpy(dst_row, src + (size_t)dy * area->width, (size_t)area->width * sizeof(uint16_t));
    }
    return XIAOTAI_OK;
}

static xiaotai_display_t s_rot_display = {
    .desc = {
        .width = 800U,
        .height = 480U,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .touch = false,
        .render = XIAOTAI_RENDER_PARTIAL,
        .rotation = 1U,
        .buffer_align = 4U,
        .transfer_pixels = 0U,
        .flags = XIAOTAI_DISPLAY_DIMMABLE,
    },
    .open = stub_display_open,
    .set_backlight = stub_display_set_backlight,
    .present = stub_rot_display_present,
    .read_touch = NULL,
    .self = &g,
};
#endif

#if LIVE_DISPLAY_MODE != 8
static xiaotai_display_t s_display = {
#if LIVE_DISPLAY_MODE == 1
    .desc = {
        .width = 128,
        .height = 64,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .touch = false,
        .render = XIAOTAI_RENDER_PARTIAL,
        .rotation = 0,
        .buffer_align = 0,
        .transfer_pixels = 128U * 8U,
        .flags = 0U,
    },
    .open = stub_display_open,
    .set_backlight = NULL,
    .present = stub_display_present,
    .read_touch = NULL,
#elif LIVE_DISPLAY_MODE == 6
    .desc = {
        .width = 320,
        .height = 240,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .touch = false,
        .render = XIAOTAI_RENDER_PARTIAL,
        .rotation = 0,
        .buffer_align = 16,
        .transfer_pixels = 320U * 24U,
        .flags = XIAOTAI_DISPLAY_SWAP_BYTES | XIAOTAI_DISPLAY_DMA_BUFFER,
    },
    .open = stub_display_open,
    .set_backlight = stub_display_set_backlight,
    .present = stub_display_present,
    .read_touch = stub_legacy_read_touch_forbidden,
#elif LIVE_DISPLAY_MODE == 7 || LIVE_DISPLAY_MODE == 8
    .desc = {
        .width = 320,
        .height = 160,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .touch = false,
        .render = XIAOTAI_RENDER_PARTIAL,
        .rotation = 0,
        .buffer_align = 4,
        .transfer_pixels = 320U * 16U,
        .flags = XIAOTAI_DISPLAY_SWAP_BYTES,
    },
    .open = stub_display_open,
    .set_backlight = stub_display_set_backlight,
    .present = stub_display_present,
    .read_touch = NULL,
#else
    .desc = {
        .width = 320,
        .height = 240,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .touch = true,
        .render = XIAOTAI_RENDER_PARTIAL,
        .rotation = 0,
        .buffer_align = 16,
        .transfer_pixels = 320U * 30U,
        .flags = XIAOTAI_DISPLAY_SWAP_BYTES | XIAOTAI_DISPLAY_DMA_BUFFER | XIAOTAI_DISPLAY_DIMMABLE |
                 XIAOTAI_DISPLAY_EVEN_AREAS | XIAOTAI_DISPLAY_EVEN_ROWS,
    },
    .open = stub_display_open,
    .set_backlight = stub_display_set_backlight,
    .present = stub_display_present,
    .read_touch = stub_display_read_touch,
#endif
    .self = &g,
};
#endif
#endif

#if LIVE_DISPLAY_MODE != 3
static xiaotai_err_t stub_key_open(void *self)
{
    (void)self;
    ++g.key_open_calls;
    record_seq(SEQ_KEY_OPEN);
    return g.key_open_err;
}

static uint32_t stub_key_poll(void *self)
{
    (void)self;
    ++g.key_poll_calls;
    if (g.key_poll_calls == 1) record_seq(SEQ_KEY_POLL);
    if (g.reenter_poll_in_key && g.live_poll_cb) {
        g.reenter_poll_in_key = false;
        xiaotai_live_input_t re = {.keys = 0xAA55u, .x = 9U, .y = 8U, .down = true};
        const xiaotai_live_input_t expected = re;
        g.reenter_poll_err = g.live_poll_cb(&re);
        assert(memcmp(&re, &expected, sizeof(re)) == 0);
    }
    if (g.selftest_fault_poll && g.key_poll_calls == g.selftest_fault_poll) {
        return g.selftest_fault_bits;
    }
    const uint32_t ev = g.next_key_raw;
    g.next_key_raw = 0U;
    return ev;
}

static xiaotai_input_t s_key = {
    .desc = {
        .kind = XIAOTAI_INPUT_BUTTON,
        .role = "main",
        .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED,
    },
    .open = stub_key_open,
    .poll = stub_key_poll,
    .self = &g,
};

#if LIVE_DISPLAY_MODE == 7
static xiaotai_err_t stub_vol_up_open(void *self)
{
    (void)self;
    ++g.vol_up_open_calls;
    return XIAOTAI_OK;
}

static uint32_t stub_vol_up_poll(void *self)
{
    (void)self;
    ++g.vol_up_poll_calls;
    const uint32_t ev = g.next_vol_up_raw;
    g.next_vol_up_raw = 0U;
    return ev;
}

static xiaotai_err_t stub_vol_down_open(void *self)
{
    (void)self;
    ++g.vol_down_open_calls;
    return XIAOTAI_OK;
}

static uint32_t stub_vol_down_poll(void *self)
{
    (void)self;
    ++g.vol_down_poll_calls;
    const uint32_t ev = g.next_vol_down_raw;
    g.next_vol_down_raw = 0U;
    return ev;
}

static xiaotai_input_t s_key_vol_up = {
    .desc = {
        .kind = XIAOTAI_INPUT_BUTTON,
        .role = "volume_up",
        .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED,
    },
    .open = stub_vol_up_open,
    .poll = stub_vol_up_poll,
    .self = &g,
};

static xiaotai_input_t s_key_vol_down = {
    .desc = {
        .kind = XIAOTAI_INPUT_BUTTON,
        .role = "volume_down",
        .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED,
    },
    .open = stub_vol_down_open,
    .poll = stub_vol_down_poll,
    .self = &g,
};

static xiaotai_input_t s_key_vol_up_std = {
    .desc = {
        .kind = XIAOTAI_INPUT_BUTTON,
        .role = "vol_up",
        .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED,
    },
    .open = stub_vol_up_open,
    .poll = stub_vol_up_poll,
    .self = &g,
};

static xiaotai_input_t s_key_vol_down_std = {
    .desc = {
        .kind = XIAOTAI_INPUT_BUTTON,
        .role = "vol_down",
        .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED,
    },
    .open = stub_vol_down_open,
    .poll = stub_vol_down_poll,
    .self = &g,
};

static xiaotai_err_t stub_ptt_open(void *self)
{
    (void)self;
    ++g.ptt_open_calls;
    return XIAOTAI_OK;
}

static uint32_t stub_ptt_poll(void *self)
{
    (void)self;
    ++g.ptt_poll_calls;
    const uint32_t ev = g.next_ptt_raw;
    g.next_ptt_raw = 0U;
    return ev;
}

static xiaotai_err_t stub_call_open(void *self)
{
    (void)self;
    ++g.call_open_calls;
    return XIAOTAI_OK;
}

static uint32_t stub_call_poll(void *self)
{
    (void)self;
    ++g.call_poll_calls;
    const uint32_t ev = g.next_call_raw;
    g.next_call_raw = 0U;
    return ev;
}

static xiaotai_err_t stub_aux1_open(void *self)
{
    (void)self;
    ++g.aux1_open_calls;
    return XIAOTAI_OK;
}

static uint32_t stub_aux1_poll(void *self)
{
    (void)self;
    ++g.aux1_poll_calls;
    const uint32_t ev = g.next_aux1_raw;
    g.next_aux1_raw = 0U;
    return ev;
}

static xiaotai_err_t stub_aux2_open(void *self)
{
    (void)self;
    ++g.aux2_open_calls;
    return XIAOTAI_OK;
}

static uint32_t stub_aux2_poll(void *self)
{
    (void)self;
    ++g.aux2_poll_calls;
    if (g.aux2_selftest_fault_poll && g.aux2_poll_calls == g.aux2_selftest_fault_poll) {
        return g.aux2_selftest_fault_bits;
    }
    const uint32_t ev = g.next_aux2_raw;
    g.next_aux2_raw = 0U;
    return ev;
}

static xiaotai_err_t stub_ignored_open(void *self)
{
    (void)self;
    ++g.ignored_open_calls;
    return XIAOTAI_OK;
}

static uint32_t stub_ignored_poll(void *self)
{
    (void)self;
    ++g.ignored_poll_calls;
    return XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED;
}

static xiaotai_input_t s_key_ptt = {
    .desc = {
        .kind = XIAOTAI_INPUT_BUTTON,
        .role = "ptt",
        .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED,
    },
    .open = stub_ptt_open,
    .poll = stub_ptt_poll,
    .self = &g,
};

static xiaotai_input_t s_key_call = {
    .desc = {
        .kind = XIAOTAI_INPUT_BUTTON,
        .role = "call",
        .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED,
    },
    .open = stub_call_open,
    .poll = stub_call_poll,
    .self = &g,
};

static xiaotai_input_t s_key_aux1 = {
    .desc = {
        .kind = XIAOTAI_INPUT_BUTTON,
        .role = "aux1",
        .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED,
    },
    .open = stub_aux1_open,
    .poll = stub_aux1_poll,
    .self = &g,
};

static xiaotai_input_t s_key_aux2 = {
    .desc = {
        .kind = XIAOTAI_INPUT_BUTTON,
        .role = "aux2",
        .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED,
    },
    .open = stub_aux2_open,
    .poll = stub_aux2_poll,
    .self = &g,
};

static xiaotai_input_t s_key_reset = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "reset"},
    .open = NULL,
    .poll = NULL,
    .self = &g,
};

static xiaotai_input_t s_key_power = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "power", .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED},
    .open = stub_ignored_open,
    .poll = stub_ignored_poll,
    .self = &g,
};

static xiaotai_input_t s_key_boot = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "boot", .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED},
    .open = stub_ignored_open,
    .poll = stub_ignored_poll,
    .self = &g,
};

static xiaotai_input_t s_key_unknown = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "doorbell", .events = XIAOTAI_INPUT_PRESSED},
    .open = stub_ignored_open,
    .poll = stub_ignored_poll,
    .self = &g,
};

static xiaotai_input_t s_key_non_button_call = {
    .desc = {.kind = XIAOTAI_INPUT_CONTACT, .role = "call", .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED},
    .open = stub_ignored_open,
    .poll = stub_ignored_poll,
    .self = &g,
};

static xiaotai_input_t s_key_dup_ptt = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "ptt", .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED},
    .open = stub_ignored_open,
    .poll = stub_ignored_poll,
    .self = &g,
};

static xiaotai_input_t s_key_dup_vol_up = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "volume_up", .events = XIAOTAI_INPUT_PRESSED},
    .open = stub_ignored_open,
    .poll = stub_ignored_poll,
    .self = &g,
};

static xiaotai_input_t s_key_call_unusable = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "call", .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED},
    .open = stub_call_open,
    .poll = NULL,
    .self = &g,
};
#endif
#else
static xiaotai_err_t stub_mode3_non_user_open(void *self)
{
    (void)self;
    ++g.non_user_open_calls;
    return XIAOTAI_OK;
}

static uint32_t stub_mode3_non_user_poll(void *self)
{
    (void)self;
    ++g.non_user_poll_calls;
    return XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED;
}

static xiaotai_err_t stub_mode3_ptt_open(void *self)
{
    (void)self;
    ++g.ptt_open_calls;
    return XIAOTAI_OK;
}

static uint32_t stub_mode3_ptt_poll(void *self)
{
    (void)self;
    ++g.ptt_poll_calls;
    const uint32_t ev = g.next_ptt_raw;
    g.next_ptt_raw = 0U;
    return ev;
}

static xiaotai_input_t s_mode3_reset = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "reset"},
    .open = NULL,
    .poll = NULL,
    .self = &g,
};

static xiaotai_input_t s_mode3_power = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "power", .events = XIAOTAI_INPUT_PRESSED},
    .open = stub_mode3_non_user_open,
    .poll = stub_mode3_non_user_poll,
    .self = &g,
};

static xiaotai_input_t s_mode3_boot = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "boot", .events = XIAOTAI_INPUT_PRESSED},
    .open = stub_mode3_non_user_open,
    .poll = stub_mode3_non_user_poll,
    .self = &g,
};

static xiaotai_input_t s_mode3_unknown = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "doorbell", .events = XIAOTAI_INPUT_PRESSED},
    .open = stub_mode3_non_user_open,
    .poll = stub_mode3_non_user_poll,
    .self = &g,
};

static xiaotai_input_t s_mode3_null_role = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = NULL, .events = XIAOTAI_INPUT_PRESSED},
    .open = stub_mode3_non_user_open,
    .poll = stub_mode3_non_user_poll,
    .self = &g,
};

static xiaotai_input_t s_mode3_slider_main = {
    .desc = {.kind = XIAOTAI_INPUT_SLIDER, .role = "main", .events = XIAOTAI_INPUT_LEVEL},
    .open = stub_mode3_non_user_open,
    .poll = stub_mode3_non_user_poll,
    .self = &g,
};

static xiaotai_input_t s_mode3_ptt = {
    .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "ptt", .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED},
    .open = stub_mode3_ptt_open,
    .poll = stub_mode3_ptt_poll,
    .self = &g,
};
#endif

static const xiaotai_audio_input_t s_mic = {
    .desc = {.encoding = XIAOTAI_CODEC_PCM16, .rate_hz = 16000, .channels = 1},
};

static const xiaotai_display_t *board_display(void *ctx, size_t index)
{
    (void)ctx;
#if LIVE_DISPLAY_MODE == 2 || LIVE_DISPLAY_MODE == 3
    (void)index;
    return NULL;
#elif LIVE_DISPLAY_MODE == 8
    return index == 0U ? g.mode8_display : NULL;
#elif LIVE_DISPLAY_MODE == 6
    return !g.touch_only && index == 0U ? &s_display : NULL;
#else
    return index == 0U ? &s_display : NULL;
#endif
}

static const xiaotai_input_t *board_input(void *ctx, size_t index)
{
    (void)ctx;
#if LIVE_DISPLAY_MODE == 3
    if (g.mode3_inputs && index < g.mode3_input_count) return g.mode3_inputs[index];
    return NULL;
#elif LIVE_DISPLAY_MODE == 7
    if (g.mode7_inputs && index < g.mode7_input_count) return g.mode7_inputs[index];
    return NULL;
#elif LIVE_DISPLAY_MODE == 6
    return !g.touch_only && index == 0U ? &s_key : NULL;
#else
    return index == 0U ? &s_key : NULL;
#endif
}

static const xiaotai_touch_t *board_touch(void *ctx, size_t index)
{
    (void)ctx;
#if LIVE_DISPLAY_MODE == 6
    return index == 0U ? &s_standalone_touch : NULL;
#else
    (void)index;
    return NULL;
#endif
}

static const xiaotai_audio_input_t *board_mic(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_mic : NULL;
}

static const xiaotai_board_ops_t s_board = {
    .identity = {.model = "live-test", .revision = "v1"},
    .init = stub_board_init,
    .audio_input = board_mic,
    .display = board_display,
    .input = board_input,
    .ctx = &g,
    .touch = board_touch,
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }

#if LIVE_DISPLAY_MODE == 0 || LIVE_DISPLAY_MODE == 4
static void wait_touch_samples(int min_delta)
{
    const int start = atomic_load_explicit(&g.touch_calls, memory_order_acquire);
    const int64_t deadline = xiaotai_time_us() + 1000000;
    while (atomic_load_explicit(&g.touch_calls, memory_order_acquire) < start + min_delta) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(5U);
    }
    /* Wait briefly for the sampler thread to finish publishing the sample after read_touch. */
    xiaotai_delay_ms(5U);
}
#endif

/* ----------------------------------------------------------- mode implementations */

#if LIVE_DISPLAY_MODE == 0
static void live_test_release_touch_after_15ms(void *arg)
{
    xiaotai_signal_t *done = (xiaotai_signal_t *)arg;
    xiaotai_delay_ms(15U);
    atomic_store_explicit(&g.touch_block, false, memory_order_release);
    xiaotai_signal_give(&g.touch_release);
    xiaotai_signal_give(done);
    xiaotai_task_exit();
}

static void run_headed_full(void)
{
    xiaotai_mem_host_clear();
    xiaotai_mem_host_ledger_start();
    assert(xiaotai_signal_init(&g.touch_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g.touch_release) == XIAOTAI_OK);
    g.touch_signals_ready = true;

    /* Invalid args leave outputs untouched. */
    uint32_t needs = s_needs_sentinel;
    xiaotai_live_display_t out = make_display_sentinel();
    const xiaotai_live_display_t out_sentinel = out;
    assert(xiaotai_hal_live_prepare(NULL, &out) == XIAOTAI_ERR_INVALID_ARG);
    assert(display_equals(&out, &out_sentinel));
    assert(xiaotai_hal_live_prepare(&needs, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(needs == s_needs_sentinel);
    assert(xiaotai_hal_live_prepare(NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_mem_host_allocations() == 0U);

    /* Hold the first touch sample on a barrier so we can prove poll() is nonblocking. */
    atomic_store_explicit(&g.touch_block, true, memory_order_release);
    atomic_store_explicit(&g.touch_down, true, memory_order_release);
    atomic_store_explicit(&g.touch_x, 123U, memory_order_relaxed);
    atomic_store_explicit(&g.touch_y, 210U, memory_order_relaxed);
    atomic_store_explicit(&g.touch_err, XIAOTAI_OK, memory_order_release);

    /* Normal prepare with reentry check inside display->open(). */
    g.reenter_prepare_in_display_open = true;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(g.reenter_prepare_err == XIAOTAI_ERR_BUSY);
    assert(needs == (XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_PCM_IN | XIAOTAI_NEED_DISPLAY |
                     XIAOTAI_NEED_TOUCH | XIAOTAI_NEED_KEY));
    assert(out.width == 320U && out.height == 240U && out.strip_rows == 24U && out.swap_bytes);
    assert(out.present != NULL && out.poll != NULL);
    assert(!out.no_touch);
    assert(out.declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN));

    /* Exact sequence: board init -> display open -> clear black (10 strips) -> backlight 100 -> key open -> 20 polls. */
    assert(g.board_init_calls == 1);
    assert(g.display_open_calls == 1);
    assert(g.clear_calls == 10 && g.present_calls == 10);
    assert(g.backlight_calls == 1 && g.last_backlight == 100U && g.backlight_off_calls == 0);
    assert(g.key_open_calls == 1 && g.key_poll_calls == 20);
    assert(g.seq_len >= 6U);
    assert(g.seq[0] == SEQ_BOARD_INIT && g.seq[1] == SEQ_DISPLAY_OPEN && g.seq[2] == SEQ_DISPLAY_CLEAR &&
           g.seq[3] == SEQ_BACKLIGHT_ON && g.seq[4] == SEQ_KEY_OPEN && g.seq[5] == SEQ_KEY_POLL);

    /* Verify DMA strip allocation (manually aligned with pad) and live_touch internal task stack. */
    xiaotai_mem_host_ledger_entry_t entries[8];
    size_t count = 0U;
    assert(xiaotai_mem_host_ledger_snapshot(entries, 8U, &count));
    bool saw_dma = false, saw_touch_task = false;
    for (size_t i = 0; i < count; ++i) {
        if (!entries[i].task && entries[i].kind == XIAOTAI_MEM_DMA &&
            entries[i].bytes == (size_t)320U * 24U * sizeof(uint16_t) + 15U) {
            saw_dma = true;
        }
        if (entries[i].task && entries[i].kind == XIAOTAI_MEM_INTERNAL &&
            strcmp(entries[i].name, "live_touch") == 0) {
            saw_touch_task = true;
        }
    }
    assert(saw_dma && saw_touch_task);
    const uint32_t allocs_after_prepare = xiaotai_mem_host_allocations();

    /* Idempotency: repeat prepare returns cached outputs without re-running hardware steps or allocating. */
    uint32_t needs2 = 0U;
    xiaotai_live_display_t out2 = {0};
    assert(xiaotai_hal_live_prepare(&needs2, &out2) == XIAOTAI_OK);
    assert(needs2 == needs && display_equals(&out2, &out));
    assert(g.board_init_calls == 1 && g.display_open_calls == 1 && g.present_calls == 10 &&
           g.backlight_calls == 1 && g.key_open_calls == 1 && g.key_poll_calls == 20);
    assert(xiaotai_mem_host_allocations() == allocs_after_prepare);

    /* Cross-task display serialization + nonblocking poll():
     * Confirm background sampler is actively inside display->read_touch(). */
    const uint16_t sample[32 * 24] = {0xABCDu};
    assert(out.poll(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_signal_take(&g.touch_entered, 1000U));

    /* While background read_touch() holds the display part, present() must return
     * XIAOTAI_ERR_BUSY without entering the driver's present() callback. */
    const int calls_while_touch_blocked = g.present_calls;
    assert(out.present(0U, 0U, 2U, 2U, sample) == XIAOTAI_ERR_BUSY);
    assert(g.present_calls == calls_while_touch_blocked);

    const int64_t poll_t0 = xiaotai_time_us();
    xiaotai_live_input_t in = {.keys = 0xFFFFu, .x = 99U, .y = 88U, .down = true};
    assert(out.poll(&in) == XIAOTAI_OK);
    const int64_t poll_elapsed_us = xiaotai_time_us() - poll_t0;
    assert(poll_elapsed_us < 20000); /* < 20 ms: never blocks on read_touch() */
    assert(in.keys == 0U && !in.down && in.x == 0U && in.y == 0U);

    /* Key events are delivered immediately even while touch I2C is blocked. */
    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_PRESSED && !in.down);

    g.next_key_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_RELEASED && !in.down);

    /* Undefined raw HAL bits must never leak into xiaotai_live_input_t.keys. */
    g.next_key_raw = XIAOTAI_INPUT_CLICK | XIAOTAI_INPUT_LONG_PRESS | XIAOTAI_INPUT_DOUBLE_CLICK | (1U << 31);
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == 0U);

    g.next_key_raw = XIAOTAI_INPUT_CLICK | XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED | XIAOTAI_INPUT_DATA;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == (XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED));

    /* Unblock touch sampler, wait for published sample (and release of display busy),
     * then verify present() succeeds cleanly on retry. */
    atomic_store_explicit(&g.touch_block, false, memory_order_release);
    xiaotai_signal_give(&g.touch_release);
    const int64_t wait_end = xiaotai_time_us() + 1000000;
    do {
        xiaotai_err_t perr = out.poll(&in);
        if (perr == XIAOTAI_OK && in.down) break;
        assert(xiaotai_time_us() < wait_end);
        xiaotai_delay_ms(5U);
    } while (true);
    assert(in.keys == 0U && in.down && in.x == 123U && in.y == 210U);
    assert(xiaotai_signal_take(&g.touch_entered, 1000U));
    const uint32_t normal_wait_ms = sampler_wait_ms;
    collide_with_sampler = true;

    /* present(): normal strip copy into private aligned DMA buffer, verbatim (no double swap), sync consumption. */
    const size_t n_pixels = 32U * 12U;
    uint16_t *caller_buf = malloc(n_pixels * sizeof(uint16_t));
    assert(caller_buf != NULL);
    for (size_t i = 0; i < n_pixels; ++i) caller_buf[i] = (uint16_t)(0x1234U ^ (uint16_t)(i * 17U));

    xiaotai_err_t perr = XIAOTAI_ERR_BUSY;
    for (unsigned retry = 0U; retry < 20U && perr == XIAOTAI_ERR_BUSY; ++retry) {
        perr = out.present(10U, 20U, 32U, 12U, caller_buf);
        if (perr == XIAOTAI_ERR_BUSY) xiaotai_delay_ms(1U);
    }
    assert(perr == XIAOTAI_OK);
    /* Immediately poison and free caller buffer to verify synchronous consumption & no dangling pointer. */
    memset(caller_buf, 0xA5, n_pixels * sizeof(uint16_t));
    free(caller_buf);

    assert(!collide_with_sampler);
    assert(normal_wait_ms == 20U);
    assert(out.poll(&in) == XIAOTAI_OK && in.down && in.x == 123U && in.y == 210U);
    atomic_store(&g.touch_down, false);
    xiaotai_signal_give(&g.touch_release);
    assert(xiaotai_signal_take(&g.touch_entered, 1000U));
    assert(atomic_load(&g.touch_calls) == 2 && sampler_wait_ms == normal_wait_ms);
    assert(out.poll(&in) == XIAOTAI_OK && !in.down);
    atomic_store(&g.touch_down, true);
    xiaotai_signal_give(&g.touch_release);
    wait_touch_samples(2);

    assert(g.present_calls == 11);
    assert(g.last_pixels_ptr != NULL && g.last_pixels_ptr != caller_buf);
    assert(((uintptr_t)g.last_pixels_ptr % 16U) == 0U);
    assert(g.last_rect.x == 10U && g.last_rect.y == 20U && g.last_rect.width == 32U && g.last_rect.height == 12U);
    assert(g.captured_pixels == n_pixels);
    for (size_t i = 0; i < n_pixels; ++i) {
        assert(g.captured[i] == (uint16_t)(0x1234U ^ (uint16_t)(i * 17U)));
    }
    assert(xiaotai_mem_host_allocations() == allocs_after_prepare);

    /* present(): invalid args, out-of-bounds, 16-bit wrap overflow, oversize strip, EVEN_AREAS/EVEN_ROWS. */
    const int calls_before = g.present_calls;
    assert(out.present(0U, 0U, 2U, 2U, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(out.present(0U, 0U, 0U, 2U, sample) == XIAOTAI_ERR_INVALID_ARG);
    assert(out.present(0U, 0U, 2U, 0U, sample) == XIAOTAI_ERR_INVALID_ARG);
    assert(out.present(0U, 0U, 2U, 26U, sample) == XIAOTAI_ERR_INVALID_ARG); /* h > strip_rows */
    assert(out.present(300U, 0U, 22U, 2U, sample) == XIAOTAI_ERR_INVALID_ARG); /* x + w > width */
    assert(out.present(0U, 230U, 2U, 12U, sample) == XIAOTAI_ERR_INVALID_ARG); /* y + h > height */
    assert(out.present(65534U, 0U, 4U, 2U, sample) == XIAOTAI_ERR_INVALID_ARG); /* uint16 x+w overflow */
    assert(out.present(0U, 65534U, 2U, 4U, sample) == XIAOTAI_ERR_INVALID_ARG); /* uint16 y+h overflow */
    assert(out.present(1U, 0U, 2U, 2U, sample) == XIAOTAI_ERR_INVALID_ARG); /* odd x (EVEN_AREAS) */
    assert(out.present(0U, 0U, 3U, 2U, sample) == XIAOTAI_ERR_INVALID_ARG); /* odd w (EVEN_AREAS) */
    assert(out.present(0U, 1U, 2U, 2U, sample) == XIAOTAI_ERR_INVALID_ARG); /* odd y (EVEN_ROWS) */
    assert(out.present(0U, 0U, 2U, 3U, sample) == XIAOTAI_ERR_INVALID_ARG); /* odd h (EVEN_ROWS) */
    assert(g.present_calls == calls_before);

    /* present(): driver error passthrough & reentry BUSY. */
    g.present_err = XIAOTAI_ERR_TIMEOUT;
    perr = XIAOTAI_ERR_BUSY;
    for (unsigned retry = 0U; retry < 20U && perr == XIAOTAI_ERR_BUSY; ++retry) {
        perr = out.present(0U, 0U, 2U, 2U, sample);
        if (perr == XIAOTAI_ERR_BUSY) xiaotai_delay_ms(1U);
    }
    assert(perr == XIAOTAI_ERR_TIMEOUT);
    g.present_err = XIAOTAI_OK;

    g.live_present_cb = out.present;
    g.reenter_present = true;
    perr = XIAOTAI_ERR_BUSY;
    for (unsigned retry = 0U; retry < 20U && perr == XIAOTAI_ERR_BUSY; ++retry) {
        perr = out.present(0U, 0U, 2U, 2U, sample);
        if (perr == XIAOTAI_ERR_BUSY) xiaotai_delay_ms(1U);
    }
    assert(perr == XIAOTAI_OK);
    assert(g.reenter_present_err == XIAOTAI_ERR_BUSY);

    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_PRESSED && in.down && in.x == 123U && in.y == 210U);

    /* Touch error propagates asynchronously, leaves *out untouched, and must not swallow queued key edge. */
    atomic_store_explicit(&g.touch_err, XIAOTAI_ERR_TIMEOUT, memory_order_release);
    wait_touch_samples(2);
    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    const xiaotai_live_input_t kept = {.keys = 0x1357u, .x = 77U, .y = 66U, .down = false};
    in = kept;
    assert(out.poll(&in) == XIAOTAI_ERR_TIMEOUT);
    assert(memcmp(&in, &kept, sizeof(in)) == 0);

    atomic_store_explicit(&g.touch_err, XIAOTAI_OK, memory_order_release);
    atomic_store_explicit(&g.touch_down, false, memory_order_release);
    wait_touch_samples(2);
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_PRESSED && !in.down);

    /* Reentry into poll returns BUSY and leaves inner output untouched. */
    g.live_poll_cb = out.poll;
    g.reenter_poll_in_key = true;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(g.reenter_poll_err == XIAOTAI_ERR_BUSY);

    /* Short touch I2C read overlapping multi-strip present() must wait briefly
     * for the display lock instead of aborting the frame with XIAOTAI_ERR_BUSY. */
    atomic_store_explicit(&g.touch_block, true, memory_order_release);
    const bool entered_touch = xiaotai_signal_take(&g.touch_entered, 1000U);
    assert(entered_touch);
    {
        xiaotai_signal_t rel_done;
        const xiaotai_err_t init_err = xiaotai_signal_init(&rel_done);
        assert(init_err == XIAOTAI_OK);
        xiaotai_task_t releaser;
        /* Use a helper thread to release the simulated 15 ms I2C touch read. */
        const xiaotai_task_config_t rel_cfg = {
            .name = "test_rel",
            .entry = live_test_release_touch_after_15ms,
            .arg = &rel_done,
            .stack_bytes = 4096U,
            .stack = XIAOTAI_MEM_INTERNAL,
            .priority = 3U,
            .core = XIAOTAI_CORE_ANY,
        };
        const xiaotai_err_t task_err = xiaotai_task_create(&rel_cfg, &releaser);
        assert(task_err == XIAOTAI_OK);
        for (unsigned strip = 0U; strip < 4U; ++strip) {
            const xiaotai_err_t strip_err = out.present(0U, (uint16_t)(strip * 2U), 4U, 2U, sample);
            assert(strip_err == XIAOTAI_OK);
        }
        const bool rel_ok = xiaotai_signal_take(&rel_done, 1000U);
        assert(rel_ok);
        xiaotai_signal_deinit(&rel_done);
    }

    assert(xiaotai_mem_host_allocations() == allocs_after_prepare);

    /* Clean teardown: background sampler exits and DMA buffer is freed with zero leaks. */
    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);
    xiaotai_signal_deinit(&g.touch_release);
    xiaotai_signal_deinit(&g.touch_entered);
    puts("hal_live_display: ok");
}
#endif

#if LIVE_DISPLAY_MODE == 1
static void run_headed_no_swap(void)
{
    xiaotai_mem_host_clear();
    uint32_t needs = 0U;
    xiaotai_live_display_t out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(needs == (XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_PCM_IN | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY));
    assert(out.width == 128U && out.height == 64U && out.strip_rows == 8U && !out.swap_bytes);
    assert(out.present != NULL && out.poll != NULL);
    assert(out.declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN));
    assert(g.clear_calls == 8 && g.backlight_calls == 0 && g.key_poll_calls == 20);

    /* Odd coordinates/dimensions are permitted when EVEN_AREAS/EVEN_ROWS are not set. */
    const uint16_t pixels[3 * 5] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    assert(out.present(1U, 1U, 3U, 5U, pixels) == XIAOTAI_OK);
    assert(g.last_rect.x == 1U && g.last_rect.y == 1U && g.last_rect.width == 3U && g.last_rect.height == 5U);
    assert(g.last_pixels_ptr != pixels);
    assert(((uintptr_t)g.last_pixels_ptr % 4U) == 0U);

    /* poll() works without read_touch (no background task started). */
    xiaotai_live_input_t in = {.keys = 99U, .x = 5U, .y = 6U, .down = true};
    g.next_key_raw = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_LONG_PRESS;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_PRESSED && !in.down && in.x == 0U && in.y == 0U);

    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);
    puts("hal_live_display_no_swap: ok");
}
#endif

#if LIVE_DISPLAY_MODE == 2
static void run_headless_key(void)
{
    xiaotai_mem_host_clear();
    uint32_t needs = s_needs_sentinel;
    xiaotai_live_display_t out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(needs == (XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_PCM_IN | XIAOTAI_NEED_KEY));
    assert(!(needs & (XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH)));
    assert(out.width == 0U && out.height == 0U && out.strip_rows == 0U && !out.swap_bytes);
    assert(out.present == NULL && out.poll != NULL);
    assert(out.declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN));
    assert(g.key_open_calls == 1 && g.key_poll_calls == 20);
    assert(xiaotai_mem_host_allocations() == 0U && xiaotai_mem_host_outstanding() == 0);

    xiaotai_live_input_t in = {.keys = 0xFFU, .x = 12U, .y = 34U, .down = true};
    g.next_key_raw = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_CLICK;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_PRESSED && !in.down && in.x == 0U && in.y == 0U);

    g.next_key_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_RELEASED && !in.down);

    /* Idempotency on keyed headless. */
    uint32_t needs2 = 0U;
    xiaotai_live_display_t out2 = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs2, &out2) == XIAOTAI_OK);
    assert(needs2 == needs && display_equals(&out2, &out));
    assert(g.key_open_calls == 1 && g.key_poll_calls == 22);

    xiaotai_hal_live_test_stop();
    puts("hal_live_display_headless_key: ok");
}
#endif

#if LIVE_DISPLAY_MODE == 3
static void run_headless_empty(void)
{
    xiaotai_mem_host_clear();
    g.mode3_inputs = NULL;
    g.mode3_input_count = 0U;

    /* 3A. Zero inputs: geometry & callbacks cleared, declared_keys == EXPLICIT (distinct from legacy 0U). */
    uint32_t needs = s_needs_sentinel;
    xiaotai_live_display_t out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(needs == (XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_PCM_IN));
    assert(display_is_explicit_keyless(&out));
    assert(out.declared_keys != 0U);
    assert(xiaotai_mem_host_allocations() == 0U && xiaotai_mem_host_outstanding() == 0);

    uint32_t needs2 = 0U;
    xiaotai_live_display_t out2 = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs2, &out2) == XIAOTAI_OK);
    assert(needs2 == needs && display_is_explicit_keyless(&out2));
    xiaotai_hal_live_test_stop();

    /* 3B. Non-user inputs only (reset/power/boot/unknown/NULL role/slider): still EXPLICIT zero-user-key,
     * none of them opened or polled, poll stays NULL. */
    static const xiaotai_input_t *const non_user_only[] = {
        &s_mode3_reset, &s_mode3_power, &s_mode3_boot,
        &s_mode3_unknown, &s_mode3_null_role, &s_mode3_slider_main,
    };
    g.mode3_inputs = non_user_only;
    g.mode3_input_count = sizeof(non_user_only) / sizeof(non_user_only[0]);
    g.non_user_open_calls = 0;
    g.non_user_poll_calls = 0;

    needs = s_needs_sentinel;
    out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(display_is_explicit_keyless(&out));
    assert(g.non_user_open_calls == 0 && g.non_user_poll_calls == 0);
    xiaotai_hal_live_test_stop();

    /* 3C. Non-user reset at index 0 + single user key ptt at index 1: NO fallback to main! */
    static const xiaotai_input_t *const reset_and_ptt[] = {&s_mode3_reset, &s_mode3_ptt};
    g.mode3_inputs = reset_and_ptt;
    g.mode3_input_count = sizeof(reset_and_ptt) / sizeof(reset_and_ptt[0]);
    g.ptt_open_calls = 0;
    g.ptt_poll_calls = 0;
    g.next_ptt_raw = 0U;

    needs = s_needs_sentinel;
    out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(out.width == 0U && out.height == 0U && out.strip_rows == 0U && !out.swap_bytes);
    assert(out.present == NULL && out.poll != NULL);
    assert(out.declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_PTT));
    assert(g.ptt_open_calls == 1 && g.ptt_poll_calls == 20);

    xiaotai_live_input_t in = {.keys = 0xFFU, .x = 7U, .y = 9U, .down = true};
    g.next_ptt_raw = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_DATA | XIAOTAI_INPUT_LEVEL;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_PTT_PRESSED && !in.down && in.x == 0U && in.y == 0U);

    g.next_ptt_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_PTT_RELEASED);

    xiaotai_hal_live_test_stop();
    puts("hal_live_display_headless_empty: ok");
}
#endif

#if LIVE_DISPLAY_MODE == 4
static bool s_fail_task_create;

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    if (s_fail_task_create) return XIAOTAI_ERR_NO_MEM;
    return __real_xiaotai_task_create(config, task);
}
#endif

#if LIVE_DISPLAY_MODE == 4 || LIVE_DISPLAY_MODE == 6
static unsigned s_bind_count;
static bool s_skip_bind;
static xiaotai_err_t s_combined_touch_error;

static xiaotai_err_t stub_open_bound(void *self, xiaotai_display_bind_fn bind, void *ctx)
{
    (void)self;
    ++s_bind_count;
    if (g.display_open_err != XIAOTAI_OK || s_skip_bind) return g.display_open_err;
    const xiaotai_display_handles_t handles = {.touch_error = s_combined_touch_error};
    bool released = false;
    const xiaotai_err_t err = bind(ctx, &handles, &released);
    if (err != XIAOTAI_OK) assert(released);
    return err;
}

static void expect_prepare_fail(xiaotai_err_t expected_err)
{
    uint32_t needs = s_needs_sentinel;
    xiaotai_live_display_t out = make_display_sentinel();
    const xiaotai_live_display_t sentinel = out;
    assert(xiaotai_hal_live_prepare(&needs, &out) == expected_err);
    assert(needs == s_needs_sentinel);
    assert(display_equals(&out, &sentinel));
    assert(xiaotai_mem_host_outstanding() == 0);
}

static void expect_cached_prepare(uint32_t needs, const xiaotai_live_display_t *out)
{
    const int opens = g.display_open_calls;
    const int lights = g.backlight_calls;
    const int keys = g.key_open_calls;
    uint32_t cached_needs = s_needs_sentinel;
    xiaotai_live_display_t cached = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&cached_needs, &cached) == XIAOTAI_OK);
    assert(cached_needs == needs && display_equals(&cached, out));
    assert(g.display_open_calls == opens && g.backlight_calls == lights && g.key_open_calls == keys);
}

static void expect_keys_without_display(const xiaotai_live_display_t *out)
{
    assert(!out->present && !out->width && !out->height && !out->strip_rows && !out->swap_bytes);
    assert(out->declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN));
    xiaotai_live_input_t in = {0};
    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    assert(out->poll && out->poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_PRESSED);
}
#endif

#if LIVE_DISPLAY_MODE == 4
static void expect_present(const xiaotai_live_display_t *out)
{
    const uint16_t px[4] = {0x1111u, 0x2222u, 0x3333u, 0x4444u};
    xiaotai_err_t perr = XIAOTAI_ERR_BUSY;
    for (unsigned retry = 0U; retry < 20U && perr == XIAOTAI_ERR_BUSY; ++retry) {
        perr = out->present(0U, 0U, 2U, 2U, px);
        if (perr == XIAOTAI_ERR_BUSY) xiaotai_delay_ms(1U);
    }
    assert(perr == XIAOTAI_OK);
    assert(((uintptr_t)g.last_pixels_ptr % 16U) == 0U);
}

static void run_bound_display(void)
{
    s_display.open_bound = stub_open_bound;
    const int opens = g.display_open_calls;
    uint32_t needs = 0;
    xiaotai_live_display_t out;
    /* Resource failures and a driver claiming success without a bind are not panel faults. */
    g.display_open_err = XIAOTAI_ERR_NO_MEM;
    expect_prepare_fail(XIAOTAI_ERR_NO_MEM);
    g.display_open_err = XIAOTAI_OK;
    s_skip_bind = true;
    expect_prepare_fail(XIAOTAI_ERR_INVALID_STATE);
    s_skip_bind = false;
    s_bind_count = 0;
    s_fail_task_create = true; /* No sampler may start for a missing display or failed touch. */
    for (int clear = 0; clear < 2; ++clear) {
        g.display_open_err = clear ? XIAOTAI_OK : XIAOTAI_FAIL;
        g.present_calls = g.backlight_calls = 0;
        g.fail_present_on_call = 2;
        g.present_err = XIAOTAI_ERR_TIMEOUT;
        out = make_display_sentinel();
        assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
        assert(needs == (xiaotai_hal_needs() & ~(XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_TOUCH)));
        assert(g.present_calls == (clear ? 2 : 0) && !g.backlight_calls);
        assert(xiaotai_mem_host_outstanding() == 0);
        expect_keys_without_display(&out);
        expect_cached_prepare(needs, &out);
        assert(s_bind_count == (unsigned)clear + 1U && g.display_open_calls == opens);
        xiaotai_hal_live_test_stop();
    }

    g.fail_present_on_call = 0;
    g.present_err = XIAOTAI_OK;
    g.present_calls = 0;
    s_combined_touch_error = XIAOTAI_ERR_NOT_FOUND;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(s_display.desc.touch && needs == (xiaotai_hal_needs() & ~XIAOTAI_NEED_TOUCH));
    assert(out.no_touch);
    assert(g.present_calls == 10 && g.last_backlight == 100U && g.backlight_calls == 1);
    assert(out.present && out.poll && out.width == 320U && out.height == 240U);
    expect_present(&out);
    xiaotai_live_input_t in = {.down = true};
    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK && !in.down && in.keys == XIAOTAI_LIVE_KEY_PRESSED);
    xiaotai_hal_live_test_stop();

    /* Native handles are all NULL even when combined touch works. */
    s_fail_task_create = false;
    s_combined_touch_error = XIAOTAI_OK;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK && (needs & XIAOTAI_NEED_TOUCH));
    wait_touch_samples(2);
    assert(s_bind_count == 4U && g.display_open_calls == opens);
    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);
}

static void run_rollback_and_retry(void)
{
    const xiaotai_display_desc_t good_desc = s_display.desc;
    xiaotai_mem_host_clear();

    /* 1. Unsupported pixel format. */
    s_display.desc = good_desc;
    s_display.desc.pixel = XIAOTAI_PIXEL_MONO1;
    expect_prepare_fail(XIAOTAI_ERR_NOT_SUPPORTED);

    /* 2. Unsupported rotation (> 3). */
    s_display.desc = good_desc;
    s_display.desc.rotation = 4U;
    expect_prepare_fail(XIAOTAI_ERR_NOT_SUPPORTED);

    /* 3. transfer_pixels too small for one row. */
    s_display.desc = good_desc;
    s_display.desc.transfer_pixels = 100U;
    expect_prepare_fail(XIAOTAI_ERR_NOT_SUPPORTED);

    /* 4. Non-power-of-two buffer alignment. */
    s_display.desc = good_desc;
    s_display.desc.buffer_align = 6U;
    expect_prepare_fail(XIAOTAI_ERR_NOT_SUPPORTED);

    /* 5. Odd width with EVEN_AREAS. */
    s_display.desc = good_desc;
    s_display.desc.width = 319U;
    expect_prepare_fail(XIAOTAI_ERR_NOT_SUPPORTED);

    s_display.desc = good_desc;

    /* 6. DMA strip OOM. */
    xiaotai_mem_host_fail_nth(1U);
    expect_prepare_fail(XIAOTAI_ERR_NO_MEM);
    assert(!xiaotai_mem_host_fail_pending());

    /* 7. display->open() failure frees DMA strip. */
    g.display_open_err = XIAOTAI_FAIL;
    expect_prepare_fail(XIAOTAI_FAIL);
    g.display_open_err = XIAOTAI_OK;

    /* 8. Clear-black present failure on strip #2 frees DMA strip and skips backlight. */
    g.present_calls = 0;
    g.backlight_calls = 0;
    g.fail_present_on_call = 2;
    g.present_err = XIAOTAI_ERR_TIMEOUT;
    expect_prepare_fail(XIAOTAI_ERR_TIMEOUT);
    assert(g.backlight_calls == 0);
    g.fail_present_on_call = 0;
    g.present_err = XIAOTAI_OK;

    /* 9. Backlight failure alone keeps the display, touch sampler and key usable. */
    g.backlight_on_err = XIAOTAI_ERR_TIMEOUT;
    atomic_store_explicit(&g.touch_down, true, memory_order_release);
    uint32_t needs = 0U;
    xiaotai_live_display_t out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(needs == xiaotai_hal_needs() && (needs & XIAOTAI_NEED_TOUCH));
    assert(g.backlight_calls == 1 && g.last_backlight == 100U);
    assert(out.present && out.poll && xiaotai_mem_host_outstanding() == 1);
    expect_cached_prepare(needs, &out);
    wait_touch_samples(2);
    xiaotai_live_input_t in = {0};
    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK && in.down && in.keys == XIAOTAI_LIVE_KEY_PRESSED);
    expect_present(&out);
    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);
    atomic_store_explicit(&g.touch_down, false, memory_order_release);

    /* A failed backlight does not mask a subsequent key error or need switching off. */
    g.key_open_err = XIAOTAI_ERR_INVALID_STATE;
    expect_prepare_fail(XIAOTAI_ERR_INVALID_STATE);
    assert(g.backlight_calls == 2 && g.backlight_off_calls == 0);
    g.backlight_on_err = XIAOTAI_OK;

    /* 10. key->open() failure turns backlight off and frees DMA strip. */
    g.backlight_off_calls = 0;
    g.key_open_err = XIAOTAI_ERR_INVALID_STATE;
    expect_prepare_fail(XIAOTAI_ERR_INVALID_STATE);
    assert(g.backlight_off_calls == 1 && g.last_backlight == 0U);
    g.key_open_err = XIAOTAI_OK;

    /* 10b. Invalid user key slot (open == NULL or poll == NULL) fails cleanly and rolls back. */
    g.backlight_off_calls = 0;
    s_key.open = NULL;
    expect_prepare_fail(XIAOTAI_ERR_NOT_SUPPORTED);
    assert(g.backlight_off_calls == 1 && g.last_backlight == 0U);
    s_key.open = stub_key_open;

    g.backlight_off_calls = 0;
    s_key.poll = NULL;
    expect_prepare_fail(XIAOTAI_ERR_NOT_SUPPORTED);
    assert(g.backlight_off_calls == 1 && g.last_backlight == 0U);
    s_key.poll = stub_key_poll;

    /* 11. Background touch sampler task creation failure -> rollback backlight off + free DMA strip. */
    g.backlight_off_calls = 0;
    g.key_poll_calls = 0;
    s_fail_task_create = true;
    expect_prepare_fail(XIAOTAI_ERR_NO_MEM);
    assert(g.key_poll_calls == 20);
    assert(g.backlight_off_calls == 1 && g.last_backlight == 0U);
    s_fail_task_create = false;

    /* 12. A complete tap during the boot polls does not abort the retry or mute the next press. */
    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    g.selftest_fault_poll = 12;
    g.selftest_fault_bits = XIAOTAI_INPUT_RELEASED | XIAOTAI_INPUT_CLICK;
    g.present_calls = 0;
    g.clear_calls = 0;
    g.backlight_calls = 0;
    g.key_poll_calls = 0;
    needs = 0U;
    out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(out.width == 320U && out.height == 240U && out.strip_rows == 24U);
    assert(out.declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN));
    assert(g.clear_calls == 10 && g.last_backlight == 100U && g.key_poll_calls == 20);
    assert(xiaotai_mem_host_outstanding() == 1);

    expect_present(&out);
    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_PRESSED);

    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);

    run_bound_display();
    puts("hal_live_display_rollback: ok");
}
#endif

#if LIVE_DISPLAY_MODE == 5
static void run_board_fail(void)
{
    xiaotai_mem_host_clear();
    g.board_init_err = XIAOTAI_FAIL;
    uint32_t needs = s_needs_sentinel;
    xiaotai_live_display_t out = make_display_sentinel();
    const xiaotai_live_display_t sentinel = out;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_FAIL);
    assert(needs == s_needs_sentinel && display_equals(&out, &sentinel));
    assert(xiaotai_mem_host_allocations() == 0U && xiaotai_mem_host_outstanding() == 0);

    /* Repeat call remembers board init failure and keeps outputs untouched. */
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_FAIL);
    assert(needs == s_needs_sentinel && display_equals(&out, &sentinel));
    assert(g.board_init_calls == 1);
    puts("hal_live_display_board_fail: ok");
}
#endif

#if LIVE_DISPLAY_MODE == 6
static void run_standalone_touch(void)
{
    xiaotai_mem_host_clear();
    assert(xiaotai_signal_init(&g.touch_entered) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g.touch_release) == XIAOTAI_OK);
    g.touch_signals_ready = true;

    /* A missing required callback is a broken contract, not a failed probe. */
    s_standalone_touch.read = NULL;
    expect_prepare_fail(XIAOTAI_ERR_NOT_SUPPORTED);
    s_standalone_touch.read = stub_standalone_touch_read;
    assert(g.standalone_touch_open_calls == 0 && g.backlight_off_calls == 1);

    uint32_t needs = s_needs_sentinel;
    xiaotai_live_display_t out = make_display_sentinel();

    /* Prepare succeeds, opens standalone touch, and starts sampler without
     * contending on s_display_busy with display->present(). */
    atomic_store_explicit(&g.touch_block, true, memory_order_release);
    atomic_store_explicit(&g.touch_down, true, memory_order_release);
    atomic_store_explicit(&g.touch_x, 144U, memory_order_relaxed);
    atomic_store_explicit(&g.touch_y, 88U, memory_order_relaxed);
    atomic_store_explicit(&g.touch_err, XIAOTAI_OK, memory_order_release);

    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(g.standalone_touch_open_calls == 1);
    assert((needs & XIAOTAI_NEED_TOUCH) != 0U);
    assert((needs & XIAOTAI_NEED_DISPLAY) != 0U);
    assert(out.present != NULL && out.poll != NULL);
    assert(!out.no_touch);
    assert(out.declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN));

    /* Wait until background sampler is actively blocked inside touch->read(). */
    assert(xiaotai_signal_take(&g.touch_entered, 1000U));

    /* Decoupling check: display->present() MUST succeed while standalone touch->read() is blocked! */
    const uint16_t pixels[4] = {0x1111u, 0x2222u, 0x3333u, 0x4444u};
    assert(out.present(0U, 0U, 2U, 2U, pixels) == XIAOTAI_OK);

    /* poll() stays nonblocking while touch->read() is blocked. */
    xiaotai_live_input_t in = {.keys = 0xFFFFu, .x = 99U, .y = 88U, .down = true};
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == 0U && !in.down);

    /* Unblock touch->read() and verify published coordinates. */
    atomic_store_explicit(&g.touch_block, false, memory_order_release);
    xiaotai_signal_give(&g.touch_release);
    const int64_t deadline = xiaotai_time_us() + 1000000;
    do {
        xiaotai_err_t perr = out.poll(&in);
        if (perr == XIAOTAI_OK && in.down) break;
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(5U);
    } while (true);
    assert(in.down && in.x == 144U && in.y == 88U && in.keys == 0U);

    xiaotai_hal_live_test_stop();
    assert(g.standalone_touch_close_calls == 1);
    assert(xiaotai_mem_host_outstanding() == 0);

    /* The last snapshot is still down. A failed standalone probe must neither
     * read it nor fall back to the display's forbidden read_touch callback. */
    xiaotai_mem_host_ledger_start();
    g.standalone_touch_open_err = XIAOTAI_ERR_NOT_FOUND;
    g.backlight_off_calls = 0;
    g.key_poll_calls = 0;
    g.selftest_fault_poll = 20;
    g.selftest_fault_bits = XIAOTAI_INPUT_PRESSED;
    const int reads = atomic_load_explicit(&g.touch_calls, memory_order_acquire);
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(needs == (XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_PCM_IN | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY));
    assert(out.declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN));
    assert(g.backlight_off_calls == 0 && g.key_poll_calls == 20);
    expect_cached_prepare(needs, &out);
    assert(g.standalone_touch_open_calls == 2);
    xiaotai_mem_host_ledger_entry_t entry;
    size_t count = 0U;
    assert(xiaotai_mem_host_ledger_snapshot(&entry, 1U, &count));
    assert(count == 1U && !entry.task && entry.kind == XIAOTAI_MEM_DMA);
    assert(out.present && out.present(0U, 0U, 2U, 2U, pixels) == XIAOTAI_OK);
    g.next_key_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.no_touch && out.poll != NULL);
    assert(out.poll && out.poll(&in) == XIAOTAI_OK && in.keys == 0U && !in.down && !in.x && !in.y);
    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_PRESSED && !in.down);
    xiaotai_hal_live_test_stop();
    assert(atomic_load_explicit(&g.touch_calls, memory_order_acquire) == reads);
    assert(g.standalone_touch_close_calls == 1 && xiaotai_mem_host_outstanding() == 0);

    /* A failed touch-only board has no input left to poll. */
    g.touch_only = true;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(needs == (XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_PCM_IN));
    assert(!out.present && !out.poll && out.declared_keys == XIAOTAI_LIVE_KEY_CAPS_EXPLICIT);
    xiaotai_hal_live_test_stop();
    assert(g.standalone_touch_close_calls == 1 && xiaotai_mem_host_outstanding() == 0);
    /* A screen failure must not take an independent touch part down with it. */
    g.touch_only = false;
    g.standalone_touch_open_err = XIAOTAI_OK;
    g.display_open_err = XIAOTAI_FAIL;
    s_display.open_bound = stub_open_bound;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(needs == (xiaotai_hal_needs() & ~XIAOTAI_NEED_DISPLAY) && (needs & XIAOTAI_NEED_TOUCH));
    assert(s_bind_count == 1U && g.standalone_touch_open_calls == 4);
    expect_keys_without_display(&out);
    xiaotai_hal_live_test_stop();
    assert(g.standalone_touch_close_calls == 2 && xiaotai_mem_host_outstanding() == 0);
    xiaotai_signal_deinit(&g.touch_release);
    xiaotai_signal_deinit(&g.touch_entered);
    puts("hal_live_display_standalone_touch: ok");
}
#endif

#if LIVE_DISPLAY_MODE == 7
static void reset_mode7_counters(void)
{
    g.key_open_calls = 0;
    g.key_poll_calls = 0;
    g.next_key_raw = 0U;
    g.vol_up_open_calls = 0;
    g.vol_up_poll_calls = 0;
    g.next_vol_up_raw = 0U;
    g.vol_down_open_calls = 0;
    g.vol_down_poll_calls = 0;
    g.next_vol_down_raw = 0U;
    g.ptt_open_calls = 0;
    g.ptt_poll_calls = 0;
    g.next_ptt_raw = 0U;
    g.call_open_calls = 0;
    g.call_poll_calls = 0;
    g.next_call_raw = 0U;
    g.aux1_open_calls = 0;
    g.aux1_poll_calls = 0;
    g.next_aux1_raw = 0U;
    g.aux2_open_calls = 0;
    g.aux2_poll_calls = 0;
    g.next_aux2_raw = 0U;
    g.aux2_selftest_fault_poll = 0;
    g.aux2_selftest_fault_bits = 0U;
    g.ignored_open_calls = 0;
    g.ignored_poll_calls = 0;
    g.backlight_off_calls = 0;
}

static void run_multi_key_no_touch(void)
{
    xiaotai_mem_host_clear();
    xiaotai_mem_host_ledger_start();

    /* 7A. Classic 3-key board (main + volume_up + volume_down -> bits 5..10 + exact declared_keys). */
    static const xiaotai_input_t *const three_keys[] = {&s_key, &s_key_vol_up, &s_key_vol_down};
    g.mode7_inputs = three_keys;
    g.mode7_input_count = sizeof(three_keys) / sizeof(three_keys[0]);
    reset_mode7_counters();

    uint32_t needs = s_needs_sentinel;
    xiaotai_live_display_t out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert((needs & XIAOTAI_NEED_DISPLAY) != 0U);
    assert((needs & XIAOTAI_NEED_KEY) != 0U);
    assert((needs & XIAOTAI_NEED_TOUCH) == 0U);
    assert(out.width == 320U && out.height == 160U && out.present != NULL && out.poll != NULL);
    assert(out.no_touch);
    assert(out.declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                                 XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN));

    /* All 3 keys opened and selftested (20 polls each). */
    assert(g.key_open_calls == 1 && g.key_poll_calls == 20);
    assert(g.vol_up_open_calls == 1 && g.vol_up_poll_calls == 20);
    assert(g.vol_down_open_calls == 1 && g.vol_down_poll_calls == 20);

    /* Confirm no live_touch task was spawned on a no-touch board. */
    xiaotai_mem_host_ledger_entry_t entries[8];
    size_t count = 0U;
    assert(xiaotai_mem_host_ledger_snapshot(entries, 8U, &count));
    for (size_t i = 0; i < count; ++i) {
        assert(!(entries[i].task && strcmp(entries[i].name, "live_touch") == 0));
    }

    /* Individual semantic mapping: main (5/6), volume_up (7/8), volume_down (9/10). */
    xiaotai_live_input_t in = {0};
    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_PRESSED && !in.down && in.x == 0U && in.y == 0U);

    g.next_key_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_RELEASED);

    g.next_vol_up_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_VOL_UP_PRESSED);

    g.next_vol_up_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_VOL_UP_RELEASED);

    g.next_vol_down_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED);

    g.next_vol_down_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED);

    /* Simultaneous presses and releases combine without collision. */
    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    g.next_vol_up_raw = XIAOTAI_INPUT_PRESSED;
    g.next_vol_down_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == (XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_VOL_UP_PRESSED |
                       XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED));

    g.next_key_raw = XIAOTAI_INPUT_RELEASED;
    g.next_vol_up_raw = XIAOTAI_INPUT_RELEASED;
    g.next_vol_down_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == (XIAOTAI_LIVE_KEY_RELEASED | XIAOTAI_LIVE_KEY_VOL_UP_RELEASED |
                       XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED));

    /* Raw hal.h bits (including DATA=bit7, LEVEL=bit8, CLICK, LONG_PRESS, high bits)
     * must NEVER leak into xiaotai_live_input_t.keys from any key! */
    const uint32_t spurious = XIAOTAI_INPUT_CLICK | XIAOTAI_INPUT_LONG_PRESS |
                              XIAOTAI_INPUT_DOUBLE_CLICK | XIAOTAI_INPUT_TURN_UP |
                              XIAOTAI_INPUT_TURN_DOWN | XIAOTAI_INPUT_DATA |
                              XIAOTAI_INPUT_LEVEL | (1U << 9) | (1U << 10) | (1U << 31);
    g.next_key_raw = spurious;
    g.next_vol_up_raw = spurious;
    g.next_vol_down_raw = spurious;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == 0U && !in.down);

    /* Display present works cleanly with zero touch contention. */
    const uint16_t pixels[4] = {0xAAAAu, 0xBBBBu, 0xCCCCu, 0xDDDDu};
    assert(out.present(0U, 0U, 2U, 2U, pixels) == XIAOTAI_OK);

    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);

    /* 7B. Full 7 standard user keys (including standard vol_up/vol_down names) interleaved with
     * non-user keys (reset/power/boot/unknown/contact) and duplicate declarations. */
    static const xiaotai_input_t *const all_seven_plus_noise[] = {
        &s_key_reset, &s_key, &s_key_power, &s_key_vol_up_std, &s_key_dup_vol_up,
        &s_key_vol_down_std, &s_key_non_button_call, &s_key_ptt, &s_key_dup_ptt,
        &s_key_boot, &s_key_call, &s_key_unknown, &s_key_aux1, &s_key, &s_key_aux2,
    };
    g.mode7_inputs = all_seven_plus_noise;
    g.mode7_input_count = sizeof(all_seven_plus_noise) / sizeof(all_seven_plus_noise[0]);
    reset_mode7_counters();

    needs = s_needs_sentinel;
    out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(out.declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                                 XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN |
                                 XIAOTAI_LIVE_KEY_CAP_PTT | XIAOTAI_LIVE_KEY_CAP_CALL |
                                 XIAOTAI_LIVE_KEY_CAP_AUX1 | XIAOTAI_LIVE_KEY_CAP_AUX2));
    assert(g.key_open_calls == 1 && g.key_poll_calls == 20);
    assert(g.vol_up_open_calls == 1 && g.vol_up_poll_calls == 20);
    assert(g.vol_down_open_calls == 1 && g.vol_down_poll_calls == 20);
    assert(g.ptt_open_calls == 1 && g.ptt_poll_calls == 20);
    assert(g.call_open_calls == 1 && g.call_poll_calls == 20);
    assert(g.aux1_open_calls == 1 && g.aux1_poll_calls == 20);
    assert(g.aux2_open_calls == 1 && g.aux2_poll_calls == 20);
    assert(g.ignored_open_calls == 0 && g.ignored_poll_calls == 0);

    /* Individual press/release for ptt (11/12), call (13/14), aux1 (15/16), aux2 (17/18). */
    g.next_ptt_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_PTT_PRESSED);
    g.next_ptt_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_PTT_RELEASED);

    g.next_call_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_CALL_PRESSED);
    g.next_call_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_CALL_RELEASED);

    g.next_aux1_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_AUX1_PRESSED);
    g.next_aux1_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_AUX1_RELEASED);

    g.next_aux2_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_AUX2_PRESSED);
    g.next_aux2_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_AUX2_RELEASED);

    /* All 7 keys pressed concurrently without collision. */
    g.next_key_raw = XIAOTAI_INPUT_PRESSED;
    g.next_vol_up_raw = XIAOTAI_INPUT_PRESSED;
    g.next_vol_down_raw = XIAOTAI_INPUT_PRESSED;
    g.next_ptt_raw = XIAOTAI_INPUT_PRESSED;
    g.next_call_raw = XIAOTAI_INPUT_PRESSED;
    g.next_aux1_raw = XIAOTAI_INPUT_PRESSED;
    g.next_aux2_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == (XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_VOL_UP_PRESSED |
                       XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED | XIAOTAI_LIVE_KEY_PTT_PRESSED |
                       XIAOTAI_LIVE_KEY_CALL_PRESSED | XIAOTAI_LIVE_KEY_AUX1_PRESSED |
                       XIAOTAI_LIVE_KEY_AUX2_PRESSED));

    /* Mixed simultaneous edges across all 7 keys: verify independent per-key tracking with zero cross-talk. */
    g.next_key_raw = XIAOTAI_INPUT_RELEASED;
    g.next_vol_up_raw = 0U;
    g.next_vol_down_raw = XIAOTAI_INPUT_RELEASED;
    g.next_ptt_raw = XIAOTAI_INPUT_PRESSED;
    g.next_call_raw = XIAOTAI_INPUT_RELEASED;
    g.next_aux1_raw = XIAOTAI_INPUT_PRESSED;
    g.next_aux2_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == (XIAOTAI_LIVE_KEY_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED |
                       XIAOTAI_LIVE_KEY_PTT_PRESSED | XIAOTAI_LIVE_KEY_CALL_RELEASED |
                       XIAOTAI_LIVE_KEY_AUX1_PRESSED | XIAOTAI_LIVE_KEY_AUX2_RELEASED));

    /* All 7 keys released concurrently. */
    g.next_key_raw = XIAOTAI_INPUT_RELEASED;
    g.next_vol_up_raw = XIAOTAI_INPUT_RELEASED;
    g.next_vol_down_raw = XIAOTAI_INPUT_RELEASED;
    g.next_ptt_raw = XIAOTAI_INPUT_RELEASED;
    g.next_call_raw = XIAOTAI_INPUT_RELEASED;
    g.next_aux1_raw = XIAOTAI_INPUT_RELEASED;
    g.next_aux2_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == (XIAOTAI_LIVE_KEY_RELEASED | XIAOTAI_LIVE_KEY_VOL_UP_RELEASED |
                       XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED | XIAOTAI_LIVE_KEY_PTT_RELEASED |
                       XIAOTAI_LIVE_KEY_CALL_RELEASED | XIAOTAI_LIVE_KEY_AUX1_RELEASED |
                       XIAOTAI_LIVE_KEY_AUX2_RELEASED));

    /* Spurious raw bits (DATA/LEVEL/CLICK/high bits) on all 7 keys never leak; mixed with valid edges keep only valid. */
    g.next_key_raw = spurious;
    g.next_vol_up_raw = spurious;
    g.next_vol_down_raw = spurious;
    g.next_ptt_raw = spurious;
    g.next_call_raw = spurious;
    g.next_aux1_raw = spurious;
    g.next_aux2_raw = spurious;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == 0U);

    g.next_ptt_raw = spurious | XIAOTAI_INPUT_PRESSED;
    g.next_aux2_raw = spurious | XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == (XIAOTAI_LIVE_KEY_PTT_PRESSED | XIAOTAI_LIVE_KEY_AUX2_RELEASED));
    assert(g.ignored_open_calls == 0 && g.ignored_poll_calls == 0);

    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);

    /* 7C. Headed keyless board (only non-user reset/power): EXPLICIT with 0 user key caps, poll returns keys == 0. */
    static const xiaotai_input_t *const headed_non_user[] = {&s_key_reset, &s_key_power};
    g.mode7_inputs = headed_non_user;
    g.mode7_input_count = sizeof(headed_non_user) / sizeof(headed_non_user[0]);
    reset_mode7_counters();

    needs = s_needs_sentinel;
    out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(out.present != NULL && out.poll != NULL);
    assert(out.declared_keys == XIAOTAI_LIVE_KEY_CAPS_EXPLICIT);
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == 0U && !in.down);
    assert(g.ignored_open_calls == 0 && g.ignored_poll_calls == 0);
    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);

    /* 7D. Subset of new keys only (call + aux2): undeclared keys remain 0 in both caps and edges. */
    static const xiaotai_input_t *const call_and_aux2[] = {&s_key_call, &s_key_aux2};
    g.mode7_inputs = call_and_aux2;
    g.mode7_input_count = sizeof(call_and_aux2) / sizeof(call_and_aux2[0]);
    reset_mode7_counters();

    needs = s_needs_sentinel;
    out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(out.declared_keys == (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_CALL |
                                 XIAOTAI_LIVE_KEY_CAP_AUX2));
    assert(g.key_open_calls == 0 && g.vol_up_open_calls == 0 && g.vol_down_open_calls == 0 &&
           g.ptt_open_calls == 0 && g.aux1_open_calls == 0);
    assert(g.call_open_calls == 1 && g.aux2_open_calls == 1);

    g.next_call_raw = XIAOTAI_INPUT_PRESSED;
    g.next_aux2_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK);
    assert(in.keys == (XIAOTAI_LIVE_KEY_CALL_PRESSED | XIAOTAI_LIVE_KEY_AUX2_RELEASED));
    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);

    /* 7E. A press on the last boot poll suppresses only its matching release. */
    g.mode7_inputs = call_and_aux2;
    g.mode7_input_count = sizeof(call_and_aux2) / sizeof(call_and_aux2[0]);
    reset_mode7_counters();
    g.aux2_selftest_fault_poll = 20;
    g.aux2_selftest_fault_bits = XIAOTAI_INPUT_PRESSED;

    needs = s_needs_sentinel;
    out = make_display_sentinel();
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(g.aux2_poll_calls == 20 && g.backlight_off_calls == 0);
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == 0U);
    g.next_call_raw = XIAOTAI_INPUT_PRESSED;
    g.next_aux2_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_CALL_PRESSED);
    g.next_aux2_raw = XIAOTAI_INPUT_PRESSED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_AUX2_PRESSED);
    g.next_aux2_raw = XIAOTAI_INPUT_RELEASED;
    assert(out.poll(&in) == XIAOTAI_OK && in.keys == XIAOTAI_LIVE_KEY_AUX2_RELEASED);
    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);

    /* 7F. Unusable user key slot (poll == NULL) is rejected and never misreported as available. */
    static const xiaotai_input_t *const main_and_bad_call[] = {&s_key, &s_key_call_unusable};
    g.mode7_inputs = main_and_bad_call;
    g.mode7_input_count = sizeof(main_and_bad_call) / sizeof(main_and_bad_call[0]);
    reset_mode7_counters();

    needs = s_needs_sentinel;
    out = make_display_sentinel();
    const xiaotai_live_display_t sentinel = out;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(needs == s_needs_sentinel && display_equals(&out, &sentinel));
    assert(g.backlight_off_calls == 1 && xiaotai_mem_host_outstanding() == 0);

    puts("hal_live_display_multi_key_no_touch: ok");
}
#endif

#if LIVE_DISPLAY_MODE == 8
/* Exact physical -> logical formula from hal/adapters/touch_gt911.c so we prove
 * live_display's logical -> physical pixel mapping is its strict inverse. */
static void gt911_phys_to_logical(uint16_t px, uint16_t py, uint16_t nw, uint16_t nh, uint8_t rot,
                                  uint16_t *lx, uint16_t *ly)
{
    switch (rot) {
    case 1U:
        *lx = (uint16_t)(nh - 1U - py);
        *ly = px;
        break;
    case 2U:
        *lx = (uint16_t)(nw - 1U - px);
        *ly = (uint16_t)(nh - 1U - py);
        break;
    case 3U:
        *lx = py;
        *ly = (uint16_t)(nw - 1U - px);
        break;
    default:
        *lx = px;
        *ly = py;
        break;
    }
}

static uint16_t rot_pattern(uint16_t lx, uint16_t ly, uint16_t salt)
{
    return (uint16_t)((((uint32_t)lx * 37U + (uint32_t)ly * 131U) ^ salt) | 1U);
}

static void verify_rotation_mode(uint8_t rot, uint16_t lw, uint16_t lh)
{
    const bool swapped = (rot == 1U || rot == 3U);
    const uint16_t nw = swapped ? lh : lw;
    const uint16_t nh = swapped ? lw : lh;

    xiaotai_mem_host_clear();
    xiaotai_mem_host_ledger_start();
    memset(g.mode8_fb, 0xA5, sizeof(g.mode8_fb));
    g.mode8_native_w = nw;
    g.mode8_native_h = nh;
    g.present_calls = 0;
    g.backlight_calls = 0;
    g.backlight_off_calls = 0;
    g.key_open_calls = 0;
    g.key_poll_calls = 0;

    s_rot_display.desc = (xiaotai_display_desc_t){
        .width = lw,
        .height = lh,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .touch = false,
        .render = XIAOTAI_RENDER_PARTIAL,
        .rotation = rot,
        .buffer_align = 4U,
        .transfer_pixels = 0U,
        .flags = XIAOTAI_DISPLAY_DIMMABLE,
    };
    g.mode8_display = &s_rot_display;

    /* OOM on strip/rotation buffer allocation fails cleanly with zero leaks. */
    xiaotai_mem_host_fail_nth(1U);
    uint32_t needs = s_needs_sentinel;
    xiaotai_live_display_t out = make_display_sentinel();
    const xiaotai_live_display_t sentinel = out;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_ERR_NO_MEM);
    assert(needs == s_needs_sentinel && display_equals(&out, &sentinel));
    assert(xiaotai_mem_host_outstanding() == 0);

    /* Normal prepare clears entire native framebuffer and lights backlight. */
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(out.width == lw && out.height == lh && out.strip_rows == 24U);
    assert(g.backlight_calls == 1 && g.last_backlight == 100U);

    /* Without XIAOTAI_DISPLAY_DMA_BUFFER, strip/rotation buffer uses XIAOTAI_MEM_BULK. */
    xiaotai_mem_host_ledger_entry_t entries[8];
    size_t count = 0U;
    assert(xiaotai_mem_host_ledger_snapshot(entries, 8U, &count));
    bool saw_bulk = false;
    for (size_t i = 0U; i < count; ++i) {
        if (!entries[i].task && entries[i].kind == XIAOTAI_MEM_BULK &&
            entries[i].bytes == (size_t)lw * 24U * sizeof(uint16_t) + 3U) {
            saw_bulk = true;
        }
    }
    assert(saw_bulk);
    const uint32_t allocs_after_prepare = xiaotai_mem_host_allocations();

    /* Entire native framebuffer was zeroed by clear_display_black(). */
    for (size_t i = 0U; i < (size_t)nw * (size_t)nh; ++i) {
        assert(g.mode8_fb[i] == 0U);
    }

    /* Full-frame strip submission across all logical rows. */
    static uint16_t strip_buf[800U * 24U];
    for (uint16_t y = 0U; y < lh;) {
        const uint16_t rows = (uint16_t)(lh - y < out.strip_rows ? lh - y : out.strip_rows);
        for (uint16_t sy = 0U; sy < rows; ++sy) {
            for (uint16_t sx = 0U; sx < lw; ++sx) {
                strip_buf[(size_t)sy * lw + sx] = rot_pattern(sx, (uint16_t)(y + sy), 0x5A3CU);
            }
        }
        assert(out.present(0U, y, lw, rows, strip_buf) == XIAOTAI_OK);
        y = (uint16_t)(y + rows);
    }
    assert(xiaotai_mem_host_allocations() == allocs_after_prepare);

    /* Every single physical pixel matches the exact inverse of touch_gt911.c! */
    for (uint16_t py = 0U; py < nh; ++py) {
        for (uint16_t px = 0U; px < nw; ++px) {
            uint16_t lx = 0U, ly = 0U;
            gt911_phys_to_logical(px, py, nw, nh, rot, &lx, &ly);
            assert(lx < lw && ly < lh);
            assert(g.mode8_fb[(size_t)py * nw + px] == rot_pattern(lx, ly, 0x5A3CU));
        }
    }

    /* Partial sub-rectangle strip at odd coordinates updates only its exact rotated region. */
    const uint16_t sub_x = 113U, sub_y = 77U, sub_w = 29U, sub_h = 13U;
    for (uint16_t sy = 0U; sy < sub_h; ++sy) {
        for (uint16_t sx = 0U; sx < sub_w; ++sx) {
            strip_buf[(size_t)sy * sub_w + sx] =
                rot_pattern((uint16_t)(sub_x + sx), (uint16_t)(sub_y + sy), 0xC3A5U);
        }
    }
    assert(out.present(sub_x, sub_y, sub_w, sub_h, strip_buf) == XIAOTAI_OK);
    for (uint16_t py = 0U; py < nh; ++py) {
        for (uint16_t px = 0U; px < nw; ++px) {
            uint16_t lx = 0U, ly = 0U;
            gt911_phys_to_logical(px, py, nw, nh, rot, &lx, &ly);
            const bool inside = lx >= sub_x && lx < sub_x + sub_w && ly >= sub_y && ly < sub_y + sub_h;
            const uint16_t expected = rot_pattern(lx, ly, inside ? 0xC3A5U : 0x5A3CU);
            assert(g.mode8_fb[(size_t)py * nw + px] == expected);
        }
    }

    /* Out-of-bounds, zero-size, oversize strip, and uint16 overflow are rejected without touching driver. */
    const int calls_before = g.present_calls;
    assert(out.present(0U, 0U, 10U, 10U, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(out.present(0U, 0U, 0U, 10U, strip_buf) == XIAOTAI_ERR_INVALID_ARG);
    assert(out.present(0U, 0U, 10U, 0U, strip_buf) == XIAOTAI_ERR_INVALID_ARG);
    assert(out.present(0U, 0U, 10U, 25U, strip_buf) == XIAOTAI_ERR_INVALID_ARG);
    assert(out.present((uint16_t)(lw - 5U), 0U, 6U, 4U, strip_buf) == XIAOTAI_ERR_INVALID_ARG);
    assert(out.present(0U, (uint16_t)(lh - 5U), 4U, 6U, strip_buf) == XIAOTAI_ERR_INVALID_ARG);
    assert(out.present(65530U, 0U, 10U, 4U, strip_buf) == XIAOTAI_ERR_INVALID_ARG);
    assert(out.present(0U, 65530U, 4U, 10U, strip_buf) == XIAOTAI_ERR_INVALID_ARG);
    assert(g.present_calls == calls_before);

    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);
}

static void verify_rotation_even_constraints(void)
{
    xiaotai_mem_host_clear();
    g.mode8_native_w = 480U;
    g.mode8_native_h = 800U;
    s_rot_display.desc = (xiaotai_display_desc_t){
        .width = 800U,
        .height = 479U, /* odd native width when rot=1 with EVEN_AREAS */
        .pixel = XIAOTAI_PIXEL_RGB565,
        .render = XIAOTAI_RENDER_PARTIAL,
        .rotation = 1U,
        .buffer_align = 4U,
        .flags = XIAOTAI_DISPLAY_EVEN_AREAS,
    };
    g.mode8_display = &s_rot_display;
    uint32_t needs = 0U;
    xiaotai_live_display_t out = {0};
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_mem_host_outstanding() == 0);

    s_rot_display.desc.height = 480U;
    s_rot_display.desc.width = 799U; /* odd native height when rot=1 with EVEN_ROWS */
    s_rot_display.desc.flags = XIAOTAI_DISPLAY_EVEN_ROWS;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_mem_host_outstanding() == 0);

    s_rot_display.desc.width = 800U;
    s_rot_display.desc.flags = XIAOTAI_DISPLAY_EVEN_AREAS | XIAOTAI_DISPLAY_EVEN_ROWS;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    static const uint16_t px[16] = {1};
    assert(out.present(0U, 1U, 2U, 2U, px) == XIAOTAI_ERR_INVALID_ARG); /* odd native x */
    assert(out.present(0U, 0U, 2U, 3U, px) == XIAOTAI_ERR_INVALID_ARG); /* odd native w */
    assert(out.present(1U, 0U, 2U, 2U, px) == XIAOTAI_ERR_INVALID_ARG); /* odd native y */
    assert(out.present(0U, 0U, 3U, 2U, px) == XIAOTAI_ERR_INVALID_ARG); /* odd native h */
    assert(out.present(2U, 4U, 4U, 2U, px) == XIAOTAI_OK);
    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);
}

/* Mock L7 capabilities for end-to-end live_display -> display_st7701 -> st7701 test. */
static int s_m8_dsi_tok, s_m8_disp_tok, s_m8_job_tok, s_m8_rst_tok, s_m8_bl_gpio_tok, s_m8_pwm_tok;

static xiaotai_err_t m8_dsi_open(uint32_t ep, xiaotai_dsi_t **out)
{
    (void)ep;
    *out = (xiaotai_dsi_t *)&s_m8_dsi_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m8_dsi_write(xiaotai_dsi_t *b, uint8_t cmd, const uint8_t *p, uint32_t n, uint32_t ms)
{
    (void)b; (void)cmd; (void)p; (void)n; (void)ms;
    return XIAOTAI_OK;
}
static xiaotai_err_t m8_dsi_close(xiaotai_dsi_t *b)
{
    (void)b;
    return XIAOTAI_OK;
}
static xiaotai_err_t m8_gpio_open(uint32_t pin, uint32_t dir, uint32_t init, uint32_t ms, xiaotai_gpio_t **out)
{
    (void)dir; (void)ms;
    if (pin == 27U) {
        *out = (xiaotai_gpio_t *)&s_m8_rst_tok;
    } else {
        ++g.mode8_bl_gpio_live;
        g.mode8_bl_pin_level = init ? 1 : 0;
        *out = (xiaotai_gpio_t *)&s_m8_bl_gpio_tok;
    }
    return XIAOTAI_OK;
}
static xiaotai_err_t m8_gpio_write(xiaotai_gpio_t *p, uint32_t lvl, uint32_t ms)
{
    (void)ms;
    if (p == (xiaotai_gpio_t *)&s_m8_bl_gpio_tok) g.mode8_bl_pin_level = lvl ? 1 : 0;
    return XIAOTAI_OK;
}
static xiaotai_err_t m8_gpio_read(xiaotai_gpio_t *p, uint32_t *lvl, uint32_t ms)
{
    (void)p; (void)lvl; (void)ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
static xiaotai_err_t m8_gpio_close(xiaotai_gpio_t *p)
{
    if (p == (xiaotai_gpio_t *)&s_m8_bl_gpio_tok) {
        --g.mode8_bl_gpio_live;
        g.mode8_bl_pin_level = -1;
    }
    return XIAOTAI_OK;
}
static xiaotai_err_t m8_pwm_open(uint32_t pin, xiaotai_pwm_t **out)
{
    (void)pin;
    ++g.mode8_pwm_live;
    *out = (xiaotai_pwm_t *)&s_m8_pwm_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m8_pwm_set(xiaotai_pwm_t *p, uint32_t hz, uint32_t ppm, uint32_t *ahz, uint32_t *appm)
{
    (void)p;
    g.mode8_last_ppm = ppm;
    *ahz = hz;
    *appm = ppm;
    return XIAOTAI_OK;
}
static xiaotai_err_t m8_pwm_close(xiaotai_pwm_t *p)
{
    (void)p;
    --g.mode8_pwm_live;
    return XIAOTAI_OK;
}
static xiaotai_err_t m8_disp_open(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out, uint32_t *align)
{
    assert(cfg && cfg->width == 480U && cfg->height == 800U);
    *align = 4U;
    *out = (xiaotai_stream_t *)&s_m8_disp_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m8_disp_submit(xiaotai_stream_t *s, const uint8_t *in, const xiaotai_buffer_t *info,
                                    const uint8_t *ref, uint8_t *out, uint32_t cap, xiaotai_job_t **job)
{
    (void)s; (void)ref; (void)out; (void)cap;
    assert(in && info && job);
    assert(info->x + info->width <= 480U && info->y + info->height <= 800U);
    ++g.mode8_submit_count;
    g.mode8_last_submit_ptr = in;
    g.mode8_last_submit_bytes = info->bytes;
    const uint16_t *src = (const uint16_t *)in;
    for (uint32_t dy = 0U; dy < info->height; ++dy) {
        memcpy(g.mode8_fb + (size_t)(info->y + dy) * 480U + info->x,
               src + (size_t)dy * info->width, (size_t)info->width * sizeof(uint16_t));
    }
    *job = (xiaotai_job_t *)&s_m8_job_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m8_disp_wait(xiaotai_job_t *j, uint32_t ms, xiaotai_err_t *res, uint32_t *prod)
{
    (void)j; (void)ms;
    *res = XIAOTAI_OK;
    *prod = 0U;
    return g.mode8_wait_err;
}
static xiaotai_err_t m8_disp_cancel(xiaotai_job_t *j, uint32_t ms)
{
    (void)j; (void)ms;
    return g.mode8_cancel_err;
}
static xiaotai_err_t m8_disp_close(xiaotai_stream_t *s, uint32_t ms)
{
    (void)s; (void)ms;
    return XIAOTAI_OK;
}

static const xiaotai_chip_cap_t *m8_query(uint32_t id)
{
    static const xiaotai_dsi_ops_t dsi_ops = {m8_dsi_open, m8_dsi_write, m8_dsi_close};
    static const xiaotai_gpio_ops_t gpio_ops = {
        .open = m8_gpio_open, .read = m8_gpio_read, .write = m8_gpio_write, .close = m8_gpio_close,
    };
    static const xiaotai_pwm_ops_t pwm_ops = {m8_pwm_open, m8_pwm_set, m8_pwm_close};
    static const xiaotai_display_ops_t disp_ops = {
        .open = m8_disp_open, .submit = m8_disp_submit, .wait = m8_disp_wait, .cancel = m8_disp_cancel,
        .close = m8_disp_close,
    };
    static const xiaotai_chip_cap_t dsi_cap = {
        sizeof(dsi_cap), XIAOTAI_CHIP_DSI, 1, 0, 0, 0, 64, sizeof(dsi_ops), &dsi_ops,
    };
    static const xiaotai_chip_cap_t gpio_cap = {
        sizeof(gpio_cap), XIAOTAI_CHIP_GPIO, 1, 0, 0, 0, 64, sizeof(gpio_ops), &gpio_ops,
    };
    static const xiaotai_chip_cap_t pwm_cap = {
        sizeof(pwm_cap), XIAOTAI_CHIP_PWM, 1, 0, 0, 0, 40000, sizeof(pwm_ops), &pwm_ops,
    };
    static const xiaotai_chip_cap_t disp_cap = {
        sizeof(disp_cap), XIAOTAI_CHIP_DISPLAY, 1, 0, 0,
        XIAOTAI_DISPLAY_FULL | XIAOTAI_DISPLAY_REGION, 480U * 800U * 2U, sizeof(disp_ops), &disp_ops,
    };
    switch (id) {
    case XIAOTAI_CHIP_DSI: return &dsi_cap;
    case XIAOTAI_CHIP_GPIO: return &gpio_cap;
    case XIAOTAI_CHIP_PWM: return &pwm_cap;
    case XIAOTAI_CHIP_DISPLAY: return &disp_cap;
    default: return NULL;
    }
}

static void verify_st7701_e2e(uint16_t deg)
{
    xiaotai_mem_host_clear();
    memset(g.mode8_fb, 0x5A, sizeof(g.mode8_fb));
    g.mode8_submit_count = 0U;
    g.mode8_pwm_live = 0;
    g.mode8_bl_gpio_live = 0;
    g.mode8_bl_pin_level = -1;
    g.mode8_last_ppm = UINT32_MAX;

    const xiaotai_display_st7701_config_t cfg = {
        .query = m8_query,
        .endpoint = 0U,
        .native_width = 480U,
        .native_height = 800U,
        .rotation = deg,
        .reset_pin = 27,
        .backlight_pin = 26,
        .backlight_hz = 5000U,
        .backlight_active_low = true,
    };
    const xiaotai_display_t *st7701 = NULL;
    assert(xiaotai_display_st7701_create(&cfg, &st7701) == XIAOTAI_OK && st7701 != NULL);
    g.mode8_display = st7701;

    uint32_t needs = 0U;
    xiaotai_live_display_t out = {0};
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    const bool swapped = (deg == 90U || deg == 270U);
    assert(out.width == (swapped ? 800U : 480U));
    assert(out.height == (swapped ? 480U : 800U));
    /* First-frame gate MUST be unlocked and active-low PWM lit to 100% (0 ppm)! */
    assert(g.mode8_submit_count > 0U);
    assert(g.mode8_pwm_live == 1 && g.mode8_bl_gpio_live == 0 && g.mode8_last_ppm == 0U);
    for (size_t i = 0U; i < 480U * 800U; ++i) assert(g.mode8_fb[i] == 0U);

    /* Present a rotated strip through display_st7701 and verify native pixels. */
    static uint16_t patch[64U * 12U];
    for (uint16_t sy = 0U; sy < 12U; ++sy) {
        for (uint16_t sx = 0U; sx < 64U; ++sx) {
            patch[(size_t)sy * 64U + sx] = rot_pattern((uint16_t)(16U + sx), (uint16_t)(24U + sy), 0x7E1DU);
        }
    }
    assert(out.present(16U, 24U, 64U, 12U, patch) == XIAOTAI_OK);
    for (uint16_t py = 0U; py < 800U; ++py) {
        for (uint16_t px = 0U; px < 480U; ++px) {
            uint16_t lx = 0U, ly = 0U;
            gt911_phys_to_logical(px, py, 480U, 800U, (uint8_t)(deg / 90U), &lx, &ly);
            const bool inside = lx >= 16U && lx < 80U && ly >= 24U && ly < 36U;
            assert(g.mode8_fb[(size_t)py * 480U + px] == (inside ? rot_pattern(lx, ly, 0x7E1DU) : 0U));
        }
    }

    assert(st7701->set_backlight(st7701->self, 0) == XIAOTAI_OK);
    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);
}

/* P1-5: ST7701 wait+cancel double timeout latches dma_locked; live_display_present()
 * MUST keep s_strip unmodified until the old DMA job drains, then resume cleanly. */
static void verify_st7701_timeout_strip_fence(void)
{
    xiaotai_mem_host_clear();
    memset(g.mode8_fb, 0x5A, sizeof(g.mode8_fb));
    g.mode8_submit_count = 0U;
    g.mode8_pwm_live = 0;
    g.mode8_bl_gpio_live = 0;
    g.mode8_bl_pin_level = -1;
    g.mode8_last_ppm = UINT32_MAX;
    g.mode8_wait_err = XIAOTAI_OK;
    g.mode8_cancel_err = XIAOTAI_OK;
    g.mode8_last_submit_ptr = NULL;
    g.mode8_last_submit_bytes = 0U;

    const xiaotai_display_st7701_config_t cfg = {
        .query = m8_query,
        .endpoint = 0U,
        .native_width = 480U,
        .native_height = 800U,
        .rotation = 90U,
        .reset_pin = 27,
        .backlight_pin = 26,
        .backlight_hz = 5000U,
        .backlight_active_low = true,
    };
    const xiaotai_display_t *st7701 = NULL;
    assert(xiaotai_display_st7701_create(&cfg, &st7701) == XIAOTAI_OK && st7701 != NULL);
    g.mode8_display = st7701;

    uint32_t needs = 0U;
    xiaotai_live_display_t out = {0};
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);

    static uint16_t patch_a[32U * 8U];
    static uint16_t patch_b[32U * 8U];
    for (size_t i = 0U; i < 32U * 8U; ++i) {
        patch_a[i] = 0x1357U;
        patch_b[i] = 0x2468U;
    }

    /* Double timeout: wait() and cancel() both fail -> ST7701 latches dma_locked. */
    g.mode8_wait_err = XIAOTAI_ERR_TIMEOUT;
    g.mode8_cancel_err = XIAOTAI_ERR_TIMEOUT;
    assert(out.present(0U, 0U, 32U, 8U, patch_a) == XIAOTAI_ERR_TIMEOUT);
    const uint8_t *const inflight_ptr = g.mode8_last_submit_ptr;
    const size_t inflight_bytes = g.mode8_last_submit_bytes;
    assert(inflight_ptr != NULL && inflight_bytes == sizeof(patch_a));
    uint8_t saved_strip[sizeof(patch_a)];
    memcpy(saved_strip, inflight_ptr, inflight_bytes);

    /* While old DMA job is still locked, next present() MUST return BUSY without
     * overwriting a single byte of the in-flight s_strip buffer! */
    const unsigned submits_before = g.mode8_submit_count;
    assert(out.present(0U, 0U, 32U, 8U, patch_b) == XIAOTAI_ERR_BUSY);
    assert(g.mode8_submit_count == submits_before);
    assert(memcmp(inflight_ptr, saved_strip, inflight_bytes) == 0);

    /* Once the late DMA completion arrives, next present() drains cleanly and writes patch_b. */
    g.mode8_wait_err = XIAOTAI_OK;
    g.mode8_cancel_err = XIAOTAI_OK;
    assert(out.present(0U, 0U, 32U, 8U, patch_b) == XIAOTAI_OK);
    assert(g.mode8_submit_count == submits_before + 2U); /* 1 probe re-present + 1 new patch_b */
    /* Verify rotated patch_b (0x2468) landed at logical (0,0) -> native (0, 799). */
    assert(g.mode8_fb[(size_t)799U * 480U + 0U] == 0x2468U);

    assert(st7701->set_backlight(st7701->self, 0) == XIAOTAI_OK);
    xiaotai_hal_live_test_stop();
    assert(xiaotai_mem_host_outstanding() == 0);
}

static void run_rotation_and_st7701_e2e(void)
{
    verify_rotation_mode(1U, 800U, 480U);
    verify_rotation_mode(2U, 800U, 480U);
    verify_rotation_mode(3U, 800U, 480U);
    verify_rotation_even_constraints();
    verify_st7701_e2e(90U);
    verify_st7701_e2e(180U);
    verify_st7701_e2e(270U);
    verify_st7701_timeout_strip_fence();
    puts("hal_live_display_rotation: ok");
}
#endif

int main(void)
{
    assert(!xiaotai_hal_live_video_presenter().present_video_rect && !xiaotai_hal_live_video_presenter().ctx);
#if LIVE_DISPLAY_MODE == 0
    run_headed_full();
#elif LIVE_DISPLAY_MODE == 1
    run_headed_no_swap();
#elif LIVE_DISPLAY_MODE == 2
    run_headless_key();
#elif LIVE_DISPLAY_MODE == 3
    run_headless_empty();
#elif LIVE_DISPLAY_MODE == 4
    run_rollback_and_retry();
#elif LIVE_DISPLAY_MODE == 5
    run_board_fail();
#elif LIVE_DISPLAY_MODE == 6
    run_standalone_touch();
#elif LIVE_DISPLAY_MODE == 7
    run_multi_key_no_touch();
#elif LIVE_DISPLAY_MODE == 8
    run_rotation_and_st7701_e2e();
#else
#error "Unknown LIVE_DISPLAY_MODE"
#endif
    assert(!xiaotai_hal_live_video_presenter().present_video_rect && !xiaotai_hal_live_video_presenter().ctx);
    return 0;
}
