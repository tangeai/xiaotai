// SPDX-License-Identifier: MIT
/* One group shares the clock and the hardware echo reference. The controller
 * serializes open/close. A capture worker and a playback worker run separately. */
#include "xiaotai/hal.h"
#if defined(XIAOTAI_HAL_INTEGRATED_AV) && XIAOTAI_HAL_INTEGRATED_AV
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/camera.h"
#include "integrated_streams.h"
#include "xiaotai/port/os.h"
#include "xiaotai_board_gen.h"
#include <string.h>
#include "xiaotai/port/atomic.h"

static const xiaotai_pcm_control_ops_t *pcm_controls(void *ctx)
{
    const xiaotai_pcm_control_ops_t *io = integrated_part(ctx, XIAOTAI_CHIP_PCM,
        XIAOTAI_PCM_API_VERSION_MAJOR, 1U,
        XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK | XIAOTAI_PCM_VOLUME |
        XIAOTAI_PCM_DISCARD | XIAOTAI_PCM_OBSERVATION, sizeof(*io));
    return io && usable_stream(&io->stream, false) && usable_stream(&io->stream, true) &&
           io->set_volume && io->discard && io->observe ? io : NULL;
}

static const xiaotai_camera_control_ops_t *camera_controls(void *ctx)
{
    const xiaotai_camera_control_ops_t *io = integrated_part(ctx, XIAOTAI_CHIP_CAMERA,
        XIAOTAI_CAMERA_API_VERSION_MAJOR, 2U,
        XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_KEYFRAME, sizeof(*io));
    return io && usable_stream(&io->stream, false) &&
           io->request_keyframe && io->is_keyframe ? io : NULL;
}

enum { INPUT = 1, OUTPUT = 2 };
static struct {
    atomic_uint active;
    atomic_bool enabled, muted, discard_pending;
    xiaotai_stream_t *input, *output;
    xiaotai_loan_t *loan;
    const int16_t *pcm;
    size_t pos, end;
    xiaotai_audio_read_info_t block, meta;
    bool valid;
} audio;
static struct {
    xiaotai_camera_mode_t mode;
    xiaotai_stream_t *stream;
    xiaotai_loan_t *buffer;
    const uint8_t *bytes;
    uint32_t sequence;
    xiaotai_camera_frame_t *loan;
} camera;

xiaotai_err_t xiaotai_hal_audio_read_info(const xiaotai_audio_input_t *input,
                                          xiaotai_audio_read_info_t *out)
{
    if (!input || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (input != xiaotai_hal_audio_input(0)) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!(audio.active & INPUT) || !audio.valid) return XIAOTAI_ERR_INVALID_STATE;
    *out = audio.meta;
    audio.valid = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t discard(void)
{
    if (!(audio.active & OUTPUT)) return XIAOTAI_ERR_INVALID_STATE;
    atomic_exchange(&audio.discard_pending, false);
    xiaotai_err_t rc = pcm_controls(xiaotai_board_selected()->ctx)->discard(audio.output);
    if (rc) atomic_store(&audio.discard_pending, true);
    return rc;
}

xiaotai_err_t xiaotai_hal_audio_discard(const xiaotai_audio_output_t *output)
{
    if (!output) return XIAOTAI_ERR_INVALID_ARG;
    if (output != xiaotai_hal_audio_output(0)) return XIAOTAI_ERR_NOT_SUPPORTED;
    return discard();
}

/* One task owns the entire camera power cycle. Keep the borrowed task
 * descriptor immutable while published. A stray caller may be checking the
 * old owner when the next power cycle begins, so never overwrite it until
 * all such inspections have finished. No lock is held across a driver call. */
enum { CAMERA_OFF, CAMERA_CLAIMING, CAMERA_POWERED };
static atomic_uint camera_state, camera_readers;
static xiaotai_task_t camera_owner;

static bool camera_owned(void)
{
    atomic_fetch_add(&camera_readers, 1);
    bool mine = atomic_load(&camera_state) == CAMERA_POWERED &&
                xiaotai_task_is_current(&camera_owner);
    atomic_fetch_sub(&camera_readers, 1);
    return mine;
}

static xiaotai_err_t request_keyframe(void *self)
{
    (void)self;
    if (!camera_owned() || !camera.mode.format) return XIAOTAI_ERR_INVALID_STATE;
    if (camera.mode.format != XIAOTAI_CAMERA_H264) return XIAOTAI_ERR_NOT_SUPPORTED;
    return camera_controls(xiaotai_board_selected()->ctx)->request_keyframe(camera.stream);
}

static xiaotai_err_t open_part(unsigned part, uint32_t mode)
{
    if (audio.active & part) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_stream_config_t cfg = {.struct_size = sizeof(cfg), .format = XIAOTAI_FORMAT_S16LE,
        .rate_hz = XT_PCM_RATE, .channels = 1,
        .mode = mode};
    uint32_t alignment;
    xiaotai_err_t rc = pcm_controls(xiaotai_board_selected()->ctx)->stream.open(&cfg,
        part == INPUT ? &audio.input : &audio.output, &alignment);
    /* Only a failed rollback is terminal. A busy part may be retried. */
    if (rc) return rc;
    if (part == INPUT) audio.valid = false;
    if (part == OUTPUT) {
        audio.enabled = false;
        audio.muted = false;
        audio.discard_pending = false;
    }
    atomic_fetch_or(&audio.active, part);
    return XIAOTAI_OK;
}

static xiaotai_err_t audio_open(void *self)
{
    unsigned part = (unsigned)(uintptr_t)self;
    return open_part(part, part == INPUT ? XIAOTAI_PCM_CAPTURE : XIAOTAI_PCM_PLAYBACK);
}

xiaotai_err_t xiaotai_hal_audio_open_unprocessed(const xiaotai_audio_input_t *input)
{
    if (!input) return XIAOTAI_ERR_INVALID_ARG;
    if (input != xiaotai_hal_audio_input(0) || input->open != audio_open)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (audio.active) return XIAOTAI_ERR_INVALID_STATE;
    if (!integrated_part(xiaotai_board_selected()->ctx, XIAOTAI_CHIP_PCM,
                         XIAOTAI_PCM_API_VERSION_MAJOR, 1U, XIAOTAI_PCM_CAPTURE_UNPROCESSED,
                         sizeof(xiaotai_pcm_control_ops_t)))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    return open_part(INPUT, XIAOTAI_PCM_CAPTURE_UNPROCESSED);
}

static xiaotai_err_t return_samples(void)
{
    if (!audio.loan) return XIAOTAI_OK;
    xiaotai_err_t rc = pcm_controls(xiaotai_board_selected()->ctx)->stream.release(audio.loan);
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
        (void)discard();
    } else {
        xiaotai_err_t rc = return_samples();
        if (rc) return rc;
    }
    xiaotai_stream_t **channel = part == INPUT ? &audio.input : &audio.output;
    const xiaotai_pcm_ops_t *io = &pcm_controls(xiaotai_board_selected()->ctx)->stream;
    xiaotai_err_t rc = io->close(*channel, UINT32_MAX);
    /* Only a successful close releases the handle. A failed restore can
     * be acknowledged by immediately retrying close without a wait.
     * Keep the diagnostic but never orphan a channel that is still busy. */
    if (rc == XIAOTAI_ERR_BUSY || (rc && io->close(*channel, 0))) return XIAOTAI_ERR_BUSY;
    *channel = NULL;
    atomic_fetch_and(&audio.active, ~part);
    return rc;
}

static xiaotai_err_t capture(void *self, void *data, size_t capacity, size_t *size)
{
    (void)self;
    /* The next read invalidates the preceding measurement even on failure. */
    audio.valid = false;
    if (!data || !size) return XIAOTAI_ERR_INVALID_ARG;
    if (!capacity || capacity % 2 || capacity > 640)
        return XIAOTAI_ERR_INVALID_SIZE;
    *size = 0;
    if (!(audio.active & INPUT)) return XIAOTAI_ERR_INVALID_STATE;
    unsigned done = 0;
    const int64_t deadline = xiaotai_time_us() + 60000;
    audio.meta = (xiaotai_audio_read_info_t){0};
    while (done < capacity / 2) {
        if (audio.pos == audio.end) {
            if (xiaotai_time_us() >= deadline) return XIAOTAI_ERR_TIMEOUT;
            xiaotai_err_t rc = return_samples();
            if (rc) return rc;
            xiaotai_buffer_t info = {.struct_size = sizeof(info)};
            const uint8_t *data_block;
            rc = pcm_controls(xiaotai_board_selected()->ctx)->stream.acquire(audio.input, &audio.loan, &data_block, &info, 40);
            if (rc) return rc;
            if (!data_block || !info.bytes || info.bytes > info.capacity || info.bytes % 2 ||
                (uintptr_t)data_block % _Alignof(int16_t)) {
                rc = return_samples();
                return rc ? rc : XIAOTAI_ERR_INVALID_RESPONSE;
            }
            xiaotai_pcm_observation_t obs = {.struct_size = sizeof(obs)};
            rc = pcm_controls(xiaotai_board_selected()->ctx)->observe(audio.loan, &obs);
            audio.block = (xiaotai_audio_read_info_t){.timestamp_us = info.timestamp_us,
                .observation = rc, .event = !!obs.event, .loud = !!obs.loud, .level_mdb = obs.level_mdb};
            audio.pcm = (const int16_t *)data_block;
            audio.end = info.bytes / sizeof(*audio.pcm);
        }
        uint64_t pts = audio.block.timestamp_us + (uint64_t)audio.pos * 1000000u / XT_PCM_RATE;
        if (!done) audio.meta.timestamp_us = pts;
        uint64_t next = audio.meta.timestamp_us + (uint64_t)done * 1000000u / XT_PCM_RATE;
        if (pts > next + 1000u || pts + 1000u < next) return XIAOTAI_FAIL;
        audio.meta.event |= audio.block.event;
        audio.meta.loud |= audio.block.loud;
        if (audio.block.observation) audio.meta.observation = audio.block.observation;
        audio.meta.level_mdb = audio.block.level_mdb;
        size_t n = audio.end - audio.pos;
        if (n > capacity / 2 - done) n = capacity / 2 - done;
        memcpy((uint8_t *)data + done * 2, &audio.pcm[audio.pos], n * 2);
        done += n;
        audio.pos += n;
    }
    audio.valid = true;
    *size = capacity;
    return XIAOTAI_OK;
}

static xiaotai_err_t play_block(void *data, size_t size, uint32_t timeout_ms)
{
    if (!data || (uintptr_t)data % _Alignof(int16_t)) return XIAOTAI_ERR_INVALID_ARG;
    if (!size || size > 3840 || size % 2) return XIAOTAI_ERR_INVALID_SIZE;
    if (!(audio.active & OUTPUT)) return XIAOTAI_ERR_INVALID_STATE;
    if (atomic_load(&audio.discard_pending)) {
        xiaotai_err_t rc = discard();
        if (rc) return rc;
    }
    static const int16_t silence[1920] = {0};
    const uint8_t *pcm = audio.enabled && !audio.muted ? data : (const uint8_t *)silence;
    const xiaotai_pcm_ops_t *io = &pcm_controls(xiaotai_board_selected()->ctx)->stream;
    xiaotai_buffer_t block = {.struct_size = sizeof(block), .bytes = size, .capacity = size};
    xiaotai_job_t *job;
    xiaotai_err_t rc = io->submit(audio.output, pcm, &block, NULL, NULL, 0, &job);
    if (rc) return rc;
    return integrated_complete(io, job, timeout_ms);
}

static xiaotai_err_t play(void *self, void *data, size_t size)
{
    (void)self;
    /* Keep the original device write bound for users of the plain HAL.
     * The timed variant forwards its own explicit budget. */
    return play_block(data, size, 100);
}

xiaotai_err_t xiaotai_hal_audio_write_timed(const xiaotai_audio_output_t *output,
                                            void *data, size_t size, uint32_t timeout_ms)
{
    if (!output || !data) return XIAOTAI_ERR_INVALID_ARG;
    if (output != xiaotai_hal_audio_output(0)) return XIAOTAI_ERR_NOT_SUPPORTED;
    return play_block(data, size, timeout_ms);
}

static xiaotai_err_t volume(void *self, uint8_t percent)
{
    (void)self;
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (!(audio.active & OUTPUT)) return XIAOTAI_ERR_INVALID_STATE;
    return pcm_controls(xiaotai_board_selected()->ctx)->set_volume(audio.output, percent);
}

static xiaotai_err_t mute(void *self, bool on)
{
    (void)self;
    /* The control path never touches the stream handle. The sole writer
     * consumes the request at its next block, or close does so after join. */
    if (!atomic_exchange(&audio.muted, on) && on) atomic_store(&audio.discard_pending, true);
    return XIAOTAI_OK;
}

static xiaotai_err_t enable(void *self, bool on)
{
    (void)self;
    if (atomic_exchange(&audio.enabled, on) && !on) atomic_store(&audio.discard_pending, true);
    return XIAOTAI_OK;
}

const xiaotai_audio_input_t *xiaotai_managed_mic(void *ctx, size_t index)
{
    if (!pcm_controls(ctx)) return NULL;
    static const xiaotai_audio_input_t part = {
        .desc = {.encoding = XIAOTAI_AUDIO_PCM16, .rate_hz = XT_PCM_RATE, .channels = 1,
                 .roles = {XIAOTAI_CHANNEL_MIC}, .frame_ms = 0},
        .info = {.group = 1, .read_timeout_ms = 100, .block_frames = 160,
                 .echo_coupling_db = XIAOTAI_AUDIO_COUPLING_UNKNOWN},
        .open = audio_open, .read = capture, .close = audio_close, .self = (void *)(uintptr_t)INPUT
    };
    return index ? NULL : &part;
}

const xiaotai_audio_output_t *xiaotai_managed_speaker(void *ctx, size_t index)
{
    if (!pcm_controls(ctx)) return NULL;
    static const xiaotai_audio_output_t part = {
        .desc = {.encoding = XIAOTAI_AUDIO_PCM16, .rate_hz = XT_PCM_RATE, .channels = 1,
                 .roles = {XIAOTAI_CHANNEL_MONO}, .frame_ms = 0},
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
        unsigned expected = CAMERA_OFF;
        if (!atomic_compare_exchange_strong(&camera_state, &expected, CAMERA_CLAIMING))
            return XIAOTAI_ERR_INVALID_STATE;
        xiaotai_err_t rc = atomic_load(&camera_readers) ? XIAOTAI_ERR_BUSY :
                           xiaotai_task_borrow_current(&camera_owner);
        atomic_store(&camera_state, rc ? CAMERA_OFF : CAMERA_POWERED);
        return rc;
    }
    if (!camera_owned() || camera.mode.format || camera.loan) return XIAOTAI_ERR_INVALID_STATE;
    atomic_store(&camera_state, CAMERA_OFF);
    return XIAOTAI_OK;
}

static uint8_t encoded_sizes(void *ctx)
{
    const xiaotai_chip_cap_t *cap = integrated_cap(ctx, XIAOTAI_CHIP_CAMERA,
        XIAOTAI_CAMERA_API_VERSION_MAJOR, 3U, XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_KEYFRAME,
        sizeof(xiaotai_camera_control_ops_t));
    if (!cap) return 0;
    uint8_t sizes = 0;
    if (XT_CAMERA_WIDTH >= 1280 && XT_CAMERA_HEIGHT >= 720 && (cap->features & XIAOTAI_CAMERA_ENC_1280X720))
        sizes |= XIAOTAI_CAMERA_OUTPUT_1280X720;
    if (XT_CAMERA_WIDTH >= 960 && XT_CAMERA_HEIGHT >= 720) {
        if (cap->features & XIAOTAI_CAMERA_ENC_960X720) sizes |= XIAOTAI_CAMERA_OUTPUT_960X720;
        if (cap->features & XIAOTAI_CAMERA_ENC_720X960) sizes |= XIAOTAI_CAMERA_OUTPUT_720X960;
    }
    return sizes;
}

static xiaotai_err_t camera_open(void *self, const xiaotai_camera_mode_t *mode)
{
    (void)self;
    if (!mode) return XIAOTAI_ERR_INVALID_ARG;
    if (!camera_owned() || camera.mode.format) return XIAOTAI_ERR_INVALID_STATE;
    bool raw = mode->format == XIAOTAI_CAMERA_NV12;
    /* The board declares the sensor limits. Only the selected driver
     * knows which exact preview and encoder profiles it supports. */
    if ((!raw && mode->format != XIAOTAI_CAMERA_H264) ||
        !mode->width || !mode->height || mode->width > XT_CAMERA_WIDTH ||
        (mode->height > XT_CAMERA_HEIGHT &&
         (raw || mode->width != 720 || mode->height != 960 ||
          !(encoded_sizes(xiaotai_board_selected()->ctx) & XIAOTAI_CAMERA_OUTPUT_720X960))) ||
        (raw && ((mode->width | mode->height) & 1u)))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_stream_config_t cfg = {.struct_size = sizeof(cfg), .mode = XIAOTAI_CAMERA_CAPTURE,
        .format = raw ? XIAOTAI_FORMAT_NV12 : XIAOTAI_FORMAT_H264, .width = mode->width, .height = mode->height};
    uint32_t alignment;
    xiaotai_err_t rc = camera_controls(xiaotai_board_selected()->ctx)->stream.open(&cfg, &camera.stream, &alignment);
    if (rc) return rc;
    camera.mode = *mode;
    return XIAOTAI_OK;
}

static xiaotai_err_t borrow(void *self, xiaotai_camera_frame_t *out)
{
    (void)self;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (!camera_owned() || !camera.mode.format || camera.buffer) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_buffer_t info = {.struct_size = sizeof(info)};
    xiaotai_err_t rc = camera_controls(xiaotai_board_selected()->ctx)->stream.acquire(camera.stream, &camera.buffer,
                                                     &camera.bytes, &info, 40);
    if (rc == XIAOTAI_ERR_TIMEOUT) return XIAOTAI_ERR_NOT_FOUND;
    if (rc) return rc;
    uint32_t key = 0;
    const xiaotai_camera_control_ops_t *io = camera_controls(xiaotai_board_selected()->ctx);
    if (!camera.bytes || !info.bytes || info.bytes > info.capacity ||
        info.width != camera.mode.width || info.height != camera.mode.height || info.x || info.y) {
        rc = XIAOTAI_ERR_INVALID_RESPONSE;
    } else if (camera.mode.format == XIAOTAI_CAMERA_H264) {
        rc = io->is_keyframe(camera.buffer, &key);
    } else if ((info.stride && info.stride != info.width) ||
               info.bytes != (uint64_t)info.width * info.height * 3u / 2u) {
        rc = XIAOTAI_ERR_INVALID_RESPONSE;
    }
    if (rc) {
        xiaotai_err_t released = io->stream.release(camera.buffer);
        if (!released) {
            camera.buffer = NULL;
            camera.bytes = NULL;
        }
        return released ? released : rc;
    }
    *out = (xiaotai_camera_frame_t){.data = camera.bytes, .size = info.bytes,
        .width = info.width, .height = info.height, .rows = info.height,
        .format = camera.mode.format, .captured_us = (int64_t)info.timestamp_us,
        .sequence = ++camera.sequence, .key = !!key};
    camera.loan = out;
    return XIAOTAI_OK;
}

static xiaotai_err_t release(void *self, xiaotai_camera_frame_t *frame)
{
    (void)self;
    if (!camera_owned() || !frame || camera.loan != frame || frame->data != camera.bytes) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t rc = camera_controls(xiaotai_board_selected()->ctx)->stream.release(camera.buffer);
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
    if (camera.buffer) {
        xiaotai_err_t rc = camera_controls(xiaotai_board_selected()->ctx)->stream.release(camera.buffer);
        if (rc) return rc;
        camera.buffer = NULL;
        camera.bytes = NULL;
    }
    xiaotai_err_t rc = camera_controls(xiaotai_board_selected()->ctx)->stream.close(camera.stream, UINT32_MAX);
    if (rc) return rc;
    camera.stream = NULL;
    camera.mode = (xiaotai_camera_mode_t){0};
    return XIAOTAI_OK;
}

const xiaotai_camera_t *xiaotai_managed_camera(void *ctx, size_t index)
{
    if (index || !camera_controls(ctx)) return NULL;
    /* Immutable descriptors may be queried concurrently. Do not change
     * the sensor limits for raw capture or infer rotation from mounting. */
    enum { WIDE = XIAOTAI_CAMERA_OUTPUT_1280X720, STANDARD = XIAOTAI_CAMERA_OUTPUT_960X720,
           PORTRAIT = XIAOTAI_CAMERA_OUTPUT_720X960 };
#define PART(bits) { \
    .desc = {.formats = XIAOTAI_CAMERA_H264 | XIAOTAI_CAMERA_NV12, .flags = (bits), \
             .max_width = XT_CAMERA_WIDTH, .max_fps = 15, \
             .max_height = ((bits) & PORTRAIT) && XT_CAMERA_HEIGHT < 960 ? 960 : XT_CAMERA_HEIGHT}, \
    .set_power = power, .open = camera_open, .close = camera_close, \
    .borrow = borrow, .release = release, .request_keyframe = request_keyframe }
    static const xiaotai_camera_t parts[] = {
        PART(0), PART(WIDE), PART(STANDARD), PART(PORTRAIT),
        PART(WIDE | STANDARD), PART(WIDE | PORTRAIT), PART(STANDARD | PORTRAIT), PART(WIDE | STANDARD | PORTRAIT)
    };
#undef PART
    uint8_t sizes = encoded_sizes(ctx);
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i)
        if (parts[i].desc.flags == sizes) return &parts[i];
    return NULL;
}
#endif /* XIAOTAI_HAL_INTEGRATED_AV */
