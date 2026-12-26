// SPDX-License-Identifier: MIT
/* Public HAL contracts, without a running camera service or physical microphone. */
#include "xiaotai/board_ops.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/hal.h"
#include "managed_parts.h"
#include "av_driver.h"
#include "../src/panel_adapter.h"
#include "panel_driver.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/ui_surface.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static int opens, closes, opens_failed, read_index, discontinuity, next_pts;
static int flushes, volume, frames, inject, video_closed, video_started, power_loss;
static int frame_ready, last_sample, gain_seen, delay_seen, write_fail;

static int open_av(void) { ++opens; return opens_failed ? -EBUSY : 0; }
static int restore_error;
static int close_av(void) { ++closes; return restore_error; }
static int level(int v) { volume = v; return 0; }
static int flush(void) { ++flushes; return 0; }
static int pcm(int16_t *p, size_t cap, xt_audio_meta_t *info, int detect, int timeout_ms)
{
    assert(timeout_ms >= 0 && timeout_ms <= 40);
    assert(cap >= 160);
    if (power_loss) return -EAGAIN;
    if (discontinuity && read_index % 2) next_pts += 40000;
    info->pts_us = next_pts;
    next_pts += 10000;
    info->samples = 160;
    info->loud = detect ? 1 : 0;
    for (int i = 0; i < 160; ++i) p[i] = (int16_t)(read_index * 160 + i);
    ++read_index;
    return 0;
}
static int output(const int16_t *p, unsigned n, int gain, int ms)
{
    assert(n == 320);
    gain_seen = gain;
    delay_seen = ms;
    last_sample = p[319];
    return write_fail ? -ETIMEDOUT : 0;
}
static int start_video(int ratio) { video_started = ratio + 1; return inject ? -EIO : 0; }
static void stop_video(void) { ++video_closed; }
static int encoded(uint8_t *p, size_t cap, xt_video_meta_t *out, int key, int timeout_ms)
{
    assert(timeout_ms >= 0 && timeout_ms <= 40);
    if (!frame_ready) return -EAGAIN;
    assert(cap >= 16);
    *out = (xt_video_meta_t){.size = 16, .pts_us = 77, .key = key};
    memset(p, ++frames, 16);
    return 0;
}
static int raw(uint8_t *p) { memset(p, 1, XT_NV12_BYTES); return 0; }
static void raw_close(void) { ++video_closed; }
const xt_av_ops_t *xt_port_av(void)
{
    static const xt_av_ops_t ops = {
        .open = open_av, .close = close_av, .read = pcm, .write = output,
        .flush = flush, .volume = level, .video_open = start_video,
        .video = encoded, .video_close = stop_video, .nv12 = raw, .nv12_close = raw_close
    };
    return &ops;
}
int xt_panel_open(unsigned w, unsigned h) { return w == 720 && h == 720 ? 0 : -1; }
void xt_panel_close(void) {}
const char *xt_panel_error(void) { return ""; }
static int attempts, backlight, reject;
int xt_panel_brightness(int v)
{
    ++attempts;
    if (v > 100 || reject) return -1;
    backlight = v;
    return 0;
}
static const uint8_t *expected_row;
static unsigned rows_seen;
int xt_panel_present(unsigned x, unsigned y, unsigned w, unsigned h, const void *pixels)
{
    if (expected_row) {
        assert(!x && y == rows_seen && w == 1 && h == 1);
        assert(pixels == expected_row + 8u * rows_seen);
        ++rows_seen;
        return 0;
    }
    return !x && !y && w == 1 && h == 1 && pixels ? 0 : -1;
}
static int fail_touch, touch_more;
int xt_panel_touch(int *x, int *y, int *pressed, int *more)
{
    if (fail_touch) return fail_touch == 2 ? -EAGAIN : -1;
    *x = 19; *y = 53; *pressed = 1; *more = touch_more; return 0;
}

static xiaotai_err_t alternate_open(void *self) { return self ? XIAOTAI_OK : XIAOTAI_FAIL; }

static xiaotai_err_t alternate_touch(void *self, xiaotai_touch_point_t *pt, size_t capacity, size_t *count)
{
    assert(pt && capacity == 1 && count);
    ++*(int *)self;
    *pt = (xiaotai_touch_point_t){.x = 40, .y = 55};
    *count = 1;
    return XIAOTAI_OK;
}

static xiaotai_chip_cap_t broken;
static bool hide_discovery;
static xiaotai_chip_cap_t discovery;
static const xiaotai_chip_cap_t *malformed(uint32_t id)
{
    if (id == XIAOTAI_CHIP_DISCOVERY) return hide_discovery ? NULL : &discovery;
    return &broken;
}

/* Replace just one operation of the synthetic chip at a time. The real
 * stream code still owns every loan and job, including on failure. */
static const xiaotai_chip_cap_t *injected_query(uint32_t id)
{
    return id == broken.id ? &broken : xiaotai_chip_query(id);
}

static int bad_frame;
static xiaotai_err_t bad_acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan,
                                 const uint8_t **data, xiaotai_buffer_t *info, uint32_t ms)
{
    const xiaotai_camera_control_ops_t *real = xiaotai_chip_query(XIAOTAI_CHIP_CAMERA)->ops;
    xiaotai_err_t rc = real->stream.acquire(s, loan, data, info, ms);
    if (rc) return rc;
    switch (bad_frame) {
    case 1: ++info->x; break;
    case 2: ++info->y; break;
    case 3: --info->width; break;
    case 4: --info->height; break;
    case 5: ++info->stride; break;
    case 6: --info->bytes; break;
    case 7: info->stride = 0; break;
    }
    return XIAOTAI_OK;
}

static void *try_foreign_camera(void *arg)
{
    const xiaotai_camera_t *cam = arg;
    xiaotai_camera_frame_t frame = {0};
    assert(cam->set_power(cam->self, true) == XIAOTAI_ERR_INVALID_STATE);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_ERR_INVALID_STATE);
    assert(cam->close(cam->self) == XIAOTAI_ERR_INVALID_STATE);
    assert(cam->set_power(cam->self, false) == XIAOTAI_ERR_INVALID_STATE);
    return NULL;
}

static void test_nv12(const xiaotai_camera_t *cam)
{
    pthread_t other;
    assert(!pthread_create(&other, NULL, try_foreign_camera, (void *)cam));
    assert(!pthread_join(other, NULL));
    xiaotai_chip_query_t *query = xiaotai_board_selected()->ctx;
    broken = *xiaotai_chip_query(XIAOTAI_CHIP_CAMERA);
    xiaotai_camera_control_ops_t ops = *(const xiaotai_camera_control_ops_t *)broken.ops;
    ops.stream.acquire = bad_acquire;
    broken.ops = &ops;
    *query = injected_query;
    xiaotai_camera_frame_t frame = {.sequence = 99};
    for (bad_frame = 1; bad_frame <= 6; ++bad_frame) {
        assert(cam->borrow(cam->self, &frame) == XIAOTAI_ERR_INVALID_RESPONSE);
        assert(!frame.data && frame.sequence == 99);
    }
    assert(!cam->borrow(cam->self, &frame) && frame.size == XT_NV12_BYTES);
    assert(!cam->release(cam->self, &frame));
    *query = xiaotai_chip_query;
}

static int waits, cancels;
static xiaotai_err_t fail_wait(xiaotai_job_t *job, uint32_t ms, xiaotai_err_t *result, uint32_t *bytes)
{
    assert(job && ms == UINT32_MAX);
    if (!waits++) return XIAOTAI_ERR_TIMEOUT;
    const xiaotai_display_control_ops_t *real = xiaotai_chip_query(XIAOTAI_CHIP_DISPLAY)->ops;
    return real->stream.wait(job, ms, result, bytes);
}

static xiaotai_err_t fail_cancel(xiaotai_job_t *job, uint32_t ms)
{
    assert(job && ms == UINT32_MAX);
    ++cancels;
    return XIAOTAI_ERR_BUSY;
}

static void test_display_drain(const xiaotai_display_t *d, const xiaotai_rect_t *r, const void *pixels)
{
    xiaotai_chip_query_t *query = xiaotai_board_selected()->ctx;
    broken = *xiaotai_chip_query(XIAOTAI_CHIP_DISPLAY);
    xiaotai_display_control_ops_t ops = *(const xiaotai_display_control_ops_t *)broken.ops;
    ops.stream.wait = fail_wait;
    ops.stream.cancel = fail_cancel;
    broken.ops = &ops;
    *query = injected_query;
    assert(d->present(d->self, r, pixels) == XIAOTAI_ERR_TIMEOUT);
    assert(waits == 2 && cancels == 1);
    *query = xiaotai_chip_query;
}

static void test_stream_discovery(void)
{
    const xiaotai_board_ops_t *board = xiaotai_board_selected();
    assert(board && board->ctx);
    xiaotai_chip_query_t query = *(const xiaotai_chip_query_t *)board->ctx;
    assert(query && !query(UINT32_MAX));
    const xiaotai_chip_cap_t *pcm_cap = query(XIAOTAI_CHIP_PCM);
    const xiaotai_chip_cap_t *camera_cap = query(XIAOTAI_CHIP_CAMERA);
    const xiaotai_chip_cap_t *display_cap = query(XIAOTAI_CHIP_DISPLAY);
    assert(pcm_cap && pcm_cap->ops && pcm_cap->ops_size == sizeof(xiaotai_pcm_control_ops_t));
    assert(camera_cap && camera_cap->ops && camera_cap->ops_size == sizeof(xiaotai_camera_control_ops_t));
    assert(display_cap && display_cap->ops && display_cap->ops_size == sizeof(xiaotai_display_control_ops_t));
    xiaotai_chip_query_t bad = malformed;
    assert(!board->audio_input(NULL, 0));
    broken = *pcm_cap;
    hide_discovery = true;
    assert(!board->audio_input(&bad, 0));
    hide_discovery = false;
    discovery = *query(XIAOTAI_CHIP_DISCOVERY);
    /* Later optional families must not invalidate existing stream boards. */
    discovery.minor = 3;
    assert(!board->audio_input(&bad, 0));
    discovery.minor = 4;
    assert(board->audio_input(&bad, 0));
    discovery.minor = 5;
    assert(board->audio_input(&bad, 0));
    broken.limit = 0;
    assert(!board->audio_input(&bad, 0));
    broken = *pcm_cap;
    broken.struct_size--;
    assert(!board->audio_input(&bad, 0));
    broken = *pcm_cap;
    broken.ops_size--;
    assert(!board->audio_output(&bad, 0));
    broken = *camera_cap;
    assert(!board->audio_input(&bad, 0));
    ++broken.major;
    assert(!board->camera(&bad, 0));
    broken = *display_cap;
    broken.features = 0;
    assert(!board->display(&bad, 0));
    broken = *display_cap;
    broken.ops = NULL;
    assert(!board->display(&bad, 0));
    broken = *display_cap;
    xiaotai_display_control_ops_t missing = *(const xiaotai_display_control_ops_t *)display_cap->ops;
    missing.stream.wait = NULL;
    broken.ops = &missing;
    assert(!board->display(&bad, 0));
    assert(!opens);
}

int main(void)
{
    test_stream_discovery();
    /* Reject unsupported profiles and oversized display regions before
     * touching the private device. Unreturned inputs and output jobs fence close. */
    xiaotai_stream_config_t cfg = {.struct_size=sizeof(cfg), .mode=XIAOTAI_PCM_CAPTURE,
        .format=XIAOTAI_FORMAT_S16LE, .rate_hz=8000, .channels=1};
    xiaotai_stream_t *channel=NULL;
    uint32_t alignment=0;
    const xiaotai_pcm_ops_t *io=xiaotai_chip_query(XIAOTAI_CHIP_PCM)->ops;
    assert(io->open(&cfg,&channel,&alignment)==XIAOTAI_ERR_NOT_SUPPORTED && !channel && !opens);
    cfg.rate_hz=16000;
    assert(!io->open(&cfg,&channel,&alignment) && channel && alignment==2);
    xiaotai_loan_t *loan=NULL;
    const uint8_t *payload=NULL;
    xiaotai_buffer_t packet={.struct_size=sizeof(packet)};
    assert(!io->acquire(channel,&loan,&payload,&packet,40) && loan && payload && packet.bytes==320);
    assert(packet.capacity <= xiaotai_chip_query(XIAOTAI_CHIP_PCM)->limit);
    assert(io->close(channel,0)==XIAOTAI_ERR_BUSY);
    assert(!io->release(loan) && io->release(loan));
    assert(!io->close(channel,0));
    cfg.mode=XIAOTAI_PCM_PLAYBACK;
    assert(!io->open(&cfg,&channel,&alignment));
    int16_t silence[320]={0};
    packet=(xiaotai_buffer_t){.struct_size=sizeof(packet),.bytes=sizeof(silence),.capacity=sizeof(silence)};
    xiaotai_job_t *job=NULL;
    assert(!io->submit(channel,(const uint8_t *)silence,&packet,NULL,NULL,0,&job) && job);
    assert(io->close(channel,0)==XIAOTAI_ERR_BUSY);
    assert(!io->cancel(job,0) && io->cancel(job,0));
    assert(!io->close(channel,0));
    assert(!io->open(&cfg,&channel,&alignment));
    restore_error = -EAGAIN;
    int before = closes;
    assert(io->close(channel,UINT32_MAX) == XIAOTAI_ERR_TIMEOUT);
    assert(closes == before + 1);
    xiaotai_stream_t *blocked = NULL;
    cfg.mode = XIAOTAI_PCM_CAPTURE;
    assert(io->open(&cfg,&blocked,&alignment) == XIAOTAI_ERR_BUSY && !blocked);
    assert(!io->close(channel,0) && closes == before + 1);
    restore_error = 0;
    opens=closes=read_index=next_pts=0;
    assert(!xiaotai_hal_audio_input(0));
    uint32_t available = 0;
    xiaotai_live_display_t input;
    assert(xiaotai_hal_live_prepare(NULL, &input) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_live_prepare(&available, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_hal_live_prepare(&available, &input) && input.poll);
    const uint32_t needs = XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_PCM_IN | XIAOTAI_NEED_AUDIO_OUT |
        XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_CAMERA | XIAOTAI_NEED_TOUCH | XIAOTAI_NEED_DISPLAY;
    assert((xiaotai_hal_needs() & needs) == needs);
    assert((available & needs) == needs);
    assert(!xiaotai_hal_audio_input(1) && !xiaotai_hal_camera(1) && !xiaotai_hal_display(1));
    const xiaotai_audio_input_t *mic = xiaotai_hal_audio_input(0);
    const xiaotai_audio_output_t *spk = xiaotai_hal_audio_output(0);
    assert(mic && spk && mic->info.group == spk->info.group && mic->desc.rate_hz == 16000);
    _Alignas(4) int16_t p[320];
    size_t size;
    assert(mic->read(mic->self, p, sizeof p, &size) == XIAOTAI_ERR_INVALID_STATE);
    assert(mic->read(mic->self, NULL, 0, &size) == XIAOTAI_ERR_INVALID_ARG);
    assert(mic->read(mic->self, p, sizeof p, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(spk->write(spk->self, NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_audio_write_timed(spk, NULL, sizeof p, 1) == XIAOTAI_ERR_INVALID_ARG);
    opens_failed = 1;
    assert(mic->open(mic->self) == XIAOTAI_ERR_BUSY);
    assert(spk->open(spk->self) == XIAOTAI_ERR_BUSY);
    opens_failed = 0;
    assert(!mic->open(mic->self) && !spk->open(spk->self));
    assert(mic->open(mic->self) == XIAOTAI_ERR_INVALID_STATE);
    assert(spk->open(spk->self) == XIAOTAI_ERR_INVALID_STATE);
    assert(opens == 3 && !closes);
    xiaotai_audio_read_info_t meta = {.timestamp_us = 123};
    assert(xiaotai_hal_audio_read_info(mic, &meta) == XIAOTAI_ERR_INVALID_STATE && meta.timestamp_us == 123);
    assert(xiaotai_hal_audio_read_info(NULL, &meta) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_audio_read_info(mic, NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_audio_input_t other_mic = *mic;
    assert(xiaotai_hal_audio_read_info(&other_mic, &meta) == XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_audio_output_t other_speaker = *spk;
    assert(xiaotai_hal_audio_discard(&other_speaker) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_hal_audio_write_timed(&other_speaker, p, sizeof p, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!mic->read(mic->self, p, sizeof p, &size) && size == sizeof p && p[319] == 319);
    assert(!xiaotai_hal_audio_read_info(mic, &meta));
    assert(meta.timestamp_us == 0 && meta.loud && meta.observation == XIAOTAI_OK);
    meta.timestamp_us = 123;
    assert(xiaotai_hal_audio_read_info(mic, &meta) == XIAOTAI_ERR_INVALID_STATE && meta.timestamp_us == 123);
    assert(!spk->write(spk->self, p, sizeof p) && !last_sample);
    assert(!spk->set_enabled(spk->self, true));
    assert(!xiaotai_hal_audio_write_timed(spk, p, sizeof p, 20));
    assert(last_sample == 319 && !gain_seen && delay_seen == 20);
    assert(!spk->set_muted(spk->self, true));
    assert(!flushes);
    assert(!spk->write(spk->self, p, sizeof p) && flushes == 1 && !last_sample);
    assert(!spk->set_muted(spk->self, false) && !spk->set_enabled(spk->self, false));
    assert(flushes == 1);
    assert(!spk->write(spk->self, p, sizeof p) && flushes == 2 && !last_sample);
    assert(!spk->set_enabled(spk->self, true));
    assert(spk->write(spk->self, (uint8_t *)p + 1, 2) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_audio_write_timed(spk, (uint8_t *)p + 1, 2, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(!spk->set_volume(spk->self, 72) && volume == 72);
    assert(spk->set_volume(spk->self, 101) && volume == 72);
    write_fail = 1;
    assert(spk->write(spk->self, p, sizeof p) == XIAOTAI_ERR_TIMEOUT);
    discontinuity = 1;
    assert(mic->read(mic->self, p, sizeof p, &size) && size == 0);
    discontinuity = 0;
    assert(!mic->read(mic->self, p, sizeof p, &size) && p[0] == 480);
    power_loss = 1;
    assert(mic->read(mic->self, p, sizeof p, &size) == XIAOTAI_ERR_TIMEOUT && !size);
    assert(xiaotai_hal_audio_read_info(mic, &meta) == XIAOTAI_ERR_INVALID_STATE && meta.timestamp_us == 123);
    power_loss = 0;
    assert(!mic->read(mic->self, p, sizeof p, &size));
    assert(mic->read(mic->self, p, 1, &size) == XIAOTAI_ERR_INVALID_SIZE);
    assert(xiaotai_hal_audio_read_info(mic, &meta) == XIAOTAI_ERR_INVALID_STATE && meta.timestamp_us == 123);

    const xiaotai_camera_t *cam = xiaotai_hal_camera(0);
    xiaotai_camera_mode_t mode = {.width=960, .height=720, .format=XIAOTAI_CAMERA_H264, .fps=15};
    assert(cam->request_keyframe && cam->request_keyframe(cam->self) == XIAOTAI_ERR_INVALID_STATE);
    assert(cam->open(cam->self, &mode));
    assert(!cam->set_power(cam->self, true));
    inject = 1;
    assert(cam->open(cam->self, &mode) == XIAOTAI_FAIL);
    assert(!cam->close(cam->self));
    inject = 0;
    assert(cam->desc.max_fps == 15);
    mode.fps = 60;
    assert(!cam->open(cam->self, &mode) && video_started == 2);
    xiaotai_camera_frame_t f, other;
    assert(cam->borrow(cam->self, &f) == XIAOTAI_ERR_NOT_FOUND);
    frame_ready = 1;
    assert(cam->request_keyframe && !cam->request_keyframe(cam->self));
    assert(!cam->borrow(cam->self, &f) && f.size == 16 && f.data[0] == 1 && f.key);
    other = f;
    assert(cam->borrow(cam->self, &other) && cam->release(cam->self, &other));
    assert(cam->close(cam->self) && !video_closed);
    assert(!cam->release(cam->self, &f) && !f.data && cam->release(cam->self, &f));
    assert(!cam->close(cam->self) && video_closed == 1);
    assert(!cam->set_power(cam->self, false));
    assert(!mic->close(mic->self) && !closes);
    assert(!spk->close(spk->self) && closes == 1);
    mode = (xiaotai_camera_mode_t){.width=640, .height=480, .format=XIAOTAI_CAMERA_NV12};
    assert(!cam->set_power(cam->self, true));
    mode.width = 638;
    assert(cam->open(cam->self, &mode) == XIAOTAI_ERR_NOT_SUPPORTED);
    mode.width = 639;
    assert(cam->open(cam->self, &mode) == XIAOTAI_ERR_NOT_SUPPORTED);
    mode.width = 640;
    assert(!cam->open(cam->self, &mode));
    assert(cam->request_keyframe(cam->self) == XIAOTAI_ERR_NOT_SUPPORTED);
    test_nv12(cam);
    assert(!cam->borrow(cam->self, &f) && f.size == XT_NV12_BYTES && !f.key);
    assert(!cam->release(cam->self, &f) && !cam->close(cam->self) && video_closed == 2);
    assert(!cam->set_power(cam->self, false));
    /* A completed close can still report failure to restore the previous
     * owner. This is distinct from a BUSY close with an outstanding loan. */
    const int failures[] = {-EAGAIN, -EIO, -EBUSY};
    for (unsigned i = 0; i < 3; ++i) {
        assert(!mic->open(mic->self) && !spk->open(spk->self));
        restore_error = failures[i];
        if (i % 2) {
            assert(!mic->close(mic->self));
            assert(spk->close(spk->self) == XIAOTAI_FAIL);
        } else {
            assert(!spk->close(spk->self));
            assert(mic->close(mic->self) == (i ? XIAOTAI_FAIL : XIAOTAI_ERR_TIMEOUT));
        }
        restore_error = 0;
        int released = closes;
        assert(!spk->close(spk->self) && !mic->close(mic->self) && closes == released);
        assert(!spk->open(spk->self) && !mic->open(mic->self));
        assert(!spk->close(spk->self) && !mic->close(mic->self) && closes == released + 1);
    }
    puts("integrated audio: busy loans retained, detached channels reopen after failed OEM restore");
    const xiaotai_display_t *d = xiaotai_hal_display(0);
    xiaotai_touch_point_t pt;
    xiaotai_rect_t area = {.width=1, .height=1};
    assert(!d->open(d->self, NULL));
    xiaotai_rect_t invalid={.x=719,.y=0,.width=2,.height=1};
    assert(d->present(d->self,&invalid,p)==XIAOTAI_ERR_INVALID_ARG);
    assert(d->desc.buffer_align == 4);
    assert(d->present(d->self, &area, (const uint8_t *)p+1) == XIAOTAI_ERR_INVALID_ARG);
    const xiaotai_rect_t bad[] = {
        {0,0,0,1}, {0,0,1,0}, {UINT16_MAX,0,1,1}, {0,UINT16_MAX,1,1},
        {1,0,d->desc.width,1}, {0,1,1,d->desc.height},
    };
    for (size_t i=0; i<sizeof bad/sizeof bad[0]; ++i)
        assert(d->present(d->self,&bad[i],p)==XIAOTAI_ERR_INVALID_ARG);
    test_display_drain(d, &area, p);
    assert(!d->present(d->self, &area, p));
    assert(!d->desc.touch && !d->read_touch);
    const xiaotai_touch_t *finger = xiaotai_hal_touch(0);
    assert(finger && !finger->open(finger->self));
    assert(!finger->read(finger->self, &pt, 1, &size) && size == 1 && pt.x == 19 && pt.y == 53);
    fail_touch = 2;
    assert(!finger->read(finger->self, &pt, 1, &size) && size == 1 && pt.x == 19 && pt.y == 53);
    fail_touch = 0;
    assert(d->set_backlight(d->self, 101) == XIAOTAI_ERR_INVALID_ARG);
    xt_hal_panel_close();
    xiaotai_ui_surface_t surface;
    assert(!xiaotai_live_surface_open(&surface));
    assert(surface.version == XIAOTAI_UI_SURFACE_VERSION && surface.size == sizeof(surface));
    assert(surface.pixel_format == XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 && surface.width == 720 &&
           surface.height == 720 && (surface.flags & XIAOTAI_UI_SURFACE_HAS_TOUCH));
    xiaotai_live_input_t sample = {0};
    assert(!input.poll(&sample) && sample.down && sample.x == 19 && sample.y == 53);
    touch_more = 1;
    assert(!input.poll(&sample) && sample.down && (sample.keys & XIAOTAI_LIVE_INPUT_MORE));
    touch_more = 0;
    fail_touch = 1;
    assert(input.poll(&sample) && sample.down); /* error leaves the output untouched */
    xiaotai_ui_surface_rect_t rect = {.width=1,.height=1};
    xiaotai_ui_surface_buffer_t src = {.pixels=p,.width=1,.height=1,.size_bytes=4,
        .pixel_format=XIAOTAI_UI_SURFACE_PIXEL_XRGB8888};
    assert(!surface.ops.present(surface.ctx, &rect, &src));
    src.size_bytes = 3;
    assert(surface.ops.present(surface.ctx, &rect, &src) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    src.size_bytes = 4;
    src.stride_bytes = 8;
    assert(surface.ops.present(surface.ctx, &rect, &src) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    src.size_bytes = 16;
    src.height = rect.height = 2;
    assert(surface.buffer_align == 4 && surface.transfer_pixels == d->desc.transfer_pixels);
    src.stride_bytes = 5;
    assert(surface.ops.present(surface.ctx, &rect, &src) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    src.stride_bytes = 8;
    src.pixels = (uint8_t *)p + 1;
    assert(surface.ops.present(surface.ctx, &rect, &src) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    src.pixels = p;
    assert(!rows_seen);
    expected_row = src.pixels;
    assert(!surface.ops.present(surface.ctx, &rect, &src) && rows_seen == 2);
    expected_row = NULL;
    src.stride_bytes = 0;
    rect.height = src.height = surface.strip_rows + 1;
    src.size_bytes = 4u * rect.height;
    assert(surface.ops.present(surface.ctx, &rect, &src) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    rect.height = src.height = 1;
    src.size_bytes = 4;
    rect.x = surface.width;
    assert(surface.ops.present(surface.ctx, &rect, &src) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    rect.x = 0;
    fail_touch = 0;
    assert(!input.poll(&sample) && sample.down);
    assert(surface.ops.set_backlight(surface.ctx, 101) == XIAOTAI_UI_SURFACE_ERR_INVALID_ARG);
    assert(!attempts);
    assert(!surface.ops.set_backlight(surface.ctx, 70));
    assert(attempts == 1 && backlight == 70);
    assert(!surface.ops.set_backlight(surface.ctx, 70));
    assert(attempts == 1);
    reject = 1;
    xt_hal_panel_sync(40, 1000);
    reject = 0;
    xt_hal_panel_sync(40, 5999);
    assert(attempts == 2 && backlight == 70);
    xt_hal_panel_sync(40, 6000);
    assert(attempts == 3 && backlight == 40);
    assert(!surface.ops.set_backlight(surface.ctx, 0) && !backlight);
    assert(!surface.ops.set_backlight(surface.ctx, 1) && backlight == 1);
    assert(!surface.ops.set_backlight(surface.ctx, 100) && backlight == 100);
    xiaotai_live_surface_close();
    assert(surface.ops.set_backlight(surface.ctx, 90) == XIAOTAI_UI_SURFACE_ERR_INVALID_STATE);
    assert(surface.ops.present(surface.ctx, &rect, &src) == XIAOTAI_UI_SURFACE_ERR_INVALID_STATE);
    assert(attempts == 6);
    const xiaotai_touch_t *independent = xiaotai_hal_touch(0);
    assert(independent && !xiaotai_hal_touch(1));
    assert(independent->open && independent->read && !independent->open(independent->self));
    assert(independent->desc.width == d->desc.width && independent->desc.height == d->desc.height);
    assert(!independent->read(independent->self, &pt, 1, &size) && size == 1 && pt.x == 19 && pt.y == 53);
    if (independent->close) assert(!independent->close(independent->self));
    assert(xt_hal_surface_open(&(xiaotai_touch_t){0}, &surface) < 0);
    fail_touch = 1;
    assert(!xt_hal_surface_open(NULL, &surface));
    assert(!(surface.flags & XIAOTAI_UI_SURFACE_HAS_TOUCH));
    assert(!input.poll(&sample) && !sample.down && !sample.keys);
    assert(!surface.ops.present(surface.ctx, &rect, &src));
    xiaotai_live_surface_close();
    int samples = 0;
    const xiaotai_touch_t pointer = {.self = &samples, .open = alternate_open, .read = alternate_touch};
    assert(!xt_hal_surface_open(&pointer, &surface));
    assert(!input.poll(&sample) && sample.down && !sample.keys);
    assert(samples == 1 && sample.x == 40 && sample.y == 55);
    xiaotai_live_surface_close();
    assert(input.poll(&sample) == XIAOTAI_ERR_INVALID_STATE && samples == 1);
    puts("integrated HAL: independent touch, read failure, display-only and replacement passed");
    puts("integrated HAL: backlight snapshot, retry and display close passed");
    puts("integrated HAL: grouped PCM, discontinuity, AVC/NV12 loans and display passed");
    return 0;
}
