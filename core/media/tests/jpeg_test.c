// SPDX-License-Identifier: MIT
#include "camera_fixture.h"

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
    unsigned attempts = opened;
    terminal_open = true;
    assert(!xiaotai_media_prepare(3, &cfg));
    assert(xiaotai_media_start(3) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_start(3) == XIAOTAI_MEDIA_IO);
    assert(opened == attempts + 1 && opened == closed && !powered);
    assert(!xiaotai_media_stop(3, 0));
    assert(xiaotai_media_prepare(4, &cfg) == XIAOTAI_MEDIA_IO);
}
