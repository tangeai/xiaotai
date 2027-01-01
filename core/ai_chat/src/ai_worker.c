// SPDX-License-Identifier: MIT
#include "../../internal/ai_domain.h"

#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"

#define LIVE_TAG "live_session"

#if XIAOTAI_FEATURE_AI_TALK
static xiaotai_err_t send_command(const ai_work_t *op, live_busy_wait_t *wait)
{
    if (!op->cops->rtc_send_command) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_err_t err;
    do {
        err = op->cops->rtc_send_command(op->cs, op->rtc_gen, op->packet->word, op->packet->payload, op->packet->size);
    } while (op->owner->again(wait, err, op->item, op->owner->command));
    return err;
}

void ai_connect_worker(const ai_work_t *op)
{
    live_busy_wait_t wait = {0};
    const ai_admission_t admission = op->owner->admit(op->item);
    if (admission == AI_STALE) return;
    if (admission == AI_DEFER) {
        const xiaotai_err_t qerr = op->owner->requeue(op->item);
        if (qerr != XIAOTAI_OK) op->owner->failed(op->biz_gen, op->rtc_gen, "requeue", qerr, false);
        return;
    }

    xiaotai_cloud_service_access acc = {0};
    xiaotai_err_t cerr;
    do {
        cerr = op->cops->ai_access ? op->cops->ai_access(op->cs, &acc) : XIAOTAI_OK;
    } while (op->owner->again(&wait, cerr, op->item, op->owner->connecting));
    if (cerr != XIAOTAI_OK) {
        op->owner->failed(op->biz_gen, op->rtc_gen, "ai_access", cerr, false);
        return;
    }

    char role_id[65] = {0};
    if (op->cops->ai_role_id) {
        xiaotai_err_t rerr;
        do {
            rerr = op->cops->ai_role_id(op->cs, acc.ref, role_id, sizeof role_id);
        } while (op->owner->again(&wait, rerr, op->item, op->owner->connecting));
        if (rerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "ai role_id read failed: gen=%llu err=%d", (unsigned long long)op->biz_gen,
                         (int)rerr);
            role_id[0] = '\0';
        }
    }

    uint64_t older_drain_gen = 0U;
    if (!op->owner->access(op->item, acc.ref, role_id, &older_drain_gen)) {
        XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during ai_access: gen=%llu", (unsigned long long)op->biz_gen);
        return;
    }

    if (older_drain_gen != 0U) {
        op->owner->drain(op->cs, op->cops, older_drain_gen);
        if (!op->owner->connecting(op->item)) return;
    }

    do {
        cerr = op->cops->rtc_start ? op->cops->rtc_start(op->cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, op->rtc_gen)
                                  : XIAOTAI_OK;
    } while (op->owner->again(&wait, cerr, op->item, op->owner->connecting));
    if (cerr != XIAOTAI_OK) {
        op->owner->retry_drain();
        op->owner->failed(op->biz_gen, op->rtc_gen, "rtc_start", cerr, false);
        return;
    }

    if (!op->owner->started(op->item)) {
        XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during rtc_start: gen=%llu rtc_gen=%llu",
                     (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
        op->owner->drain(op->cs, op->cops, op->rtc_gen);
    }
}

void ai_handshake_worker(const ai_work_t *op)
{
    live_busy_wait_t wait = {0};
    if (!op->owner->connecting(op->item)) {
        op->owner->after_command(op->cs, op->cops, op->rtc_gen);
        return;
    }

    xiaotai_err_t serr = XIAOTAI_OK;
    if (op->cops->rtc_subscribe_audio) {
        do {
            serr = op->cops->rtc_subscribe_audio(op->cs, op->rtc_gen, LIVE_AUDIO_STREAM_AI, true);
        } while (op->owner->again(&wait, serr, op->item, op->owner->connecting));
    }

    /* Re-verify cancellation AFTER rtc_subscribe_audio releases BUSINESS:
     * never send start_session for a hung-up session, and immediately issue
     * real RTC_IDLE drain so the old RTC cannot stay occupying the slot! */
    if (!op->owner->handshake(op->item, false)) {
        XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during rtc_subscribe_audio: gen=%llu rtc_gen=%llu",
                     (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
        op->owner->drain(op->cs, op->cops, op->rtc_gen);
        return;
    }
    if (serr != XIAOTAI_OK) {
        op->owner->failed(op->biz_gen, op->rtc_gen, "rtc_subscribe_audio", serr, true);
        return;
    }

    xiaotai_err_t cerr;
    do {
        cerr = op->cops->rtc_send_command
                   ? op->cops->rtc_send_command(op->cs, op->rtc_gen, op->packet->word, op->packet->payload, op->packet->size)
                   : XIAOTAI_ERR_NOT_SUPPORTED;
    } while (op->owner->again(&wait, cerr, op->item, op->owner->connecting));

    if (!op->owner->handshake(op->item, true)) {
        op->owner->drain(op->cs, op->cops, op->rtc_gen);
        return;
    }
    if (cerr != XIAOTAI_OK) {
        op->owner->failed(op->biz_gen, op->rtc_gen, "start_session_send", cerr, true);
        return;
    }
    XIAOTAI_LOGI(LIVE_TAG, "ai start_session sent: gen=%llu rtc_gen=%llu",
                 (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
}

void ai_command_worker(const ai_work_t *op, bool interrupt)
{
    live_busy_wait_t wait = {0};
    if (op->owner->command(op->item)) {
        const xiaotai_err_t cerr = send_command(op, &wait);
        if (cerr != XIAOTAI_OK) {
            if (interrupt && op->owner->command(op->item))
                op->owner->failed(op->biz_gen, op->rtc_gen, "interrupt_send", cerr, true);
            XIAOTAI_LOGW(LIVE_TAG, "ai command send failed: gen=%llu rtc_gen=%llu word=0x%lx err=%d",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen,
                         (unsigned long)op->packet->word, (int)cerr);
        }
    }
    op->owner->after_command(op->cs, op->cops, op->rtc_gen);
}

void ai_end_worker(const ai_work_t *op)
{
    if (op->cs && op->cops->rtc_send_command && op->packet->size > 0U) {
        const xiaotai_err_t cerr =
            op->cops->rtc_send_command(op->cs, op->rtc_gen, op->packet->word, op->packet->payload, op->packet->size);
        if (cerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "ai end_session send failed: gen=%llu rtc_gen=%llu err=%d",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)cerr);
        }
    }
    op->owner->ended(op->item);
}

void ai_reply_worker(const ai_work_t *op)
{
    live_busy_wait_t wait = {0};
    live_audio_gate_t gate;
    if (!op->owner->ending(op->item, &gate)) {
        op->owner->after_command(op->cs, op->cops, op->rtc_gen);
        return;
    }
    bool reply_failed = !op->owner->command(op->item);
    /* The RTC owner can send another batch before this worker sees
     * success. Hold across the reply, including any BUSY retries. */
    uint64_t ticket = 0;
    if (!reply_failed && gate.hold) (void)gate.hold(op->rtc_gen, &ticket);
    if (!reply_failed && op->packet->size > 0U) {
        const xiaotai_err_t rerr = send_command(op, &wait);
        if (rerr == XIAOTAI_ERR_TIMEOUT) {
            /* A backend may still complete an abandoned command. Neither
             * reopen the microphone nor start an unconfirmed handoff. */
            op->owner->failed(op->biz_gen, op->rtc_gen, "handoff_timeout", rerr, true);
            return;
        }
        if (rerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "ai tool reply send failed: gen=%llu rtc_gen=%llu err=%d",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)rerr);
            reply_failed = true;
        }
    }
    if (!reply_failed && op->cs && op->cops->rtc_send_command && op->owner->command(op->item)) {
        xiaotai_err_t eerr = xiaotai_cloud_ai_end(op->packet);
        if (eerr == XIAOTAI_OK)
            eerr = send_command(op, &wait);
        if (eerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "ai handoff end_session send failed: gen=%llu rtc_gen=%llu err=%d",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)eerr);
        }
    }
    if (reply_failed && ticket) {
        /* Serialize rollback with unbind and cancellation. Never reopen
         * their generation, or return to ACTIVE with an expired ticket. */
        live_busy_wait_t drain = {0};
        xiaotai_err_t err;
        do {
            err = op->owner->resume(op->item, gate, ticket);
        } while (op->owner->again(&drain, err, op->item, op->owner->command));
        if (err && op->owner->command(op->item)) {
            op->owner->failed(op->biz_gen, op->rtc_gen, "handoff_resume", err, true);
            return;
        }
    }
    op->owner->replied(op->biz_gen, op->rtc_gen, reply_failed);
}
#endif
#if CORE_ANY_CALL
void ai_dial_worker(const ai_work_t *op)
{
    live_busy_wait_t wait = {0};
    const join_status_t status = op->owner->dial(op->item);
    if (status != JOIN_CURRENT) {
        if (status == JOIN_OFFLINE) {
            op->owner->completed(op->wechat ? LIVE_AI_HANDOFF_WECHAT_CALL : LIVE_AI_HANDOFF_DEVICE_CALL,
                                        op->biz_gen, op->rtc_gen, op->online_gen, XIAOTAI_ERR_INVALID_STATE, "offline",
                                        NULL, NULL, NULL);
        }
        return;
    }
    char room[64] = {0};
    xiaotai_err_t err = XIAOTAI_ERR_NOT_SUPPORTED;
#if XIAOTAI_FEATURE_WECHAT
    if (op->wechat) {
        XIAOTAI_LOGI(LIVE_TAG, "wx dial gen=%llu %s", (unsigned long long)op->biz_gen,
                     op->video ? "video" : "audio");
        if (op->cs && op->cops->voip_cancel) {
            do {
                if (op->handoff->has_opaque_ref && op->cops->voip_call_by_ref) {
                    err = op->cops->voip_call_by_ref(op->cs, op->handoff->opaque_ref, op->dir, op->biz_gen);
                } else if (op->cops->voip_call) {
                    err = op->cops->voip_call(op->cs, &op->handoff->wechat_contact, op->dir, op->biz_gen);
                }
            } while (op->owner->again(&wait, err, op->item, op->owner->target));
            if (err == XIAOTAI_OK) op->owner->attempted(op->item);
        }
    }
#endif
#if CORE_DEVICE_CALL
    if (!op->wechat && op->cs && op->cops->call_request) {
        do {
            err = op->cops->call_request(op->cs, op->handoff->peer_id, op->video, room, sizeof room);
        } while (op->owner->again(&wait, err, op->item, op->owner->target));
    }
#endif
    op->owner->completed(op->wechat ? LIVE_AI_HANDOFF_WECHAT_CALL : LIVE_AI_HANDOFF_DEVICE_CALL,
                                op->biz_gen, op->rtc_gen, op->online_gen, err, "dial", room, NULL, NULL);
}
#endif
#if XIAOTAI_FEATURE_ROOM
static void post_room_rejection(const ai_work_t *op, join_status_t status)
{
    if (status == JOIN_STALE) return;
    op->owner->completed(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                XIAOTAI_ERR_INVALID_STATE, status == JOIN_CLOSED ? "closed" : "offline",
                                NULL, NULL, NULL);
}

void ai_join_worker(const ai_work_t *op)
{
    live_busy_wait_t wait = {0};
    join_status_t status = op->owner->join(op->item, NULL);
    if (status != JOIN_CURRENT) {
        xiaotai_live_wipe(op->handoff->room_password, sizeof op->handoff->room_password);
        post_room_rejection(op, status);
        return;
    }
    xiaotai_cloud_service_room room = {0};
    xiaotai_cloud_service_access acc = {0};
    const char *stage = "join";
    xiaotai_err_t err;
    do {
        err = (op->cs && op->cops->room_join)
                  ? op->cops->room_join(op->cs, op->handoff->room_code, op->handoff->room_password)
                  : XIAOTAI_ERR_NOT_SUPPORTED;
    } while (op->owner->again(&wait, err, op->item, op->owner->target));
    xiaotai_live_wipe(op->handoff->room_password, sizeof op->handoff->room_password);
    op->owner->room_log(stage, err);

    status = op->owner->join(op->item, NULL);
    if (status != JOIN_CURRENT) {
        post_room_rejection(op, status);
        return;
    }

    if (err == XIAOTAI_OK) {
        stage = "assignment";
        do {
            err = (op->cs && op->cops->room_assignment) ? op->cops->room_assignment(op->cs, &room)
                                                       : XIAOTAI_ERR_NOT_SUPPORTED;
        } while (op->owner->again(&wait, err, op->item, op->owner->target));
        op->owner->room_log(stage, err);
    }
    if (err == XIAOTAI_OK && (!room.assigned || !room.id[0] || strcmp(room.code, op->handoff->room_code) != 0)) {
        err = XIAOTAI_ERR_INVALID_RESPONSE;
    }

    status = op->owner->join(op->item, err == XIAOTAI_OK ? room.id : NULL);
    if (status != JOIN_CURRENT) {
        post_room_rejection(op, status);
        return;
    }

    if (err == XIAOTAI_OK) {
        xiaotai_cloud_service_link link = {.room = room};
        memcpy(link.session_id, op->handoff->room_session_id, sizeof link.session_id);
        stage = "token";
        do {
            err = (op->cs && op->cops->room_connect) ? op->cops->room_connect(op->cs, &link, &acc)
                                                    : XIAOTAI_ERR_NOT_SUPPORTED;
        } while (op->owner->again(&wait, err, op->item, op->owner->target));
        op->owner->room_log(stage, err);
    }

    status = op->owner->join(op->item, NULL);
    if (status == JOIN_STALE) return;
    const bool valid = status == JOIN_CURRENT;
    op->owner->completed(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                valid ? err : XIAOTAI_ERR_INVALID_STATE, valid ? stage : "offline", NULL, &room,
                                &acc.ref);
}
#endif

#if XIAOTAI_FEATURE_AI_TALK
static void ai_io_fail_job(void *ctx)
{
    (void)ctx;
    live_sess_flush_pending_ai_fail_owner();
}

static void ai_handoff_done_job(void *ctx)
{
    (void)ctx;
    live_sess_flush_pending_ai_handoff_owner();
}
#endif

static void ai_handoff_target_done_job(void *ctx)
{
    (void)ctx;
    live_sess_flush_pending_ai_handoff_target_owner();
}

/* Publish to the owner FIFO after previously queued terminal events. A
 * consumer may empty the slot before the worker records the successful post.
 * Only the owner may arm a timer. Worker retries go through the drain job. */
static void post_notice(ai_notice_t notice, bool on_owner)
{
    xiaotai_err_t err;
    switch (notice) {
#if XIAOTAI_FEATURE_AI_TALK
    case AI_NOTICE_FAILURE:
        err = xiaotai_run(ai_io_fail_job, NULL);
        break;
    case AI_NOTICE_REPLY:
        err = xiaotai_run(ai_handoff_done_job, NULL);
        break;
#endif
    case AI_NOTICE_TARGET:
        err = xiaotai_run(ai_handoff_target_done_job, NULL);
        break;
    default:
        return;
    }
    if (!err) {
        if (notice != AI_NOTICE_FAILURE) ai_delivery_owner.posted(notice);
    } else if (on_owner) {
        ai_delivery_owner.arm();
    } else {
        ai_delivery_owner.retry();
    }
}

void ai_post_notice(ai_notice_t notice)
{
    if (xiaotai_framework_active()) post_notice(notice, false);
}

void live_sess_ai_post_handoff_done_job_owner(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    if (ai_delivery_owner.ready(AI_NOTICE_REPLY)) post_notice(AI_NOTICE_REPLY, true);
#endif
}

void live_sess_ai_post_handoff_target_done_job_owner(void)
{
    if (ai_delivery_owner.ready(AI_NOTICE_TARGET)) post_notice(AI_NOTICE_TARGET, true);
}
