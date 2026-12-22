// SPDX-License-Identifier: MIT
/* Owner-serialized session and call arbitration for core/desk live business:
 * - strictly increasing nonzero generations per attempt
 * - incoming RINGING dedup, second incoming auto BUSY_REJECT
 * - independent ring_timeout_ms and answer_timeout_ms deadlines
 * - asynchronous handover via ③ (xiaotai_activity_begin) without polling
 * - atomic TALKING commit ONLY when previous_released && cloud_connected &&
 *   media_ready hold for the same generation before expiry
 * - #144 playback/PA start failure rollback to MEDIA_FAILED with independent
 *   retention of media/cloud/pump cleanup errors
 * - room creation with local-only 4-digit password vs strict 6+4 invite join
 *   that never falls back to creation. */
#include "live_state.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/port/mem.h"

/* ----------------------------------------------------------- helper calls */

static void cancel_call_timers_locked(void)
{
    if (g_live.ring_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ring_timer_id);
        g_live.ring_timer_id = 0U;
    }
    if (g_live.answer_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.answer_timer_id);
        g_live.answer_timer_id = 0U;
    }
    g_live.ring_deadline_us = 0;
    g_live.answer_deadline_us = 0;
}

static bool deadline_expired(int64_t deadline_us)
{
    return deadline_us > 0 && xiaotai_time_us() >= deadline_us;
}

void live_session_reset_timers_locked(void)
{
    cancel_call_timers_locked();
}

#define LIVE_AUDIO_STREAM_AI   1U
#define LIVE_AUDIO_STREAM_ROOM 1U
#define LIVE_AUDIO_STREAM_CALL 10U
#define LIVE_VIDEO_STREAM_NONE 0U
#define LIVE_VIDEO_STREAM_H264 11U

static xiaotai_err_t stop_pump_if_running(uint64_t generation)
{
    xiaotai_err_t (*installed_stop)(uint64_t) = NULL;
    xiaotai_live_pump_stop_fn legacy_stop = NULL;
    void *ctx = NULL;
    bool should_stop = false;

    live_lock_acquire();
    if (g_live.pump_running && g_live.pump_gen == generation) {
        g_live.pump_running = false;
        g_live.pump_gen = 0U;
        installed_stop = g_live.pump_ops.stop;
        legacy_stop = g_live.assembly.pump_stop;
        ctx = g_live.assembly.pump_ctx;
        should_stop = true;
    }
    live_lock_release();

    if (!should_stop) return XIAOTAI_OK;
    live_diag_count_pump_stop();
    if (installed_stop) return installed_stop(generation);
    return legacy_stop ? legacy_stop(generation, ctx) : XIAOTAI_OK;
}

static xiaotai_err_t start_pump_for_gen(uint64_t generation, uint8_t audio_stream, uint8_t video_stream)
{
    xiaotai_err_t (*installed_start)(uint64_t, uint8_t, uint8_t) = NULL;
    xiaotai_live_pump_start_fn legacy_start = NULL;
    void *ctx = NULL;
    live_lock_acquire();
    installed_start = g_live.pump_ops.start;
    legacy_start = g_live.assembly.pump_start;
    ctx = g_live.assembly.pump_ctx;
    live_lock_release();

    if (!installed_start && !legacy_start) return XIAOTAI_OK;
    const xiaotai_err_t err = installed_start ? installed_start(generation, audio_stream, video_stream)
                                              : legacy_start(generation, video_stream != LIVE_VIDEO_STREAM_NONE, ctx);
    if (err == XIAOTAI_OK) {
        live_lock_acquire();
        g_live.pump_running = true;
        g_live.pump_gen = generation;
        live_lock_release();
        live_diag_count_pump_start();
    }
    return err;
}

static xiaotai_err_t stop_cloud_rtc(uint64_t generation)
{
    xiaotai_cloud_service_session *s = NULL;
    xiaotai_err_t (*rtc_start)(xiaotai_cloud_service_session *, xiaotai_cloud_service_rtc_mode, uint64_t) = NULL;
    live_lock_acquire();
    if (g_live.has_cloud_ops && g_live.cloud_session && g_live.cloud_ops.rtc_start) {
        s = g_live.cloud_session;
        rtc_start = g_live.cloud_ops.rtc_start;
    }
    live_lock_release();
    if (!rtc_start || generation == 0U) return XIAOTAI_OK;
    return rtc_start(s, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, generation);
}

/* Re-verify a previously BUSY draining RTC generation per cloud_service.h:354-360
 * so a single dropped RTC_CLOSED event never permanently wedges future answers.
 * Clears draining_rtc_gen ONLY when IDLE returns XIAOTAI_OK (truly drained);
 * keeps draining_rtc_gen intact when still XIAOTAI_ERR_BUSY. */
static xiaotai_err_t recheck_draining_rtc_owner(void)
{
    uint64_t drain_gen = 0U;
    live_lock_acquire();
    drain_gen = g_live.draining_rtc_gen;
    live_lock_release();
    if (drain_gen == 0U) return XIAOTAI_OK;

    const xiaotai_err_t err = stop_cloud_rtc(drain_gen);
    if (err == XIAOTAI_OK) {
        live_lock_acquire();
        if (g_live.draining_rtc_gen == drain_gen) {
            g_live.draining_rtc_gen = 0U;
        }
        live_lock_release();
    }
    return err;
}

static void clear_older_draining_locked(uint64_t started_rtc_gen)
{
    if (g_live.draining_rtc_gen != 0U && g_live.draining_rtc_gen < started_rtc_gen) {
        g_live.draining_rtc_gen = 0U;
    }
}

static xiaotai_media_status_t stop_media_for_gen(uint64_t generation)
{
    bool started = false;
    const xiaotai_live_media_ops_t *mops = NULL;
    live_lock_acquire();
    if (g_live.media_started && g_live.media_gen == generation) {
        g_live.media_started = false;
        g_live.media_gen = 0U;
        started = true;
    }
    mops = live_media_ops();
    live_lock_release();
    if (!started || !mops->stop || generation == 0U) return XIAOTAI_MEDIA_OK;
    return mops->stop(generation, 0U);
}

static void end_fg_activity_locked(void)
{
    if (g_live.fg_activity_id != 0U) {
        const uint32_t id = g_live.fg_activity_id;
        g_live.fg_activity_id = 0U;
        live_lock_release();
        xiaotai_activity_end(id);
        live_lock_acquire();
    }
}

static void end_call_activity_locked(void)
{
    if (g_live.call_activity_id != 0U) {
        const uint32_t id = g_live.call_activity_id;
        g_live.call_activity_id = 0U;
        live_lock_release();
        xiaotai_activity_end(id);
        live_lock_acquire();
    }
}

static void clear_room_private_locked(void)
{
    g_live.room_created_locally = false;
    xiaotai_live_wipe(g_live.room_local_password, sizeof g_live.room_local_password);
    memset(&g_live.active_room, 0, sizeof g_live.active_room);
    memset(g_live.room_session_id, 0, sizeof g_live.room_session_id);
    g_live.snap.room_code[0] = '\0';
    g_live.snap.talker[0] = '\0';
    g_live.snap.room_members = 0U;
    g_live.snap.room_up = 0U;
    g_live.snap.room_down = 0U;
    g_live.snap.room_signal = 0U;
    g_live.snap.ptt = 0U;
}

static void teardown_fg_activity_owner(void)
{
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool was_room = false;
    xiaotai_cloud_service_room room_copy = {0};
    xiaotai_cloud_service_link link_copy = {0};

    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;

    live_lock_acquire();
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    rtc_gen = g_live.fg_rtc_gen;
    g_live.fg_rtc_gen = 0U;
    if (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE) {
        biz_gen = g_live.snap.ai.generation;
        g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
        g_live.snap.ai.elapsed_s = 0U;
        g_live.ai_start_us = 0;
        g_live.fg_has_access = false;
    } else if (g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE) {
        biz_gen = g_live.snap.room.generation;
        was_room = true;
        room_copy = g_live.active_room;
        link_copy.room = g_live.active_room;
        memcpy(link_copy.session_id, g_live.room_session_id, sizeof link_copy.session_id);
        g_live.snap.room.state = XIAOTAI_UI_SESSION_IDLE;
        g_live.snap.room.elapsed_s = 0U;
        g_live.room_start_us = 0;
        g_live.fg_has_access = false;
        clear_room_private_locked();
    } else if (g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE) {
        biz_gen = g_live.snap.view.generation;
        g_live.snap.view.state = XIAOTAI_UI_SESSION_IDLE;
        g_live.snap.view.elapsed_s = 0U;
        g_live.snap.view_video = 0U;
        g_live.view_start_us = 0;
        g_live.fg_has_access = false;
    }
    if (biz_gen != 0U) live_publish_locked();
    live_lock_release();

    if (biz_gen == 0U && rtc_gen == 0U) return;
    if (rtc_gen != 0U) {
        (void)stop_pump_if_running(rtc_gen);
        (void)stop_media_for_gen(rtc_gen);
    }
    if (was_room && has_cloud) {
        if (cops.room_presence)
            (void)cops.room_presence(cs, &link_copy, XIAOTAI_CLOUD_SERVICE_LEFT);
        if (cops.room_leave)
            (void)cops.room_leave(cs, &room_copy);
    }
    if (rtc_gen != 0U) {
        const xiaotai_err_t rtc_err = stop_cloud_rtc(rtc_gen);
        live_lock_acquire();
        if (rtc_err == XIAOTAI_ERR_BUSY) {
            g_live.draining_rtc_gen = rtc_gen;
            g_live.handover_drain_err = XIAOTAI_OK;
        } else if (rtc_err != XIAOTAI_OK) {
            if (g_live.draining_rtc_gen == rtc_gen) g_live.draining_rtc_gen = 0U;
            if (g_live.handover_pending) g_live.handover_drain_err = rtc_err;
        } else if (g_live.draining_rtc_gen == rtc_gen) {
            g_live.draining_rtc_gen = 0U;
        }
        live_lock_release();
    }
}

static void on_fg_activity_revoked(uint32_t id, xiaotai_revoke_t reason, void *ctx)
{
    (void)reason;
    (void)ctx;
    live_lock_acquire();
    if (g_live.fg_activity_id == id) g_live.fg_activity_id = 0U;
    live_lock_release();
    teardown_fg_activity_owner();
}

static void on_call_activity_revoked(uint32_t id, xiaotai_revoke_t reason, void *ctx)
{
    (void)reason;
    (void)ctx;
    uint64_t rtc_gen = 0U;
    live_lock_acquire();
    if (g_live.call_activity_id == id) g_live.call_activity_id = 0U;
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        rtc_gen = g_live.call_rtc_gen;
        g_live.call_rtc_gen = 0U;
        cancel_call_timers_locked();
        g_live.snap.call.state = XIAOTAI_UI_CALL_IDLE;
        g_live.snap.call.ringing = 0U;
        g_live.snap.call.end_reason = XIAOTAI_UI_LOCAL_HANGUP;
        g_live.handover_pending = false;
        g_live.handover_gen = 0U;
        live_publish_locked();
    }
    live_lock_release();
    if (rtc_gen != 0U) {
        (void)stop_pump_if_running(rtc_gen);
        (void)stop_media_for_gen(rtc_gen);
        if (stop_cloud_rtc(rtc_gen) == XIAOTAI_ERR_BUSY) {
            live_lock_acquire();
            g_live.draining_rtc_gen = rtc_gen;
            live_lock_release();
        }
    }
}

/* -------------------------------------------------------- call lifecycle */

static void resolve_peer_name_locked(const char *peer_id, char out[65])
{
    if (!peer_id || !peer_id[0]) {
        out[0] = '\0';
        return;
    }
    for (uint16_t i = 0U; i < g_live.snap.device_count; ++i) {
        if (strcmp(g_live.devices[i].id, peer_id) == 0 && g_live.devices[i].name[0] != '\0') {
            live_copy_utf8(out, 65U, g_live.devices[i].name);
            return;
        }
    }
    live_copy_utf8(out, 65U, peer_id);
}

static void finish_call_owner(uint64_t gen, xiaotai_ui_call_reason_t reason, bool teardown_resources)
{
    bool active_match = false;
    uint64_t rtc_gen = 0U;
    live_lock_acquire();
    if (g_live.snap.call.generation == gen && g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        active_match = true;
        rtc_gen = g_live.call_rtc_gen;
        g_live.call_rtc_gen = 0U;
        cancel_call_timers_locked();
        g_live.snap.call.state = XIAOTAI_UI_CALL_IDLE;
        g_live.snap.call.ringing = 0U;
        g_live.snap.call.end_reason = (uint8_t)reason;
        g_live.call_has_access = false;
        g_live.handover_pending = false;
        g_live.handover_gen = 0U;
        g_live.handover_drain_err = XIAOTAI_OK;
        g_live.call_talk_start_us = 0;
        end_call_activity_locked();
        live_publish_locked();
    }
    live_lock_release();

    if (active_match && teardown_resources) {
        if (rtc_gen != 0U) {
            (void)stop_pump_if_running(rtc_gen);
            (void)stop_media_for_gen(rtc_gen);
            if (stop_cloud_rtc(rtc_gen) == XIAOTAI_ERR_BUSY) {
                live_lock_acquire();
                g_live.draining_rtc_gen = rtc_gen;
                live_lock_release();
            }
        } else {
            /* Answering timed out/aborted before starting a new call RTC:
             * opportunistically re-verify any previously BUSY draining RTC. */
            (void)recheck_draining_rtc_owner();
        }
    }
}

static void rollback_call_media_failure_owner(uint64_t biz_gen, uint64_t rtc_gen,
                                              xiaotai_media_status_t original_media_status,
                                              xiaotai_err_t pump_start_err)
{
    /* #144: NEVER commit TALKING. Keep media_ready false, roll back safely,
     * and record every cleanup/shutdown error independently without masking
     * the original failure. */
    const xiaotai_err_t pump_cleanup = (pump_start_err != XIAOTAI_OK) ? pump_start_err : stop_pump_if_running(rtc_gen);
    const xiaotai_media_status_t media_cleanup = stop_media_for_gen(rtc_gen);
    const xiaotai_err_t cloud_cleanup = stop_cloud_rtc(rtc_gen);

    live_diag_record_media_failure(biz_gen, original_media_status, media_cleanup, cloud_cleanup, pump_cleanup);

    live_lock_acquire();
    if (cloud_cleanup == XIAOTAI_ERR_BUSY && rtc_gen != 0U) {
        g_live.draining_rtc_gen = rtc_gen;
    }
    if (g_live.snap.call.generation == biz_gen && g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        cancel_call_timers_locked();
        g_live.call_rtc_gen = 0U;
        g_live.snap.call.media_ready = 0U;
        g_live.snap.call.ringing = 0U;
        g_live.snap.call.state = XIAOTAI_UI_CALL_IDLE;
        g_live.snap.call.end_reason = XIAOTAI_UI_MEDIA_FAILED;
        g_live.call_has_access = false;
        g_live.handover_pending = false;
        g_live.handover_gen = 0U;
        g_live.handover_drain_err = XIAOTAI_OK;
        g_live.call_talk_start_us = 0;
        end_call_activity_locked();
        live_publish_locked();
    }
    live_lock_release();
}

static void try_commit_talking_owner(uint64_t gen)
{
    bool ready = false;
    bool expired = false;
    bool video = false;
    uint64_t rtc_gen = 0U;
    live_lock_acquire();
    if (g_live.snap.call.generation == gen &&
        g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING) {
        if (g_live.snap.call.incoming != 0U &&
            (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us))) {
            expired = true;
        } else if (g_live.snap.call.previous_released == 1U &&
                   g_live.snap.call.cloud_connected == 1U &&
                   g_live.snap.call.media_ready == 1U) {
            ready = true;
            video = g_live.snap.call.video != 0U;
            rtc_gen = g_live.call_rtc_gen;
        }
    }
    live_lock_release();
    if (expired) {
        finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (!ready) return;

    const xiaotai_err_t pump_err =
        start_pump_for_gen(rtc_gen, LIVE_AUDIO_STREAM_CALL, video ? LIVE_VIDEO_STREAM_H264 : LIVE_VIDEO_STREAM_NONE);
    if (pump_err != XIAOTAI_OK) {
        rollback_call_media_failure_owner(gen, rtc_gen, XIAOTAI_MEDIA_IO, pump_err);
        return;
    }

    bool expired_after_pump = false;
    live_lock_acquire();
    if (g_live.snap.call.generation == gen &&
        g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING &&
        g_live.call_rtc_gen == rtc_gen) {
        if (g_live.snap.call.incoming != 0U &&
            (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us))) {
            expired_after_pump = true;
        } else if (g_live.snap.call.previous_released == 1U &&
                   g_live.snap.call.cloud_connected == 1U &&
                   g_live.snap.call.media_ready == 1U) {
            cancel_call_timers_locked();
            g_live.snap.call.state = XIAOTAI_UI_CALL_TALKING;
            g_live.snap.call.ringing = 0U;
            g_live.call_talk_start_us = xiaotai_time_us();
            live_publish_locked();
        }
    }
    live_lock_release();
    if (expired_after_pump) {
        finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
    }
}

static void on_ring_timeout(void *ctx)
{
    const uint64_t gen = (uint64_t)(uintptr_t)ctx;
    bool expired = false;
    live_lock_acquire();
    if (g_live.snap.call.generation == gen && g_live.snap.call.state == XIAOTAI_UI_CALL_RINGING) {
        g_live.ring_timer_id = 0U;
        expired = true;
    }
    live_lock_release();
    if (!expired) {
        live_diag_count_stale();
        return;
    }
    /* RING_TIMEOUT leaves any existing foreground activity untouched! */
    finish_call_owner(gen, XIAOTAI_UI_RING_TIMEOUT, false);
}

static void on_answer_timeout(void *ctx)
{
    const uint64_t gen = (uint64_t)(uintptr_t)ctx;
    bool expired = false;
    live_lock_acquire();
    if (g_live.snap.call.generation == gen &&
        (g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING ||
         g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING)) {
        g_live.answer_timer_id = 0U;
        expired = true;
    }
    live_lock_release();
    if (!expired) {
        live_diag_count_stale();
        return;
    }
    finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
}

static void enter_call_connecting_owner(uint64_t gen)
{
    char peer_id[65];
    char room_id[64];
    bool video = false;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;
    const xiaotai_live_media_ops_t *mops = NULL;
    uint64_t rtc_gen = 0U;

    live_lock_acquire();
    if (g_live.snap.call.generation != gen || g_live.snap.call.state != XIAOTAI_UI_CALL_ANSWERING) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    if (g_live.snap.call.incoming != 0U &&
        (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us))) {
        live_lock_release();
        finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (g_live.draining_rtc_gen != 0U) {
        live_lock_release();
        return;
    }
    rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.call_rtc_gen = rtc_gen;
    g_live.snap.call.previous_released = 1U;
    g_live.snap.call.state = XIAOTAI_UI_CALL_CONNECTING;
    memcpy(peer_id, g_live.call_peer_id, sizeof peer_id);
    memcpy(room_id, g_live.call_room, sizeof room_id);
    video = g_live.snap.call.video != 0U;
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    mops = live_media_ops();
    live_publish_locked();
    live_lock_release();

    /* Step 1: Start cloud connection using strictly monotonic RTC generation. */
    if (has_cloud) {
        xiaotai_cloud_service_access acc = {0};
        xiaotai_err_t cerr = XIAOTAI_OK;
        if (cops.call_info) cerr = cops.call_info(cs, peer_id, room_id, &acc);
        if (cerr == XIAOTAI_OK) {
            live_lock_acquire();
            g_live.call_access_ref = acc.ref;
            g_live.call_has_access = true;
            live_lock_release();
            if (cops.rtc_start) cerr = cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc_gen);
        }
        if (cerr != XIAOTAI_OK) {
            finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
            return;
        }
        /* Re-verify this generation is still CONNECTING and before deadline. */
        live_lock_acquire();
        clear_older_draining_locked(rtc_gen);
        const bool still_connecting = g_live.snap.call.generation == gen &&
                                      g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING &&
                                      g_live.call_rtc_gen == rtc_gen;
        const bool expired = still_connecting && g_live.snap.call.incoming != 0U &&
                             (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us));
        live_lock_release();
        if (expired) {
            finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (!still_connecting) return;
    }

    /* Step 2: Prepare and start media pipeline (#144 strict gate). */
    const xiaotai_media_config_t mcfg = {
        .capture = true,
        .transmit = true,
        .decode_audio = true,
        .playback = true,
        .video = video ? XIAOTAI_VIDEO_H264 : XIAOTAI_VIDEO_OFF,
    };
    xiaotai_media_status_t mst = XIAOTAI_MEDIA_OK;
    if (mops->prepare_profile) {
        mst = mops->prepare_profile(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE);
    }
    if (mst != XIAOTAI_MEDIA_OK) {
        rollback_call_media_failure_owner(gen, rtc_gen, mst, XIAOTAI_OK);
        return;
    }
    live_lock_acquire();
    g_live.media_started = true;
    g_live.media_gen = rtc_gen;
    live_lock_release();

    if (mops->start) {
        mst = mops->start(rtc_gen);
    }
    if (mst != XIAOTAI_MEDIA_OK) {
        /* Playback or amplifier enable failure (#144): NEVER set media_ready,
         * NEVER commit TALKING, roll back safely and retain cleanup errors. */
        rollback_call_media_failure_owner(gen, rtc_gen, mst, XIAOTAI_OK);
        return;
    }

    bool expired_after_media = false;
    live_lock_acquire();
    if (g_live.snap.call.generation == gen &&
        g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING &&
        g_live.call_rtc_gen == rtc_gen) {
        if (g_live.snap.call.incoming != 0U &&
            (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us))) {
            expired_after_media = true;
        } else {
            g_live.snap.call.media_ready = 1U;
            live_publish_locked();
        }
    }
    live_lock_release();
    if (expired_after_media) {
        finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }

    try_commit_talking_owner(gen);
}

typedef struct {
    uint64_t generation;
    xiaotai_err_t result;
} handover_msg_t;

static void handover_complete_job(void *ctx)
{
    handover_msg_t *msg = (handover_msg_t *)ctx;
    const uint64_t gen = msg->generation;
    const xiaotai_err_t res = msg->result;
    xiaotai_mem_free(msg);
    live_session_on_handover_complete(gen, res);
}

static void start_answer_owner(uint64_t gen)
{
    uint32_t answer_ms = 0U;
    bool defer = false;
    bool ring_expired = false;

    live_lock_acquire();
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING || g_live.snap.call.generation != gen) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    if (deadline_expired(g_live.ring_deadline_us)) {
        ring_expired = true;
    } else {
        answer_ms = g_live.config.answer_timeout_ms;
        defer = g_live.handover_defer;
    }
    live_lock_release();

    if (ring_expired) {
        finish_call_owner(gen, XIAOTAI_UI_RING_TIMEOUT, false);
        return;
    }

    /* Arm independent answer deadline timer BEFORE revoking existing activity
     * or entering ANSWERING. Refusing to proceed when timer allocation fails
     * ensures TALKING can never be committed without an active deadline. */
    const int64_t ans_deadline = xiaotai_time_us() + (int64_t)answer_ms * 1000;
    uint32_t tid = 0U;
    if (xiaotai_timer_start(answer_ms, on_answer_timeout, (void *)(uintptr_t)gen, &tid) != XIAOTAI_OK) {
        finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }

    live_lock_acquire();
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING || g_live.snap.call.generation != gen) {
        live_lock_release();
        xiaotai_timer_cancel(tid);
        live_diag_count_stale();
        return;
    }
    if (g_live.ring_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ring_timer_id);
        g_live.ring_timer_id = 0U;
    }
    g_live.ring_deadline_us = 0;
    g_live.answer_timer_id = tid;
    g_live.answer_deadline_us = ans_deadline;
    g_live.snap.call.state = XIAOTAI_UI_CALL_ANSWERING;
    /* ringing stays set through incoming setup until TALKING or terminal exit. */
    g_live.snap.call.previous_released = 0U;
    g_live.snap.call.cloud_connected = 0U;
    g_live.snap.call.media_ready = 0U;
    g_live.handover_pending = true;
    g_live.handover_gen = gen;
    g_live.handover_drain_err = XIAOTAI_OK;
    const uint64_t prev_draining = g_live.draining_rtc_gen;
    live_publish_locked();
    live_lock_release();

    live_diag_count_handover_req();

    /* Request asynchronous handover via ③ arbitration. If an active foreground
     * activity is revoked, teardown_fg_activity_owner() runs synchronously and
     * records draining_rtc_gen when stop_cloud_rtc() returns BUSY. */
    const xiaotai_activity_t call_act = {
        .name = "call",
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK,
        .revoked = on_call_activity_revoked,
        .ctx = NULL,
        .generation = (uint32_t)gen,
    };
    uint32_t act_id = 0U;
    const xiaotai_err_t act_err = xiaotai_activity_begin(&call_act, &act_id);
    if (act_err != XIAOTAI_OK) {
        finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }

    bool still_answering = false;
    bool ans_expired = false;
    uint64_t drain_gen = 0U;
    xiaotai_err_t drain_err = XIAOTAI_OK;
    live_lock_acquire();
    g_live.call_activity_id = act_id;
    still_answering = g_live.handover_pending &&
                      g_live.handover_gen == gen &&
                      g_live.snap.call.generation == gen &&
                      g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
    if (still_answering) {
        ans_expired = g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us);
        drain_gen = g_live.draining_rtc_gen;
        drain_err = g_live.handover_drain_err;
        g_live.handover_drain_err = XIAOTAI_OK;
    }
    live_lock_release();

    if (!still_answering) return;
    if (ans_expired) {
        finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (drain_err != XIAOTAI_OK) {
        finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }
    if (drain_gen != 0U) {
        /* If draining_rtc_gen was carried over from an earlier teardown whose
         * single RTC_CLOSED event may have been dropped, re-verify via IDLE
         * per cloud_service.h:354-360. Never release while still BUSY. */
        if (drain_gen != prev_draining) {
            return;
        }
        const xiaotai_err_t recheck = recheck_draining_rtc_owner();
        if (recheck == XIAOTAI_ERR_BUSY) {
            return;
        }
        if (recheck != XIAOTAI_OK) {
            finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        live_lock_acquire();
        still_answering = g_live.handover_pending &&
                          g_live.handover_gen == gen &&
                          g_live.snap.call.generation == gen &&
                          g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
        ans_expired = still_answering &&
                      (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us));
        drain_gen = g_live.draining_rtc_gen;
        live_lock_release();
        if (!still_answering) return;
        if (ans_expired) {
            finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (drain_gen != 0U) return;
    }

    if (!defer) {
        handover_msg_t *msg = (handover_msg_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*msg));
        if (!msg) {
            finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        msg->generation = gen;
        msg->result = XIAOTAI_OK;
        if (xiaotai_run(handover_complete_job, msg) != XIAOTAI_OK) {
            xiaotai_mem_free(msg);
            finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        }
    }
}

void live_session_on_handover_complete(uint64_t generation, xiaotai_err_t result)
{
    bool valid = false;
    bool expired = false;
    bool needs_recheck = false;

    live_lock_acquire();
    valid = g_live.handover_pending &&
            g_live.handover_gen == generation &&
            g_live.snap.call.generation == generation &&
            g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
    if (valid) {
        if (g_live.snap.call.incoming != 0U &&
            (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us))) {
            expired = true;
            g_live.handover_pending = false;
            g_live.handover_gen = 0U;
        } else if (result == XIAOTAI_OK && g_live.draining_rtc_gen != 0U) {
            needs_recheck = true;
        } else {
            g_live.handover_pending = false;
            g_live.handover_gen = 0U;
        }
    }
    live_lock_release();

    if (!valid) {
        live_diag_count_stale();
        return;
    }
    if (expired) {
        finish_call_owner(generation, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (needs_recheck) {
        const xiaotai_err_t recheck = recheck_draining_rtc_owner();
        if (recheck == XIAOTAI_ERR_BUSY) {
            /* Previous RTC is still draining; keep waiting for its CLOSED event. */
            return;
        }
        if (recheck != XIAOTAI_OK) {
            finish_call_owner(generation, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        bool still_valid = false;
        bool late_expired = false;
        bool still_draining = false;
        live_lock_acquire();
        still_valid = g_live.handover_pending &&
                      g_live.handover_gen == generation &&
                      g_live.snap.call.generation == generation &&
                      g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
        if (still_valid) {
            if (g_live.snap.call.incoming != 0U &&
                (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us))) {
                late_expired = true;
                g_live.handover_pending = false;
                g_live.handover_gen = 0U;
            } else if (g_live.draining_rtc_gen != 0U) {
                still_draining = true;
            } else {
                g_live.handover_pending = false;
                g_live.handover_gen = 0U;
            }
        }
        live_lock_release();
        if (!still_valid) return;
        if (late_expired) {
            finish_call_owner(generation, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (still_draining) return;
    }
    if (result != XIAOTAI_OK) {
        finish_call_owner(generation, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }
    live_diag_count_handover_done();
    enter_call_connecting_owner(generation);
}

/* ------------------------------------------- AI / Room / View / Dial ops */

static void start_ai_owner(void)
{
    live_lock_acquire();
    if (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
        (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE && g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        return;
    }
    const uint64_t gen = live_alloc_gen_locked();
    live_lock_release();

    const xiaotai_activity_t ai_act = {
        .name = "ai",
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK,
        .revoked = on_fg_activity_revoked,
        .ctx = NULL,
        .generation = (uint32_t)gen,
    };
    uint32_t act_id = 0U;
    if (xiaotai_activity_begin(&ai_act, &act_id) != XIAOTAI_OK) return;

    live_lock_acquire();
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_activity_id = act_id;
    g_live.fg_rtc_gen = rtc_gen;
    g_live.snap.ai.generation = gen;
    g_live.snap.ai.state = XIAOTAI_UI_SESSION_CONNECTING;
    g_live.snap.ai.elapsed_s = 0U;
    g_live.snap.no_memory = 0U;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    live_publish_locked();
    live_lock_release();

    const xiaotai_media_config_t mcfg = {
        .capture = true,
        .transmit = true,
        .decode_audio = true,
        .playback = true,
        .video = XIAOTAI_VIDEO_OFF,
    };
    xiaotai_media_status_t mst = XIAOTAI_MEDIA_OK;
    if (mops->prepare_profile) mst = mops->prepare_profile(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE);
    if (mst == XIAOTAI_MEDIA_OK) {
        live_lock_acquire();
        g_live.media_started = true;
        g_live.media_gen = rtc_gen;
        live_lock_release();
        if (mops->start) mst = mops->start(rtc_gen);
    }
    if (mst != XIAOTAI_MEDIA_OK) {
        (void)stop_media_for_gen(rtc_gen);
        live_lock_acquire();
        g_live.fg_rtc_gen = 0U;
        g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
        if (mst == XIAOTAI_MEDIA_NO_MEMORY) g_live.snap.no_memory = 1U;
        ++g_live.snap.last_failures;
        end_fg_activity_locked();
        live_publish_locked();
        live_lock_release();
        return;
    }

    if (has_cloud) {
        xiaotai_cloud_service_access acc = {0};
        xiaotai_err_t cerr = cops.ai_access ? cops.ai_access(cs, &acc) : XIAOTAI_OK;
        if (cerr == XIAOTAI_OK) {
            live_lock_acquire();
            g_live.fg_access_ref = acc.ref;
            g_live.fg_has_access = true;
            live_lock_release();
            if (cops.rtc_start) cerr = cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc_gen);
        }
        if (cerr == XIAOTAI_OK) {
            live_lock_acquire();
            clear_older_draining_locked(rtc_gen);
            live_lock_release();
        } else {
            (void)stop_media_for_gen(rtc_gen);
            live_lock_acquire();
            g_live.fg_rtc_gen = 0U;
            g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
            ++g_live.snap.last_failures;
            end_fg_activity_locked();
            live_publish_locked();
            live_lock_release();
        }
    } else {
        live_lock_acquire();
        if (g_live.snap.ai.generation == gen) {
            g_live.snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
            g_live.ai_start_us = xiaotai_time_us();
            ++g_live.snap.rounds;
            live_publish_locked();
        }
        live_lock_release();
    }
}

static void generate_room_password(uint64_t gen, char out[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U])
{
    uint64_t x = (uint64_t)xiaotai_time_us() ^ (gen * UINT64_C(0x9E3779B97F4A7C15));
    x ^= x >> 30;
    x *= UINT64_C(0xBF58476D1CE4E5B9);
    x ^= x >> 27;
    const unsigned v = (unsigned)(x % 10000U);
    out[0] = (char)('0' + ((v / 1000U) % 10U));
    out[1] = (char)('0' + ((v / 100U) % 10U));
    out[2] = (char)('0' + ((v / 10U) % 10U));
    out[3] = (char)('0' + (v % 10U));
    out[4] = '\0';
}

static void format_session_id(uint64_t gen, char out[33])
{
    static const char hex[] = "0123456789abcdef";
    uint64_t hi = (uint64_t)xiaotai_time_us() ^ UINT64_C(0xA5A55A5A12345678);
    uint64_t lo = gen ^ UINT64_C(0x0F0F1E1E2D2D3C3C);
    for (unsigned i = 0U; i < 16U; ++i) {
        out[i] = hex[(hi >> ((15U - i) * 4U)) & 0xFU];
        out[16U + i] = hex[(lo >> ((15U - i) * 4U)) & 0xFU];
    }
    out[32] = '\0';
}

static void start_room_owner(const xiaotai_ui_room_invite_t *invite)
{
    live_lock_acquire();
    if (g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
        (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE && g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        return;
    }
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    const bool cloud_ready = has_cloud && cops.room_assignment != NULL &&
                             cops.room_connect != NULL && cops.rtc_start != NULL &&
                             (!invite || cops.room_join != NULL);
    if (!cloud_ready) {
        live_lock_release();
        return;
    }
    const uint64_t gen = live_alloc_gen_locked();
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    live_lock_release();

    const xiaotai_activity_t room_act = {
        .name = "room",
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK,
        .revoked = on_fg_activity_revoked,
        .ctx = NULL,
        .generation = (uint32_t)gen,
    };
    uint32_t act_id = 0U;
    if (xiaotai_activity_begin(&room_act, &act_id) != XIAOTAI_OK) return;

    xiaotai_cloud_service_room room = {0};
    bool created_locally = false;
    char local_pw[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U] = {0};
    xiaotai_err_t err = XIAOTAI_OK;

    if (invite) {
        /* 6+4 invite join: NEVER fall back to room_create or fabricate an
         * assignment on any failure or assignment mismatch! */
        err = cops.room_join(cs, invite->code, invite->password);
        if (err == XIAOTAI_OK) {
            err = cops.room_assignment(cs, &room);
        }
        if (err == XIAOTAI_OK && (!room.assigned || !room.id[0] || strcmp(room.code, invite->code) != 0)) {
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        }
    } else {
        err = cops.room_assignment(cs, &room);
        if (err == XIAOTAI_OK && !room.assigned) {
            if (!cops.room_create) {
                err = XIAOTAI_ERR_INVALID_STATE;
            } else {
                generate_room_password(gen, local_pw);
                err = cops.room_create(cs, local_pw);
                if (err == XIAOTAI_OK) {
                    err = cops.room_assignment(cs, &room);
                }
                if (err == XIAOTAI_OK && (!room.assigned || !room.id[0] || !room.code[0])) {
                    err = XIAOTAI_ERR_INVALID_RESPONSE;
                }
                if (err == XIAOTAI_OK) created_locally = true;
            }
        } else if (err == XIAOTAI_OK && (!room.id[0] || !room.code[0])) {
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        }
    }

    if (err != XIAOTAI_OK) {
        xiaotai_live_wipe(local_pw, sizeof local_pw);
        xiaotai_activity_end(act_id);
        return;
    }

    char session_id[33];
    format_session_id(gen, session_id);
    xiaotai_cloud_service_link link = {.room = room};
    memcpy(link.session_id, session_id, sizeof link.session_id);

    live_lock_acquire();
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_activity_id = act_id;
    g_live.fg_rtc_gen = rtc_gen;
    g_live.snap.room.generation = gen;
    g_live.snap.room.state = XIAOTAI_UI_SESSION_CONNECTING;
    g_live.snap.room.elapsed_s = 0U;
    g_live.active_room = room;
    memcpy(g_live.room_session_id, session_id, sizeof g_live.room_session_id);
    live_copy_utf8(g_live.snap.room_code, sizeof g_live.snap.room_code, room.code);
    g_live.room_created_locally = created_locally;
    if (created_locally) {
        memcpy(g_live.room_local_password, local_pw, sizeof g_live.room_local_password);
    } else {
        xiaotai_live_wipe(g_live.room_local_password, sizeof g_live.room_local_password);
    }
    xiaotai_live_wipe(local_pw, sizeof local_pw);
    live_publish_locked();
    live_lock_release();

    const xiaotai_media_config_t mcfg = {
        .capture = true,
        .transmit = false, /* starts listening */
        .decode_audio = true,
        .playback = true,
        .video = XIAOTAI_VIDEO_OFF,
    };
    xiaotai_media_status_t mst = XIAOTAI_MEDIA_OK;
    if (mops->prepare_profile) mst = mops->prepare_profile(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE);
    if (mst == XIAOTAI_MEDIA_OK) {
        live_lock_acquire();
        g_live.media_started = true;
        g_live.media_gen = rtc_gen;
        live_lock_release();
        if (mops->start) mst = mops->start(rtc_gen);
    }
    if (mst != XIAOTAI_MEDIA_OK) {
        (void)stop_media_for_gen(rtc_gen);
        live_lock_acquire();
        g_live.fg_rtc_gen = 0U;
        g_live.snap.room.state = XIAOTAI_UI_SESSION_IDLE;
        clear_room_private_locked();
        end_fg_activity_locked();
        live_publish_locked();
        live_lock_release();
        return;
    }

    xiaotai_cloud_service_access acc = {0};
    xiaotai_err_t cerr = cops.room_connect(cs, &link, &acc);
    if (cerr == XIAOTAI_OK) {
        live_lock_acquire();
        g_live.fg_access_ref = acc.ref;
        g_live.fg_has_access = true;
        live_lock_release();
        cerr = cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc_gen);
    }
    if (cerr == XIAOTAI_OK) {
        live_lock_acquire();
        clear_older_draining_locked(rtc_gen);
        live_lock_release();
    } else {
        (void)stop_media_for_gen(rtc_gen);
        live_lock_acquire();
        g_live.fg_rtc_gen = 0U;
        g_live.snap.room.state = XIAOTAI_UI_SESSION_IDLE;
        clear_room_private_locked();
        end_fg_activity_locked();
        live_publish_locked();
        live_lock_release();
    }
}

static void start_view_owner(void)
{
    live_lock_acquire();
    if (g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
        (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE && g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        return;
    }
    const uint64_t gen = live_alloc_gen_locked();
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    live_lock_release();

    const xiaotai_activity_t act = {
        .name = "view",
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_LINK,
        .revoked = on_fg_activity_revoked,
        .ctx = NULL,
        .generation = (uint32_t)gen,
    };
    uint32_t act_id = 0U;
    if (xiaotai_activity_begin(&act, &act_id) != XIAOTAI_OK) return;

    live_lock_acquire();
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_activity_id = act_id;
    g_live.fg_rtc_gen = rtc_gen;
    g_live.snap.view.generation = gen;
    g_live.snap.view.state = XIAOTAI_UI_SESSION_CONNECTING;
    g_live.snap.view_video = 1U;
    live_publish_locked();
    live_lock_release();

    if (has_cloud && cops.rtc_start) {
        if (cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, rtc_gen) == XIAOTAI_OK) {
            live_lock_acquire();
            clear_older_draining_locked(rtc_gen);
            live_lock_release();
        } else {
            live_lock_acquire();
            g_live.fg_rtc_gen = 0U;
            g_live.snap.view.state = XIAOTAI_UI_SESSION_IDLE;
            g_live.snap.view_video = 0U;
            end_fg_activity_locked();
            live_publish_locked();
            live_lock_release();
        }
    }
}

static void start_dial_owner(uint64_t book_gen, uint16_t index, bool video)
{
    char peer_id[65] = {0};
    char peer_name[65] = {0};
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;

    live_lock_acquire();
    if (g_live.snap.contacts_generation == 0U || book_gen != g_live.snap.contacts_generation ||
        index >= g_live.snap.device_count || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        live_lock_release();
        return;
    }
    memcpy(peer_id, g_live.devices[index].id, sizeof peer_id);
    memcpy(peer_name, g_live.devices[index].name, sizeof peer_name);
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    const uint64_t gen = live_alloc_gen_locked();
    live_lock_release();

    const xiaotai_activity_t call_act = {
        .name = "call",
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK |
                     (video ? XIAOTAI_RESOURCE_CAMERA : 0U),
        .revoked = on_call_activity_revoked,
        .ctx = NULL,
        .generation = (uint32_t)gen,
    };
    uint32_t act_id = 0U;
    if (xiaotai_activity_begin(&call_act, &act_id) != XIAOTAI_OK) return;

    char room[64] = {0};
    if (has_cloud && cops.call_request) {
        if (cops.call_request(cs, peer_id, video, room, sizeof room) != XIAOTAI_OK) {
            xiaotai_activity_end(act_id);
            live_lock_acquire();
            g_live.snap.call.generation = gen;
            g_live.snap.call.state = XIAOTAI_UI_CALL_IDLE;
            g_live.snap.call.end_reason = XIAOTAI_UI_CLOUD_FAILED;
            live_publish_locked();
            live_lock_release();
            return;
        }
    }

    live_lock_acquire();
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.call_activity_id = act_id;
    g_live.call_rtc_gen = rtc_gen;
    g_live.snap.call = (xiaotai_ui_call_t){
        .generation = gen,
        .state = XIAOTAI_UI_CALL_DIALING,
        .incoming = 0U,
        .ringing = 0U,
        .video = video ? 1U : 0U,
        .previous_released = 1U,
    };
    live_copy_utf8(g_live.snap.call.peer, sizeof g_live.snap.call.peer, peer_name[0] ? peer_name : peer_id);
    memcpy(g_live.call_peer_id, peer_id, sizeof g_live.call_peer_id);
    live_copy_utf8(g_live.call_room, sizeof g_live.call_room, room);
    live_publish_locked();
    live_lock_release();

    if (has_cloud && cops.rtc_start) {
        if (cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, rtc_gen) == XIAOTAI_OK) {
            live_lock_acquire();
            clear_older_draining_locked(rtc_gen);
            live_lock_release();
        } else {
            finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
        }
    }
}

/* ------------------------------------------- owner dispatch & events */

void live_session_dispatch_request(const xiaotai_ui_request_t *req, bool external)
{
    if (!req) return;
    /* Recheck origin gate on owner dispatch (defense in depth). */
    if (external && (req->action == XIAOTAI_UI_BIND_CONFIRM ||
                     req->action == XIAOTAI_UI_BIND_RETRY ||
                     req->action == XIAOTAI_UI_BIND_CANCEL)) {
        return;
    }

    switch ((xiaotai_ui_action_t)req->action) {
    case XIAOTAI_UI_AI_START:
        start_ai_owner();
        break;
    case XIAOTAI_UI_AI_SUBMIT: {
        uint64_t rtc_gen = 0U;
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        live_lock_acquire();
        if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.snap.ai.generation == req->generation) {
            rtc_gen = g_live.fg_rtc_gen;
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
        }
        live_lock_release();
        if (rtc_gen != 0U && cs && cops.rtc_send_command) {
            (void)cops.rtc_send_command(cs, rtc_gen, 1U, NULL, 0U);
        }
        break;
    }
    case XIAOTAI_UI_AI_STOP: {
        bool match = false;
        live_lock_acquire();
        if (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE && g_live.snap.ai.generation == req->generation) {
            match = true;
            end_fg_activity_locked();
        }
        live_lock_release();
        if (match) teardown_fg_activity_owner();
        else live_diag_count_stale();
        break;
    }
    case XIAOTAI_UI_DIAL:
        start_dial_owner(req->generation, req->value, false);
        break;
    case XIAOTAI_UI_VIDEO_DIAL:
        start_dial_owner(req->generation, req->value, true);
        break;
    case XIAOTAI_UI_ANSWER:
        start_answer_owner(req->generation);
        break;
    case XIAOTAI_UI_REJECT: {
        char room[64] = {0};
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        bool match = false;
        live_lock_acquire();
        if (g_live.snap.call.state == XIAOTAI_UI_CALL_RINGING && g_live.snap.call.generation == req->generation) {
            match = true;
            memcpy(room, g_live.call_room, sizeof room);
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
        }
        live_lock_release();
        if (!match) {
            live_diag_count_stale();
            break;
        }
        if (cs && cops.call_reject && room[0]) (void)cops.call_reject(cs, room);
        /* Rejecting a RINGING call leaves any existing activity untouched. */
        finish_call_owner(req->generation, XIAOTAI_UI_LOCAL_REJECT, false);
        break;
    }
    case XIAOTAI_UI_HANGUP: {
        char room[64] = {0};
        bool dialing = false;
        bool match = false;
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        live_lock_acquire();
        if (g_live.snap.call.generation == req->generation &&
            g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE &&
            g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING) {
            match = true;
            dialing = g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING;
            memcpy(room, g_live.call_room, sizeof room);
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
        }
        live_lock_release();
        if (!match) {
            live_diag_count_stale();
            break;
        }
        if (cs && room[0]) {
            if (dialing && cops.call_cancel) (void)cops.call_cancel(cs, room);
            else if (!dialing && cops.call_hangup) (void)cops.call_hangup(cs, room);
        }
        finish_call_owner(req->generation, XIAOTAI_UI_LOCAL_HANGUP, true);
        break;
    }
    case XIAOTAI_UI_ROOM_JOIN:
        start_room_owner(NULL);
        break;
    case XIAOTAI_UI_ROOM_JOIN_INVITE:
        start_room_owner(&req->invite);
        break;
    case XIAOTAI_UI_ROOM_TALK:
    case XIAOTAI_UI_ROOM_LISTEN: {
        const bool talk = req->action == XIAOTAI_UI_ROOM_TALK;
        bool match = false;
        uint64_t rtc_gen = 0U;
        const xiaotai_live_media_ops_t *mops = NULL;
        live_lock_acquire();
        if (g_live.snap.room.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.snap.room.generation == req->generation) {
            match = true;
            rtc_gen = g_live.fg_rtc_gen;
            g_live.snap.ptt = talk ? 1U : 0U;
            mops = live_media_ops();
            live_publish_locked();
        }
        live_lock_release();
        if (match && rtc_gen != 0U && mops && mops->set_capture) (void)mops->set_capture(rtc_gen, talk);
        else if (!match) live_diag_count_stale();
        break;
    }
    case XIAOTAI_UI_ROOM_LEAVE: {
        bool match = false;
        live_lock_acquire();
        if (g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE && g_live.snap.room.generation == req->generation) {
            match = true;
            end_fg_activity_locked();
        }
        live_lock_release();
        if (match) teardown_fg_activity_owner();
        else live_diag_count_stale();
        break;
    }
    case XIAOTAI_UI_VIEW_OPEN:
        start_view_owner();
        break;
    case XIAOTAI_UI_VIEW_CLOSE: {
        bool match = false;
        live_lock_acquire();
        if (g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE && g_live.snap.view.generation == req->generation) {
            match = true;
            end_fg_activity_locked();
        }
        live_lock_release();
        if (match) teardown_fg_activity_owner();
        else live_diag_count_stale();
        break;
    }
    case XIAOTAI_UI_SET_OUTPUT: {
        const unsigned pct = req->value > 100U ? 100U : req->value;
        const bool muted = req->muted != 0U;
        const xiaotai_live_media_ops_t *mops = live_media_ops();
        if (mops->set_output) (void)mops->set_output(pct, muted);
        live_lock_acquire();
        g_live.snap.volume_percent = (uint8_t)pct;
        g_live.snap.muted = muted ? 1U : 0U;
        live_publish_locked();
        live_lock_release();
        break;
    }
    case XIAOTAI_UI_BIND_CONFIRM:
    case XIAOTAI_UI_BIND_RETRY:
    case XIAOTAI_UI_BIND_CANCEL: {
        xiaotai_live_bind_hooks_t hooks = {0};
        live_lock_acquire();
        hooks = g_live.bind_hooks;
        live_lock_release();
        if (hooks.on_action) {
            (void)hooks.on_action((xiaotai_ui_action_t)req->action, req->generation, external, hooks.ctx);
        }
        break;
    }
    }
}

void live_session_on_call_signal(const xiaotai_cloud_service_call_signal *sig)
{
    if (!sig) return;

    live_lock_acquire();
    if (!g_live.registered || g_live.online_gen == 0U || sig->online_generation != g_live.online_gen) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }

    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_INCOMING) {
        if (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
            /* Deduplicate repeated notices for the same room + caller. */
            if (strcmp(g_live.call_room, sig->room_id) == 0 && strcmp(g_live.call_peer_id, sig->caller_id) == 0) {
                live_lock_release();
                live_diag_count_dup_ring();
                return;
            }
            /* Second distinct incoming call: auto BUSY_REJECT, keep primary untouched! */
            ++g_live.snap.call.busy_rejects;
            g_live.snap.call.second_reason = XIAOTAI_UI_BUSY_REJECT;
            xiaotai_cloud_service_session *cs = g_live.cloud_session;
            xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
            live_publish_locked();
            live_lock_release();
            if (cs && cops.call_reject && sig->room_id[0]) {
                (void)cops.call_reject(cs, sig->room_id);
            }
            return;
        }

        /* Fresh incoming call while call state is IDLE. Arm the ring timeout
         * timer FIRST; never enter RINGING without an active deadline timer. */
        const uint64_t gen = live_alloc_gen_locked();
        const uint32_t ring_ms = g_live.config.ring_timeout_ms;
        xiaotai_cloud_service_session *cs = g_live.cloud_session;
        xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        live_lock_release();

        const int64_t ring_deadline = xiaotai_time_us() + (int64_t)ring_ms * 1000;
        uint32_t tid = 0U;
        if (xiaotai_timer_start(ring_ms, on_ring_timeout, (void *)(uintptr_t)gen, &tid) != XIAOTAI_OK) {
            if (cs && cops.call_reject && sig->room_id[0]) {
                (void)cops.call_reject(cs, sig->room_id);
            }
            return;
        }

        live_lock_acquire();
        if (!g_live.registered || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
            live_lock_release();
            xiaotai_timer_cancel(tid);
            return;
        }
        g_live.ring_timer_id = tid;
        g_live.ring_deadline_us = ring_deadline;
        g_live.call_rtc_gen = 0U;
        g_live.snap.call = (xiaotai_ui_call_t){
            .generation = gen,
            .talking_s = 0U,
            .busy_rejects = 0U,
            .state = XIAOTAI_UI_CALL_RINGING,
            .end_reason = XIAOTAI_UI_REASON_NONE,
            .second_reason = XIAOTAI_UI_REASON_NONE,
            .incoming = 1U,
            .ringing = 1U,
            .video = 0U,
            .previous_released = 0U,
            .cloud_connected = 0U,
            .media_ready = 0U,
        };
        live_copy_utf8(g_live.call_room, sizeof g_live.call_room, sig->room_id);
        live_copy_utf8(g_live.call_peer_id, sizeof g_live.call_peer_id, sig->caller_id);
        resolve_peer_name_locked(sig->caller_id, g_live.snap.call.peer);
        live_publish_locked();
        live_lock_release();
        return;
    }

    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_CANCEL) {
        const bool match = g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE &&
                           g_live.snap.call.incoming == 1U &&
                           strcmp(g_live.call_room, sig->room_id) == 0;
        const uint64_t gen = g_live.snap.call.generation;
        const bool needs_teardown = g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING;
        live_lock_release();
        if (match) finish_call_owner(gen, XIAOTAI_UI_PEER_CANCEL, needs_teardown);
        else live_diag_count_stale();
        return;
    }

    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_REJECT) {
        const bool match = g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING &&
                           strcmp(g_live.call_room, sig->room_id) == 0;
        const uint64_t gen = g_live.snap.call.generation;
        live_lock_release();
        if (match) finish_call_owner(gen, XIAOTAI_UI_PEER_REJECT, true);
        else live_diag_count_stale();
        return;
    }

    if (sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL) {
        const bool match = g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE &&
                           strcmp(g_live.active_room.id, sig->room_id) == 0;
        if (match) end_fg_activity_locked();
        live_lock_release();
        if (match) teardown_fg_activity_owner();
        else live_diag_count_stale();
        return;
    }

    live_lock_release();
}

void live_session_on_rtc_event(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!ev || ev->generation == 0U) {
        live_diag_count_stale();
        return;
    }

    live_lock_acquire();
    /* P0-1: Handle completion of an asynchronous old RTC drain (CLOSED). */
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED &&
        g_live.draining_rtc_gen != 0U &&
        g_live.draining_rtc_gen == ev->generation) {
        g_live.draining_rtc_gen = 0U;
        const bool complete_now = g_live.handover_pending &&
                                  !g_live.handover_defer &&
                                  g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING &&
                                  g_live.handover_gen == g_live.snap.call.generation;
        const uint64_t hgen = g_live.handover_gen;
        const xiaotai_err_t hres = (ev->result == XIAOTAI_OK) ? XIAOTAI_OK : ev->result;
        live_lock_release();
        if (complete_now) {
            live_session_on_handover_complete(hgen, hres);
        }
        return;
    }

    /* Check call RTC generation match first (decoupled from business call.generation). */
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE &&
        g_live.call_rtc_gen != 0U &&
        g_live.call_rtc_gen == ev->generation) {
        const uint64_t biz_gen = g_live.snap.call.generation;
        const uint8_t state = g_live.snap.call.state;
        const bool incoming = g_live.snap.call.incoming != 0U;
        const bool expired = incoming && state == XIAOTAI_UI_CALL_CONNECTING &&
                             (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us));
        const bool has_acc = g_live.call_has_access;
        const xiaotai_cloud_service_access_ref ref = g_live.call_access_ref;
        xiaotai_cloud_service_session *cs = g_live.cloud_session;
        xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        live_lock_release();

        if (expired && (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY ||
                        ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED)) {
            finish_call_owner(biz_gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY) {
            if (state == XIAOTAI_UI_CALL_CONNECTING && has_acc && cs && cops.rtc_connect) {
                if (cops.rtc_connect(cs, ev->generation, ref) != XIAOTAI_OK) {
                    finish_call_owner(biz_gen, XIAOTAI_UI_CLOUD_FAILED, true);
                }
            }
            return;
        }
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
            if (state == XIAOTAI_UI_CALL_CONNECTING) {
                bool late_expired = false;
                live_lock_acquire();
                if (g_live.snap.call.generation == biz_gen &&
                    g_live.call_rtc_gen == ev->generation &&
                    g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING) {
                    if (g_live.snap.call.incoming != 0U &&
                        (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us))) {
                        late_expired = true;
                    } else {
                        g_live.snap.call.cloud_connected = 1U;
                        live_publish_locked();
                    }
                }
                live_lock_release();
                if (late_expired) {
                    finish_call_owner(biz_gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
                } else {
                    try_commit_talking_owner(biz_gen);
                }
            } else if (state == XIAOTAI_UI_CALL_DIALING) {
                /* Outgoing call connected; start media + pump with #144 check. */
                live_lock_acquire();
                g_live.snap.call.state = XIAOTAI_UI_CALL_CONNECTING;
                g_live.snap.call.cloud_connected = 1U;
                const bool video = g_live.snap.call.video != 0U;
                const xiaotai_live_media_ops_t *mops = live_media_ops();
                live_publish_locked();
                live_lock_release();
                const xiaotai_media_config_t mcfg = {
                    .capture = true, .transmit = true, .decode_audio = true, .playback = true,
                    .video = video ? XIAOTAI_VIDEO_H264 : XIAOTAI_VIDEO_OFF,
                };
                xiaotai_media_status_t mst = mops->prepare_profile
                                                 ? mops->prepare_profile(ev->generation, &mcfg,
                                                                         XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE)
                                                 : XIAOTAI_MEDIA_OK;
                if (mst == XIAOTAI_MEDIA_OK) {
                    live_lock_acquire();
                    g_live.media_started = true;
                    g_live.media_gen = ev->generation;
                    live_lock_release();
                    if (mops->start) mst = mops->start(ev->generation);
                }
                if (mst != XIAOTAI_MEDIA_OK) {
                    rollback_call_media_failure_owner(biz_gen, ev->generation, mst, XIAOTAI_OK);
                    return;
                }
                live_lock_acquire();
                if (g_live.snap.call.generation == biz_gen && g_live.call_rtc_gen == ev->generation) {
                    g_live.snap.call.media_ready = 1U;
                    live_publish_locked();
                }
                live_lock_release();
                try_commit_talking_owner(biz_gen);
            }
            return;
        }
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED) {
            const xiaotai_ui_call_reason_t reason =
                state == XIAOTAI_UI_CALL_TALKING ? XIAOTAI_UI_PEER_HANGUP : XIAOTAI_UI_CLOUD_FAILED;
            finish_call_owner(biz_gen, reason, true);
            return;
        }
        return;
    }

    /* Check AI RTC generation match. */
    if (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
        g_live.fg_rtc_gen != 0U &&
        g_live.fg_rtc_gen == ev->generation) {
        const uint64_t biz_gen = g_live.snap.ai.generation;
        const bool has_acc = g_live.fg_has_access;
        const xiaotai_cloud_service_access_ref ref = g_live.fg_access_ref;
        xiaotai_cloud_service_session *cs = g_live.cloud_session;
        xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        live_lock_release();

        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY && has_acc && cs && cops.rtc_connect) {
            (void)cops.rtc_connect(cs, ev->generation, ref);
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
            const xiaotai_err_t perr = start_pump_for_gen(ev->generation, LIVE_AUDIO_STREAM_AI, LIVE_VIDEO_STREAM_NONE);
            if (perr == XIAOTAI_OK) {
                live_lock_acquire();
                if (g_live.snap.ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
                    g_live.snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
                    g_live.ai_start_us = xiaotai_time_us();
                    ++g_live.snap.rounds;
                    live_publish_locked();
                }
                live_lock_release();
            } else {
                live_diag_record_media_failure(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_MEDIA_OK, XIAOTAI_OK, perr);
                live_lock_acquire();
                ++g_live.snap.last_failures;
                end_fg_activity_locked();
                live_lock_release();
                teardown_fg_activity_owner();
            }
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED) {
            live_lock_acquire();
            end_fg_activity_locked();
            live_lock_release();
            teardown_fg_activity_owner();
        }
        return;
    }

    /* Check Room RTC generation match. */
    if (g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE &&
        g_live.fg_rtc_gen != 0U &&
        g_live.fg_rtc_gen == ev->generation) {
        const uint64_t biz_gen = g_live.snap.room.generation;
        const bool has_acc = g_live.fg_has_access;
        const xiaotai_cloud_service_access_ref ref = g_live.fg_access_ref;
        xiaotai_cloud_service_session *cs = g_live.cloud_session;
        xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        xiaotai_cloud_service_link link = {.room = g_live.active_room};
        memcpy(link.session_id, g_live.room_session_id, sizeof link.session_id);
        live_lock_release();

        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY && has_acc && cs && cops.rtc_connect) {
            (void)cops.rtc_connect(cs, ev->generation, ref);
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
            const xiaotai_err_t perr =
                start_pump_for_gen(ev->generation, LIVE_AUDIO_STREAM_ROOM, LIVE_VIDEO_STREAM_NONE);
            if (perr == XIAOTAI_OK) {
                if (cs && cops.room_presence) (void)cops.room_presence(cs, &link, XIAOTAI_CLOUD_SERVICE_JOINED);
                live_lock_acquire();
                if (g_live.snap.room.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
                    g_live.snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
                    g_live.room_start_us = xiaotai_time_us();
                    live_publish_locked();
                }
                live_lock_release();
            } else {
                live_diag_record_media_failure(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_MEDIA_OK, XIAOTAI_OK, perr);
                live_lock_acquire();
                end_fg_activity_locked();
                live_lock_release();
                teardown_fg_activity_owner();
            }
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED) {
            live_lock_acquire();
            end_fg_activity_locked();
            live_lock_release();
            teardown_fg_activity_owner();
        }
        return;
    }

    /* Check View RTC generation match. */
    if (g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE &&
        g_live.fg_rtc_gen != 0U &&
        g_live.fg_rtc_gen == ev->generation) {
        const uint64_t biz_gen = g_live.snap.view.generation;
        live_lock_release();
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
            const xiaotai_err_t perr =
                start_pump_for_gen(ev->generation, LIVE_AUDIO_STREAM_CALL, LIVE_VIDEO_STREAM_H264);
            if (perr == XIAOTAI_OK) {
                live_lock_acquire();
                if (g_live.snap.view.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
                    g_live.snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
                    g_live.view_start_us = xiaotai_time_us();
                    live_publish_locked();
                }
                live_lock_release();
            } else {
                live_diag_record_media_failure(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_MEDIA_OK, XIAOTAI_OK, perr);
                live_lock_acquire();
                end_fg_activity_locked();
                live_lock_release();
                teardown_fg_activity_owner();
            }
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED) {
            live_lock_acquire();
            end_fg_activity_locked();
            live_lock_release();
            teardown_fg_activity_owner();
        }
        return;
    }

    live_lock_release();
    live_diag_count_stale();
}

/* --------------------------------- async owner posting for event injection */

static void call_signal_job(void *ctx)
{
    xiaotai_cloud_service_call_signal *copy = (xiaotai_cloud_service_call_signal *)ctx;
    live_session_on_call_signal(copy);
    xiaotai_mem_free(copy);
}

static void rtc_event_job(void *ctx)
{
    xiaotai_cloud_service_rtc_event *copy = (xiaotai_cloud_service_rtc_event *)ctx;
    live_session_on_rtc_event(copy);
    xiaotai_mem_free(copy);
}

xiaotai_err_t xiaotai_live_feed_call_signal(const xiaotai_cloud_service_call_signal *signal)
{
    if (!signal) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_on_owner()) {
        live_session_on_call_signal(signal);
        return XIAOTAI_OK;
    }
    xiaotai_cloud_service_call_signal *copy =
        (xiaotai_cloud_service_call_signal *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*copy));
    if (!copy) return XIAOTAI_ERR_NO_MEM;
    *copy = *signal;
    const xiaotai_err_t err = xiaotai_run(call_signal_job, copy);
    if (err != XIAOTAI_OK) xiaotai_mem_free(copy);
    return err;
}

xiaotai_err_t xiaotai_live_feed_rtc_event(const xiaotai_cloud_service_rtc_event *event)
{
    if (!event) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_on_owner()) {
        live_session_on_rtc_event(event);
        return XIAOTAI_OK;
    }
    xiaotai_cloud_service_rtc_event *copy =
        (xiaotai_cloud_service_rtc_event *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*copy));
    if (!copy) return XIAOTAI_ERR_NO_MEM;
    *copy = *event;
    const xiaotai_err_t err = xiaotai_run(rtc_event_job, copy);
    if (err != XIAOTAI_OK) xiaotai_mem_free(copy);
    return err;
}

xiaotai_err_t xiaotai_live_complete_handover(uint64_t generation, xiaotai_err_t result)
{
    if (generation == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_on_owner()) {
        live_session_on_handover_complete(generation, result);
        return XIAOTAI_OK;
    }
    handover_msg_t *msg = (handover_msg_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*msg));
    if (!msg) return XIAOTAI_ERR_NO_MEM;
    msg->generation = generation;
    msg->result = result;
    const xiaotai_err_t err = xiaotai_run(handover_complete_job, msg);
    if (err != XIAOTAI_OK) xiaotai_mem_free(msg);
    return err;
}
