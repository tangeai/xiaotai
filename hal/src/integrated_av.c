// SPDX-License-Identifier: MIT
/* One group shares the clock and the hardware echo reference. The controller
 * serializes open/close. A capture worker and a playback worker run separately. */
#include "xiaotai/integrated_av.h"
#if defined(XIAOTAI_HAL_INTEGRATED_AV) && XIAOTAI_HAL_INTEGRATED_AV
#include "xiaotai/port/av.h"
#include "xiaotai/port/os.h"
#include "xiaotai_board_gen.h"
#include <string.h>
#include <stdatomic.h>

enum { INPUT = 1, OUTPUT = 2 };
static struct {
    atomic_uint active;
    atomic_bool enabled, muted;
    xiaotai_stream_t *input, *output;
    xiaotai_loan_t *loan;
    const int16_t *pcm;
    size_t pos, end;
    xt_audio_meta_t block;
    xt_capture_info_t meta;
} audio;
static struct {
    xiaotai_camera_mode_t mode;
    xiaotai_stream_t *stream;
    xiaotai_loan_t *buffer;
    const uint8_t *bytes;
    uint32_t sequence;
    xiaotai_camera_frame_t *loan;
} camera;

int xt_hal_av_recover(void) { return xt_av_recover(); }
int xt_hal_av_volume(void) { return xt_av_volume(); }
void xt_hal_av_output_mode(bool gain, unsigned ms) { xt_pcm_output_mode(gain, ms); }
void xt_hal_av_detect(bool enabled) { xt_pcm_detect(enabled); }
void xt_hal_av_capture_info(xt_capture_info_t *out) { if (out) *out = audio.meta; }
void xt_hal_av_flush(void) { xt_av_flush(); }
bool xt_hal_camera_portrait(void) { return xt_camera_portrait(); }

/* hal.h assigns one worker to the complete power-to-power cycle. Claim
 * it before accessing any shared fields. The token stays set throughout a
 * slow close, including time spent in the vendor driver without its lock. */
static atomic_uint camera_owner, camera_sequence;
static _Thread_local unsigned camera_token;
static bool camera_owned(void)
{
    return camera_token && atomic_load(&camera_owner) == camera_token;
}

static xiaotai_err_t request_keyframe(void *self)
{
    (void)self;
    if (!camera_owned() || !camera.mode.format) return XIAOTAI_ERR_INVALID_STATE;
    if (camera.mode.format != XIAOTAI_CAMERA_H264) return XIAOTAI_ERR_NOT_SUPPORTED;
    xt_camera_request_key();
    return XIAOTAI_OK;
}

static xiaotai_err_t audio_open(void *self)
{
    unsigned part = (unsigned)(uintptr_t)self;
    if (audio.active & part) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_stream_config_t cfg = {.struct_size = sizeof(cfg), .format = XIAOTAI_FORMAT_S16LE,
        .rate_hz = XT_PCM_RATE, .channels = 1,
        .mode = part == INPUT ? XIAOTAI_PCM_CAPTURE : XIAOTAI_PCM_PLAYBACK};
    uint32_t alignment;
    xiaotai_err_t rc = xiaotai_port_pcm()->open(&cfg,
        part == INPUT ? &audio.input : &audio.output, &alignment);
    if (rc) return rc == XIAOTAI_ERR_BUSY ? XIAOTAI_ERR_INVALID_STATE : rc;
    if (part == OUTPUT) {
        audio.enabled = false;
        audio.muted = false;
    }
    atomic_fetch_or(&audio.active, part);
    return XIAOTAI_OK;
}

static xiaotai_err_t return_samples(void)
{
    if (!audio.loan) return XIAOTAI_OK;
    xiaotai_err_t rc = xiaotai_port_pcm()->release(audio.loan);
    if (rc) return rc;
    audio.loan = NULL;
    audio.pcm = NULL;
    audio.pos = audio.end = 0;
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
        xiaotai_err_t rc = return_samples();
        if (rc) return rc;
    }
    xiaotai_stream_t **channel = part == INPUT ? &audio.input : &audio.output;
    xiaotai_err_t rc = xiaotai_port_pcm()->close(*channel, UINT32_MAX);
    /* Only an outstanding loan/job keeps the port handle live. Preserve
     * the restore result for the controller after detaching this part. */
    if (rc == XIAOTAI_ERR_BUSY) return rc;
    *channel = NULL;
    atomic_fetch_and(&audio.active, ~part);
    return rc;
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
            xiaotai_err_t rc = return_samples();
            if (rc) return rc;
            xiaotai_buffer_t info = {.struct_size = sizeof(info)};
            const uint8_t *data_block;
            rc = xiaotai_port_pcm()->acquire(audio.input, &audio.loan, &data_block, &info, 40);
            if (rc) return rc;
            xt_pcm_capture_info(&audio.block);
            audio.pcm = (const int16_t *)data_block;
            audio.end = info.bytes / sizeof(*audio.pcm);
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
    const xiaotai_pcm_ops_t *io = xiaotai_port_pcm();
    xiaotai_buffer_t block = {.struct_size = sizeof(block), .bytes = size, .capacity = size};
    xiaotai_job_t *job;
    xiaotai_err_t rc = io->submit(audio.output, (const uint8_t *)pcm, &block, NULL, NULL, 0, &job);
    if (rc) return rc;
    xiaotai_err_t result;
    uint32_t produced;
    rc = io->wait(job, UINT32_MAX, &result, &produced);
    return rc ? rc : result;
}

static xiaotai_err_t volume(void *self, uint8_t percent)
{
    (void)self;
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    return xt_av_set_volume(percent);
}

static xiaotai_err_t mute(void *self, bool on)
{
    (void)self;
    if (!atomic_exchange(&audio.muted, on) && on) xt_hal_av_flush();
    return XIAOTAI_OK;
}

static xiaotai_err_t enable(void *self, bool on)
{
    (void)self;
    if (atomic_exchange(&audio.enabled, on) && !on) xt_hal_av_flush();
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
    xiaotai_stream_config_t cfg = {.struct_size = sizeof(cfg), .mode = XIAOTAI_CAMERA_CAPTURE,
        .format = raw ? XT_FORMAT_NV12 : XIAOTAI_FORMAT_H264, .width = mode->width, .height = mode->height};
    uint32_t alignment;
    xiaotai_err_t rc = xiaotai_port_camera()->open(&cfg, &camera.stream, &alignment);
    if (rc) return rc;
    camera.mode = *mode;
    return XIAOTAI_OK;
}

static xiaotai_err_t borrow(void *self, xiaotai_camera_frame_t *out)
{
    (void)self;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (!camera_owned() || !camera.mode.format || camera.loan) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_buffer_t info = {.struct_size = sizeof(info)};
    xiaotai_err_t rc = xiaotai_port_camera()->acquire(camera.stream, &camera.buffer,
                                                     &camera.bytes, &info, 40);
    if (rc == XIAOTAI_ERR_TIMEOUT) return XIAOTAI_ERR_NOT_FOUND;
    if (rc) return rc;
    *out = (xiaotai_camera_frame_t){.data = camera.bytes, .size = info.bytes,
        .width = info.width, .height = info.height, .rows = info.height,
        .format = camera.mode.format, .captured_us = (int64_t)info.timestamp_us,
        .sequence = ++camera.sequence, .key = xt_camera_frame_key()};
    camera.loan = out;
    return XIAOTAI_OK;
}

static xiaotai_err_t release(void *self, xiaotai_camera_frame_t *frame)
{
    (void)self;
    if (!camera_owned() || !frame || camera.loan != frame || frame->data != camera.bytes) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t rc = xiaotai_port_camera()->release(camera.buffer);
    if (rc) return rc;
    camera.buffer = NULL;
    camera.bytes = NULL;
    camera.loan = NULL;
    *frame = (xiaotai_camera_frame_t){0};
    return XIAOTAI_OK;
}

static xiaotai_err_t camera_close(void *self)
{
    (void)self;
    if (!camera_owned() || camera.loan) return XIAOTAI_ERR_INVALID_STATE;
    if (!camera.stream) return XIAOTAI_OK;
    xiaotai_err_t rc = xiaotai_port_camera()->close(camera.stream, UINT32_MAX);
    if (rc) return rc;
    camera.stream = NULL;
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
        .borrow = borrow, .release = release, .request_keyframe = request_keyframe
    };
    return index ? NULL : &part;
}
#endif /* XIAOTAI_HAL_INTEGRATED_AV */
