// SPDX-License-Identifier: MIT
/* RTC commands, push-to-talk and bounded leave. */
#include "../../internal/intercom_domain.h"

#include "xiaotai/port/log.h"

#if XIAOTAI_FEATURE_ROOM

/* Each retry coalesces intervening presses into the latest PTT state.
 * A BUSY result restores queue ownership only for the original session. */
static xiaotai_err_t send_command(const room_work_t *work)
{
    xiaotai_cloud_service_rtc_request request = *work->request;
    const bool mic = request.action == XIAOTAI_CLOUD_SERVICE_RTC_SET_MIC;
    if (mic) request.speaking = room_io.speaking();
    const xiaotai_err_t err = work->rtc_send
        ? work->rtc_send(work->cs, &request) : XIAOTAI_ERR_NOT_SUPPORTED;
    if (mic && err == XIAOTAI_ERR_BUSY) room_io.requeue(work->retry);
    return err;
}

void live_sess_room_exec_io_op(const room_work_t *work)
{
    if (!work || !room_io.current(work->retry)) return;
    xiaotai_err_t err;
    do {
        err = send_command(work);
    } while (room_io.again(work->retry, err));

    if (work->leaving) {
        if (room_io.current(work->retry)) room_io.post_left(work->retry);
    } else if (err) {
        const bool busy = err == XIAOTAI_ERR_BUSY;
        int64_t deadline;
        if (room_io.keep(work->retry, busy, &deadline)) {
            XIAOTAI_LOGW("live_session", "room action=%u err=%d", (unsigned)work->request->action, (int)err);
            room_io.post_failure(work->retry, busy, deadline);
        }
    }
    if (!room_io.current(work->retry)) room_io.drain();
}

bool room_prepare_command(live_room_domain_t *room, xiaotai_cloud_service_rtc_request *request, bool join)
{
    if (!join && (room->mic & ROOM_MIC_QUEUED)) return false;
    if (join) {
        request->action = XIAOTAI_CLOUD_SERVICE_RTC_JOIN_ROOM;
        request->request_id = ROOM_JOIN_REQUEST;
    } else {
        request->action = XIAOTAI_CLOUD_SERVICE_RTC_SET_MIC;
        request->request_id = ++room->mic_request;
        room->mic = ROOM_MIC_PENDING | ROOM_MIC_QUEUED;
    }
    return true;
}

static void room_command(uint64_t rtc, bool join)
{
    const xiaotai_err_t err = room_io.command(rtc, join);
    if (err) room_session.fail(rtc, join ? "join" : "microphone", err);
}

static bool set_capture(uint64_t generation, const room_capture_t *capture, bool talk, live_room_phase_t phase)
{
    const xiaotai_live_media_ops_t *media = capture->media;
    if (phase == ROOM_ACTIVE && (!capture->rtc || !media || !media->set_capture)) {
        room_session.fail(capture->rtc, "capture", XIAOTAI_ERR_NOT_SUPPORTED);
        return false;
    }
    const xiaotai_media_status_t status = media->set_capture ? media->set_capture(capture->rtc, talk)
                                                            : XIAOTAI_MEDIA_UNSUPPORTED;
    if (status != XIAOTAI_MEDIA_OK) {
        room_session.fail(capture->rtc, "capture", status);
        return false;
    }
    return room_io.captured(generation, capture->rtc, phase, talk);
}

void live_sess_room_ptt_action_owner(uint64_t generation, bool talk)
{
    room_capture_t capture;
    if (!room_io.capture(generation, &capture)) {
        room_io.stale();
    } else if (set_capture(generation, &capture, talk, ROOM_ACTIVE)) {
        room_command(capture.rtc, false);
    }
}

/* Close the uplink immediately, before posting leave on the PTT worker.
 * A connecting room has no active uplink and can be torn down directly. */
bool room_stop_capture(uint64_t generation, const room_capture_t *capture)
{
    return set_capture(generation, capture, false, ROOM_LEAVING);
}

static void room_exit_action_owner(uint64_t generation, bool preserve_assignment)
{
    const live_room_exit_t policy = preserve_assignment ? ROOM_KEEP_ASSIGNMENT : ROOM_RELEASE_ASSIGNMENT;
    const room_action_t action = room_io.exit(generation, policy, 500U);
    if (action == ROOM_STALE) room_io.stale();
    else if (action == ROOM_CANCEL) room_session.teardown();
}

void live_sess_room_leave_action_owner(uint64_t generation)
{
    room_exit_action_owner(generation, false);
}

void live_sess_room_disconnect_action_owner(uint64_t generation)
{
    room_exit_action_owner(generation, true);
}

bool live_sess_room_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev)
{
    room_event_t event;
    if (!room_io.take_event(ev->generation, &event)) return false;
    const room_service_ops_t *ops = &event.cloud.ops;
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY && event.ready && event.cloud.cs && ops->rtc_connect) {
        xiaotai_err_t err = room_session.can_run(false, ev->generation)
            ? ops->rtc_connect(event.cloud.cs, ev->generation, event.ref) : XIAOTAI_ERR_INVALID_STATE;
        if (room_session.later(false, ev->generation, err)) return true;
        if (err) room_session.fail(ev->generation, "rtc", err);
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
        room_command(ev->generation, true);
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED || ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
        room_session.fail(ev->generation, "rtc", ev->result ? ev->result : XIAOTAI_FAIL);
    }
    return true;
}
#endif
