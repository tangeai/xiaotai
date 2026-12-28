// SPDX-License-Identifier: MIT
/* Host regression suite for L1 call video display in
 * app/status_panel/src/live_screen.c:
 *   1. xiaotai_live_video_ui_install() contract: NULL/clear, partial arg
 *      rejection leaving prior source intact, value copy, active-framework
 *      INVALID_STATE rejection.
 *   2. 800x480 screen centered 640x480 RGB565 rendering with MCU-padded stride,
 *      black pillarbox bars, swap_bytes matching & mismatching conversion.
 *   3. Small / square screens (320x240, 360x360) aspect-preserving fit & center.
 *   4. All 4 clockwise rotations (0/90/180/270) driven exclusively by
 *      snap->call_video_rotation (single source of truth; frame.rotation_deg is
 *      never summed -> zero double rotation).
 *   5. Invalid frame rejection & mid-frame present() BUSY error still call
 *      release() exactly once (zero leaked loans).
 *   6. Hangup / IDLE / SENDONLY / incoming ringing overlay immediately resets
 *      video sequence and repaints normal UI without black screen or residue. */
#include "live_screen.h"

#include "xiaotai/framework.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_contract.h"

#undef NDEBUG
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Minimal standalone UI / framework stubs matching live_screen_test.c ---- */
static bool s_fw_active;
static xiaotai_ui_snapshot_t s_snap;

bool xiaotai_framework_active(void) { return s_fw_active; }
bool xiaotai_on_owner(void) { return true; }
xiaotai_err_t xiaotai_timer_start(uint32_t ms, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    (void)ms;
    (void)fn;
    (void)ctx;
    if (id) *id = 1U;
    return XIAOTAI_OK;
}
void xiaotai_timer_cancel(uint32_t id) { (void)id; }
int64_t xiaotai_time_us(void) { return 1000000LL; }
void *xiaotai_mem_calloc(xiaotai_mem_kind_t k, size_t n, size_t sz)
{
    (void)k;
    return calloc(n, sz);
}
void xiaotai_mem_free(void *p) { free(p); }
bool xiaotai_log_enabled(uint8_t level, const char *tag)
{
    (void)level;
    (void)tag;
    return false;
}

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = s_snap;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_contact(uint64_t g, uint16_t i, xiaotai_ui_contact_t *o)
{
    (void)g;
    (void)i;
    (void)o;
    return XIAOTAI_ERR_NOT_FOUND;
}
xiaotai_err_t xiaotai_ui_wechat_view(uint64_t r, xiaotai_ui_wechat_view_t *o)
{
    (void)r;
    if (o) memset(o, 0, sizeof(*o));
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_video_view(uint64_t r, xiaotai_ui_video_view_t *o)
{
    (void)r;
    if (o) {
        *o = (xiaotai_ui_video_view_t){
            .up_mask = 1U << 1,
            .down_mask = 1U << 2,
            .duplex_mask = 1U << 1,
            .up_video = 1U,
            .down_video = 2U,
        };
    }
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_ui_room_member(uint64_t r, uint16_t i, xiaotai_ui_room_member_t *o)
{
    (void)r;
    (void)i;
    (void)o;
    return XIAOTAI_ERR_NOT_FOUND;
}
xiaotai_err_t xiaotai_ui_room_password_local(uint64_t g, xiaotai_ui_room_password_t *o)
{
    (void)g;
    (void)o;
    return XIAOTAI_ERR_NOT_FOUND;
}
xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *r)
{
    (void)r;
    return XIAOTAI_OK;
}

/* ---- Offscreen framebuffer capturing present() strips ---- */
typedef struct {
    uint16_t width;
    uint16_t height;
    uint16_t strip_rows;
    uint16_t *fb;
    unsigned presents;
    int fail_at_strip;
    xiaotai_err_t fail_err;
} test_fb_t;

static xiaotai_err_t fb_present(const xiaotai_live_screen_area_t *area, const uint16_t *pixels, void *ctx)
{
    test_fb_t *f = (test_fb_t *)ctx;
    assert(area && pixels);
    assert(area->x == 0U && area->width == f->width);
    assert(area->height > 0U && area->height <= f->strip_rows);
    assert((uint32_t)area->y + area->height <= f->height);
    if (f->fail_at_strip >= 0 && (int)f->presents == f->fail_at_strip) {
        ++f->presents;
        return f->fail_err;
    }
    memcpy(f->fb + (size_t)area->y * f->width, pixels, (size_t)area->width * area->height * sizeof(uint16_t));
    ++f->presents;
    return XIAOTAI_OK;
}

/* ---- Fake borrowed video source ---- */
typedef struct {
    xiaotai_live_video_frame_t next;
    bool available;
    unsigned acquires;
    unsigned releases;
    int active_loans;
    uint32_t last_query_seq;
} mock_video_src_t;

static bool mock_acquire(void *ctx, uint32_t last_seq, xiaotai_live_video_frame_t *out)
{
    mock_video_src_t *m = (mock_video_src_t *)ctx;
    m->last_query_seq = last_seq;
    if (!m->available || !out || m->active_loans != 0) return false;
    if (last_seq != 0U && m->next.sequence == last_seq) return false;
    *out = m->next;
    ++m->acquires;
    ++m->active_loans;
    return true;
}

static void mock_release(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    mock_video_src_t *m = (mock_video_src_t *)ctx;
    assert(frame != NULL && frame->token == m->next.token);
    assert(m->active_loans == 1);
    --m->active_loans;
    ++m->releases;
}

static uint16_t bswap16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }

static xiaotai_ui_snapshot_t make_call_snap(uint8_t state, uint8_t dir, uint8_t rot)
{
    xiaotai_ui_snapshot_t snap = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof(snap),
        .online = 1U,
        .revision = 10U,
        .call = {
            .generation = 1U,
            .state = state,
            .video = (dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV || dir == XIAOTAI_UI_CALL_VIDEO_SENDONLY) ? 1U : 0U,
            .peer = "测试联系人",
        },
        .call_video_dir = dir,
        .call_video_rotation = rot,
    };
    return snap;
}

static void test_install_contract(void)
{
    xiaotai_live_ui_reset();
    s_fw_active = false;
    xiaotai_live_video_source_t out = {0};
    assert(!xiaotai_live_video_ui_installed(&out));

    /* Partial callbacks rejected, leaving state unchanged. */
    xiaotai_live_video_source_t bad1 = {.ctx = (void *)1, .acquire = mock_acquire, .release = NULL};
    xiaotai_live_video_source_t bad2 = {.ctx = (void *)1, .acquire = NULL, .release = mock_release};
    assert(xiaotai_live_video_ui_install(&bad1) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_video_ui_install(&bad2) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_live_video_ui_installed(NULL));

    /* Valid install copied by value. */
    mock_video_src_t mock = {0};
    xiaotai_live_video_source_t good = {.ctx = &mock, .acquire = mock_acquire, .release = mock_release};
    assert(xiaotai_live_video_ui_install(&good) == XIAOTAI_OK);
    memset(&good, 0, sizeof(good));
    assert(xiaotai_live_video_ui_installed(&out));
    assert(out.ctx == &mock && out.acquire == mock_acquire && out.release == mock_release);

    /* Partial arg leaves already-installed source intact. */
    assert(xiaotai_live_video_ui_install(&bad1) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_video_ui_installed(&out) && out.ctx == &mock);

    /* Reject while framework is active. */
    s_fw_active = true;
    assert(xiaotai_live_video_ui_install(NULL) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_live_video_ui_installed(NULL));
    s_fw_active = false;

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

static void test_800x480_centering_stride_swap_and_recovery(void)
{
    xiaotai_live_ui_reset();
    s_fw_active = false;

    const uint16_t sw = 800U, sh = 480U, rows = 24U;
    uint16_t *fb_mem = calloc((size_t)sw * sh, sizeof(uint16_t));
    uint16_t *strip = calloc((size_t)sw * rows, sizeof(uint16_t));
    assert(fb_mem && strip);
    test_fb_t fb = {.width = sw, .height = sh, .strip_rows = rows, .fb = fb_mem, .fail_at_strip = -1};

    xiaotai_live_screen_t screen;
    xiaotai_live_screen_config_t cfg = {
        .width = sw, .height = sh, .strip = strip, .strip_rows = rows,
        .swap_bytes = false, .present = fb_present, .ctx = &fb,
    };
    assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_OK);

    /* 640x480 frame with MCU-padded stride (656*2 = 1312 bytes > 640*2). */
    const uint16_t fw = 640U, fh = 480U;
    const uint32_t stride = 656U * 2U;
    uint8_t *pixels = calloc(fh, stride);
    assert(pixels);
    const uint16_t c_tl = 0xF800U; /* red */
    const uint16_t c_tr = 0x07E0U; /* green */
    const uint16_t c_bl = 0x001FU; /* blue */
    const uint16_t c_br = 0xFFE0U; /* yellow */
    for (uint16_t y = 0U; y < fh; ++y) {
        uint16_t *row = (uint16_t *)(pixels + (size_t)y * stride);
        for (uint16_t x = 0U; x < fw; ++x) {
            row[x] = (y < fh / 2U) ? (x < fw / 2U ? c_tl : c_tr) : (x < fw / 2U ? c_bl : c_br);
        }
        /* Fill padding columns with poison value that must NEVER appear on screen. */
        for (uint16_t x = fw; x < 656U; ++x) row[x] = 0xAAAAU;
    }

    mock_video_src_t mock = {
        .available = true,
        .next = {
            .pixels = pixels,
            .size = (size_t)fh * stride,
            .width = fw,
            .height = fh,
            .stride_bytes = stride,
            .rotation_deg = 0U,
            .swap_bytes = false,
            .sequence = 1U,
            .token = (void *)(uintptr_t)1U,
        },
    };
    xiaotai_live_video_source_t vsrc = {.ctx = &mock, .acquire = mock_acquire, .release = mock_release};
    assert(xiaotai_live_video_ui_install(&vsrc) == XIAOTAI_OK);

    /* SENDRECV talking call paints centered 640x480 at x=80..719, black pillarbox at x=0..79 and 720..799. */
    xiaotai_ui_snapshot_t snap = make_call_snap(XIAOTAI_UI_CALL_TALKING, XIAOTAI_UI_CALL_VIDEO_SENDRECV, 0U);
    bool painted = false;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK);
    assert(painted && screen.video_active && screen.video_last_seq == 1U);
    assert(mock.acquires == 1U && mock.releases == 1U && mock.active_loans == 0);
    /* Left/right pillarbox black */
    assert(fb_mem[0] == 0U && fb_mem[79] == 0U && fb_mem[720] == 0U && fb_mem[799] == 0U);
    /* Centered quadrants */
    assert(fb_mem[0U * sw + 80U] == c_tl);
    assert(fb_mem[0U * sw + 719U] == c_tr);
    assert(fb_mem[479U * sw + 80U] == c_bl);
    assert(fb_mem[479U * sw + 719U] == c_br);

    /* Next tick with same sequence -> deduplicated, no flicker, no extra present. */
    const unsigned prev_presents = fb.presents;
    painted = true;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK);
    assert(!painted && fb.presents == prev_presents && mock.active_loans == 0);

    /* Byte-swap mismatch (frame.swap_bytes=true, display.swap_bytes=false) swaps pixels accurately. */
    mock.next.swap_bytes = true;
    mock.next.sequence = 2U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK);
    assert(painted && mock.releases == mock.acquires && mock.active_loans == 0);
    assert(fb_mem[0U * sw + 80U] == bswap16(c_tl));
    assert(fb_mem[479U * sw + 719U] == bswap16(c_br));
    mock.next.swap_bytes = false;

    /* Mid-frame present() BUSY error still releases borrowed frame immediately! */
    fb.fail_at_strip = (int)(fb.presents + 3U);
    fb.fail_err = XIAOTAI_ERR_BUSY;
    mock.next.sequence = 3U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_ERR_BUSY);
    assert(!painted && mock.active_loans == 0 && mock.releases == mock.acquires);
    assert(screen.video_last_seq == 2U); /* did not advance on failed present */
    fb.fail_at_strip = -1;

    /* Invalid odd stride rejected cleanly and released immediately! */
    mock.next.stride_bytes = stride + 1U;
    mock.next.size = (size_t)fh * (stride + 1U);
    mock.next.sequence = 4U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK);
    assert(!painted && mock.active_loans == 0 && mock.releases == mock.acquires);
    mock.next.stride_bytes = stride;
    mock.next.size = (size_t)fh * stride;

    /* Hangup -> IDLE immediately exits video mode, resets sequence, and repaints normal UI (non-black bar!). */
    snap = make_call_snap(XIAOTAI_UI_CALL_IDLE, XIAOTAI_UI_CALL_VIDEO_NONE, 0U);
    painted = false;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK);
    assert(painted && !screen.video_active && screen.video_last_seq == 0U);
    /* Title bar at (0, 0) is normal UI cyan title_bg, NOT black pillarbox! */
    assert(fb_mem[0] != 0U);

    /* SENDONLY talking call must NOT enter video display. */
    snap = make_call_snap(XIAOTAI_UI_CALL_TALKING, XIAOTAI_UI_CALL_VIDEO_SENDONLY, 0U);
    mock.next.sequence = 5U;
    const unsigned acq_before = mock.acquires;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK);
    assert(!screen.video_active && mock.acquires == acq_before);

    /* RECVONLY talking call enters video display cleanly even with call.video == 0! */
    snap = make_call_snap(XIAOTAI_UI_CALL_TALKING, XIAOTAI_UI_CALL_VIDEO_RECVONLY, 0U);
    assert(snap.call.video == 0U);
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK);
    assert(painted && screen.video_active && screen.video_last_seq == 5U);
    assert(fb_mem[0] == 0U && fb_mem[0U * sw + 80U] == c_tl);

    /* Incoming ringing overlay immediately exits video mode to show call overlay. */
    snap.call.ringing = 1U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK);
    assert(painted && !screen.video_active && screen.video_last_seq == 0U && fb_mem[0] != 0U);

    free(pixels);
    free(strip);
    free(fb_mem);
}

static void test_rotations_single_source_and_small_square_screens(void)
{
    xiaotai_live_ui_reset();
    s_fw_active = false;

    /* 40x20 rectangular source with 4 distinct corner colors so every 90-degree step is unambiguous. */
    const uint16_t fw = 40U, fh = 20U;
    const uint32_t stride = fw * 2U;
    uint16_t pixels[40U * 20U];
    const uint16_t c_tl = 0xF800U; /* red */
    const uint16_t c_tr = 0x07E0U; /* green */
    const uint16_t c_bl = 0x001FU; /* blue */
    const uint16_t c_br = 0xFFE0U; /* yellow */
    for (uint16_t y = 0U; y < fh; ++y) {
        for (uint16_t x = 0U; x < fw; ++x) {
            pixels[(size_t)y * fw + x] =
                (y < fh / 2U) ? (x < fw / 2U ? c_tl : c_tr) : (x < fw / 2U ? c_bl : c_br);
        }
    }

    const uint16_t sw = 320U, sh = 240U, rows = 20U;
    uint16_t *fb_mem = calloc((size_t)sw * sh, sizeof(uint16_t));
    uint16_t *strip = calloc((size_t)sw * rows, sizeof(uint16_t));
    assert(fb_mem && strip);
    test_fb_t fb = {.width = sw, .height = sh, .strip_rows = rows, .fb = fb_mem, .fail_at_strip = -1};

    xiaotai_live_screen_t screen;
    xiaotai_live_screen_config_t cfg = {
        .width = sw, .height = sh, .strip = strip, .strip_rows = rows,
        .swap_bytes = false, .present = fb_present, .ctx = &fb,
    };
    assert(xiaotai_live_screen_init(&screen, &cfg) == XIAOTAI_OK);

    /* Deliberately set non-zero frame.rotation_deg = 90 to prove L1 NEVER double-rotates! */
    mock_video_src_t mock = {
        .available = true,
        .next = {
            .pixels = (const uint8_t *)pixels,
            .size = sizeof(pixels),
            .width = fw,
            .height = fh,
            .stride_bytes = stride,
            .rotation_deg = 90U, /* MUST NOT be summed with snap.call_video_rotation! */
            .swap_bytes = false,
            .sequence = 10U,
            .token = (void *)(uintptr_t)10U,
        },
    };
    xiaotai_live_video_source_t vsrc = {.ctx = &mock, .acquire = mock_acquire, .release = mock_release};
    assert(xiaotai_live_video_ui_install(&vsrc) == XIAOTAI_OK);

    /* rot = 0 (0 deg): centered 40x20 at (140, 110). */
    xiaotai_ui_snapshot_t snap = make_call_snap(XIAOTAI_UI_CALL_TALKING, XIAOTAI_UI_CALL_VIDEO_SENDRECV, 0U);
    bool painted = false;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK && painted);
    assert(fb_mem[110U * sw + 140U] == c_tl);
    assert(fb_mem[110U * sw + 179U] == c_tr);
    assert(fb_mem[129U * sw + 140U] == c_bl);
    assert(fb_mem[129U * sw + 179U] == c_br);

    /* rot = 1 (90 deg CW): rotated size 20x40 centered at (150, 100); TL->TR, TR->BR, BR->BL, BL->TL! */
    snap.call_video_rotation = 1U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK && painted);
    assert(fb_mem[100U * sw + 150U] == c_bl); /* new TL = old BL */
    assert(fb_mem[100U * sw + 169U] == c_tl); /* new TR = old TL */
    assert(fb_mem[139U * sw + 150U] == c_br); /* new BL = old BR */
    assert(fb_mem[139U * sw + 169U] == c_tr); /* new BR = old TR */

    /* rot = 2 (180 deg CW): centered 40x20 at (140, 110); TL<->BR, TR<->BL. */
    snap.call_video_rotation = 2U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK && painted);
    assert(fb_mem[110U * sw + 140U] == c_br);
    assert(fb_mem[110U * sw + 179U] == c_bl);
    assert(fb_mem[129U * sw + 140U] == c_tr);
    assert(fb_mem[129U * sw + 179U] == c_tl);

    /* rot = 3 (270 deg CW): rotated size 20x40 centered at (150, 100); TL->BL, TR->TL, BR->TR, BL->BR. */
    snap.call_video_rotation = 3U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK && painted);
    assert(fb_mem[100U * sw + 150U] == c_tr); /* new TL = old TR */
    assert(fb_mem[100U * sw + 169U] == c_br); /* new TR = old BR */
    assert(fb_mem[139U * sw + 150U] == c_tl); /* new BL = old TL */
    assert(fb_mem[139U * sw + 169U] == c_bl); /* new BR = old BL */

    /* Cycle 3 -> 0 returns cleanly to 0 deg (not 90 deg from frame.rotation_deg!). */
    snap.call_video_rotation = 0U;
    assert(xiaotai_live_screen_draw_snapshot(&screen, &snap, &painted) == XIAOTAI_OK && painted);
    assert(fb_mem[110U * sw + 140U] == c_tl);
    assert(mock.active_loans == 0 && mock.releases == mock.acquires);

    /* Square 360x360 screen receiving 640x480 frame -> aspect-fit 360x270 centered at y=45..314! */
    const uint16_t sq = 360U;
    uint16_t *sq_fb = calloc((size_t)sq * sq, sizeof(uint16_t));
    uint16_t *sq_strip = calloc((size_t)sq * 20U, sizeof(uint16_t));
    uint16_t *big_px = calloc(640U * 480U, sizeof(uint16_t));
    assert(sq_fb && sq_strip && big_px);
    for (size_t i = 0U; i < 640U * 480U; ++i) big_px[i] = 0x1234U;
    test_fb_t fb_sq = {.width = sq, .height = sq, .strip_rows = 20U, .fb = sq_fb, .fail_at_strip = -1};
    xiaotai_live_screen_t sq_screen;
    xiaotai_live_screen_config_t sq_cfg = {
        .width = sq, .height = sq, .strip = sq_strip, .strip_rows = 20U,
        .swap_bytes = false, .present = fb_present, .ctx = &fb_sq,
    };
    assert(xiaotai_live_screen_init(&sq_screen, &sq_cfg) == XIAOTAI_OK);
    mock.next = (xiaotai_live_video_frame_t){
        .pixels = (const uint8_t *)big_px,
        .size = 640U * 480U * 2U,
        .width = 640U,
        .height = 480U,
        .stride_bytes = 640U * 2U,
        .rotation_deg = 0U,
        .swap_bytes = false,
        .sequence = 20U,
        .token = (void *)(uintptr_t)20U,
    };
    assert(xiaotai_live_screen_draw_snapshot(&sq_screen, &snap, &painted) == XIAOTAI_OK && painted);
    /* Top 45 rows black, rows 45..314 video (0x1234), bottom 45 rows black. */
    assert(sq_fb[0U * sq + 180U] == 0U && sq_fb[44U * sq + 180U] == 0U);
    assert(sq_fb[45U * sq + 0U] == 0x1234U && sq_fb[314U * sq + 359U] == 0x1234U);
    assert(sq_fb[315U * sq + 180U] == 0U && sq_fb[359U * sq + 180U] == 0U);
    assert(mock.active_loans == 0 && mock.releases == mock.acquires);

    free(big_px);
    free(sq_strip);
    free(sq_fb);
    free(strip);
    free(fb_mem);
}

int main(void)
{
    test_install_contract();
    test_800x480_centering_stride_swap_and_recovery();
    test_rotations_single_source_and_small_square_screens();
    xiaotai_live_ui_reset();
    puts("app_live_video_display: PASS");
    return 0;
}
