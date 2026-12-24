// SPDX-License-Identifier: MIT
/* One group shares the clock and the hardware echo reference. The controller
 * serializes open/close. A capture worker and a playback worker run separately. */
#include "xiaotai/integrated_av.h"
#if defined(XIAOTAI_HAL_INTEGRATED_AV) && XIAOTAI_HAL_INTEGRATED_AV
#include "xiaotai/port/av.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai_board_gen.h"
#include <errno.h>
#include <string.h>
#include <stdatomic.h>

enum { INPUT = 1, OUTPUT = 2, PCM_MAX = 4096, AVC_MAX = 2 * 1024 * 1024 };
static struct {
    unsigned active, timeout_ms;
    bool enabled, muted, gain, detect;
    int16_t pcm[PCM_MAX];
    size_t pos, end;
    xt_audio_meta_t block;
    xt_capture_info_t meta;
} audio;
static struct {
    xiaotai_camera_mode_t mode;
    uint8_t *bytes;
    size_t capacity;
    uint32_t sequence;
    bool key, request_key;
    xiaotai_camera_frame_t *loan;
} camera;

static xiaotai_err_t map_error(int rc)
{
    if (!rc) return XIAOTAI_OK;
    if (rc == -EAGAIN || rc == -ETIMEDOUT) return XIAOTAI_ERR_TIMEOUT;
    if (rc == -ENOMEM) return XIAOTAI_ERR_NO_MEM;
    if (rc == -EINVAL) return XIAOTAI_ERR_INVALID_ARG;
    if (rc == -EBUSY) return XIAOTAI_ERR_INVALID_STATE;
    return XIAOTAI_FAIL;
}

int xt_hal_av_recover(void) { return xt_port_av()->recover(); }
int xt_hal_av_volume(void) { return xt_port_av()->get_volume(); }
void xt_hal_av_output_mode(bool gain, unsigned ms)
{
    audio.gain = gain;
    audio.timeout_ms = ms > 100 ? 100 : ms;
}
void xt_hal_av_detect(bool enabled) { audio.detect = enabled; }
void xt_hal_av_capture_info(xt_capture_info_t *out) { if (out) *out = audio.meta; }
void xt_hal_av_flush(void) { (void)xt_port_av()->flush(); }
bool xt_hal_camera_portrait(void)
{
    const xt_av_ops_t *driver=xt_port_av();
    return driver->video_portrait && driver->video_portrait()>0;
}
/* hal.h assigns one worker to the complete power-to-power cycle. Claim
 * it before accessing any shared fields. The token stays set throughout a
 * slow close, including time spent in the vendor driver without its lock. */
static atomic_uint camera_owner, camera_sequence;
static _Thread_local unsigned camera_token;
static bool camera_owned(void)
{
    return camera_token && atomic_load(&camera_owner) == camera_token;
}
void xt_hal_camera_key(void) { if (camera_owned()) camera.request_key = true; }
bool xt_hal_camera_is_key(void) { return camera_owned() && camera.key; }

static xiaotai_err_t audio_open(void *self)
{
    unsigned part = (unsigned)(uintptr_t)self;
    if (audio.active & part) return XIAOTAI_ERR_INVALID_STATE;
    if (!audio.active) {
        int rc = xt_port_av()->open();
        if (rc) return map_error(rc);
        memset(&audio, 0, sizeof(audio));
        audio.timeout_ms = 100;
    }
    audio.active |= part;
    return XIAOTAI_OK;
}

static xiaotai_err_t audio_close(void *self)
{
    unsigned part = (unsigned)(uintptr_t)self;
    if (!(audio.active & part)) return XIAOTAI_OK;
    if (part == OUTPUT) {
        audio.enabled = false;
        xt_hal_av_flush();
    } else {
        audio.pos = audio.end = 0;
    }
    audio.active &= ~part;
    return audio.active ? XIAOTAI_OK : map_error(xt_port_av()->close());
}

static xiaotai_err_t capture(void *self, void *data, size_t capacity, size_t *size)
{
    (void)self;
    if (!data || !size || !capacity || capacity % 2 || capacity > 640)
        return XIAOTAI_ERR_INVALID_SIZE;
    *size = 0;
    if (!(audio.active & INPUT)) return XIAOTAI_ERR_INVALID_STATE;
    unsigned done = 0;
    const int64_t deadline = xiaotai_time_us() + 60000;
    audio.meta = (xt_capture_info_t){0};
    while (done < capacity / 2) {
        if (audio.pos == audio.end) {
            if (xiaotai_time_us() >= deadline) return XIAOTAI_ERR_TIMEOUT;
            int rc = xt_port_av()->read(audio.pcm, PCM_MAX, &audio.block, audio.detect);
            if (rc) return map_error(rc);
            if (!audio.block.samples || audio.block.samples > PCM_MAX) return XIAOTAI_FAIL;
            audio.pos = 0;
            audio.end = audio.block.samples;
        }
        uint64_t pts = audio.block.pts_us + (uint64_t)audio.pos * 1000000u / XT_PCM_RATE;
        if (!done) audio.meta.pts_us = pts;
        uint64_t next = audio.meta.pts_us + (uint64_t)done * 1000000u / XT_PCM_RATE;
        if (pts > next + 1000u || pts + 1000u < next) return XIAOTAI_FAIL;
        audio.meta.event |= audio.block.event;
        audio.meta.loud |= audio.block.loud;
        if (audio.block.event_error) audio.meta.event_error = audio.block.event_error;
        audio.meta.level_db = audio.block.db;
        size_t n = audio.end - audio.pos;
        if (n > capacity / 2 - done) n = capacity / 2 - done;
        memcpy((uint8_t *)data + done * 2, &audio.pcm[audio.pos], n * 2);
        done += n;
        audio.pos += n;
    }
    *size = capacity;
    return XIAOTAI_OK;
}

static xiaotai_err_t play(void *self, void *data, size_t size)
{
    (void)self;
    if (!(audio.active & OUTPUT)) return XIAOTAI_ERR_INVALID_STATE;
    if (!data || !size || size > 3840 || size % 2) return XIAOTAI_ERR_INVALID_SIZE;
    static const int16_t silence[1920] = {0};
    const int16_t *pcm = audio.enabled && !audio.muted ? data : silence;
    return map_error(xt_port_av()->write(pcm, size / 2, audio.gain, audio.timeout_ms));
}

static xiaotai_err_t volume(void *self, uint8_t percent)
{
    (void)self;
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    return map_error(xt_port_av()->volume(percent));
}

static xiaotai_err_t mute(void *self, bool on)
{
    (void)self;
    if (on && !audio.muted) xt_hal_av_flush();
    audio.muted = on;
    return XIAOTAI_OK;
}

static xiaotai_err_t enable(void *self, bool on)
{
    (void)self;
    if (!on && audio.enabled) xt_hal_av_flush();
    audio.enabled = on;
    return XIAOTAI_OK;
}

const xiaotai_audio_input_t *xt_integrated_mic(void *ctx, size_t index)
{
    (void)ctx;
    static const xiaotai_audio_input_t part = {
        .desc = {.encoding = XIAOTAI_AUDIO_PCM16, .rate_hz = XT_PCM_RATE, .channels = 1,
                 .roles = {XIAOTAI_CHANNEL_MIC}, .frame_ms = 10},
        .info = {.group = 1, .read_timeout_ms = 100, .block_frames = 160,
                 .echo_coupling_db = XIAOTAI_AUDIO_COUPLING_UNKNOWN},
        .open = audio_open, .read = capture, .close = audio_close, .self = (void *)(uintptr_t)INPUT
    };
    return index ? NULL : &part;
}

const xiaotai_audio_output_t *xt_integrated_speaker(void *ctx, size_t index)
{
    (void)ctx;
    static const xiaotai_audio_output_t part = {
        .desc = {.encoding = XIAOTAI_AUDIO_PCM16, .rate_hz = XT_PCM_RATE, .channels = 1,
                 .roles = {XIAOTAI_CHANNEL_MONO}, .frame_ms = 20},
        .info = {.group = 1, .flags = XIAOTAI_AUDIO_OUTPUT_PACED, .max_write_frames = 1920},
        .open = audio_open, .write = play, .close = audio_close, .set_volume = volume,
        .set_enabled = enable, .set_muted = mute, .self = (void *)(uintptr_t)OUTPUT
    };
    return index ? NULL : &part;
}

static xiaotai_err_t power(void *self, bool on)
{
    (void)self;
    if (on) {
        unsigned expected = 0;
        unsigned token = ++camera_sequence;
        if (!token) token = ++camera_sequence;
        if (!atomic_compare_exchange_strong(&camera_owner, &expected, token))
            return XIAOTAI_ERR_INVALID_STATE;
        camera_token = token;
    } else {
        if (!camera_owned() || camera.mode.format || camera.loan) return XIAOTAI_ERR_INVALID_STATE;
        camera_token = 0;
        atomic_store(&camera_owner, 0);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t camera_open(void *self, const xiaotai_camera_mode_t *mode)
{
    (void)self;
    if (!camera_owned() || camera.mode.format) return XIAOTAI_ERR_INVALID_STATE;
    if (!mode || mode->fps > 15) return XIAOTAI_ERR_INVALID_ARG;
    bool raw = mode->format == XIAOTAI_CAMERA_NV12;
    if (raw) {
        if (mode->width != XT_NV12_WIDTH || mode->height != XT_NV12_HEIGHT)
            return XIAOTAI_ERR_NOT_SUPPORTED;
    } else if (mode->format != XIAOTAI_CAMERA_H264 ||
               (mode->width != XT_CAMERA_WIDTH && mode->width != 960) ||
               mode->height != XT_CAMERA_HEIGHT) return XIAOTAI_ERR_NOT_SUPPORTED;
    camera.capacity = raw ? XT_NV12_BYTES : AVC_MAX;
    camera.bytes = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, camera.capacity);
    if (!camera.bytes) return XIAOTAI_ERR_NO_MEM;
    if (!raw) {
        int rc = xt_port_av()->video_open(mode->width == 960);
        if (rc) {
            xiaotai_mem_free(camera.bytes);
            camera.bytes = NULL;
            return map_error(rc);
        }
    }
    camera.mode = *mode;
    camera.key = false;
    camera.request_key = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t borrow(void *self, xiaotai_camera_frame_t *out)
{
    (void)self;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (!camera_owned() || !camera.mode.format || camera.loan) return XIAOTAI_ERR_INVALID_STATE;
    xt_video_meta_t info = {0};
    int rc;
    if (camera.mode.format == XIAOTAI_CAMERA_NV12) {
        rc = xt_port_av()->nv12(camera.bytes);
        info.pts_us = (uint64_t)xiaotai_time_us();
        info.size = XT_NV12_BYTES;
    } else {
        rc = xt_port_av()->video(camera.bytes, camera.capacity, &info, camera.request_key);
        camera.request_key = false;
    }
    if (rc == -EAGAIN || rc == -ETIMEDOUT) return XIAOTAI_ERR_NOT_FOUND;
    if (rc) return map_error(rc);
    if (!info.size || info.size > camera.capacity) return XIAOTAI_ERR_INVALID_SIZE;
    *out = (xiaotai_camera_frame_t){.data = camera.bytes, .size = info.size,
        .width = camera.mode.width, .height = camera.mode.height, .rows = camera.mode.height,
        .format = camera.mode.format, .captured_us = (int64_t)info.pts_us, .sequence = ++camera.sequence};
    camera.key = info.key;
    camera.loan = out;
    return XIAOTAI_OK;
}

static xiaotai_err_t release(void *self, xiaotai_camera_frame_t *frame)
{
    (void)self;
    if (!camera_owned() || !frame || camera.loan != frame || frame->data != camera.bytes) return XIAOTAI_ERR_INVALID_ARG;
    camera.loan = NULL;
    *frame = (xiaotai_camera_frame_t){0};
    return XIAOTAI_OK;
}

static xiaotai_err_t camera_close(void *self)
{
    (void)self;
    if (!camera_owned() || camera.loan) return XIAOTAI_ERR_INVALID_STATE;
    if (camera.mode.format == XIAOTAI_CAMERA_NV12) xt_port_av()->nv12_close();
    else if (camera.mode.format) xt_port_av()->video_close();
    xiaotai_mem_free(camera.bytes);
    camera.bytes = NULL;
    camera.mode = (xiaotai_camera_mode_t){0};
    return XIAOTAI_OK;
}

const xiaotai_camera_t *xt_integrated_camera(void *ctx, size_t index)
{
    (void)ctx;
    static const xiaotai_camera_t part = {
        .desc = {.formats = XIAOTAI_CAMERA_H264 | XIAOTAI_CAMERA_NV12,
                 .max_width = XT_CAMERA_WIDTH, .max_height = XT_CAMERA_HEIGHT,
                 .min_width = XT_NV12_WIDTH, .min_height = XT_NV12_HEIGHT, .max_fps = 15},
        .set_power = power, .open = camera_open, .close = camera_close,
        .borrow = borrow, .release = release
    };
    return index ? NULL : &part;
}
#endif /* XIAOTAI_HAL_INTEGRATED_AV */
