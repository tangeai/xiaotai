// SPDX-License-Identifier: MIT
#include "beken_sdk_ops_internal.h"

#include "xiaotai/port/camera.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"

#ifdef XIAOTAI_BEKEN_HAL_TEST
static int64_t (*s_test_time_us_fn)(void);

void xiaotai_beken_sdk_ops_test_set_time_fn(int64_t (*fn)(void))
{
    s_test_time_us_fn = fn;
}

static int64_t beken_now_us(void)
{
    return s_test_time_us_fn ? s_test_time_us_fn() : xiaotai_time_us();
}
#else
static int64_t beken_now_us(void)
{
    return xiaotai_time_us();
}
#endif

/* ----------------------------------------------------------- DVP camera */

#if defined(XIAOTAI_SDK_CAMERA_MCLK_PIN)

#define BK_CAMERA_MAX_DRAIN 8U

static struct {
    const xiaotai_stream_ops_t *cam;
    xiaotai_stream_t *stream;
    uint8_t *frame_buf;
    size_t frame_cap;
    bool borrowed;
    bool close_failed;
    const uint8_t *loan_data;
    size_t loan_size;
    uint16_t loan_width;
    uint16_t loan_height;
    uint16_t loan_rows;
    int64_t loan_captured_us;
    uint32_t loan_sequence;
    uint32_t format;
    uint32_t sequence;
    bool ts32_inited;
    uint32_t ts32_last;
    uint64_t ts32_high;
    bool ts_has_last;
    int64_t ts_last_out;
} s_camera;

static bool h264_annexb_is_keyframe(const uint8_t *data, size_t size)
{
    if (!data || size < 4U) return false;
    for (size_t i = 0U; i + 3U < size; ++i) {
        if (data[i] == 0x00U && data[i + 1U] == 0x00U) {
            size_t nal_idx = 0U;
            if (data[i + 2U] == 0x01U) {
                nal_idx = i + 3U;
            } else if (data[i + 2U] == 0x00U && i + 4U < size && data[i + 3U] == 0x01U) {
                nal_idx = i + 4U;
            }
            if (nal_idx > 0U && nal_idx < size) {
                const uint8_t nal_type = (uint8_t)(data[nal_idx] & 0x1FU);
                /* Strictly identify IDR slice (NAL type 5); SPS (type 7) alone is not a keyframe. */
                if (nal_type == 5U) return true;
            }
        }
    }
    return false;
}

static int64_t camera_extend_timestamp_us(uint64_t raw_ts)
{
    int64_t out = 0;
    if (raw_ts == 0ULL) {
        out = beken_now_us();
    } else if (raw_ts <= 0xFFFFFFFFULL) {
        const uint32_t raw32 = (uint32_t)raw_ts;
        if (!s_camera.ts32_inited) {
            const int64_t now_us = beken_now_us();
            uint64_t high = 0ULL;
            if (now_us > 0) {
                const uint64_t now = (uint64_t)now_us;
                const uint32_t now_lo = (uint32_t)now;
                high = now & ~0xFFFFFFFFULL;
                const uint32_t fwd = (uint32_t)(raw32 - now_lo);
                if (fwd < 0x80000000U) {
                    if (raw32 < now_lo) {
                        high += (1ULL << 32);
                    }
                } else if (raw32 > now_lo && high >= (1ULL << 32)) {
                    high -= (1ULL << 32);
                }
            }
            s_camera.ts32_inited = true;
            s_camera.ts32_last = raw32;
            s_camera.ts32_high = high;
        } else {
            const uint32_t fwd = (uint32_t)(raw32 - s_camera.ts32_last);
            if (fwd < 0x80000000U) {
                if (raw32 < s_camera.ts32_last) {
                    s_camera.ts32_high += (1ULL << 32);
                }
                s_camera.ts32_last = raw32;
            }
        }
        out = (int64_t)(s_camera.ts32_high | (uint64_t)s_camera.ts32_last);
    } else {
        out = (int64_t)raw_ts;
    }
    if (s_camera.ts_has_last && out < s_camera.ts_last_out) {
        out = s_camera.ts_last_out;
    }
    s_camera.ts_has_last = true;
    s_camera.ts_last_out = out;
    return out;
}

static xiaotai_err_t camera_set_power(void *self, bool enabled)
{
    (void)self;
#if defined(XIAOTAI_SDK_CAMERA_SHARED_POWER_PIN)
    if (enabled) {
        return bk_ops_ensure_shared_rail(XIAOTAI_SDK_CAMERA_SHARED_POWER_PIN);
    }
#else
    (void)enabled;
#endif
    return XIAOTAI_OK;
}

static xiaotai_err_t camera_close(void *self);

static xiaotai_err_t camera_open(void *self, const xiaotai_camera_mode_t *mode)
{
    (void)self;
    if (!mode || mode->width == 0U || mode->height == 0U) return XIAOTAI_ERR_INVALID_ARG;

    uint32_t port_fmt = 0U;
    switch (mode->format) {
    case XIAOTAI_CAMERA_H264: port_fmt = XIAOTAI_FORMAT_H264; break;
    case XIAOTAI_CAMERA_JPEG: port_fmt = XIAOTAI_FORMAT_JPEG; break;
    case XIAOTAI_CAMERA_YUV422: port_fmt = XIAOTAI_FORMAT_YUYV; break;
    default: return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    const xiaotai_stream_ops_t *cam =
        (const xiaotai_stream_ops_t *)bk_ops_query(XIAOTAI_CHIP_CAMERA, sizeof(*cam));
    if (!cam || !cam->open || !cam->acquire || !cam->release || !cam->close) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    if (s_camera.stream) {
        if (!s_camera.close_failed || s_camera.borrowed) {
            XIAOTAI_LOGE("bk_cam", "camera_open rejected: stream already open (close_failed=%u borrowed=%u)",
                         (unsigned)s_camera.close_failed, (unsigned)s_camera.borrowed);
            return XIAOTAI_ERR_INVALID_STATE;
        }
        XIAOTAI_LOGW("bk_cam", "camera_open found stale close-failed stream; retrying close before reopen");
        const xiaotai_err_t close_err = camera_close(self);
        if (close_err != XIAOTAI_OK) {
            XIAOTAI_LOGE("bk_cam", "camera_open stale stream close retry failed: err=%d", (int)close_err);
            return close_err;
        }
    }
    const xiaotai_stream_config_t cfg = {
        .struct_size = sizeof(cfg),
        .endpoint = 0U,
        .mode = XIAOTAI_CAMERA_CAPTURE,
        .format = port_fmt,
        .width = mode->width,
        .height = mode->height,
    };
    uint32_t align = 0U;
    xiaotai_stream_t *stream = NULL;
    const xiaotai_err_t err = cam->open(&cfg, &stream, &align);
    if (err != XIAOTAI_OK) {
        XIAOTAI_LOGE("bk_cam", "camera_open failed: fmt=%u %ux%u err=%d",
                     (unsigned)mode->format, (unsigned)mode->width, (unsigned)mode->height, (int)err);
        return err;
    }
    s_camera.cam = cam;
    s_camera.stream = stream;
    s_camera.borrowed = false;
    s_camera.close_failed = false;
    s_camera.loan_data = NULL;
    s_camera.loan_size = 0U;
    s_camera.loan_width = 0U;
    s_camera.loan_height = 0U;
    s_camera.loan_rows = 0U;
    s_camera.loan_captured_us = 0;
    s_camera.loan_sequence = 0U;
    s_camera.format = mode->format;
    s_camera.sequence = 0U;
    s_camera.ts32_inited = false;
    s_camera.ts32_last = 0U;
    s_camera.ts32_high = 0ULL;
    s_camera.ts_has_last = false;
    s_camera.ts_last_out = 0;
    return XIAOTAI_OK;
}

static xiaotai_err_t camera_close(void *self)
{
    (void)self;
    if (!s_camera.stream) return XIAOTAI_OK;
    if (s_camera.borrowed) {
        XIAOTAI_LOGE("bk_cam", "camera_close rejected: frame still borrowed");
        return XIAOTAI_ERR_INVALID_STATE;
    }
    const xiaotai_err_t err = s_camera.cam->close(s_camera.stream, 2000U);
    if (err == XIAOTAI_OK) {
        s_camera.stream = NULL;
        s_camera.close_failed = false;
        xiaotai_mem_free(s_camera.frame_buf);
        s_camera.frame_buf = NULL;
        s_camera.frame_cap = 0U;
    } else {
        s_camera.close_failed = true;
        XIAOTAI_LOGE("bk_cam", "camera_close failed: err=%d", (int)err);
    }
    return err;
}

static xiaotai_err_t camera_borrow(void *self, xiaotai_camera_frame_t *frame)
{
    (void)self;
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    if (!s_camera.stream || s_camera.borrowed) return XIAOTAI_ERR_INVALID_STATE;

    bool have_frame = false;
    xiaotai_buffer_t latest_info = {.struct_size = sizeof(latest_info)};
    uint32_t skipped = 0U;

    const bool drain_to_latest = (s_camera.format != XIAOTAI_CAMERA_H264);

    /* Never drain/discard valid encoded H.264 frames: P-frames reference prior
     * encoded frames so skipping one breaks the decoder chain until the next IDR.
     * Non-H.264 modes (MJPEG/YUV) retain newest-frame draining while releasing
     * every discarded intermediate loan immediately. */
    for (uint32_t iter = 0U; iter < BK_CAMERA_MAX_DRAIN; ++iter) {
        xiaotai_loan_t *loan = NULL;
        const uint8_t *data = NULL;
        xiaotai_buffer_t info = {.struct_size = sizeof(info)};
        const xiaotai_err_t err = s_camera.cam->acquire(s_camera.stream, &loan, &data, &info, 0U);
        if (err == XIAOTAI_ERR_TIMEOUT) {
            break;
        }
        if (err != XIAOTAI_OK) {
            if (have_frame) break;
            return err;
        }
        if (!data || info.bytes == 0U) {
            (void)s_camera.cam->release(loan);
            ++skipped;
            continue;
        }
        if (info.bytes > s_camera.frame_cap) {
            uint8_t *grown = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, info.bytes);
            if (!grown) {
                (void)s_camera.cam->release(loan);
                if (have_frame) {
                    ++skipped;
                    break;
                }
                return XIAOTAI_ERR_NO_MEM;
            }
            xiaotai_mem_free(s_camera.frame_buf);
            s_camera.frame_buf = grown;
            s_camera.frame_cap = info.bytes;
        }
        if (have_frame) {
            ++skipped;
        }
        memcpy(s_camera.frame_buf, data, info.bytes);
        latest_info = info;
        have_frame = true;
        (void)s_camera.cam->release(loan);
        if (!drain_to_latest) {
            break;
        }
    }

    if (!have_frame) return XIAOTAI_ERR_NOT_FOUND;

    ++s_camera.sequence;
    const int64_t captured_us = camera_extend_timestamp_us(latest_info.timestamp_us);
    const uint16_t width = (uint16_t)latest_info.width;
    const uint16_t height = (uint16_t)latest_info.height;
    const uint16_t rows = (uint16_t)latest_info.height;

    s_camera.borrowed = true;
    s_camera.loan_data = s_camera.frame_buf;
    s_camera.loan_size = latest_info.bytes;
    s_camera.loan_width = width;
    s_camera.loan_height = height;
    s_camera.loan_rows = rows;
    s_camera.loan_captured_us = captured_us;
    s_camera.loan_sequence = s_camera.sequence;

    *frame = (xiaotai_camera_frame_t){
        .data = s_camera.frame_buf,
        .size = latest_info.bytes,
        .width = width,
        .height = height,
        .rows = rows,
        .format = s_camera.format,
        .captured_us = captured_us,
        .sequence = s_camera.sequence,
        .skipped = skipped,
        .key = (s_camera.format == XIAOTAI_CAMERA_H264)
                   ? h264_annexb_is_keyframe(s_camera.frame_buf, latest_info.bytes)
                   : false,
    };
    return XIAOTAI_OK;
}

static xiaotai_err_t camera_release(void *self, xiaotai_camera_frame_t *frame)
{
    (void)self;
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    if (!s_camera.stream || !s_camera.borrowed) return XIAOTAI_ERR_INVALID_STATE;
    if (frame->data != s_camera.loan_data ||
        frame->size != s_camera.loan_size ||
        frame->width != s_camera.loan_width ||
        frame->height != s_camera.loan_height ||
        frame->rows != s_camera.loan_rows ||
        frame->captured_us != s_camera.loan_captured_us ||
        frame->sequence != s_camera.loan_sequence) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    s_camera.borrowed = false;
    s_camera.loan_data = NULL;
    s_camera.loan_size = 0U;
    s_camera.loan_width = 0U;
    s_camera.loan_height = 0U;
    s_camera.loan_rows = 0U;
    s_camera.loan_captured_us = 0;
    s_camera.loan_sequence = 0U;
    frame->data = NULL;
    frame->size = 0U;
    return XIAOTAI_OK;
}

static xiaotai_err_t camera_request_keyframe(void *self)
{
    (void)self;
    if (!s_camera.stream) return XIAOTAI_ERR_INVALID_STATE;
    return xiaotai_beken_camera_request_keyframe(s_camera.stream);
}

#ifndef XIAOTAI_SDK_CAMERA_ROTATION
#define XIAOTAI_SDK_CAMERA_ROTATION 0
#endif
_Static_assert((XIAOTAI_SDK_CAMERA_ROTATION) >= 0 && (XIAOTAI_SDK_CAMERA_ROTATION) <= 3,
               "XIAOTAI_SDK_CAMERA_ROTATION must be in 0..3 quarter turns");

static const xiaotai_camera_t s_camera_part = {
    .desc = {
        .formats = XIAOTAI_CAMERA_H264 | XIAOTAI_CAMERA_JPEG | XIAOTAI_CAMERA_YUV422,
        .max_width = 640U,
        .max_height = 480U,
        .min_width = 320U,
        .min_height = 240U,
        .max_fps = 20U,
        .rotation = (uint8_t)(XIAOTAI_SDK_CAMERA_ROTATION),
        .row_align = 0U,
        .flags = 0U,
    },
    .prepare = NULL,
    .set_power = camera_set_power,
    .open = camera_open,
    .close = camera_close,
    .borrow = camera_borrow,
    .release = camera_release,
    .self = &s_camera,
    .request_keyframe = camera_request_keyframe,
};

#endif /* camera */

#if defined(XIAOTAI_SDK_CAMERA_MCLK_PIN)
const xiaotai_camera_t *bk_ops_camera(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_camera_part : NULL;
}
#endif

#ifdef XIAOTAI_BEKEN_HAL_TEST
void bk_ops_camera_reset(void)
{
#if defined(XIAOTAI_SDK_CAMERA_MCLK_PIN)
    s_camera.borrowed = false;
    (void)camera_close(NULL);
    xiaotai_mem_free(s_camera.frame_buf);
    memset(&s_camera, 0, sizeof(s_camera));
#endif
}
#endif
