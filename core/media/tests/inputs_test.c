// SPDX-License-Identifier: MIT
#include "camera_fixture.h"
#include <pthread.h>
#include <stdatomic.h>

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

/* 0=pass, 1=inject once, 2=injected (awaiting reopen borrow), 3=recovered */
static atomic_int transient_fault_state;

static xiaotai_err_t fail_borrow_once(xiaotai_camera_frame_t *frame)
{
    (void)frame;
    int st = atomic_load(&transient_fault_state);
    if (st == 1 && atomic_compare_exchange_strong(&transient_fault_state, &st, 2))
        return XIAOTAI_FAIL;
    if (st == 2) atomic_store(&transient_fault_state, 3);
    return XIAOTAI_OK;
}

static xiaotai_frame_result_t accept_frame(uint64_t g, const xiaotai_media_frame_t *frame)
{
    assert(g && frame && frame->data == jpeg && frame->size == sizeof jpeg);
    return XIAOTAI_FRAME_OK;
}

/* Arm the next borrow while the first frame is still pinned. Once the
 * sink returns, the producer may already be waiting on the second frame. */
static xiaotai_frame_result_t arm_fault(uint64_t g, const xiaotai_media_frame_t *frame)
{
    atomic_store(&transient_fault_state, 1);
    return accept_frame(g, frame);
}

/* Issue #818: a transient camera error that recovered via reopen must not
 * poison subsequent set_inputs(OFF/LIVE), while stop still reports IO. */
static void transient_fault_then_toggle(uint64_t g)
{
    const xiaotai_media_camera_gate_t off = XIAOTAI_MEDIA_CAMERA_OFF, live = XIAOTAI_MEDIA_CAMERA_LIVE;
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_MJPEG};
    fail_open = false;
    terminal_open = false;
    atomic_store(&fail_close, false);
    atomic_store(&fail_release, false);
    atomic_store(&transient_fault_state, 0);
    on_camera_fill = fail_borrow_once;
    unsigned opens_before = opened;
    assert(!xiaotai_media_prepare(g, &cfg));
    assert(!xiaotai_media_start(g));
    assert(poll_video(g, arm_fault) == XIAOTAI_FRAME_OK);
    int64_t deadline = xiaotai_time_us() + 3000000;
    while (atomic_load(&transient_fault_state) != 3) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(2);
    }
    assert(poll_video(g, accept_frame) == XIAOTAI_FRAME_OK);
    /* Closing camera after recovery must succeed instead of hanging up the call. */
    assert(xiaotai_media_set_inputs(g, false, off) == XIAOTAI_MEDIA_OK);
    assert(!powered && opened >= opens_before + 2 && opened == closed && borrowed == returned);
    /* Reopening camera after a clean close must also succeed. */
    assert(xiaotai_media_set_inputs(g, false, live) == XIAOTAI_MEDIA_OK);
    assert(poll_video(g, accept_frame) == XIAOTAI_FRAME_OK);
    /* Closing camera with a real close() failure must still fail-closed. */
    atomic_store(&fail_close, true);
    assert(xiaotai_media_set_inputs(g, false, off) == XIAOTAI_MEDIA_IO);
    atomic_store(&fail_close, false);
    assert(!powered && opened == closed && borrowed == returned);
    unsigned before_retry = opened;
    assert(xiaotai_media_set_inputs(g, false, live) == XIAOTAI_MEDIA_IO);
    assert(opened == before_retry);
    /* Whole-session diagnostic remains IO on stop. */
    assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_IO);
    on_camera_fill = NULL;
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
    for (unsigned g = 2; g <= 4; ++g) {
        if (g == 3) {
            transient_fault_then_toggle(g);
            continue;
        }
        assert(!xiaotai_media_prepare(g, &cfg));
        assert(xiaotai_media_set_inputs(g, true, off) == XIAOTAI_MEDIA_STATE);
        assert(xiaotai_media_set_inputs(g, false, 99) == XIAOTAI_MEDIA_INVALID);
        assert(xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_BLACK) == XIAOTAI_MEDIA_UNSUPPORTED);
        assert(!xiaotai_media_set_inputs(g, false, off));
        assert(!xiaotai_media_start(g) && !powered);
        if (g == 2) drain_loan();
        unsigned before = opened;
        fail_open = g == 2;
        terminal_open = g == 4;
        assert(xiaotai_media_set_inputs(g, false, live) == XIAOTAI_MEDIA_IO);
        assert(!powered && opened == closed && borrowed == returned);
        assert(xiaotai_media_set_inputs(g, false, live) == XIAOTAI_MEDIA_IO);
        assert(opened == before + 1);
        assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_IO);
        assert(xiaotai_media_set_inputs(g, false, off) == XIAOTAI_MEDIA_STATE);
    }
    assert(xiaotai_media_prepare(5, &cfg) == XIAOTAI_MEDIA_IO);
}
