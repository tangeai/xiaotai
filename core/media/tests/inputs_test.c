// SPDX-License-Identifier: MIT
#include "camera_fixture.h"
#include <pthread.h>

static xiaotai_signal_t admitted, resume;

static xiaotai_frame_result_t hold(uint64_t g, const xiaotai_media_frame_t *frame)
{
    assert(g == 2 && frame->data == jpeg);
    assert(xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OFF) == XIAOTAI_MEDIA_BUSY);
    xiaotai_signal_give(&admitted);
    assert(xiaotai_signal_take(&resume, 3000));
    assert(powered && borrowed == returned + 1);
    return XIAOTAI_FRAME_OK;
}

static void *poll_frame(void *arg)
{
    (void)arg;
    assert(!poll_video(2, hold));
    return NULL;
}

static void *disable(void *arg)
{
    (void)arg;
    assert(!xiaotai_media_set_inputs(2, false, XIAOTAI_MEDIA_CAMERA_OFF));
    return NULL;
}

static void drain_loan(void)
{
    pthread_t poller, controller;
    assert(!xiaotai_signal_init(&admitted) && !xiaotai_signal_init(&resume));
    assert(!xiaotai_media_set_inputs(2, false, XIAOTAI_MEDIA_CAMERA_LIVE));
    assert(!pthread_create(&poller, NULL, poll_frame, NULL));
    assert(xiaotai_signal_take(&admitted, 3000));
    assert(!pthread_create(&controller, NULL, disable, NULL));
    assert(poll_video(2, hold) == XIAOTAI_FRAME_INACTIVE);
    xiaotai_signal_give(&resume);
    assert(!pthread_join(controller, NULL) && !pthread_join(poller, NULL));
    assert(!powered && borrowed == returned && opened == closed);
    xiaotai_signal_deinit(&admitted);
    xiaotai_signal_deinit(&resume);
}

int main(void)
{
    const xiaotai_media_camera_gate_t off = XIAOTAI_MEDIA_CAMERA_OFF, live = XIAOTAI_MEDIA_CAMERA_LIVE;
    assert(!xiaotai_hal_init());
    assert(xiaotai_media_set_inputs(0, false, live) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_set_inputs(1, false, off) == XIAOTAI_MEDIA_STATE);
    xiaotai_media_config_t cfg = {.decode_audio = true};
    assert(!xiaotai_media_prepare(1, &cfg) && !xiaotai_media_start(1));
    assert(xiaotai_media_set_inputs(1, false, live) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_stop(1, 0));

    cfg = (xiaotai_media_config_t){.video = XIAOTAI_VIDEO_MJPEG};
    for (unsigned g = 2; g <= 3; ++g) {
        assert(!xiaotai_media_prepare(g, &cfg));
        assert(xiaotai_media_set_inputs(g, true, off) == XIAOTAI_MEDIA_STATE);
        assert(xiaotai_media_set_inputs(g, false, 99) == XIAOTAI_MEDIA_INVALID);
        assert(xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_BLACK) == XIAOTAI_MEDIA_UNSUPPORTED);
        assert(!xiaotai_media_set_inputs(g, false, off));
        assert(!xiaotai_media_start(g) && !powered);
        if (g == 2) drain_loan();
        unsigned before = opened;
        fail_open = g == 2;
        terminal_open = g == 3;
        assert(xiaotai_media_set_inputs(g, false, live) == XIAOTAI_MEDIA_IO);
        assert(!powered && opened == closed && borrowed == returned);
        assert(xiaotai_media_set_inputs(g, false, live) == XIAOTAI_MEDIA_IO);
        assert(opened == before + 1);
        assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_IO);
        assert(xiaotai_media_set_inputs(g, false, off) == XIAOTAI_MEDIA_STATE);
    }
    assert(xiaotai_media_prepare(4, &cfg) == XIAOTAI_MEDIA_IO);
}
