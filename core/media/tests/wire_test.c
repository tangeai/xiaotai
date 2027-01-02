// SPDX-License-Identifier: MIT
#include "camera_fixture.h"
#include "video_test_check.h"
#include "encoder_internal.h"
#include <pthread.h>
#include <string.h>

static const uint8_t key[] = {0, 0, 0, 1, 0x67, 66, 0, 30, 0x80, 0, 0, 1, 0x68, 1, 0x80, 0, 0, 1, 0x65, 0x80};
static const uint8_t delta[] = {0, 0, 1, 0x41, 0x80};
/* Minimal grey 320x240 JPEG. One quantizer, two one-symbol Huffman
 * tables and 300 MCUs of six zero DC differences and EOBs (450 bytes). */
static uint8_t image[2 + 69 + 40 + 19 + 14 + 450 + 2];
static void make_image(void)
{
    const uint8_t prefix[] = {255, 216, 255, 219, 0, 67, 0};
    const uint8_t tables[] = {255, 196, 0, 38, 0, 1, [22] = 16, 1, [39] = 0};
    const uint8_t scan[] = {255,  192, 0,   17,  8, 0,  240, 1, 64, 3, 1, 0x22, 0, 2, 0x11, 0, 3,
                            0x11, 0,   255, 218, 0, 12, 3,   1, 0,  2, 0, 3,    0, 0, 63,   0};
    memcpy(image, prefix, sizeof(prefix));
    memset(image + sizeof(prefix), 1, 64);
    memcpy(image + 71, tables, sizeof(tables));
    memcpy(image + 111, scan, sizeof(scan));
    image[sizeof(image) - 2] = 255;
    image[sizeof(image) - 1] = 217;
}

static bool available;
static unsigned starts, finishes, attempts, packets, delivered;
static int device;
static xiaotai_signal_t pending, proceed;

/* The camera worker identifies each loan by its monotonically increasing
 * ordinal. Only the loan held across stop may bypass the encoder. */
static unsigned stop_loan, encoded_loan, direct_returns;
static bool fenced;

static void borrowed_frame(void)
{
    assert(borrowed <= stop_loan);
    if (borrowed != stop_loan) return;
    xiaotai_signal_give(&pending);
    assert(xiaotai_signal_take(&proceed, 3000));
    fenced = true;
}

static void encoding_frame(void)
{
    assert(!fenced && encoded_loan != borrowed);
    encoded_loan = borrowed;
}

static void released_frame(void)
{
    if (fenced) {
        assert(borrowed == stop_loan && encoded_loan != borrowed);
        ++direct_returns;
    } else {
        assert(encoded_loan == borrowed);
    }
    /* Exactly one busy attempt, on the second H.264 input. */
    assert(borrowed == packets + (attempts >= 2) + direct_returns);
}

bool xiaotai_h264_available(void) { return available; }
bool xiaotai_jpeg_available(void) { return available; }

static unsigned expected_h264_bitrate = 1400000U;
static unsigned expected_h264_fps = 20U;

xiaotai_err_t xiaotai_h264_open(const xiaotai_h264_config_t *c, xiaotai_h264_encoder_t **out)
{
    CHECK(c->bitrate_bps == expected_h264_bitrate);
    assert(c->height == 238 && c->rows == 240 && c->fps == expected_h264_fps);
    *out = (void *)&device;
    ++starts;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_h264_encode(xiaotai_h264_encoder_t *e, const xiaotai_camera_frame_t *f, bool force,
                                  xiaotai_h264_packet_t *p)
{
    assert((void *)e == &device && f->format == XIAOTAI_CAMERA_YUV420_PAIRED);
    encoding_frame();
    ++attempts;
    xiaotai_delay_ms(1);
    if (attempts == 2) return XIAOTAI_ERR_BUSY;
    if (attempts == 4) {
        assert(!force);
        xiaotai_signal_give(&pending);
        assert(xiaotai_signal_take(&proceed, 3000));
    }
    if (attempts <= 6) assert(force == (attempts != 4));
    p->data = force ? key : delta;
    p->size = force ? sizeof key : sizeof delta;
    ++packets;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_h264_finish(xiaotai_h264_encoder_t *e)
{
    assert((void *)e == &device && borrowed == returned);
    ++finishes;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_jpeg_open_reserved(const xiaotai_jpeg_config_t *c, size_t capacity, xiaotai_jpeg_encoder_t **out)
{
    CHECK(c->width == 320 && c->height == 240 && c->quality == 78);
    CHECK(capacity == 320U * 240U && capacity >= sizeof image);
    *out = (void *)&device;
    ++starts;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_jpeg_encode(xiaotai_jpeg_encoder_t *e, const xiaotai_camera_frame_t *f, xiaotai_jpeg_packet_t *p)
{
    assert((void *)e == &device && f->format == XIAOTAI_CAMERA_YUV422);
    encoding_frame();
    *p = (xiaotai_jpeg_packet_t){image, sizeof image, 5};
    ++packets;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_jpeg_finish(xiaotai_jpeg_encoder_t *e)
{
    assert((void *)e == &device && borrowed == returned);
    ++finishes;
    return XIAOTAI_FAIL;
}

static xiaotai_frame_result_t receive(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(borrowed == returned + 1 && f->timestamp_ms == 42);
    if (g >= 4) {
        assert(f->format == XIAOTAI_FRAME_H264 && f->key);
        return XIAOTAI_FRAME_OK;
    }
    if (g == 3) {
        assert(f->format == XIAOTAI_FRAME_MJPEG && f->key && f->data == image && f->size == sizeof image);
        return XIAOTAI_FRAME_OK;
    }
    assert(g == 2 && f->format == XIAOTAI_FRAME_H264);
    ++delivered;
    assert(f->key == (delivered != 3));
    assert(f->data == (f->key ? key : delta) && f->size == (f->key ? sizeof key : sizeof delta));
    if (delivered == 1) return XIAOTAI_FRAME_AGAIN;
    if (delivered == 4) return XIAOTAI_FRAME_FAILED;
    return XIAOTAI_FRAME_OK;
}

static void *stop_stream(void *arg)
{
    uint64_t g = *(uint64_t *)arg;
    assert(xiaotai_media_stop(g, 0) == (g == 3 ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK));
    return NULL;
}

static void stop_during_borrow(uint64_t g)
{
    assert(xiaotai_signal_take(&pending, 3000));
    assert(borrowed == stop_loan && returned + 1 == borrowed);
    unsigned before = packets, direct = direct_returns;
    pthread_t controller;
    assert(!pthread_create(&controller, NULL, stop_stream, &g));
    int64_t end = xiaotai_time_us() + 3000000;
    xiaotai_frame_result_t result;
    do {
        assert(xiaotai_time_us() < end);
        result = xiaotai_media_take(g, XIAOTAI_FRAME_VIDEO, receive);
    } while (result == XIAOTAI_FRAME_AGAIN);
    assert(result == XIAOTAI_FRAME_INACTIVE);
    xiaotai_signal_give(&proceed);
    assert(!pthread_join(controller, NULL));
    assert(returned == stop_loan && borrowed == returned && direct_returns == direct + 1 && packets == before);
    fenced = false;
    stop_loan = returned + 2; /* Subsequent runs each deliver one packet. */
}

#include "../src/pipeline.h"
static bool down_available, decoding;
static uint8_t copy[6];
static bool supports(xiaotai_video_mode_t up, xiaotai_video_mode_t down)
{
    return down == XIAOTAI_VIDEO_MJPEG && up != XIAOTAI_VIDEO_MJPEG;
}
static xiaotai_media_status_t open_down(xiaotai_video_mode_t mode)
{
    assert(!decoding && mode == XIAOTAI_VIDEO_MJPEG);
    decoding = true;
    return XIAOTAI_MEDIA_OK;
}
static xiaotai_frame_result_t submit_down(const xiaotai_media_frame_t *f)
{
    assert(decoding && f->size == sizeof copy);
    memcpy(copy, f->data, sizeof copy);
    return XIAOTAI_FRAME_OK;
}
static xiaotai_err_t close_down(void)
{
    decoding = false;
    return XIAOTAI_OK;
}
const media_decoder_ops_t *media_decoder(void)
{
    static const media_decoder_ops_t ops = {supports, open_down, submit_down, close_down};
    return down_available ? &ops : NULL;
}

int main(void)
{
    camera_desc = (xiaotai_camera_desc_t){.formats = XIAOTAI_CAMERA_YUV420_PAIRED | XIAOTAI_CAMERA_JPEG,
        .max_width = 320, .max_height = 238, .row_align = 16, .max_fps = 30};
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_OFF);
    xiaotai_media_video_capabilities_t caps;
    assert(xiaotai_media_get_video_capabilities(NULL) == XIAOTAI_MEDIA_INVALID);
    assert(!xiaotai_media_get_video_capabilities(&caps) && !caps.up_mask && !caps.down_mask);
    assert(!caps.up_width && !caps.up_height && !caps.up_rotation_deg);
    assert(!xiaotai_hal_init());
    for (unsigned turns = 0; turns <= 4; ++turns) {
        camera_desc.rotation = turns;
        assert(!xiaotai_media_get_video_capabilities(&caps));
        assert(caps.up_width == 320 && caps.up_height == 238);
        assert(caps.up_rotation_deg == (turns < 4 ? turns * 90 : 0));
        assert(!powered && !opened && !starts);
    }
    camera_desc.rotation = 0;
    assert(!xiaotai_media_get_video_capabilities(&caps) && caps.up_mask == 4 && !caps.duplex_mask);
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_MJPEG);
    const xiaotai_camera_desc_t original = camera_desc;
    camera_desc.formats = XIAOTAI_CAMERA_YUV422;
    camera_desc.max_height = 240;
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_OFF);
    available = true;
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_MJPEG);
    camera_desc.max_width = 322;
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_OFF);
    camera_desc.max_width = 320;
    camera_desc.flags = XIAOTAI_CAMERA_FULL_RANGE;
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_OFF);
    camera_desc.flags = 0;
    camera_desc.max_height = 238;
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_OFF);
    camera_desc = original;
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_H264);
    camera_desc.row_align = 1;
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_MJPEG);
    camera_desc = original;
    down_available = true;
    assert(!xiaotai_media_get_video_capabilities(&caps));
    assert(caps.up_mask == 6 && caps.down_mask == 4 && caps.duplex_mask == 2 && !decoding);
    assert(!powered && !opened && !starts);
    available = false;
    assert(!xiaotai_signal_init(&pending) && !xiaotai_signal_init(&proceed));
    xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    assert(xiaotai_media_prepare(1, &cfg) == XIAOTAI_MEDIA_UNSUPPORTED);
    available = true;
    on_camera_borrow = borrowed_frame;
    on_camera_release = released_frame;
    stop_loan = 7; /* Five packets, one busy attempt, then the stop loan. */
    assert(!xiaotai_media_prepare(2, &cfg));
    assert(!xiaotai_media_enable_loopback(2, false, true));
    assert(!xiaotai_media_start(2));
    assert(!poll_video(2, receive) && delivered == 2);
    assert(xiaotai_signal_take(&pending, 3000));
    assert(!xiaotai_media_request_key(2));
    xiaotai_signal_give(&proceed);
    assert(!poll_video(2, receive));
    assert(poll_video(2, receive) == XIAOTAI_FRAME_FAILED);
    assert(!poll_video(2, receive));
    xiaotai_media_diagnostics_t d;
    assert(!xiaotai_media_finalize_loopback(2) && !xiaotai_media_get_diagnostics(2, &d));
    assert(d.video_loopback == XIAOTAI_LOOPBACK_FAIL && d.video_drops == 3);
    assert(d.raw_frames == 6 && d.raw_checked == d.raw_frames && d.raw_invalid == d.raw_checked);
    assert(d.encode_us > 0);
    assert(d.raw_width == 320 && d.raw_height == 238 && d.raw_bytes == 320 * 240 * 2);
    stop_during_borrow(2);
    assert(delivered == 5 && finishes == 1 && attempts == packets + 1);
    make_image();
    camera_desc.formats = XIAOTAI_CAMERA_YUV422;
    camera_desc.max_height = 240;
    camera_desc.max_fps = 0;
    cfg.video = xiaotai_media_get_preferred_video_mode();
    assert(cfg.video == XIAOTAI_VIDEO_MJPEG);
    assert(!xiaotai_media_prepare(3, &cfg) && !xiaotai_media_start(3));
    assert(!poll_video(3, receive));
    assert(!xiaotai_media_get_diagnostics(3, &d) && !d.video_loopback && !d.video_drops);
    stop_during_borrow(3);
    assert(starts == 2 && finishes == starts && !powered && opened == closed);
    camera_desc.formats = XIAOTAI_CAMERA_YUV420_PAIRED;
    camera_desc.max_height = 238;
    cfg.video = XIAOTAI_VIDEO_H264;
    expected_h264_bitrate = 2000000U;
    expected_h264_fps = 30U;
    for (unsigned g = 4; g <= 6; g++) {
        assert(!xiaotai_media_prepare_profile(g, &cfg, 0, XIAOTAI_H264_SELF_TEST));
        assert(!xiaotai_media_enable_loopback(g, false, true));
        assert(!xiaotai_media_start(g));
        assert(!poll_video(g, receive));
        uint8_t bytes[sizeof key];
        memcpy(bytes, key, sizeof key);
        if (g == 5) bytes[5] ^= 1;
        xiaotai_media_frame_t f = {XIAOTAI_FRAME_H264, bytes, sizeof bytes, 0, true};
        if (g == 6) f = (xiaotai_media_frame_t){XIAOTAI_FRAME_H264, delta, sizeof delta, 0, false};
        assert(!xiaotai_media_submit(g, &f));
        assert(!xiaotai_media_finalize_loopback(g));
        assert(!xiaotai_media_get_diagnostics(g, &d));
        assert(d.video_loopback == (g == 4 ? XIAOTAI_LOOPBACK_PASS : XIAOTAI_LOOPBACK_FAIL));
        stop_during_borrow(g);
    }
    assert(direct_returns == 5);
    cfg = (xiaotai_media_config_t){.down_video = XIAOTAI_VIDEO_MJPEG};
    assert(!xiaotai_media_prepare(7, &cfg) && decoding && !xiaotai_media_start(7));
    xiaotai_media_frame_t picture = {XIAOTAI_FRAME_MJPEG, jpeg, sizeof jpeg, 0, true};
    assert(!xiaotai_media_submit(7, &picture) && !memcmp(copy, jpeg, sizeof copy));
    picture.format = XIAOTAI_FRAME_H264;
    assert(xiaotai_media_submit(7, &picture) == XIAOTAI_FRAME_INVALID);
    assert(!xiaotai_media_stop(7, 0) && !decoding);
    assert(xiaotai_media_submit(7, &picture) == XIAOTAI_FRAME_INACTIVE);
    down_available = false;
    assert(xiaotai_media_prepare(8, &cfg) == XIAOTAI_MEDIA_UNSUPPORTED);

    /* Issue #160: verify LIVE profile bitrate (1.4 Mbps) and fps clamping (45->20, 10->10). */
    on_camera_borrow = NULL;
    on_camera_release = NULL;
    camera_desc = (xiaotai_camera_desc_t){.formats = XIAOTAI_CAMERA_YUV420_PAIRED,
        .max_width = 320, .max_height = 238, .row_align = 16, .max_fps = 45};
    cfg = (xiaotai_media_config_t){.video = XIAOTAI_VIDEO_H264};
    expected_h264_bitrate = 1400000U;
    expected_h264_fps = 20U;
    assert(!xiaotai_media_prepare(9, &cfg));
    assert(!xiaotai_media_stop(9, 0));

    camera_desc.max_fps = 10;
    expected_h264_bitrate = 1400000U;
    expected_h264_fps = 10U;
    assert(!xiaotai_media_prepare(10, &cfg));
    assert(!xiaotai_media_stop(10, 0));

    /* Native XIAOTAI_CAMERA_H264 passthrough takes priority over an independent H.264 encoder. */
    camera_desc = (xiaotai_camera_desc_t){.formats = XIAOTAI_CAMERA_H264 | XIAOTAI_CAMERA_YUV420_PAIRED,
        .max_width = 640, .max_height = 480, .row_align = 16, .max_fps = 20};
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_H264);
    const unsigned starts_before = starts;
    assert(!xiaotai_media_prepare(11, &cfg));
    assert(starts == starts_before);
    assert(!xiaotai_media_stop(11, 0));

    xiaotai_signal_deinit(&pending);
    xiaotai_signal_deinit(&proceed);
}
