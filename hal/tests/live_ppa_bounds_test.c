// SPDX-License-Identifier: MIT
/* Host regression test for hal/src/live_display.c with XIAOTAI_VIDEO_PPA=1:
 *   - P2-3: live_ppa_blit / live_ppa_fill validate src->size_bytes, src_rect bounds,
 *           dst->size_bytes, dst_rect bounds, and zero dimensions.
 *   - P0-1: live_ppa_blit passes flush_dst_before=true and clear_uncovered_dst=true.
 *   - P1-5: after s_display->present() times out, subsequent live_display_present()
 *           MUST NOT invoke xt_ppa_srm_rgb565() (or overwrite s_strip) until the
 *           probe on unmodified s_strip returns XIAOTAI_OK. */
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/hal_live.h"
#include "ppa_internal.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/log.h"
#include "xiaotai_os_host.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>

#include "../assembly/hal_display_strip.h"

static unsigned s_ppa_srm_calls;
static unsigned s_ppa_fill_calls;
static xt_ppa_srm_rgb565_t s_last_op;
static xiaotai_err_t s_present_err = XIAOTAI_OK;
static unsigned s_present_calls;
static _Alignas(128) uint8_t strip[4096];
static uint8_t *slot;
static const void *presented;
static bool busy, detach;
static size_t slot_capacity;
static int panel;

static xiaotai_err_t offer_strip(void *self, size_t bytes, hal_display_strip_t *out)
{
    assert(self == &panel);
    assert(bytes <= sizeof(strip));
    if (busy) return XIAOTAI_ERR_BUSY;
    slot = strip;
    slot_capacity = sizeof(strip);
    *out = (hal_display_strip_t){.data = &slot, .capacity = &slot_capacity};
    return XIAOTAI_OK;
}
static uint16_t s_present_first_px;

static unsigned warnings;
static bool lock_busy, slow_ppa, fallback;
static int64_t clock_us;
int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    if (!clock_us) return __real_xiaotai_time_us();
    if (fallback) clock_us += 3000;
    return clock_us;
}
bool __real_xiaotai_mutex_lock(xiaotai_mutex_t *, uint32_t);
bool __wrap_xiaotai_mutex_lock(xiaotai_mutex_t *lock, uint32_t ms)
{
    if (lock_busy) {
        assert(ms == 80);
        xiaotai_os_host_advance_us(80000);
        return false;
    }
    return __real_xiaotai_mutex_lock(lock, ms);
}

bool __wrap_xiaotai_log_enabled(uint8_t level, const char *tag)
{
    if (level == XIAOTAI_LOG_LEVEL_WARN && !strcmp(tag, "live_display")) ++warnings;
    return level == XIAOTAI_LOG_LEVEL_WARN;
}

static bool active;
static xiaotai_err_t warmup;
bool __wrap_xiaotai_framework_active(void) { return active; }
xiaotai_err_t xt_ppa_prewarm(void) { return warmup; }

xiaotai_err_t xt_ppa_srm_rgb565(const xt_ppa_srm_rgb565_t *op)
{
    assert(!busy);
    if (detach) {
        assert(op->dst_owner == &slot && *op->dst_owner == op->dst);
        *op->dst_owner = NULL;
        return XIAOTAI_ERR_TIMEOUT;
    }
    if (slow_ppa) clock_us += 75000;
    if (fallback) return XIAOTAI_ERR_TIMEOUT;
    ++s_ppa_srm_calls;
    s_last_op = *op;
    /* Mark dst with src[0] so we can detect if s_strip was modified. */
    if (op->dst && op->src && op->dst_capacity >= 2U) {
        memcpy(op->dst, op->src, 2U);
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xt_ppa_fill_rgb565(uint8_t *dst, uint32_t dst_capacity,
                                 uint16_t pic_w, uint16_t pic_h,
                                 uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                 uint16_t color_rgb565)
{
    (void)dst; (void)dst_capacity; (void)pic_w; (void)pic_h;
    (void)x; (void)y; (void)w; (void)h; (void)color_rgb565;
    ++s_ppa_fill_calls;
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_open(void *self, xiaotai_display_handles_t *handles)
{
    (void)self; (void)handles;
    return XIAOTAI_OK;
}

static xiaotai_err_t disp_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    (void)self; (void)area;
    presented = pixels;
    ++s_present_calls;
    s_present_first_px = ((const uint16_t *)pixels)[0];
    return s_present_err;
}

static const xiaotai_display_t s_disp = {
    .self = &panel,
    .desc = {
        .width = 64U,
        .height = 32U,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .rotation = 1U,
        .buffer_align = 4U,
    },
    .open = disp_open,
    .present = disp_present,
};

static const xiaotai_display_t *selected = &s_disp;

static xiaotai_err_t other_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    (void)self; (void)area; (void)pixels;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static void check_provider_identity(const xiaotai_display_t *view)
{
    hal_display_strip_t loan;
    xiaotai_display_t other = *view;
    other.present = other_present;
    assert(hal_display_strip_acquire(&other, 128, &loan) == XIAOTAI_ERR_NOT_SUPPORTED && !loan.data);
    hal_display_strip_provider_t rejected = {.display = &other, .acquire = offer_strip};
    other.present = NULL;
    hal_display_strip_register(&rejected);
    assert(hal_display_strip_acquire(&other, 128, &loan) == XIAOTAI_ERR_NOT_SUPPORTED && !loan.data);
    other = *view;
    other.self = NULL;
    hal_display_strip_register(&rejected);
    assert(hal_display_strip_acquire(&other, 128, &loan) == XIAOTAI_ERR_NOT_SUPPORTED && !loan.data);
    /* A duplicate registration cannot retire the original on rollback. */
    rejected.display = view;
    hal_display_strip_register(&rejected);
    hal_display_strip_unregister(&rejected);
    assert(!hal_display_strip_acquire(view, 128, &loan) && loan.data == &slot);
}

static const xiaotai_display_t *board_display(void *ctx, size_t idx)
{
    (void)ctx;
    return idx == 0U ? selected : NULL;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t ops = {.display = board_display};
    return &ops;
}

int main(void)
{
    xiaotai_display_t view = s_disp;
    selected = &view;
    uint32_t needs = 0U;
    xiaotai_live_display_t out = {0};
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(!xiaotai_hal_live_video_presenter().present_video_rect && !xiaotai_hal_live_video_presenter().ctx);

    xiaotai_hal_live_accel_t loan = {0}, empty = {0}, invalid = {.ctx = &needs};
    assert(xiaotai_hal_live_accel_borrow(&invalid) == XIAOTAI_ERR_INVALID_ARG);
    assert(invalid.ctx == &needs);
    assert(xiaotai_hal_live_accel_borrow(&loan) == XIAOTAI_OK);
    const xiaotai_ui_surface_accel_t accel = loan.ops;
    void *ctx = loan.ctx;
    assert(accel.blit && accel.fill);
    xiaotai_hal_live_accel_t copy = loan;
    assert(xiaotai_hal_live_accel_borrow(&loan) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_hal_live_accel_borrow(&invalid) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_hal_live_accel_borrow(&empty) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_hal_live_accel_release(&copy) == XIAOTAI_ERR_INVALID_STATE);
    active = true;
    assert(xiaotai_hal_live_accel_release(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_live_accel_release(&empty) == XIAOTAI_OK);
    assert(xiaotai_hal_live_accel_release(&loan) == XIAOTAI_ERR_INVALID_STATE);
    assert(copy.ops.fill == loan.ops.fill && copy.ops.blit == loan.ops.blit && copy.ctx == loan.ctx);
    active = false;

    static uint16_t src_buf[16U * 16U];
    static uint16_t dst_buf[32U * 32U];
    const xiaotai_ui_surface_buffer_t good_src = {
        .pixels = src_buf, .stride_bytes = 32U, .size_bytes = sizeof(src_buf),
        .width = 16U, .height = 16U, .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
    };
    const xiaotai_ui_surface_buffer_t good_dst = {
        .pixels = dst_buf, .stride_bytes = 64U, .size_bytes = sizeof(dst_buf),
        .width = 32U, .height = 32U, .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
    };
    const xiaotai_ui_surface_rect_t good_sr = {0U, 0U, 16U, 16U};
    const xiaotai_ui_surface_rect_t good_dr = {0U, 0U, 32U, 32U};

    assert(accel.fill(&needs, &good_dst, &good_dr, 0) == XIAOTAI_UI_SURFACE_ERR_INVALID_STATE);
    assert(accel.blit(&needs, &good_src, &good_sr, &good_dst, &good_dr, 0) ==
           XIAOTAI_UI_SURFACE_ERR_INVALID_STATE);
    /* P2-3: src->size_bytes too small. */
    xiaotai_ui_surface_buffer_t bad_src = good_src;
    bad_src.size_bytes = sizeof(src_buf) - 2U;
    assert(accel.blit(ctx, &bad_src, &good_sr, &good_dst, &good_dr, 0U) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);

    /* P2-3: src_rect out of src->width / src->height bounds. */
    xiaotai_ui_surface_rect_t bad_sr = {10U, 0U, 8U, 16U};
    assert(accel.blit(ctx, &good_src, &bad_sr, &good_dst, &good_dr, 0U) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    bad_sr = (xiaotai_ui_surface_rect_t){0U, 10U, 16U, 8U};
    assert(accel.blit(ctx, &good_src, &bad_sr, &good_dst, &good_dr, 0U) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);

    /* P2-3: dst->size_bytes too small / dst_rect out of bounds for blit and fill. */
    xiaotai_ui_surface_buffer_t bad_dst = good_dst;
    bad_dst.size_bytes = sizeof(dst_buf) - 2U;
    assert(accel.blit(ctx, &good_src, &good_sr, &bad_dst, &good_dr, 0U) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    assert(accel.fill(ctx, &bad_dst, &good_dr, 0U) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    const xiaotai_ui_surface_rect_t bad_dr = {20U, 0U, 16U, 32U};
    assert(accel.blit(ctx, &good_src, &good_sr, &good_dst, &bad_dr, 0U) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    assert(accel.fill(ctx, &good_dst, &bad_dr, 0U) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    assert(s_ppa_srm_calls == 0U && s_ppa_fill_calls == 0U);

    /* P0-1: Valid blit passes flush_dst_before=true & clear_uncovered_dst=true. */
    assert(accel.blit(ctx, &good_src, &good_sr, &good_dst, &good_dr, 1U) == XIAOTAI_UI_SURFACE_OK);
    assert(s_ppa_srm_calls == 1U);
    assert(s_last_op.flush_dst_before && s_last_op.clear_uncovered_dst && !s_last_op.require_exact_dst);
    assert(s_last_op.ccw_qturns == 3U);

    /* P1-5: Timeout during present() latches strip occupancy fence -> next present()
     * MUST NOT call xt_ppa_srm_rgb565() while panel still returns BUSY! */
    uint16_t strip_a[16U * 4U];
    uint16_t strip_b[16U * 4U];
    for (size_t i = 0U; i < 64U; ++i) {
        strip_a[i] = 0xAAAAU;
        strip_b[i] = 0xBBBBU;
    }
    s_ppa_srm_calls = 0U;
    unsigned before = warnings;
    lock_busy = true;
    assert(out.present(0, 0, 16, 4, strip_a) == XIAOTAI_ERR_BUSY);
    assert(s_ppa_srm_calls == 0 && warnings == before + 1);
    lock_busy = false;
    xiaotai_os_host_advance_us(2000000);
    FILE *capture = tmpfile();
    const int saved = dup(STDERR_FILENO);
    assert(capture && saved >= 0 && dup2(fileno(capture), STDERR_FILENO) >= 0);
    clock_us = 1000000;
    slow_ppa = true;
    assert(out.present(0, 0, 16, 4, strip_a) == XIAOTAI_OK);
    assert(warnings == before + 2);
    assert(out.present(0, 0, 16, 4, strip_a) == XIAOTAI_OK);
    assert(warnings == before + 2); /* repeated slow frames are rate limited */
    for (unsigned i = 3; i < 64; ++i)
        assert(out.present(0, 0, 16, 4, strip_a) == XIAOTAI_OK);
    assert(warnings == before + 2);
    fallback = true;
    assert(out.present(0, 0, 16, 4, strip_b) == XIAOTAI_OK && s_present_first_px == 0xbbbb);
    assert(warnings == before + 3);
    fallback = slow_ppa = false;
    clock_us = 0;
    fflush(stderr);
    assert(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    rewind(capture);
    char line[256];
    assert(fgets(line, sizeof(line), capture) && strstr(line, "ppa_ms=75 sw_ms=0 present_ms=0"));
    assert(fgets(line, sizeof(line), capture) && strstr(line, "ppa_ms=78 sw_ms=3 present_ms=3"));
    assert(!fgets(line, sizeof(line), capture));
    fclose(capture);
    s_ppa_srm_calls = 0;
    s_present_err = XIAOTAI_ERR_TIMEOUT;
    assert(out.present(0U, 0U, 16U, 4U, strip_a) == XIAOTAI_ERR_TIMEOUT);
    assert(s_ppa_srm_calls == 1U && s_last_op.require_exact_dst && s_present_first_px == 0xAAAAU);

    /* Panel still busy draining old DMA -> PPA SRM MUST NOT run and s_strip stays 0xAAAA! */
    s_present_err = XIAOTAI_ERR_BUSY;
    assert(out.present(0U, 0U, 16U, 4U, strip_b) == XIAOTAI_ERR_BUSY);
    assert(s_ppa_srm_calls == 1U && s_present_first_px == 0xAAAAU);

    /* Panel drains -> probe succeeds on unmodified 0xAAAA, then PPA SRM runs for 0xBBBB! */
    s_present_err = XIAOTAI_OK;
    assert(out.present(0U, 0U, 16U, 4U, strip_b) == XIAOTAI_OK);
    assert(s_ppa_srm_calls == 2U && s_present_first_px == 0xBBBBU);

    hal_display_strip_provider_t provider = {.display = &s_disp, .acquire = offer_strip};
    hal_display_strip_register(&provider);
    hal_display_strip_register(&provider);
    check_provider_identity(&view);
    s_present_err = XIAOTAI_ERR_TIMEOUT;
    assert(out.present(0, 0, 16, 4, strip_a) == XIAOTAI_ERR_TIMEOUT);
    assert(presented == strip && s_last_op.dst == strip && s_last_op.dst_owner == &slot);
    unsigned submitted = s_present_calls;
    busy = true;
    assert(out.present(0, 0, 16, 4, strip_b) == XIAOTAI_ERR_BUSY);
    assert(s_present_calls == submitted && strip[0] == 0xaa && s_ppa_srm_calls == 3);
    busy = false;
    s_present_err = XIAOTAI_OK;
    assert(!out.present(0, 0, 16, 4, strip_b) && s_present_calls == submitted + 1);
    detach = true;
    s_present_err = XIAOTAI_ERR_TIMEOUT;
    assert(out.present(0, 0, 16, 4, strip_a) == XIAOTAI_ERR_TIMEOUT);
    assert(!slot && !slot_capacity && presented != strip && strip[0] == 0xbb && s_present_first_px == 0xaaaa);
    hal_display_strip_unregister(&provider);
    hal_display_strip_t retired;
    assert(hal_display_strip_acquire(&view, 128, &retired) == XIAOTAI_ERR_NOT_SUPPORTED && !retired.data);
    detach = false;
    const void *fallback_strip = presented;
    s_present_err = XIAOTAI_ERR_BUSY;
    assert(out.present(0, 0, 16, 4, strip_b) == XIAOTAI_ERR_BUSY);
    assert(presented == fallback_strip && s_present_first_px == 0xaaaa && s_ppa_srm_calls == 4);
    s_present_err = XIAOTAI_OK;
    submitted = s_present_calls;
    assert(!out.present(0, 0, 16, 4, strip_b));
    assert(presented == fallback_strip && !s_last_op.dst_owner);
    assert(s_present_calls == submitted + 2 && s_present_first_px == 0xbbbb && s_ppa_srm_calls == 5);
    assert(xiaotai_hal_live_accel_release(&loan) == XIAOTAI_OK);
    assert(!loan.ops.fill && !loan.ops.blit && !loan.ctx);
    assert(xiaotai_hal_live_accel_release(&copy) == XIAOTAI_ERR_INVALID_STATE);
    active = true;
    assert(xiaotai_hal_live_accel_borrow(&invalid) == XIAOTAI_ERR_INVALID_STATE);
    active = false;
    assert(xiaotai_hal_live_accel_borrow(&empty) == XIAOTAI_OK);
    assert(xiaotai_hal_live_accel_release(&empty) == XIAOTAI_OK);
    xiaotai_hal_live_test_stop();
    assert(xiaotai_hal_live_accel_borrow(&invalid) == XIAOTAI_ERR_INVALID_STATE);
    warmup = XIAOTAI_FAIL;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
    assert(!xiaotai_hal_live_video_presenter().present_video_rect && !xiaotai_hal_live_video_presenter().ctx);
    assert(xiaotai_hal_live_accel_borrow(&loan) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!loan.ops.fill && !loan.ops.blit && !loan.ctx);
    assert(out.present(0, 0, 16, 4, strip_a) == XIAOTAI_OK);
    assert(s_ppa_srm_calls == 5U && s_present_first_px == 0xAAAAU);
    xiaotai_hal_live_test_stop();
    /* A successful warmup alone cannot authorize a loan. */
    warmup = XIAOTAI_OK;
    selected = &(xiaotai_display_t){0};
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_hal_live_accel_borrow(&loan) == XIAOTAI_ERR_INVALID_STATE);
    selected = NULL;
    assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK && !out.present);
    assert(!xiaotai_hal_live_video_presenter().present_video_rect && !xiaotai_hal_live_video_presenter().ctx);
    assert(xiaotai_hal_live_accel_borrow(&loan) == XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_hal_live_test_stop();
    puts("hal_live_ppa_bounds: ok");
    return 0;
}
