// SPDX-License-Identifier: MIT
#include "../src/pipeline.h"
#include "xiaotai/board_ops.h"
#include <pthread.h>
#include <string.h>
#undef NDEBUG
#include <assert.h>

enum { VIDEO_BYTES = 256 * 1024, AUDIO_BYTES = 64 * 1024 };
static uint8_t image[VIDEO_BYTES + 1], audio[XIAOTAI_PCMA_UP_BYTES];
static size_t length;
static uint64_t generation;
static xiaotai_signal_t allocating, resume;
static bool fail_alloc, pause_alloc, reject_audio, consumed;

/* Watch only the polling task's take allocations. A blocked allocation
 * resumes only after the control task has checked and freed the old FIFO. */
static _Thread_local bool taking;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    void *ptr;
    size_t bytes;
} copies[258];
static size_t live, bytes, calls;

void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void __real_xiaotai_mem_free(void *p);
void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    if (!taking) return __real_xiaotai_mem_alloc(kind, size);
    ++calls;
    if (fail_alloc) return NULL;
    if (pause_alloc) {
        xiaotai_signal_give(&allocating);
        assert(xiaotai_signal_take(&resume, 3000));
    }
    void *p = __real_xiaotai_mem_alloc(kind, size);
    pthread_mutex_lock(&lock);
    assert(p && live < sizeof copies / sizeof copies[0]);
    copies[live].ptr = p;
    copies[live++].bytes = size;
    bytes += size;
    pthread_mutex_unlock(&lock);
    return p;
}
void __wrap_xiaotai_mem_free(void *p)
{
    pthread_mutex_lock(&lock);
    for (size_t i = 0; i < live; ++i) {
        if (copies[i].ptr != p) continue;
        bytes -= copies[i].bytes;
        copies[i] = copies[--live];
        break;
    }
    pthread_mutex_unlock(&lock);
    __real_xiaotai_mem_free(p);
}

static xiaotai_err_t ok(void *p)
{
    (void)p;
    return XIAOTAI_OK;
}
static xiaotai_err_t power(void *p, bool on)
{
    (void)on;
    return ok(p);
}
static xiaotai_err_t open_camera(void *p, const xiaotai_camera_mode_t *m)
{
    (void)m;
    return ok(p);
}
static xiaotai_err_t borrow(void *p, xiaotai_camera_frame_t *raw)
{
    *raw = (xiaotai_camera_frame_t){.data = image, .size = length, .format = XIAOTAI_CAMERA_JPEG};
    return ok(p);
}
static xiaotai_err_t release(void *p, xiaotai_camera_frame_t *raw)
{
    (void)raw;
    return ok(p);
}
static const xiaotai_camera_t *camera(void *p, size_t i)
{
    (void)p;
    static const xiaotai_camera_t c = {.desc = {.formats = XIAOTAI_CAMERA_JPEG, .max_width = 2, .max_height = 2},
                                       .open = open_camera,
                                       .close = ok,
                                       .set_power = power,
                                       .borrow = borrow,
                                       .release = release};
    return i ? NULL : &c;
}
static xiaotai_err_t record(void *p, void *data, size_t n, size_t *got)
{
    memset(data, 0, n);
    *got = n;
    xiaotai_delay_ms(1);
    return ok(p);
}
static const xiaotai_audio_input_t *mic(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_input_t m = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16, .roles = {XIAOTAI_CHANNEL_MIC}},
        .info = {.read_timeout_ms = 100},
        .open = ok,
        .close = ok,
        .read = record};
    return i ? NULL : &m;
}
const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.audio_input = mic, .camera = camera};
    return &board;
}

static void start(size_t size, bool enable)
{
    assert(!live && !bytes);
    length = size;
    image[0] = image[size - 2] = 255;
    image[1] = 216;
    image[size - 1] = 217;
    const xiaotai_media_config_t cfg = {
        .video = XIAOTAI_VIDEO_MJPEG, .capture = true, .transmit = true, .decode_audio = true};
    assert(!xiaotai_media_prepare(++generation, &cfg));
    if (enable) assert(!xiaotai_media_enable_loopback(generation, true, true));
    assert(!xiaotai_media_start(generation));
}
static void stop(void)
{
    assert(!xiaotai_media_stop(generation, 0));
    assert(!live && !bytes);
}
static xiaotai_media_diagnostics_t snapshot(void)
{
    xiaotai_media_diagnostics_t d;
    assert(!xiaotai_media_get_diagnostics(generation, &d));
    return d;
}
static xiaotai_frame_result_t sink(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == generation);
    consumed = true;
    if (f->format == XIAOTAI_FRAME_PCMA) {
        if (reject_audio) return XIAOTAI_FRAME_AGAIN;
        memcpy(audio, f->data, sizeof audio);
    } else
        assert(f->key && f->size == length);
    return XIAOTAI_FRAME_OK;
}
static void take(xiaotai_frame_kind_t kind)
{
    int64_t end = xiaotai_time_us() + 3000000;
    xiaotai_frame_result_t r;
    consumed = false;
    taking = true;
    do {
        assert(xiaotai_time_us() < end);
        r = xiaotai_media_take(generation, kind, sink);
        if (r == XIAOTAI_FRAME_AGAIN) xiaotai_delay_ms(1);
    } while (!consumed && r == XIAOTAI_FRAME_AGAIN);
    taking = false;
    assert(consumed && r == (reject_audio ? XIAOTAI_FRAME_AGAIN : XIAOTAI_FRAME_OK));
}
static void send_video(void)
{
    xiaotai_media_frame_t f = {XIAOTAI_FRAME_MJPEG, image, length, 0, true};
    assert(!xiaotai_media_submit(generation, &f));
}
static void video_failed(void)
{
    assert(snapshot().video_loopback == XIAOTAI_LOOPBACK_FAIL && !live && !bytes);
    size_t before = calls;
    take(XIAOTAI_FRAME_VIDEO);
    send_video();
    assert(calls == before && !live && !bytes && snapshot().video_loopback == XIAOTAI_LOOPBACK_FAIL);
}
static void *poller(void *arg)
{
    (void)arg;
    take(XIAOTAI_FRAME_VIDEO);
    return NULL;
}
int main(void)
{
    /* Fixed 160-byte audio reaches the frame cap before the byte cap.
     * Exercise the exact byte boundary and overflow at admission too. */
    assert(media_copy_fits(XIAOTAI_FRAME_AUDIO, 1, 100, AUDIO_BYTES - 100 - sizeof(expected_t)));
    assert(!media_copy_fits(XIAOTAI_FRAME_AUDIO, 1, 101, AUDIO_BYTES - 100 - sizeof(expected_t)));
    assert(!media_copy_fits(XIAOTAI_FRAME_VIDEO, 0, 0, SIZE_MAX));
    assert(!media_copy_fits(XIAOTAI_FRAME_AUDIO, 0, SIZE_MAX, 1));
    assert(!xiaotai_hal_init());
    assert(!xiaotai_signal_init(&allocating) && !xiaotai_signal_init(&resume));
    start(65536, true);
    for (unsigned i = 0; i < 128; i++)
        take(XIAOTAI_FRAME_VIDEO);
    assert(calls == 3); /* The fourth payload alone would fit, its header would not. */
    video_failed();
    stop();

    start(VIDEO_BYTES - sizeof(expected_t), true);
    take(XIAOTAI_FRAME_VIDEO);
    assert(live == 1 && bytes == VIDEO_BYTES);
    send_video();
    assert(!live && !bytes && snapshot().video_loopback == XIAOTAI_LOOPBACK_PASS);
    send_video();
    video_failed();
    stop();

    start(VIDEO_BYTES - sizeof(expected_t) + 1, true);
    size_t before = calls;
    take(XIAOTAI_FRAME_VIDEO);
    assert(calls == before);
    video_failed();
    stop();

    start(8, true);
    take(XIAOTAI_FRAME_AUDIO);
    for (unsigned i = 0; i < 8; i++)
        take(XIAOTAI_FRAME_VIDEO);
    assert(live == 9);
    before = calls;
    take(XIAOTAI_FRAME_VIDEO);
    assert(calls == before && live == 1);
    xiaotai_media_frame_t f = {XIAOTAI_FRAME_PCMA, audio, sizeof audio, 0, false};
    assert(!xiaotai_media_submit(generation, &f));
    assert(snapshot().audio_loopback == XIAOTAI_LOOPBACK_PASS);
    video_failed();
    stop();

    start(8, true);
    take(XIAOTAI_FRAME_VIDEO);
    reject_audio = true;
    for (unsigned i = 0; i < 256; i++)
        take(XIAOTAI_FRAME_AUDIO);
    assert(live == 257 && bytes - 8 - sizeof(expected_t) <= AUDIO_BYTES);
    before = calls;
    for (unsigned i = 256; i < 291; i++)
        take(XIAOTAI_FRAME_AUDIO);
    reject_audio = false;
    assert(calls == before && live == 1 && snapshot().audio_loopback == XIAOTAI_LOOPBACK_FAIL);
    send_video();
    assert(!live && snapshot().video_loopback == XIAOTAI_LOOPBACK_PASS);
    stop();

    for (unsigned mode = 0; mode < 3; mode++) {
        start(8, true);
        take(XIAOTAI_FRAME_VIDEO);
        take(XIAOTAI_FRAME_VIDEO);
        assert(live == 2);
        if (mode == 0) {
            fail_alloc = true;
            take(XIAOTAI_FRAME_VIDEO);
            fail_alloc = false;
        } else if (mode == 1) {
            uint8_t wrong[] = {255, 216, 1, 2, 3, 4, 255, 217};
            xiaotai_media_frame_t bad = {XIAOTAI_FRAME_MJPEG, wrong, sizeof wrong, 0, true};
            assert(!xiaotai_media_submit(generation, &bad));
        } else {
            pthread_t reader;
            pause_alloc = true;
            assert(!pthread_create(&reader, NULL, poller, NULL));
            assert(xiaotai_signal_take(&allocating, 3000));
            assert(!xiaotai_media_finalize_loopback(generation));
            assert(!live && !bytes);
            xiaotai_signal_give(&resume);
            assert(!pthread_join(reader, NULL));
            pause_alloc = false;
        }
        video_failed();
        stop();
    }
    start(8, false);
    before = calls;
    take(XIAOTAI_FRAME_AUDIO);
    take(XIAOTAI_FRAME_VIDEO);
    assert(calls == before && !snapshot().audio_loopback && !snapshot().video_loopback);
    stop();
    xiaotai_signal_deinit(&allocating);
    xiaotai_signal_deinit(&resume);
}
