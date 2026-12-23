// SPDX-License-Identifier: MIT
#include "camera_fixture.h"

static xiaotai_frame_result_t accept(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    assert(f->key);
    return XIAOTAI_FRAME_OK;
}
static xiaotai_frame_result_t check(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == 2 && f->key && f->format == XIAOTAI_FRAME_MJPEG);
    assert(f->timestamp_ms == 42 && f->data == jpeg && f->size == sizeof jpeg);
    assert(borrowed == returned + 1);
    return XIAOTAI_FRAME_FAILED;
}
int main(void)
{
    assert(!xiaotai_hal_init());
    xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    assert(xiaotai_media_prepare(1, &cfg) == XIAOTAI_MEDIA_UNSUPPORTED);
    assert(xiaotai_media_request_key(1) == XIAOTAI_MEDIA_STATE);
    cfg.video = XIAOTAI_VIDEO_MJPEG;
    assert(!xiaotai_media_prepare(2, &cfg));
    assert(!xiaotai_media_enable_loopback(2, false, true));
    fail_open = true;
    assert(xiaotai_media_start(2) == XIAOTAI_MEDIA_IO);
    assert(opened == closed && !powered);
    fail_open = false;
    assert(!xiaotai_media_start(2));
    assert(poll_video(2, check) == XIAOTAI_FRAME_FAILED);
    xiaotai_media_frame_t f = {XIAOTAI_FRAME_MJPEG, jpeg, sizeof jpeg, 42, false};
    assert(xiaotai_media_submit(2, &f) == XIAOTAI_FRAME_INVALID);
    f.key = true;
    assert(!xiaotai_media_submit(2, &f));
    assert(!xiaotai_media_stop(2, 0));
    assert(borrowed == returned && opened == closed && !powered);
    for (unsigned g = 3; g <= 6; g++) {
        assert(!xiaotai_media_prepare(g, &cfg));
        assert(!xiaotai_media_enable_loopback(g, false, true));
        assert(!xiaotai_media_start(g));
        if (g != 3) assert(!poll_video(g, accept));
        if (g == 4 || g == 6) assert(!xiaotai_media_submit(g, &f));
        if (g == 6) assert(!poll_video(g, accept));
        assert(!xiaotai_media_finalize_loopback(g));
        xiaotai_media_diagnostics_t d;
        assert(!xiaotai_media_get_diagnostics(g, &d));
        assert(d.video_loopback == (g == 3   ? XIAOTAI_LOOPBACK_UNTESTED
                                    : g == 4 ? XIAOTAI_LOOPBACK_PASS
                                             : XIAOTAI_LOOPBACK_FAIL));
        assert(!xiaotai_media_stop(g, 0));
    }
    unsigned attempts = opened;
    terminal_open = true;
    assert(!xiaotai_media_prepare(7, &cfg));
    assert(xiaotai_media_start(7) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_start(7) == XIAOTAI_MEDIA_IO);
    assert(opened == attempts + 1 && opened == closed && !powered);
    assert(!xiaotai_media_stop(7, 0));
    assert(xiaotai_media_prepare(8, &cfg) == XIAOTAI_MEDIA_IO);
}
