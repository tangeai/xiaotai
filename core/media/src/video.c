// SPDX-License-Identifier: MIT
#include "pipeline.h"
#include "xiaotai/media_live.h"
#include "xiaotai/mjpeg.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#if MEDIA_HAS_DEVICES
#include "xiaotai/hal_video_decoder.h"
#endif
#include <string.h>

enum { VIDEO_STAT_INTERVAL_US = 2000000U };

/* Check Annex B boundaries, not slice contents. Parameter sets must precede
 * the first IDR. Reject mixed pictures and falsely tagged recovery points. */
static bool annex_b(const xiaotai_media_frame_t *f)
{
    bool sps = false, pps = false, idr = false, delta = false;
    size_t zeros = 0;
    bool started = false;
    for (size_t i = 0; i < f->size; i++) {
        uint8_t b = f->data[i];
        if (!b) {
            ++zeros;
            continue;
        }
        if (b == 1 && zeros >= 2) {
            if (++i >= f->size || (f->data[i] & 0x80)) return false;
            unsigned type = f->data[i] & 31;
            if (!type || type >= 24) return false;
            started = true;
            if (type == 7) sps = true;
            if (type == 8) pps = true;
            if (type == 5) {
                if (!sps || !pps) return false;
                idr = true;
            }
            if (type == 1) delta = true;
        } else if (!started)
            return false;
        zeros = 0;
    }
    return f->key ? idr && !delta : delta && !idr;
}

static bool valid(xiaotai_video_mode_t mode, const xiaotai_media_frame_t *f)
{
    if (!f->data || !f->size) return false;
    if (mode == XIAOTAI_VIDEO_H264) return f->format == XIAOTAI_FRAME_H264 && annex_b(f);
    return f->format == XIAOTAI_FRAME_MJPEG && f->key && xiaotai_mjpeg_check(f->data, f->size) == XIAOTAI_MJPEG_OK;
}

xiaotai_frame_result_t media_video_submit_locked(media_session_t *s, const xiaotai_media_frame_t *f)
{
    if (!s->decoder && !s->lanes[XIAOTAI_FRAME_VIDEO].result) return XIAOTAI_FRAME_INACTIVE;
    if (s->submitting) return XIAOTAI_FRAME_AGAIN;
    s->submitting = true;
    media_unlock();
    bool ok = valid(s->decoder ? s->cfg.down_video : s->cfg.video, f);
    xiaotai_frame_result_t result = !ok ? XIAOTAI_FRAME_INVALID : s->decoder ? s->decoder->submit(f) : XIAOTAI_FRAME_OK;
    media_lock();
    s->submitting = false;
    media_wake(MEDIA_CONTROL);
    if (s->phase != RUNNING) return XIAOTAI_FRAME_INACTIVE;
    return result;
}

/* The selected camera is fixed until restart. Access is serialized by
 * worker startup and the controller joining it before retry or disposal. */
static bool camera_terminal;

static xiaotai_media_status_t select_video(const xiaotai_camera_t *c, xiaotai_video_mode_t video,
                                           xiaotai_camera_mode_t *mode, const media_encoder_ops_t **ops)
{
    if (!c || !c->open || !c->close || !c->borrow || !c->release || !c->set_power ||
        !c->desc.max_width || !c->desc.max_height)
        return XIAOTAI_MEDIA_UNSUPPORTED;
    *ops = NULL;
    if (video == XIAOTAI_VIDEO_H264 && (c->desc.formats & XIAOTAI_CAMERA_H264)) {
        *mode = (xiaotai_camera_mode_t){c->desc.max_width, c->desc.max_height, XIAOTAI_CAMERA_H264, c->desc.max_fps};
        return XIAOTAI_MEDIA_OK;
    }
    if (video == XIAOTAI_VIDEO_MJPEG && (c->desc.formats & XIAOTAI_CAMERA_JPEG)) {
        *mode = (xiaotai_camera_mode_t){c->desc.max_width, c->desc.max_height, XIAOTAI_CAMERA_JPEG, c->desc.max_fps};
        return XIAOTAI_MEDIA_OK;
    }
    *ops = media_encoder_for(video);
    if (!*ops) return XIAOTAI_MEDIA_UNSUPPORTED;
    uint32_t candidates = c->desc.formats & (*ops)->input_format;
    if (!candidates) {
        *ops = NULL;
        return XIAOTAI_MEDIA_UNSUPPORTED;
    }
    xiaotai_err_t last_err = XIAOTAI_ERR_NOT_SUPPORTED;
    while (candidates != 0U) {
        const uint32_t format = candidates & (~candidates + 1U);
        candidates &= ~format;
        const xiaotai_camera_mode_t candidate = {c->desc.max_width, c->desc.max_height, format, c->desc.max_fps};
        const xiaotai_err_t err = (*ops)->query(&candidate, &c->desc);
        if (err == XIAOTAI_OK) {
            *mode = candidate;
            return XIAOTAI_MEDIA_OK;
        }
        last_err = err;
    }
    *ops = NULL;
    return media_error(last_err);
}

#if MEDIA_HAS_DEVICES
enum {
    DEC_SYNC_UNINIT = 0U,
    DEC_SYNC_INITING = 1U,
    DEC_SYNC_READY = 2U,
    DEC_MAX_SLOTS = 2U,
};

typedef struct {
    xiaotai_hal_video_frame_t hal_frame;
    bool has_hal_loan;
    bool borrowed;
    bool consumed;
    uint32_t sequence;
    uintptr_t borrowed_token;
} hw_dec_slot_t;

typedef struct {
    int64_t window_start_us;
    uint32_t rx_frames;
    uint32_t dec_frames;
    uint32_t drop_again;
    uint32_t drop_overwritten;
    uint64_t dec_us_sum;
} hw_dec_stats_t;

/* Static internal-RAM state for the downlink MJPEG hardware decoder.
 * Each slot's hal_frame lives at a fixed address because
 * hal_video_decoder_release() verifies pointer identity against the active HAL
 * loan. Lock is a pure leaf lock and is never held across HAL calls or waits. */
typedef struct {
    atomic_uchar sync_state;
    xiaotai_mutex_t lock;
    xiaotai_signal_t released;
    xiaotai_hal_video_decoder_t *handle;
    hw_dec_slot_t slots[DEC_MAX_SLOTS];
    uint8_t slot_count;
    int8_t latest_slot;
    int8_t decoding_slot;
    bool active;
    bool decoding;
    uint32_t sequence;
    uintptr_t loan_token;
    hw_dec_stats_t stats;
} media_hw_decoder_t;

static media_hw_decoder_t s_hw_dec;

static bool hw_dec_any_borrowed_locked(void)
{
    for (uint8_t i = 0U; i < s_hw_dec.slot_count; ++i) {
        if (s_hw_dec.slots[i].borrowed) return true;
    }
    return false;
}

static bool hw_dec_maybe_snapshot_stats_locked(int64_t now_us, hw_dec_stats_t *out, int64_t *elapsed_out,
                                               uint8_t *slots_out)
{
    if (s_hw_dec.stats.window_start_us == 0) {
        s_hw_dec.stats.window_start_us = now_us;
        return false;
    }
    const int64_t elapsed_us = now_us - s_hw_dec.stats.window_start_us;
    if (elapsed_us < (int64_t)VIDEO_STAT_INTERVAL_US || s_hw_dec.stats.rx_frames == 0U) {
        return false;
    }
    *out = s_hw_dec.stats;
    *elapsed_out = elapsed_us;
    *slots_out = s_hw_dec.slot_count;
    s_hw_dec.stats = (hw_dec_stats_t){.window_start_us = now_us};
    return true;
}

static void hw_dec_log_stats(const hw_dec_stats_t *st, int64_t elapsed_us, uint8_t slots)
{
    if (elapsed_us <= 0) return;
    const uint64_t rx_fps10 = ((uint64_t)st->rx_frames * 10000000ULL) / (uint64_t)elapsed_us;
    const uint64_t dec_fps10 = ((uint64_t)st->dec_frames * 10000000ULL) / (uint64_t)elapsed_us;
    const uint32_t dec_avg_us = st->dec_frames ? (uint32_t)(st->dec_us_sum / st->dec_frames) : 0U;
    XIAOTAI_LOGI("media_video",
                 "downlink_dec: rx_fps=%lu.%lu dec_fps=%lu.%lu drop_again=%lu drop_overwritten=%lu "
                 "dec_avg_us=%lu slots=%u",
                 (unsigned long)(rx_fps10 / 10ULL), (unsigned long)(rx_fps10 % 10ULL),
                 (unsigned long)(dec_fps10 / 10ULL), (unsigned long)(dec_fps10 % 10ULL),
                 (unsigned long)st->drop_again, (unsigned long)st->drop_overwritten,
                 (unsigned long)dec_avg_us, (unsigned)slots);
}

/* Only the serialized decoder opener initializes these objects. Readers
 * already reject unpublished state. A concurrent opener must not spin on
 * an initializer which can be preempted by the caller itself. */
static xiaotai_media_status_t hw_dec_ensure_sync(void)
{
    unsigned char expected = DEC_SYNC_UNINIT;
    if (!atomic_compare_exchange_strong_explicit(&s_hw_dec.sync_state, &expected, DEC_SYNC_INITING,
                                                 memory_order_acq_rel, memory_order_acquire))
        return expected == DEC_SYNC_READY ? XIAOTAI_MEDIA_OK : XIAOTAI_MEDIA_BUSY;
    if (!xiaotai_mutex_init(&s_hw_dec.lock)) {
        if (!xiaotai_signal_init(&s_hw_dec.released)) {
            atomic_store_explicit(&s_hw_dec.sync_state, DEC_SYNC_READY, memory_order_release);
            return XIAOTAI_MEDIA_OK;
        }
        xiaotai_mutex_deinit(&s_hw_dec.lock);
    }
    atomic_store_explicit(&s_hw_dec.sync_state, DEC_SYNC_UNINIT, memory_order_release);
    return XIAOTAI_MEDIA_NO_MEMORY;
}

static bool hw_dec_frame_valid(const xiaotai_hal_video_frame_t *hf)
{
    if (!hf || !hf->data || hf->width == 0U || hf->height == 0U) return false;
    if (hf->pixel != XIAOTAI_PIXEL_RGB565) return false;
    if ((hf->stride_bytes & 1U) != 0U) return false;
    const uint64_t min_stride = (uint64_t)hf->width * 2ULL;
    if ((uint64_t)hf->stride_bytes < min_stride) return false;
    const uint64_t required = (uint64_t)hf->height * (uint64_t)hf->stride_bytes;
    return required > 0ULL && required <= (uint64_t)hf->size;
}

static bool hw_dec_query(xiaotai_video_mode_t up, xiaotai_video_mode_t down)
{
    if (down != XIAOTAI_VIDEO_MJPEG) return false;
    if ((unsigned)up > (unsigned)XIAOTAI_VIDEO_MJPEG) return false;
    xiaotai_hal_video_decoder_caps_t caps = {0};
    if (xiaotai_hal_video_decoder_query(XIAOTAI_CODEC_JPEG, &caps) != XIAOTAI_OK) return false;
    if ((caps.output_pixels & (1U << (unsigned)XIAOTAI_PIXEL_RGB565)) == 0U) return false;
    return caps.max_width > 0U && caps.max_height > 0U && caps.max_pixels > 0U;
}

static xiaotai_media_status_t hw_dec_open(xiaotai_video_mode_t down)
{
    if (down != XIAOTAI_VIDEO_MJPEG) return XIAOTAI_MEDIA_UNSUPPORTED;
    xiaotai_media_status_t sync = hw_dec_ensure_sync();
    if (sync) return sync;

    xiaotai_hal_video_decoder_caps_t caps = {0};
    xiaotai_err_t err = xiaotai_hal_video_decoder_query(XIAOTAI_CODEC_JPEG, &caps);
    if (err != XIAOTAI_OK) return media_error(err);
    if ((caps.output_pixels & (1U << (unsigned)XIAOTAI_PIXEL_RGB565)) == 0U ||
        caps.max_width == 0U || caps.max_height == 0U || caps.max_pixels == 0U) {
        return XIAOTAI_MEDIA_UNSUPPORTED;
    }

    const uint8_t want_slots = caps.max_output_buffers >= DEC_MAX_SLOTS ? DEC_MAX_SLOTS : 1U;
    const xiaotai_display_t *display = xiaotai_hal_display(0U);
    const bool display_swap = display != NULL && (display->desc.flags & XIAOTAI_DISPLAY_SWAP_BYTES) != 0U;
    const xiaotai_hal_video_decoder_config_t cfg = {
        .codec = XIAOTAI_CODEC_JPEG,
        .output_pixel = XIAOTAI_PIXEL_RGB565,
        .swap_bytes = display_swap && caps.supports_swap_bytes,
        .max_width = 0U,
        .max_height = 0U,
        .timeout_ms = 0U,
        .output_buffers = want_slots > 1U ? want_slots : 0U,
    };

    if (!xiaotai_mutex_lock(&s_hw_dec.lock, XIAOTAI_WAIT_FOREVER)) return XIAOTAI_MEDIA_BUSY;
    if (s_hw_dec.active || s_hw_dec.handle != NULL || hw_dec_any_borrowed_locked() || s_hw_dec.decoding) {
        xiaotai_mutex_unlock(&s_hw_dec.lock);
        return XIAOTAI_MEDIA_BUSY;
    }
    s_hw_dec.decoding = true;
    xiaotai_mutex_unlock(&s_hw_dec.lock);

    xiaotai_hal_video_decoder_t *handle = NULL;
    err = xiaotai_hal_video_decoder_open(&cfg, &handle);

    (void)xiaotai_mutex_lock(&s_hw_dec.lock, XIAOTAI_WAIT_FOREVER);
    s_hw_dec.decoding = false;
    if (err != XIAOTAI_OK || !handle) {
        xiaotai_mutex_unlock(&s_hw_dec.lock);
        if (handle) (void)xiaotai_hal_video_decoder_close(handle);
        return err != XIAOTAI_OK ? media_error(err) : XIAOTAI_MEDIA_IO;
    }
    s_hw_dec.handle = handle;
    memset(s_hw_dec.slots, 0, sizeof(s_hw_dec.slots));
    s_hw_dec.slot_count = want_slots;
    s_hw_dec.latest_slot = -1;
    s_hw_dec.decoding_slot = -1;
    s_hw_dec.stats = (hw_dec_stats_t){.window_start_us = xiaotai_time_us()};
    s_hw_dec.active = true;
    while (xiaotai_signal_take(&s_hw_dec.released, 0U)) {}
    xiaotai_mutex_unlock(&s_hw_dec.lock);
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_frame_result_t hw_dec_submit(const xiaotai_media_frame_t *f)
{
    if (!f || !f->data || f->size == 0U) return XIAOTAI_FRAME_INVALID;
    if (atomic_load_explicit(&s_hw_dec.sync_state, memory_order_acquire) != DEC_SYNC_READY) {
        return XIAOTAI_FRAME_INACTIVE;
    }

    hw_dec_stats_t log_snap = {0};
    int64_t log_elapsed = 0;
    uint8_t log_slots = 0U;
    bool should_log = false;

    (void)xiaotai_mutex_lock(&s_hw_dec.lock, XIAOTAI_WAIT_FOREVER);
    if (!s_hw_dec.active || !s_hw_dec.handle) {
        xiaotai_mutex_unlock(&s_hw_dec.lock);
        return XIAOTAI_FRAME_INACTIVE;
    }
    ++s_hw_dec.stats.rx_frames;
    if (s_hw_dec.decoding) {
        ++s_hw_dec.stats.drop_again;
        should_log = hw_dec_maybe_snapshot_stats_locked(xiaotai_time_us(), &log_snap, &log_elapsed, &log_slots);
        xiaotai_mutex_unlock(&s_hw_dec.lock);
        if (should_log) hw_dec_log_stats(&log_snap, log_elapsed, log_slots);
        return XIAOTAI_FRAME_AGAIN;
    }

    /* Ping-pong slot selection:
     * 1. Prefer a free unborrowed slot (no existing HAL loan to release).
     * 2. Otherwise prefer an unborrowed slot that is not latest_slot, so UI can
     *    keep acquiring the newest frame concurrently while this slot decodes.
     * 3. Fallback to any unborrowed slot (single-slot mode or other slot held). */
    int8_t write_slot = -1;
    for (uint8_t i = 0U; i < s_hw_dec.slot_count; ++i) {
        if (!s_hw_dec.slots[i].borrowed && !s_hw_dec.slots[i].has_hal_loan) {
            write_slot = (int8_t)i;
            break;
        }
    }
    if (write_slot < 0) {
        for (uint8_t i = 0U; i < s_hw_dec.slot_count; ++i) {
            if (!s_hw_dec.slots[i].borrowed && (int8_t)i != s_hw_dec.latest_slot) {
                write_slot = (int8_t)i;
                break;
            }
        }
    }
    if (write_slot < 0) {
        for (uint8_t i = 0U; i < s_hw_dec.slot_count; ++i) {
            if (!s_hw_dec.slots[i].borrowed) {
                write_slot = (int8_t)i;
                break;
            }
        }
    }
    if (write_slot < 0) {
        ++s_hw_dec.stats.drop_again;
        should_log = hw_dec_maybe_snapshot_stats_locked(xiaotai_time_us(), &log_snap, &log_elapsed, &log_slots);
        xiaotai_mutex_unlock(&s_hw_dec.lock);
        if (should_log) hw_dec_log_stats(&log_snap, log_elapsed, log_slots);
        return XIAOTAI_FRAME_AGAIN;
    }

    hw_dec_slot_t *ws = &s_hw_dec.slots[write_slot];
    const bool had_old = ws->has_hal_loan;
    if (had_old) {
        if (ws->sequence != 0U && !ws->consumed) {
            ++s_hw_dec.stats.drop_overwritten;
        }
        ws->has_hal_loan = false;
        ws->consumed = false;
        ws->sequence = 0U;
        if (s_hw_dec.latest_slot == write_slot) s_hw_dec.latest_slot = -1;
    }
    s_hw_dec.decoding = true;
    s_hw_dec.decoding_slot = write_slot;
    xiaotai_hal_video_decoder_t *handle = s_hw_dec.handle;
    xiaotai_mutex_unlock(&s_hw_dec.lock);

    if (had_old) {
        (void)xiaotai_hal_video_decoder_release(handle, &ws->hal_frame);
    }

    const int64_t dec_begin_us = xiaotai_time_us();
    const xiaotai_err_t err = xiaotai_hal_video_decoder_decode(handle, f->data, f->size, &ws->hal_frame);
    const int64_t dec_end_us = xiaotai_time_us();
    const uint32_t dec_us = (err == XIAOTAI_OK && ws->hal_frame.decode_us > 0U)
                                ? ws->hal_frame.decode_us
                                : (dec_end_us > dec_begin_us ? (uint32_t)(dec_end_us - dec_begin_us) : 0U);
    bool valid_frame = false;
    if (err == XIAOTAI_OK) {
        if (hw_dec_frame_valid(&ws->hal_frame)) {
            valid_frame = true;
        } else {
            /* Invalid shape/stride: immediately return the HAL loan so L1 never sees it. */
            (void)xiaotai_hal_video_decoder_release(handle, &ws->hal_frame);
        }
    }

    (void)xiaotai_mutex_lock(&s_hw_dec.lock, XIAOTAI_WAIT_FOREVER);
    if (valid_frame && s_hw_dec.active) {
        if (++s_hw_dec.sequence == 0U) s_hw_dec.sequence = 1U;
        ws->has_hal_loan = true;
        ws->consumed = false;
        ws->sequence = s_hw_dec.sequence;
        s_hw_dec.latest_slot = write_slot;
        s_hw_dec.decoding = false;
        s_hw_dec.decoding_slot = -1;
        ++s_hw_dec.stats.dec_frames;
        s_hw_dec.stats.dec_us_sum += dec_us;
        should_log = hw_dec_maybe_snapshot_stats_locked(dec_end_us, &log_snap, &log_elapsed, &log_slots);
        xiaotai_mutex_unlock(&s_hw_dec.lock);
        if (should_log) hw_dec_log_stats(&log_snap, log_elapsed, log_slots);
        return XIAOTAI_FRAME_OK;
    }
    const bool inactive = !s_hw_dec.active;
    ws->has_hal_loan = false;
    ws->consumed = false;
    ws->sequence = 0U;
    should_log = hw_dec_maybe_snapshot_stats_locked(dec_end_us, &log_snap, &log_elapsed, &log_slots);
    if (valid_frame) {
        /* Keep s_hw_dec.decoding = true while releasing the HAL loan unlocked so
         * hw_dec_close() cannot overtake and call hal_video_decoder_close() while
         * this loan is still active (which would return BUSY and leak handle/PSRAM). */
        xiaotai_mutex_unlock(&s_hw_dec.lock);
        (void)xiaotai_hal_video_decoder_release(handle, &ws->hal_frame);
        (void)xiaotai_mutex_lock(&s_hw_dec.lock, XIAOTAI_WAIT_FOREVER);
    }
    s_hw_dec.decoding = false;
    s_hw_dec.decoding_slot = -1;
    xiaotai_mutex_unlock(&s_hw_dec.lock);

    if (should_log) hw_dec_log_stats(&log_snap, log_elapsed, log_slots);
    if (inactive) {
        xiaotai_signal_give(&s_hw_dec.released);
        return XIAOTAI_FRAME_INACTIVE;
    }
    if (err == XIAOTAI_ERR_BUSY) return XIAOTAI_FRAME_AGAIN;
    if (err == XIAOTAI_ERR_INVALID_ARG) return XIAOTAI_FRAME_INVALID;
    return XIAOTAI_FRAME_FAILED;
}

static xiaotai_err_t hw_dec_close(void)
{
    if (atomic_load_explicit(&s_hw_dec.sync_state, memory_order_acquire) != DEC_SYNC_READY) {
        return XIAOTAI_OK;
    }

    (void)xiaotai_mutex_lock(&s_hw_dec.lock, XIAOTAI_WAIT_FOREVER);
    /* Block new acquire() and submit() immediately, then wait unlocked until any
     * borrowed UI frame or in-flight decode completes. */
    s_hw_dec.active = false;
    while (hw_dec_any_borrowed_locked() || s_hw_dec.decoding) {
        xiaotai_mutex_unlock(&s_hw_dec.lock);
        (void)xiaotai_signal_take(&s_hw_dec.released, 5U);
        (void)xiaotai_mutex_lock(&s_hw_dec.lock, XIAOTAI_WAIT_FOREVER);
    }
    xiaotai_hal_video_decoder_t *handle = s_hw_dec.handle;
    const uint8_t slots = s_hw_dec.slot_count;
    bool had_loan[DEC_MAX_SLOTS] = {0};
    for (uint8_t i = 0U; i < slots; ++i) {
        had_loan[i] = s_hw_dec.slots[i].has_hal_loan;
        s_hw_dec.slots[i].has_hal_loan = false;
        s_hw_dec.slots[i].borrowed = false;
        s_hw_dec.slots[i].consumed = false;
        s_hw_dec.slots[i].sequence = 0U;
        s_hw_dec.slots[i].borrowed_token = 0U;
    }
    s_hw_dec.handle = NULL;
    s_hw_dec.slot_count = 0U;
    s_hw_dec.latest_slot = -1;
    s_hw_dec.decoding_slot = -1;
    xiaotai_mutex_unlock(&s_hw_dec.lock);

    xiaotai_err_t err = XIAOTAI_OK;
    if (handle != NULL) {
        for (uint8_t i = 0U; i < slots; ++i) {
            if (had_loan[i]) {
                const xiaotai_err_t rerr = xiaotai_hal_video_decoder_release(handle, &s_hw_dec.slots[i].hal_frame);
                if (rerr != XIAOTAI_OK && err == XIAOTAI_OK) err = rerr;
            }
        }
        const xiaotai_err_t cerr = xiaotai_hal_video_decoder_close(handle);
        if (cerr != XIAOTAI_OK && err == XIAOTAI_OK) err = cerr;
    }
    return err;
}

static bool hw_dec_acquire(void *ctx, uint32_t last_sequence, xiaotai_live_video_frame_t *out)
{
    (void)ctx;
    if (!out) return false;
    if (atomic_load_explicit(&s_hw_dec.sync_state, memory_order_acquire) != DEC_SYNC_READY) return false;
    if (!xiaotai_mutex_lock(&s_hw_dec.lock, 0U)) return false;

    const int8_t r = s_hw_dec.latest_slot;
    if (!s_hw_dec.active || hw_dec_any_borrowed_locked() || r < 0 || r >= (int8_t)s_hw_dec.slot_count ||
        r == s_hw_dec.decoding_slot) {
        xiaotai_mutex_unlock(&s_hw_dec.lock);
        return false;
    }
    hw_dec_slot_t *rs = &s_hw_dec.slots[r];
    if (!rs->has_hal_loan || rs->sequence == 0U || rs->sequence == last_sequence) {
        xiaotai_mutex_unlock(&s_hw_dec.lock);
        return false;
    }

    if (++s_hw_dec.loan_token == 0U) s_hw_dec.loan_token = 1U;
    rs->borrowed = true;
    rs->consumed = true;
    rs->borrowed_token = s_hw_dec.loan_token;
    /* Single source of truth for display rotation: L4b decodes unrotated
     * (rotation_deg = 0) and L1 applies snap->call_video_rotation exclusively. */
    *out = (xiaotai_live_video_frame_t){
        .pixels = rs->hal_frame.data,
        .size = rs->hal_frame.size,
        .width = rs->hal_frame.width,
        .height = rs->hal_frame.height,
        .stride_bytes = rs->hal_frame.stride_bytes,
        .rotation_deg = 0U,
        .swap_bytes = rs->hal_frame.swap_bytes,
        .sequence = rs->sequence,
        .token = (void *)rs->borrowed_token,
    };
    xiaotai_mutex_unlock(&s_hw_dec.lock);
    return true;
}

static void hw_dec_release(void *ctx, const xiaotai_live_video_frame_t *frame)
{
    (void)ctx;
    if (!frame || !frame->token) return;
    if (atomic_load_explicit(&s_hw_dec.sync_state, memory_order_acquire) != DEC_SYNC_READY) return;

    bool notify = false;
    (void)xiaotai_mutex_lock(&s_hw_dec.lock, XIAOTAI_WAIT_FOREVER);
    for (uint8_t i = 0U; i < s_hw_dec.slot_count; ++i) {
        hw_dec_slot_t *s = &s_hw_dec.slots[i];
        if (s->borrowed && frame->token == (void *)s->borrowed_token && frame->sequence == s->sequence) {
            s->borrowed = false;
            s->borrowed_token = 0U;
            notify = !s_hw_dec.active;
            break;
        }
    }
    xiaotai_mutex_unlock(&s_hw_dec.lock);

    if (notify) xiaotai_signal_give(&s_hw_dec.released);
}

#ifdef XIAOTAI_MEDIA_VIDEO_TEST
void media_hw_decoder_test_set_sequence(uint32_t seq);
void media_hw_decoder_test_set_sequence(uint32_t seq)
{
    if (hw_dec_ensure_sync()) return;
    (void)xiaotai_mutex_lock(&s_hw_dec.lock, XIAOTAI_WAIT_FOREVER);
    s_hw_dec.sequence = seq;
    xiaotai_mutex_unlock(&s_hw_dec.lock);
}

void media_hw_decoder_test_get_stats(uint32_t *rx_frames, uint32_t *dec_frames,
                                     uint32_t *drop_again, uint32_t *drop_overwritten);
void media_hw_decoder_test_get_stats(uint32_t *rx_frames, uint32_t *dec_frames,
                                     uint32_t *drop_again, uint32_t *drop_overwritten)
{
    if (hw_dec_ensure_sync()) return;
    (void)xiaotai_mutex_lock(&s_hw_dec.lock, XIAOTAI_WAIT_FOREVER);
    if (rx_frames) *rx_frames = s_hw_dec.stats.rx_frames;
    if (dec_frames) *dec_frames = s_hw_dec.stats.dec_frames;
    if (drop_again) *drop_again = s_hw_dec.stats.drop_again;
    if (drop_overwritten) *drop_overwritten = s_hw_dec.stats.drop_overwritten;
    xiaotai_mutex_unlock(&s_hw_dec.lock);
}
#endif
#endif

xiaotai_err_t xiaotai_media_live_video_source_get(xiaotai_live_video_source_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
#if MEDIA_HAS_DEVICES
    *out = (xiaotai_live_video_source_t){
        .ctx = NULL,
        .acquire = hw_dec_acquire,
        .release = hw_dec_release,
    };
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

__attribute__((weak)) const media_decoder_ops_t *media_decoder(void)
{
#if MEDIA_HAS_DEVICES
    static const media_decoder_ops_t ops = {
        .query = hw_dec_query,
        .open = hw_dec_open,
        .submit = hw_dec_submit,
        .close = hw_dec_close,
    };
    return &ops;
#else
    return NULL;
#endif
}

xiaotai_media_status_t xiaotai_media_get_video_capabilities(xiaotai_media_video_capabilities_t *out)
{
    if (!out) return XIAOTAI_MEDIA_INVALID;
    *out = (xiaotai_media_video_capabilities_t){0};
    const xiaotai_display_t *display = MEDIA_HAS_DEVICES ? xiaotai_hal_display(0) : NULL;
    if (display && display->desc.width && display->desc.height) {
        out->screen_width = display->desc.width;
        out->screen_height = display->desc.height;
    }
    const xiaotai_camera_t *camera = MEDIA_HAS_DEVICES ? xiaotai_hal_camera(0) : NULL;
    const media_decoder_ops_t *d = media_decoder();
    for (unsigned mode = 1; mode <= XIAOTAI_VIDEO_MJPEG; ++mode) {
        xiaotai_camera_mode_t selection;
        const media_encoder_ops_t *ops;
        if (!select_video(camera, mode, &selection, &ops)) {
            out->up_mask |= 1u << mode;
            if (out->up_width == 0U) {
                out->up_width = selection.width;
                out->up_height = selection.height;
                /* HAL describes the sensor mounting in clockwise quarter turns. */
                out->up_rotation_deg = camera->desc.rotation < 4 ? camera->desc.rotation * 90 : 0;
            }
        }
        if (d && d->query && d->open && d->submit && d->close && d->query(0, mode)) out->down_mask |= 1u << mode;
    }
    for (unsigned up = 1; up <= 2; ++up)
        for (unsigned down = 1; down <= 2; ++down)
            if ((out->up_mask & (1u << up)) && (out->down_mask & (1u << down)) && d->query(up, down))
                out->duplex_mask |= 1u << (2 * (up - 1) + down - 1);
    return XIAOTAI_MEDIA_OK;
}

xiaotai_video_mode_t xiaotai_media_get_preferred_video_mode(void)
{
    const xiaotai_camera_t *c = MEDIA_HAS_DEVICES ? xiaotai_hal_camera(0) : NULL;
    xiaotai_camera_mode_t mode;
    const media_encoder_ops_t *ops;
    if (!select_video(c, XIAOTAI_VIDEO_H264, &mode, &ops)) return XIAOTAI_VIDEO_H264;
    if (!select_video(c, XIAOTAI_VIDEO_MJPEG, &mode, &ops)) return XIAOTAI_VIDEO_MJPEG;
    return XIAOTAI_VIDEO_OFF;
}

enum {
    MEDIA_NATIVE_H264_VOIP_WIDTH = 320U,
    MEDIA_NATIVE_H264_VOIP_HEIGHT = 240U,
    MEDIA_NATIVE_H264_VOIP_MAX_FPS = 15U,
};

xiaotai_media_status_t media_video_prepare(media_session_t *s)
{
    if (camera_terminal) {
        XIAOTAI_LOGE("media", "video prepare rejected: camera_terminal=1");
        return XIAOTAI_MEDIA_IO;
    }
    const xiaotai_camera_t *c = s->camera = MEDIA_HAS_DEVICES ? xiaotai_hal_camera(0) : NULL;
    xiaotai_media_status_t status = select_video(c, s->cfg.video, &s->mode, &s->ops);
    if (status) return status;
    if (!s->ops && s->cfg.video == XIAOTAI_VIDEO_H264 && s->profile == XIAOTAI_H264_VOIP) {
        const xiaotai_camera_desc_t *desc = &c->desc;
        if (desc->min_width <= MEDIA_NATIVE_H264_VOIP_WIDTH &&
            desc->max_width >= MEDIA_NATIVE_H264_VOIP_WIDTH &&
            desc->min_height <= MEDIA_NATIVE_H264_VOIP_HEIGHT &&
            desc->max_height >= MEDIA_NATIVE_H264_VOIP_HEIGHT) {
            s->mode.width = MEDIA_NATIVE_H264_VOIP_WIDTH;
            s->mode.height = MEDIA_NATIVE_H264_VOIP_HEIGHT;
            s->mode.fps = (desc->max_fps == 0U || desc->max_fps > MEDIA_NATIVE_H264_VOIP_MAX_FPS)
                              ? (uint8_t)MEDIA_NATIVE_H264_VOIP_MAX_FPS
                              : desc->max_fps;
        }
    }
    if (s->ops) {
        media_encoder_t *encoder = NULL;
        xiaotai_camera_mode_t target = s->mode;
        /* A send-only call, including decoder fallback, still uses the call layout. */
        if (s->policy == XIAOTAI_PLAYBACK_DEFAULT && s->cfg.video == XIAOTAI_VIDEO_H264 &&
            s->cfg.down_video == XIAOTAI_VIDEO_OFF && media_live_sensor(&s->mode, s->profile))
            target.height = MEDIA_H264_CROP_HEIGHT;
        xiaotai_err_t err = s->ops->open(&target, &c->desc, s->profile, &encoder);
        if (err) return media_error(err);
        if (!encoder) return XIAOTAI_MEDIA_IO;
        s->encoder = encoder;
    }
    return XIAOTAI_MEDIA_OK;
}

static uint32_t elapsed(int64_t start)
{
    int64_t us = xiaotai_time_us() - start;
    return us > UINT32_MAX ? UINT32_MAX : us > 0 ? (uint32_t)us : 0;
}

#define MEDIA_H264_MIN_INTERVAL_US 50000LL
#define MEDIA_H264_VOIP_MIN_INTERVAL_US 62000LL

/* Carry early time forward, but never bank a late frame as burst credit. */
typedef struct {
    int64_t last, early, period, tolerance;
    bool active;
} h264_pacer_t;

static h264_pacer_t h264_pacer(const media_session_t *s)
{
    const unsigned fps = s->mode.fps;
    if (s->profile != XIAOTAI_H264_VOIP) {
        const int64_t period = MEDIA_H264_MIN_INTERVAL_US;
        if (s->profile != XIAOTAI_H264_LIVE || fps < 40) return (h264_pacer_t){.period = period};
        /* At 45 Hz three two-tick gaps need 16.67 ms of advance before
         * a three-tick gap repays it. Bound jitter to one tick and 3/8 period. */
        const int64_t tick = 1000000 / fps;
        const int64_t limit = period * 3 / 8;
        return (h264_pacer_t){.period = period, .tolerance = tick < limit ? tick : limit};
    }
    if (fps < 3 * MEDIA_NATIVE_H264_VOIP_MAX_FPS)
        return (h264_pacer_t){.period = MEDIA_H264_VOIP_MIN_INTERVAL_US};
    const int64_t period = 1000000 / MEDIA_NATIVE_H264_VOIP_MAX_FPS;
    const int64_t half_tick = 500000 / fps;
    return (h264_pacer_t){.period = period, .tolerance = half_tick < period / 8 ? half_tick : period / 8};
}

static bool h264_skip(const h264_pacer_t *p, int64_t stamp)
{
    return p->active && stamp >= p->last && (stamp != p->last || p->tolerance) &&
           stamp - p->last < p->period + p->early - p->tolerance;
}

static void h264_commit(h264_pacer_t *p, int64_t stamp)
{
    const int64_t gap = p->active && stamp > p->last ? stamp - p->last : p->period + p->early;
    p->early = gap < p->period + p->early ? p->period + p->early - gap : 0;
    p->last = stamp;
    p->active = true;
}

/* Throttle repeated keyframe requests while waiting for an asynchronous
 * camera IDR frame to take effect. */
#define MEDIA_H264_KEYFRAME_RETRY_US 500000ULL

static void request_camera_keyframe(const xiaotai_camera_t *c, bool *has_req_us, uint64_t *last_req_us)
{
    if (!c->request_keyframe) return;
    const uint64_t now_us = (uint64_t)xiaotai_time_us();
    if (!*has_req_us || (uint64_t)(now_us - *last_req_us) >= MEDIA_H264_KEYFRAME_RETRY_US) {
        (void)c->request_keyframe(c->self);
        *last_req_us = now_us;
        *has_req_us = true;
    }
}

typedef struct {
    uint64_t generation;
    unsigned retries;
    bool close_due;
    bool release_failed;
} capture_run_t;

static bool can_reopen_locked(const media_session_t *s, const capture_run_t *run)
{
    const media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_VIDEO];
    return s->phase == RUNNING && !s->video_off && s->generation == run->generation &&
           !lane->ready && !lane->busy && !lane->copying;
}

/* Only the camera worker recovers, after a failed borrow or the single
 * release of a drained loan. Device calls must not stall the audio lanes. */
static bool reopen_locked(media_session_t *s, capture_run_t *run, xiaotai_err_t err)
{
    const xiaotai_camera_t *c = s->camera;
    /* Bound the whole generation, including open-success/first-frame-failure loops. */
    while (run->retries < 3U && can_reopen_locked(s, run)) {
        const int64_t until = xiaotai_time_us() + (20000LL << run->retries);
        while (can_reopen_locked(s, run)) {
            int64_t left = until - xiaotai_time_us();
            if (left <= 0) break;
            media_wait_locked(MEDIA_CAMERA, (uint32_t)((left + 999) / 1000));
        }
        if (!can_reopen_locked(s, run)) return false;
        ++run->retries;
        media_unlock();
        err = c->close(c->self);
        media_lock();
        if (err) continue;
        if (!can_reopen_locked(s, run)) {
            run->close_due = false;
            return false;
        }
        /* Pair each open attempt with close, including a sensor mismatch. */
        media_unlock();
        err = c->open(c->self, &s->mode);
        media_lock();
        if (err == XIAOTAI_ERR_INVALID_STATE) {
            camera_terminal = true;
            media_unlock();
            XIAOTAI_LOGE("media", "camera marked terminal on reopen: retries=%u err=%d camera_terminal=1",
                         run->retries, (int)err);
            media_lock();
            break;
        }
        if (!err) return can_reopen_locked(s, run);
    }
    if (s->phase == RUNNING && !s->video_off) {
        media_unlock();
        XIAOTAI_LOGE("media", "camera uplink stopped: retries=%u err=%d", run->retries, (int)err);
        media_lock();
    }
    return false;
}

enum { MEDIA_VIDEO_STAGE_BYTES = 64 * 1024, MEDIA_VIDEO_SMALL_STAGE_BYTES = 16 * 1024 };

static size_t video_stage_bytes(const media_session_t *s)
{
    return s->profile == XIAOTAI_H264_LIVE ? MEDIA_VIDEO_STAGE_BYTES : MEDIA_VIDEO_SMALL_STAGE_BYTES;
}

/* The single camera worker owns the staging area for one stream, even
 * when the encoder stays open across camera OFF/ON. */
static struct {
    bool private_input, staging_attempted;
    uint32_t scale_us;
    uint8_t *staging;
} encode_stage;

static void begin_encode(void)
{
    encode_stage.private_input = false;
    encode_stage.scale_us = 0;
}

void media_video_scaled(uint32_t us)
{
    encode_stage.private_input = true;
    encode_stage.scale_us = us;
}

static void drain_video_locked(media_session_t *s)
{
    media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_VIDEO];
    while ((lane->ready && s->phase == RUNNING && !s->video_off) || lane->busy)
        media_wait_locked(MEDIA_CAMERA, XIAOTAI_WAIT_FOREVER);
    lane->ready = false;
}

typedef struct {
    int64_t start, last;
    uint32_t frames, skipped;
    uint64_t acquire, scale, encode, publish;
} uplink_stats_t;

static uplink_stats_t uplink_reset(int64_t now)
{
    return (uplink_stats_t){.start = now, .last = now};
}

/* Worker-local, called without the media lock, including on empty polls. */
static void uplink_tick(uplink_stats_t *stats, int64_t now)
{
    if (now < stats->last) *stats = uplink_reset(now);
    stats->last = now;
    const uint64_t span = (uint64_t)now - (uint64_t)stats->start;
    if (span < VIDEO_STAT_INTERVAL_US) return;
    const uint32_t frames = stats->frames;
    if (frames || stats->skipped) {
        const uint64_t fps10 = (uint64_t)frames * 10000000U / span;
        const uint32_t divisor = frames ? frames : 1;
        XIAOTAI_LOGI("media_video",
                     "uplink_enc: enc_fps=%lu.%lu pacing_skip=%lu acq_avg_us=%lu scale_avg_us=%lu "
                     "enc_avg_us=%lu pub_wait_avg_us=%lu frames=%lu",
                     (unsigned long)(fps10 / 10), (unsigned long)(fps10 % 10), (unsigned long)stats->skipped,
                     (unsigned long)(stats->acquire / divisor), (unsigned long)(stats->scale / divisor),
                     (unsigned long)(stats->encode / divisor), (unsigned long)(stats->publish / divisor),
                     (unsigned long)frames);
    }
    *stats = uplink_reset(now);
}

static void uplink_frame(uplink_stats_t *stats, uint32_t acquire, uint32_t duration, uint32_t publish)
{
    const uint32_t scale = encode_stage.scale_us < duration ? encode_stage.scale_us : duration;
    ++stats->frames;
    stats->acquire += acquire;
    stats->scale += scale;
    stats->encode += duration - scale;
    stats->publish += publish;
}

/* Only the camera worker owns the window. The polling task returns the
 * sink result through the pinned lane, never retaining the camera loan. */
typedef struct {
    int64_t start, last;
    uint64_t bytes, encode_us;
    size_t peak;
    uint32_t encoded, sent, drop_invalid, drop_encode, drop_queue, drop_send;
} mjpeg_window_t;

static void mjpeg_tick(mjpeg_window_t *w, int64_t now)
{
    if (now < w->last) *w = (mjpeg_window_t){.start = now};
    w->last = now;
    const uint64_t span = (uint64_t)now - (uint64_t)w->start;
    if (span < VIDEO_STAT_INTERVAL_US) return;
    if (w->encoded || w->sent || w->drop_invalid || w->drop_encode || w->drop_queue || w->drop_send) {
        const uint64_t enc = w->encoded * 10000000ULL / span;
        const uint64_t tx = w->sent * 10000000ULL / span;
        XIAOTAI_LOGI("media",
                     "uplink_mjpeg enc_fps=%lu.%lu tx_fps=%lu.%lu bitrate_kbps=%lu avg_bytes=%lu peak_bytes=%lu "
                     "encode_avg_us=%lu drop_invalid=%lu drop_encode=%lu drop_queue=%lu drop_send=%lu",
                     (unsigned long)(enc / 10), (unsigned long)(enc % 10),
                     (unsigned long)(tx / 10), (unsigned long)(tx % 10),
                     (unsigned long)(w->bytes * 8000ULL / span), (unsigned long)(w->sent ? w->bytes / w->sent : 0),
                     (unsigned long)w->peak, (unsigned long)(w->encoded ? w->encode_us / w->encoded : 0),
                     (unsigned long)w->drop_invalid, (unsigned long)w->drop_encode,
                     (unsigned long)w->drop_queue, (unsigned long)w->drop_send);
    }
    *w = (mjpeg_window_t){.start = now, .last = now};
}

/* A crop aliases the camera loan. Even on synchronous hardware, the HAL
 * contract keeps that input alive until packet release. A private scaled
 * input, in contrast, never pins the original frame. */
typedef struct {
    xiaotai_camera_frame_t *camera;
    bool packet, failed;
    xiaotai_err_t capture_error;
} video_loans_t;

static void retire_video(media_session_t *s, video_loans_t *loans, const xiaotai_media_frame_t *packet)
{
    if (loans->packet) {
        loans->failed = s->ops->release(s->encoder, packet) != XIAOTAI_OK;
        loans->packet = false;
    }
    if (loans->camera) {
        loans->capture_error = s->camera->release(s->camera->self, loans->camera);
        loans->camera = NULL;
    }
}

/* One external copy can overlap delivery with the next capture and encode.
 * The worker owns writes, and always drains a pinned reader before reuse,
 * reopen or exit. Oversize packets use the original synchronous loan. */
static void publish_video_locked(media_session_t *s, const xiaotai_media_frame_t *packet, mjpeg_window_t *w,
                                 video_loans_t *loans)
{
    if (encode_stage.staging) drain_video_locked(s);
    if (s->phase != RUNNING || s->video_off) {
        if (w) ++w->drop_queue;
        return;
    }
    media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_VIDEO];
    /* A failed prior sink may have requested recovery during this encode. */
    if (encode_stage.staging && s->key && !packet->key) {
        media_add(&s->diag.video_drops, 1);
        return;
    }
    const bool copy = encode_stage.staging && packet->size <= video_stage_bytes(s);
    xiaotai_media_frame_t delivery = *packet;
    if (copy) {
        media_unlock();
        memcpy(encode_stage.staging, packet->data, packet->size);
        delivery.data = encode_stage.staging;
        retire_video(s, loans, packet);
        media_lock();
        if (s->phase != RUNNING || s->video_off) return;
    }
    lane->frame = delivery;
    lane->ready = true;
    if (copy) return;
    while ((lane->ready && s->phase == RUNNING && !s->video_off) || lane->busy) {
        /* A stalled sink must not hide an entire window. Once reported,
         * an empty window can sleep until retirement or cancellation. */
        uint32_t wait = XIAOTAI_WAIT_FOREVER;
        if (w && w->encoded) {
            const int64_t now = xiaotai_time_us();
            const uint64_t span = (uint64_t)now - (uint64_t)w->start;
            if (span >= VIDEO_STAT_INTERVAL_US || now < w->last) {
                media_unlock();
                mjpeg_tick(w, now);
                media_lock();
                continue;
            }
            wait = (uint32_t)((VIDEO_STAT_INTERVAL_US - span + 999) / 1000);
        }
        media_wait_locked(MEDIA_CAMERA, wait);
    }
    if (w) {
        /* An unclaimed slot or full sink is backpressure. Other callback
         * failures are delivery errors. Frame sizes describe accepted bytes. */
        if (lane->ready || lane->delivery == XIAOTAI_FRAME_AGAIN) ++w->drop_queue;
        else if (lane->delivery != XIAOTAI_FRAME_OK) ++w->drop_send;
        else {
            ++w->sent;
            w->bytes += packet->size;
            if (packet->size > w->peak) w->peak = packet->size;
        }
    }
    lane->ready = false;
}

enum {
    MEDIA_MJPEG_DUPLEX_INTERVAL_US = 125000, /* 8 fps: duplex video or paired YUV420 downscale */
    MEDIA_MJPEG_VIEW_HZ = 12,
    MEDIA_MJPEG_FAST_PERIOD_US = 100000,    /* Live rates above 10 fps. */
    MEDIA_MJPEG_FAST_HEAVY_GAP_US = 24000,
    MEDIA_MJPEG_LATE_US = 8000,             /* Rebase after excessive wakeup or camera delay. */
#if defined(XIAOTAI_MJPEG_VIEW_FPS) && XIAOTAI_MJPEG_VIEW_FPS == 12
    MEDIA_MJPEG_LIVE_INTERVAL_US = 1000000 / MEDIA_MJPEG_VIEW_HZ,
#else
    MEDIA_MJPEG_LIVE_INTERVAL_US = MEDIA_MJPEG_DUPLEX_INTERVAL_US,
#endif
    MEDIA_MJPEG_MIN_GAP_US = 8000,           /* 8 ms breathing gap after paced encode for idle/audio */
};

static int64_t mjpeg_pace_us(const media_session_t *s)
{
    if (!s->ops || s->cfg.video != XIAOTAI_VIDEO_MJPEG) return 0;
    if (s->cfg.down_video != XIAOTAI_VIDEO_OFF || s->mode.format == XIAOTAI_CAMERA_YUV420_PAIRED)
        return MEDIA_MJPEG_DUPLEX_INTERVAL_US;
    if (!s->cfg.decode_audio) return 0;
    /* Calls keep continuous playout even when a missing decoder removes
     * down_video. Only live view uses default playout with talkback. */
    return s->policy == XIAOTAI_PLAYBACK_DEFAULT ? MEDIA_MJPEG_LIVE_INTERVAL_US : MEDIA_MJPEG_DUPLEX_INTERVAL_US;
}

static int64_t mjpeg_next_deadline_us(int64_t start_us, int64_t pace_us, int64_t previous, unsigned *fraction)
{
    if (!pace_us) return 0;
    const int64_t target = start_us + pace_us;
    const int64_t floor_us = xiaotai_time_us() + MEDIA_MJPEG_MIN_GAP_US;
    if (pace_us == MEDIA_MJPEG_DUPLEX_INTERVAL_US) return floor_us > target ? floor_us : target;

    /* Carry the 12 fps phase across millisecond wakeup rounding. A late
     * borrow or slow encode starts a new phase instead of repaying debt. */
    if (!previous || start_us - previous > MEDIA_MJPEG_LATE_US) {
        previous = start_us;
        *fraction = 0;
    }
    *fraction += 1000000 % MEDIA_MJPEG_VIEW_HZ;
    const int64_t next = previous + pace_us + *fraction / MEDIA_MJPEG_VIEW_HZ;
    *fraction %= MEDIA_MJPEG_VIEW_HZ;
    if (next >= floor_us) return next;
    *fraction = 0;
    return floor_us > target ? floor_us : target;
}

static int64_t mjpeg_heavy_deadline_us(const media_session_t *s, int64_t pace_us, int64_t next_us,
                                       unsigned *fraction)
{
    const bool fast_live = s->policy == XIAOTAI_PLAYBACK_DEFAULT && pace_us < MEDIA_MJPEG_FAST_PERIOD_US;
    const int64_t gap_us = fast_live ? MEDIA_MJPEG_FAST_HEAVY_GAP_US : pace_us / 2;
    const int64_t idle_until = xiaotai_time_us() + gap_us;
    if (fast_live && next_us >= idle_until) return next_us;
    *fraction = 0;
    return idle_until;
}

static uint32_t complete_packet(media_session_t *s, mjpeg_window_t *w, const xiaotai_media_frame_t *packet,
                                video_loans_t *loans, uint32_t duration, bool good, bool encode_failed)
{
    const bool loan = loans->packet;
    if (w) {
        if (good) {
            ++w->encoded;
            w->encode_us += duration;
        } else if (encode_failed) ++w->drop_encode;
        else ++w->drop_invalid;
    } else if (good && loan && !encode_stage.staging_attempted &&
               (encode_stage.private_input || media_live_sensor(&s->mode, s->profile))) {
        /* Try once per stream outside the lock. A failed allocation leaves
         * synchronous delivery in place until the next camera start. */
        encode_stage.staging_attempted = true;
        if (xiaotai_mem_has_external())
            encode_stage.staging = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, video_stage_bytes(s));
    }
    media_lock();
    if (loan) s->diag.encode_us = duration;
    if (!good) media_add(&s->diag.video_drops, 1);
    const bool timed = !w && loan && good;
    const int64_t start = timed ? xiaotai_time_us() : 0;
    if (good) publish_video_locked(s, packet, w, loans);
    media_unlock();
    return timed ? elapsed(start) : 0;
}

static bool flat_frame(const xiaotai_camera_frame_t *raw)
{
    const uint8_t *bytes = raw->data;
    for (size_t i = 1; bytes && i < raw->size; ++i)
        if (bytes[i] != bytes[0]) return false;
    return true;
}

/* Scan outside the lock. Consume key requests only at encode admission,
 * never on an empty poll or a throttled frame. */
static bool admit_camera_frame(media_session_t *s, const xiaotai_camera_frame_t *raw, uint32_t wait,
                               bool throttled, bool *force)
{
    const bool invalid = flat_frame(raw);
    media_lock();
    xiaotai_media_diagnostics_t *d = &s->diag;
    media_add(&d->raw_frames, 1);
    media_add(&d->raw_checked, 1);
    if (invalid) media_add(&d->raw_invalid, 1);
    d->raw_width = raw->width;
    d->raw_height = raw->height;
    d->raw_bytes = raw->size > UINT32_MAX ? UINT32_MAX : (uint32_t)raw->size;
    d->raw_wait_us = wait;
    const bool running = s->phase == RUNNING && !s->video_off;
    if (running && !throttled) {
        *force = s->key;
        s->key = false;
    }
    media_unlock();
    return running;
}

static void stream(media_session_t *s, capture_run_t *run)
{
    const xiaotai_camera_t *c = s->camera;
    const int64_t pace_us = mjpeg_pace_us(s);
    mjpeg_window_t window;
    mjpeg_window_t *w = s->cfg.video == XIAOTAI_VIDEO_MJPEG ? &window : NULL;
    if (w) *w = (mjpeg_window_t){.start = xiaotai_time_us()};
    bool previous_heavy = false;
    const bool h264_throttle = s->ops && s->cfg.video == XIAOTAI_VIDEO_H264;
    const bool native_h264 = !s->ops && s->cfg.video == XIAOTAI_VIDEO_H264;
    int64_t next_us = 0;
    unsigned fraction = 0;
    h264_pacer_t pacer = h264_pacer(s);
    uplink_stats_t stats = uplink_reset(h264_throttle ? xiaotai_time_us() : 0);
    bool wait_keyframe = false;
    bool has_key_req_us = false;
    uint64_t last_key_req_us = 0;
    xiaotai_err_t capture_error = XIAOTAI_OK;
    s->key = true;
    while (s->phase == RUNNING && !s->video_off) {
        if (capture_error) {
            drain_video_locked(s);
            if (!reopen_locked(s, run, capture_error)) break;
            if (w) *w = (mjpeg_window_t){.start = xiaotai_time_us()};
            capture_error = XIAOTAI_OK;
            next_us = 0;
            previous_heavy = false;
            pacer = h264_pacer(s);
            if (h264_throttle) stats = uplink_reset(xiaotai_time_us());
            has_key_req_us = false;
            s->key = true;
        }
        /* Stop and input changes wake the worker without a camera loan. */
        if (pace_us && next_us) {
            int64_t left = next_us - xiaotai_time_us();
            if (left > 0) {
                media_wait_locked(MEDIA_CAMERA, (uint32_t)((left + 999) / 1000));
                continue;
            }
        }
        bool req_key = false;
        if (native_h264 && s->key) {
            s->key = false;
            wait_keyframe = true;
            req_key = true;
        }
        media_unlock();
        if (req_key) request_camera_keyframe(c, &has_key_req_us, &last_key_req_us);
        xiaotai_camera_frame_t raw = {0};
        int64_t start = xiaotai_time_us();
        xiaotai_err_t err = c->borrow(c->self, &raw);
        uint32_t wait = elapsed(start);
        if (err) {
            if (h264_throttle) uplink_tick(&stats, xiaotai_time_us());
            if (w) mjpeg_tick(w, xiaotai_time_us());
            if (err == XIAOTAI_ERR_NOT_FOUND || err == XIAOTAI_ERR_TIMEOUT || err == XIAOTAI_ERR_BUSY) {
                media_lock();
                if (s->phase == RUNNING && !s->video_off)
                    media_wait_locked(MEDIA_CAMERA, err == XIAOTAI_ERR_NOT_FOUND ? 1 : 20);
                continue;
            } else {
                capture_error = err;
                media_fault(s);
            }
            media_lock();
            continue;
        }
        const int64_t stamp_us = raw.captured_us > 0 ? raw.captured_us : xiaotai_time_us();
        const bool throttled = h264_throttle && h264_skip(&pacer, stamp_us);
        bool force = false;
        const bool running = admit_camera_frame(s, &raw, wait, throttled, &force);
        if (!running || throttled) {
            capture_error = c->release(c->self, &raw);
            if (throttled) {
                ++stats.skipped;
                uplink_tick(&stats, xiaotai_time_us());
            }
            if (capture_error) media_fault(s);
            media_lock();
            if (!running || s->phase != RUNNING || s->video_off) {
                if (capture_error != XIAOTAI_OK) run->release_failed = true;
                break;
            }
            continue;
        }
        if (native_h264 && force) wait_keyframe = true;
        xiaotai_media_frame_t packet = {
            .data = raw.data,
            .size = raw.size,
            .format = native_h264 ? XIAOTAI_FRAME_H264 : XIAOTAI_FRAME_MJPEG,
            .key = native_h264 ? raw.key : true,
        };
        uint32_t duration = 0;
        bool loan = false;
        begin_encode();
        const bool bad_input = !raw.data || !raw.size || raw.format != s->mode.format;
        if (bad_input)
            err = XIAOTAI_ERR_INVALID_ARG;
        else if (s->ops) {
            start = xiaotai_time_us();
            err = s->ops->encode(s->encoder, &raw, force, &packet);
            duration = elapsed(start);
            loan = !err;
        } else {
            packet.timestamp_ms = (uint32_t)(stamp_us / 1000);
        }
        video_loans_t loans = {.camera = &raw, .packet = loan};
        if (h264_throttle && encode_stage.private_input) {
            loans.capture_error = c->release(c->self, &raw);
            loans.camera = NULL;
        }
        const bool frame_valid = !err && valid(s->cfg.video, &packet);
        const bool awaiting_key = native_h264 && frame_valid && wait_keyframe && !packet.key;
        const bool good = frame_valid && !awaiting_key && (!force || packet.key);
        if (native_h264 && good && packet.key) {
            wait_keyframe = false;
            has_key_req_us = false;
        }
        if (good && h264_throttle) h264_commit(&pacer, stamp_us);
        const uint32_t publish_us = complete_packet(s, w, &packet, &loans, duration, good, !bad_input && err);
        retire_video(s, &loans, &packet);
        const bool failed = loans.failed;
        capture_error = loans.capture_error;
        if (h264_throttle) {
            if (loan) uplink_frame(&stats, wait, duration, publish_us);
            uplink_tick(&stats, xiaotai_time_us());
        }
        if (w) mjpeg_tick(w, xiaotai_time_us());
        /* Measure the minimum idle gap after both loans have returned.
         * Keep the frame period anchored to the start of encoding. */
        if (pace_us) next_us = mjpeg_next_deadline_us(start, pace_us, next_us, &fraction);
        /* Two successful encodes costing at least half a period reserve
         * idle time after publication and release. Only fast live view
         * shortens that gap, without advancing the normal deadline. */
        if (pace_us && pace_us <= MEDIA_MJPEG_DUPLEX_INTERVAL_US) {
            const bool heavy = good && duration >= pace_us / 2;
            if (heavy && previous_heavy) {
                next_us = mjpeg_heavy_deadline_us(s, pace_us, next_us, &fraction);
            }
            previous_heavy = heavy;
        }
        if (capture_error) {
            media_fault(s);
        } else if (failed || (!good && !awaiting_key)) {
            if (failed || err != XIAOTAI_ERR_BUSY) media_fault(s);
            media_lock();
            if (s->phase == RUNNING && !s->video_off) media_wait_locked(MEDIA_CAMERA, 20);
            media_unlock();
        } else if (awaiting_key) {
            request_camera_keyframe(c, &has_key_req_us, &last_key_req_us);
        }
        media_lock();
        if (failed || (!good && !awaiting_key)) s->key = true;
        if ((capture_error || failed) && (s->phase != RUNNING || s->video_off)) run->release_failed = true;
    }
    drain_video_locked(s);
}

/* The camera loan never leaves this worker. A polling task only sees bytes
 * until its callback returns, including when stop has fenced new calls. */
void media_camera_task(void *arg)
{
    static bool prepared;
    media_session_t *s = arg;
    const xiaotai_camera_t *c = s->camera;
    xiaotai_err_t err = camera_terminal ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_OK;
    if (!prepared && c->prepare) {
        prepared = true;
        err = c->prepare(c->self);
    }
    if (!err) err = c->set_power(c->self, true);
    bool power = !err;
    if (power) {
        err = c->open(c->self, &s->mode);
        if (err == XIAOTAI_ERR_INVALID_STATE) {
            camera_terminal = true;
            XIAOTAI_LOGE("media", "camera marked terminal on open: err=%d %ux%u fmt=%u camera_terminal=1",
                         (int)err, (unsigned)s->mode.width, (unsigned)s->mode.height,
                         (unsigned)s->mode.format);
        } else if (err != XIAOTAI_OK) {
            XIAOTAI_LOGE("media", "camera open failed: err=%d %ux%u fmt=%u camera_terminal=%u",
                         (int)err, (unsigned)s->mode.width, (unsigned)s->mode.height,
                         (unsigned)s->mode.format, (unsigned)camera_terminal);
        }
    }
    media_lock();
    s->camera_worker = true;
    s->video_status = media_error(err);
    s->video_starting = false;
    media_wake(MEDIA_CONTROL);
    while (s->phase == STARTING) media_wait_locked(MEDIA_CAMERA, XIAOTAI_WAIT_FOREVER);
    capture_run_t run = {.generation = s->generation, .close_due = power};
    if (!err) stream(s, &run);
    media_unlock();
    /* stream() drained the last reader before releasing the media lock. */
    xiaotai_mem_free(encode_stage.staging);
    memset(&encode_stage, 0, sizeof encode_stage);
    bool teardown_err = run.release_failed;
    if (power) {
        if (run.close_due) {
            const xiaotai_err_t close_err = c->close(c->self);
            if (close_err) {
                XIAOTAI_LOGE("media", "camera close failed: err=%d", (int)close_err);
                teardown_err = true;
                media_fault(s);
            }
        }
        if (c->set_power(c->self, false)) {
            teardown_err = true;
            media_fault(s);
        }
    }
    media_lock();
    if (teardown_err) s->inputs_io = true;
    s->camera_worker = false;
    media_unlock();
    media_finished(s);
}
