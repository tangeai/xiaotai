// SPDX-License-Identifier: MIT
#include "../../internal/ai_domain.h"

#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"

#define LIVE_TAG "live_session"

#if XIAOTAI_FEATURE_AI_TALK
static void format_ai_request_id(uint64_t rtc_gen, char out[XIAOTAI_CLOUD_AI_REQUEST_ID_MAX])
{
    static const char hex[] = "0123456789abcdef";
    uint64_t x = ((uint64_t)xiaotai_time_us() << 16) ^ (rtc_gen * UINT64_C(0x9E3779B97F4A7C15));
    if (x == 0U) x = rtc_gen ? rtc_gen : 1U;
    for (unsigned i = 0U; i < 16U; ++i) {
        out[i] = hex[(x >> ((15U - i) * 4U)) & 0xFU];
    }
    out[16] = '\0';
}

xiaotai_ui_ai_start_error_t live_sess_ai_media_error(xiaotai_media_status_t status)
{
    switch (status) {
    case XIAOTAI_MEDIA_NO_MEMORY: return XIAOTAI_UI_AI_START_ERROR_NO_MEMORY;
    case XIAOTAI_MEDIA_BUSY: return XIAOTAI_UI_AI_START_ERROR_RESOURCE;
    case XIAOTAI_MEDIA_TIMEOUT: return XIAOTAI_UI_AI_START_ERROR_TIMEOUT;
    default: return XIAOTAI_UI_AI_START_ERROR_MEDIA;
    }
}

xiaotai_ui_ai_start_error_t ai_start_error(xiaotai_err_t err, xiaotai_ui_ai_start_error_t fallback, bool offline)
{
    if (err == XIAOTAI_ERR_NO_MEM) return XIAOTAI_UI_AI_START_ERROR_NO_MEMORY;
    if (err == XIAOTAI_ERR_TIMEOUT) return XIAOTAI_UI_AI_START_ERROR_TIMEOUT;
    if (err == XIAOTAI_ERR_BUSY) return XIAOTAI_UI_AI_START_ERROR_RESOURCE;
    if (fallback == XIAOTAI_UI_AI_START_ERROR_CONNECT && offline)
        return XIAOTAI_UI_AI_START_ERROR_OFFLINE;
    return fallback;
}

static void timeout(uint32_t token, bool handshake)
{
    const ai_session_ops_t *owner = &ai_session_owner;
    live_sess_flush_pending_ai_fail_owner();
    uint64_t biz, rtc;
    bool started;
    if (!owner->expired(token, handshake, &biz, &rtc, &started)) {
        owner->stale();
        return;
    }
    live_sess_fail_ai_session_owner(biz, rtc, handshake ? "start_session_timeout" : "connect_timeout",
                XIAOTAI_ERR_TIMEOUT, handshake || started, XIAOTAI_UI_AI_START_ERROR_TIMEOUT);
}

static void on_ai_connect_timeout(void *ctx)
{
    timeout((uint32_t)(uintptr_t)ctx, false);
}

static void on_ai_handshake_timeout(void *ctx)
{
    timeout((uint32_t)(uintptr_t)ctx, true);
}

static void schedule(const ai_session_ops_t *owner, const ai_tx_t *tx, uint32_t ms, const char *request_id)
{
    const bool handshake = request_id != NULL;
    uint32_t timer = 0;
    xiaotai_err_t err = xiaotai_timer_start(ms, handshake ? on_ai_handshake_timeout : on_ai_connect_timeout,
                                            (void *)(uintptr_t)(uint32_t)tx->rtc, &timer);
    if (err) {
        live_sess_fail_ai_session_owner(tx->biz, tx->rtc, handshake ? "start_session_timer" : "connect_timer",
                    err, handshake, XIAOTAI_UI_AI_START_ERROR_OTHER);
        return;
    }
    if (!owner->arm(tx, timer, request_id)) return;
    err = owner->enqueue(tx->item);
    if (err)
        live_sess_fail_ai_session_owner(tx->biz, tx->rtc, handshake ? "start_session_enqueue" : "async_connect_enqueue",
                    err, handshake, XIAOTAI_UI_AI_START_ERROR_OTHER);
}

void ai_start_session(const ai_session_ops_t *owner, const ai_tx_t *tx,
                      const xiaotai_live_media_ops_t *mops, bool has_cloud)
{
    const uint64_t gen = tx->biz, rtc_gen = tx->rtc;
    XIAOTAI_LOGI(LIVE_TAG, "ai start: gen=%llu rtc_gen=%llu cloud=%u", (unsigned long long)gen,
                 (unsigned long long)rtc_gen, has_cloud ? 1U : 0U);

    const xiaotai_media_config_t mcfg = {
        .capture = true,
        .transmit = true,
        .decode_audio = true,
        .playback = true,
        .video = XIAOTAI_VIDEO_OFF,
    };
    owner->ring_stop();
    xiaotai_media_status_t mst = XIAOTAI_MEDIA_OK;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const xiaotai_media_audio_pair_t formats = {XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET};
    mst = mops->prepare_audio ? mops->prepare_audio(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_BURST,
                                                    XIAOTAI_H264_LIVE, formats) : XIAOTAI_MEDIA_UNSUPPORTED;
#else
    if (mops->prepare_profile) mst = mops->prepare_profile(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE);
#endif
    const bool prepared = mst == XIAOTAI_MEDIA_OK;
    if (prepared) {
        owner->prepared(rtc_gen);
        if (mops->start) mst = mops->start(rtc_gen);
    }
    if (!prepared || mst == XIAOTAI_MEDIA_OK) owner->ring_start();
    if (mst != XIAOTAI_MEDIA_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "ai media start failed: gen=%llu rtc_gen=%llu status=%d",
                     (unsigned long long)gen, (unsigned long long)rtc_gen, (int)mst);
        owner->media_failed(rtc_gen, mst);
        return;
    }
    if (has_cloud) schedule(owner, tx, owner->timeout_ms(), NULL);
    else (void)owner->activate(gen, rtc_gen, AI_LOCAL_START);
}

void ai_pump_result(uint64_t biz, uint64_t rtc, xiaotai_err_t error)
{
    if (error != XIAOTAI_OK) {
        live_sess_fail_ai_session_owner(biz, rtc, "pump_start", error, true, XIAOTAI_UI_AI_START_ERROR_MEDIA);
    } else if (ai_session_owner.activate(biz, rtc, AI_ACCEPT)) {
        XIAOTAI_LOGI(LIVE_TAG, "ai start_session accepted: gen=%llu rtc_gen=%llu",
                     (unsigned long long)biz, (unsigned long long)rtc);
    }
}

void ai_rtc_event(const ai_session_ops_t *owner, const ai_tx_t *tx, const ai_rtc_snapshot_t *snap,
                  const xiaotai_cloud_service_rtc_event *ev)
{
    const uint64_t biz_gen = tx->biz;
    const uint8_t ai_state = snap->state;
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
        if (ai_state != XIAOTAI_UI_SESSION_CONNECTING) return;
        if (!tx->can_send) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_unsupported",
                                            XIAOTAI_ERR_NOT_SUPPORTED, true, XIAOTAI_UI_AI_START_ERROR_OTHER);
            return;
        }
        char req_id[XIAOTAI_CLOUD_AI_REQUEST_ID_MAX];
        format_ai_request_id(ev->generation, req_id);
        const xiaotai_err_t werr =
            xiaotai_cloud_ai_start(req_id, snap->device_id, snap->role_id, LIVE_AI_AUDIO_MODE, tx->packet);
        if (werr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_encode", werr, true,
                                            XIAOTAI_UI_AI_START_ERROR_OTHER);
            return;
        }
        schedule(owner, tx, snap->timeout_ms, req_id);
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED ||
               ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
        if (ai_state == XIAOTAI_UI_SESSION_ENDING) {
            /* Record that the remote RTC is dead so a reply-send failure
             * during ENDING never bounces the dead AI session back to ACTIVE! */
            owner->remote_end(biz_gen, ev->generation);
            return;
        }
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED && ev->result == XIAOTAI_OK &&
            ai_state == XIAOTAI_UI_SESSION_ACTIVE) {
            XIAOTAI_LOGI(LIVE_TAG, "ai rtc closed normally: gen=%llu rtc_gen=%llu",
                         (unsigned long long)biz_gen, (unsigned long long)ev->generation);
            owner->teardown();
            return;
        }
        if (ev->result != XIAOTAI_OK || ai_state == XIAOTAI_UI_SESSION_CONNECTING) {
            const xiaotai_err_t rerr = ev->result != XIAOTAI_OK ? ev->result : XIAOTAI_FAIL;
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "rtc_ended", rerr, true,
                                            XIAOTAI_UI_AI_START_ERROR_CONNECT);
        } else {
            XIAOTAI_LOGI(LIVE_TAG, "ai rtc ended normally: gen=%llu rtc_gen=%llu",
                         (unsigned long long)biz_gen, (unsigned long long)ev->generation);
            owner->teardown();
        }
    }
}
#endif

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI && XIAOTAI_FEATURE_AI_TALK
/* An accepted packet can invalidate even a fully drained burst. Query
 * before re-sealing: an unconditional end here would hide a late packet
 * that has already played between owner ticks. No second wire END is due. */
static void opening_progress(live_opening_t *o, const xiaotai_live_media_ops_t *media, uint32_t tail_ms)
{
    bool drained = false;
    uint64_t prompt;
    if (o->phase == OPEN_TAIL) {
        xiaotai_media_status_t rc = media->progress(o->rtc, false, &drained, &prompt);
        if (!rc && drained) return;
        o->phase = OPEN_DRAIN;
        if (rc) return;
    }
    if (!media->progress(o->rtc, true, &drained, &prompt) && drained) {
        o->phase = OPEN_TAIL;
        o->tail_us = xiaotai_time_us() + 1000LL * tail_ms;
    }
}

xiaotai_media_status_t ai_opening_step(live_opening_t *o, const xiaotai_live_media_ops_t *media,
                                           live_open_event_t event, uint32_t limit_ms, uint32_t tail_ms,
                                           uint32_t *next_ms)
{
    if (event == OPEN_ACCEPT) {
        /* Fence before starting the pump, through the installed transport-aware control. */
        if (!media->set_inputs || !media->progress) return XIAOTAI_MEDIA_UNSUPPORTED;
        const xiaotai_media_status_t status = media->set_inputs(o->rtc, true, XIAOTAI_MEDIA_CAMERA_OFF);
        if (status) return status;
        o->limit_us = xiaotai_time_us() + 1000LL * limit_ms;
    }
    if (event == OPEN_BEGIN) o->phase = OPEN_WAIT_END;
    if (event == OPEN_END && o->phase == OPEN_WAIT_END) o->phase = OPEN_DRAIN;
    if (event != OPEN_CUT && o->phase != OPEN_WAIT_END && xiaotai_time_us() < o->limit_us)
        opening_progress(o, media, tail_ms);

    const int64_t now = xiaotai_time_us();
    if (event == OPEN_CUT || now >= o->limit_us || (o->phase == OPEN_TAIL && now >= o->tail_us)) {
        /* BUSY/IO can retain silence. Retire this session instead of
         * acknowledging a gate transition that never completed. */
        const xiaotai_media_status_t status = media->set_inputs(o->rtc, false, XIAOTAI_MEDIA_CAMERA_OFF);
        if (status) return status;
        o->phase = OPEN_RELEASED;
        return XIAOTAI_MEDIA_OK;
    }
    int64_t next = o->limit_us;
    /* Observe late admission at each 20 ms audio period and always
     * recheck the seal on the final tick, even for a shorter tail. */
    if (o->phase != OPEN_WAIT_END && next - now > 20000) next = now + 20000;
    if (o->phase == OPEN_TAIL && o->tail_us < next) next = o->tail_us;
    *next_ms = (uint32_t)((next - now + 999) / 1000);
    return XIAOTAI_MEDIA_OK;
}
#endif

#if XIAOTAI_FEATURE_AI_TALK
ai_grant_t ai_request_grant(uint64_t gen, live_ai_handoff_kind_t target, bool up, bool down, int64_t timeout_us)
{
    const bool start = target == LIVE_AI_HANDOFF_NONE;
    const xiaotai_lease_request_t request = {
        .name = start ? "ai" : target == LIVE_AI_HANDOFF_ROOM_JOIN ? "room" : "call",
        .generation = gen,
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK |
                     (up ? XIAOTAI_RESOURCE_CAMERA : 0U) | (down ? XIAOTAI_RESOURCE_SCREEN : 0U),
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + timeout_us,
    };
    ai_grant_t grant = {.mask = request.resources};
    grant.error = xiaotai_lease_request(&request, &grant.key);
    if (!grant.error) {
        xiaotai_lease_snapshot_t snap = {0};
        grant.error = xiaotai_lease_snapshot(grant.key, &snap);
        grant.held = snap.held;
        grant.pending = snap.pending;
        grant.granted = !grant.error && snap.held == grant.mask && !snap.pending;
    }
    if (start && grant.error)
        XIAOTAI_LOGW(LIVE_TAG, "ai lease request failed: gen=%llu err=%d", (unsigned long long)gen, (int)grant.error);
    return grant;
}
#endif

#if XIAOTAI_FEATURE_AI_TALK
void live_sess_fail_ai_session_owner(uint64_t biz_gen, uint64_t rtc_gen, const char *stage, xiaotai_err_t err,
                                     bool stop_rtc, xiaotai_ui_ai_start_error_t fallback)
{
    const ai_failure_info_t failure = {
        .biz = biz_gen, .rtc = rtc_gen, .stage = stage, .error = err, .stop_rtc = stop_rtc,
    };
    ai_failure_snapshot_t snapshot = {.start_error = XIAOTAI_UI_AI_START_ERROR_NONE};
    if (!ai_session_owner.reject(&failure, fallback, &snapshot)) {
        ai_session_owner.stale();
        return;
    }

    if (snapshot.start_error != XIAOTAI_UI_AI_START_ERROR_NONE) {
        XIAOTAI_LOGW(LIVE_TAG, "ai %s failed: gen=%llu rtc_gen=%llu err=%d "
                     "ai_start_error=%u net_connected=%d cloud_online=%d",
                     stage ? stage : "unknown", (unsigned long long)biz_gen, (unsigned long long)rtc_gen,
                     (int)err, (unsigned)snapshot.start_error, snapshot.net_connected, snapshot.cloud_online);
    } else {
        XIAOTAI_LOGW(LIVE_TAG, "ai %s failed: gen=%llu rtc_gen=%llu err=%d",
                     stage ? stage : "unknown", (unsigned long long)biz_gen, (unsigned long long)rtc_gen, (int)err);
    }
    ai_session_owner.retire(rtc_gen, stop_rtc && snapshot.started);
}
#endif

void live_sess_flush_pending_ai_fail_owner(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    ai_failure_info_t failure;
    if (ai_session_owner.take_failure(&failure))
        live_sess_fail_ai_session_owner(failure.biz, failure.rtc, failure.stage, failure.error,
                                        failure.stop_rtc, XIAOTAI_UI_AI_START_ERROR_CONNECT);
    /* Recover even when a full owner FIFO rejected the worker's drain job. */
    ai_delivery_owner.arm();
#endif
}
