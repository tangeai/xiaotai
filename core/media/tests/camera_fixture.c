// SPDX-License-Identifier: MIT
#include "camera_fixture.h"

unsigned borrowed, returned, powered, opened, closed;
bool fail_open, terminal_open;
atomic_bool fail_close, fail_release;
void (*on_camera_borrow)(void);
void (*on_camera_release)(void);
xiaotai_err_t (*on_camera_fill)(xiaotai_camera_frame_t *frame);
const uint8_t jpeg[] = {255, 216, 1, 2, 255, 217};
static xiaotai_camera_mode_t mode;
xiaotai_camera_desc_t camera_desc;
static _Alignas(16) uint8_t raw[320 * 240 * 2];
static xiaotai_task_t owner;
#ifdef CAMERA_TEST_CLOCK
/* Advance only the capture worker's clock. Test deadlines still use real time. */
bool use_camera_clock;
static _Thread_local int64_t camera_us;
int64_t __real_xiaotai_time_us(void);

int64_t __wrap_xiaotai_time_us(void)
{
    return camera_us ? camera_us : __real_xiaotai_time_us();
}

void __real_xiaotai_delay_ms(uint32_t ms);
void __wrap_xiaotai_delay_ms(uint32_t ms)
{
    if (camera_us) camera_us += (int64_t)ms * 1000;
    else __real_xiaotai_delay_ms(ms);
}

bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms)
{
    /* Only advance scheduled capture sleeps. With a loan outstanding,
     * a timed publication wait still needs the real polling task to run. */
    if (!camera_us || !ms || ms == XIAOTAI_WAIT_FOREVER || borrowed != returned)
        return __real_xiaotai_signal_take(signal, ms);
    if (__real_xiaotai_signal_take(signal, 0)) return true;
    camera_us += (int64_t)ms * 1000;
    return false;
}
#endif

static xiaotai_err_t power(void *p, bool on)
{
    (void)p;
#ifdef CAMERA_TEST_CLOCK
    camera_us = on && use_camera_clock ? __real_xiaotai_time_us() : 0;
#endif
    if (on) {
        assert(!powered);
        ++powered;
        assert(!xiaotai_task_borrow_current(&owner));
    } else {
        assert(powered && opened == closed && xiaotai_task_is_current(&owner));
        --powered;
    }
    return XIAOTAI_OK;
}
static xiaotai_err_t start(void *p, const xiaotai_camera_mode_t *m)
{
    (void)p;
    assert(powered && xiaotai_task_is_current(&owner));
    ++opened;
    mode = *m;
    if (terminal_open) return XIAOTAI_ERR_INVALID_STATE;
    return fail_open ? XIAOTAI_FAIL : XIAOTAI_OK;
}
static xiaotai_err_t stop(void *p)
{
    (void)p;
    assert(borrowed == returned && xiaotai_task_is_current(&owner));
    ++closed;
    return atomic_load(&fail_close) ? XIAOTAI_FAIL : XIAOTAI_OK;
}
static xiaotai_err_t borrow(void *p, xiaotai_camera_frame_t *frame)
{
    (void)p;
    assert(borrowed == returned && xiaotai_task_is_current(&owner));
    ++borrowed;
    void (*borrow_cb)(void) = on_camera_borrow;
    if (borrow_cb) borrow_cb();
    if (camera_desc.formats) {
        *frame = (xiaotai_camera_frame_t){.data = raw, .size = sizeof raw, .width = mode.width,
            .height = mode.height, .rows = 240, .format = mode.format, .captured_us = 42000};
    } else {
        *frame =
            (xiaotai_camera_frame_t){.data = jpeg, .size = sizeof jpeg, .format = mode.format, .captured_us = 42000};
    }
    xiaotai_err_t (*fill_cb)(xiaotai_camera_frame_t *) = on_camera_fill;
    if (fill_cb) {
        xiaotai_err_t fill_err = fill_cb(frame);
        if (fill_err != XIAOTAI_OK) {
            --borrowed;
            return fill_err;
        }
    }
    return XIAOTAI_OK;
}
static xiaotai_err_t release(void *p, xiaotai_camera_frame_t *f)
{
    (void)p;
    assert(f->data == (camera_desc.formats ? raw : jpeg) && borrowed == returned + 1 && xiaotai_task_is_current(&owner));
    void (*release_cb)(void) = on_camera_release;
    if (release_cb) release_cb();
    ++returned;
    return atomic_load(&fail_release) ? XIAOTAI_FAIL : XIAOTAI_OK;
}
static const xiaotai_camera_t *camera(void *p, size_t i)
{
    (void)p;
    static xiaotai_camera_t c = {
        .desc = {.formats = XIAOTAI_CAMERA_JPEG | XIAOTAI_CAMERA_YUV422, .max_width = 2, .max_height = 2},
        .set_power = power,
        .open = start,
        .close = stop,
        .borrow = borrow,
        .release = release};
    if (camera_desc.formats) c.desc = camera_desc;
    return i ? NULL : &c;
}
#ifdef CAMERA_TEST_PLAYOUT
static xiaotai_err_t speaker_ok(void *p) { (void)p; return XIAOTAI_OK; }
static xiaotai_err_t speaker_volume(void *p, uint8_t v) { (void)p; (void)v; return XIAOTAI_OK; }
static xiaotai_err_t speaker_write(void *p, void *data, size_t n)
{
    (void)p;
    (void)data;
    (void)n;
    xiaotai_delay_ms(5);
    return XIAOTAI_OK;
}

static const xiaotai_audio_output_t *speaker(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_output_t out = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 160, .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
        .open = speaker_ok, .close = speaker_ok, .write = speaker_write, .set_volume = speaker_volume,
    };
    return i ? NULL : &out;
}
#endif

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {
        .camera = camera,
#ifdef CAMERA_TEST_PLAYOUT
        .audio_output = speaker,
#endif
    };
    return &board;
}

xiaotai_frame_result_t poll_video(uint64_t g, xiaotai_frame_sink_t sink)
{
    int64_t end = xiaotai_time_us() + 3000000;
    xiaotai_frame_result_t r;
    do {
        assert(xiaotai_time_us() < end);
        r = xiaotai_media_take(g, XIAOTAI_FRAME_VIDEO, sink);
    } while (r == XIAOTAI_FRAME_AGAIN);
    return r;
}
