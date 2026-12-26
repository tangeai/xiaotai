// SPDX-License-Identifier: MIT
/* AI chat (0x2100 protocol) and AI voice intent handoff domain for core/desk live session. */
#include "live_session_internal.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/ai_wire.h"
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "ai_interrupt.h"
#include "local.h"
#endif
#include "xiaotai/port/log.h"

void live_sess_cancel_ai_connect_timer_locked(void)
{
    if (g_live.ai_connect_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ai_connect_timer_id);
        g_live.ai_connect_timer_id = 0U;
    }
    g_live.ai_connect_timer_gen = 0U;
}

void live_sess_cancel_ai_handshake_timer_locked(void)
{
    if (g_live.ai_handshake_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ai_handshake_timer_id);
        g_live.ai_handshake_timer_id = 0U;
    }
    g_live.ai_handshake_timer_gen = 0U;
}

void live_sess_clear_ai_handoff_locked(void)
{
    g_live.ai_handoff_pending = false;
    g_live.ai_handoff_done_pending = false;
    g_live.ai_handoff_done_queued = false;
    g_live.ai_handoff_reply_failed = false;
    g_live.ai_handoff_wait_drain = false;
    g_live.ai_handoff_remote_ended = false;
    g_live.ai_handoff_cancel_biz_gen = 0U;
    g_live.ai_handoff_remote_end_rtc_gen = 0U;
    xiaotai_live_wipe(&g_live.ai_handoff, sizeof g_live.ai_handoff);
}

void live_sess_clear_ai_handoff_target_locked(void)
{
    g_live.ai_handoff_target_inflight = false;
    g_live.ai_handoff_target_done_pending = false;
    g_live.ai_handoff_target_done_queued = false;
    g_live.ai_handoff_target_kind = LIVE_AI_HANDOFF_NONE;
    g_live.ai_handoff_target_biz_gen = 0U;
    g_live.ai_handoff_target_rtc_gen = 0U;
    g_live.ai_handoff_target_online_gen = 0U;
    g_live.ai_handoff_target_err = XIAOTAI_OK;
    g_live.ai_handoff_target_stage = NULL;
    g_live.ai_handoff_target_pending_room_id[0] = '\0';
    xiaotai_live_wipe(g_live.ai_handoff_target_call_room, sizeof g_live.ai_handoff_target_call_room);
    xiaotai_live_wipe(&g_live.ai_handoff_target_room, sizeof g_live.ai_handoff_target_room);
    xiaotai_live_wipe(&g_live.ai_handoff_target_access_ref, sizeof g_live.ai_handoff_target_access_ref);
}

static void finish_caption_locked(void)
{
    g_live.ai_caption_open = false;
    g_live.ai_caption_cut = false;
}

static void clear_caption_locked(void)
{
    if (g_live.snap.ai_text[0] || g_live.snap.ai_emotion[0]) ++g_live.snap.ai_caption_seq;
    memset(g_live.snap.ai_text, 0, sizeof g_live.snap.ai_text);
    memset(g_live.snap.ai_emotion, 0, sizeof g_live.snap.ai_emotion);
    g_live.snap.ai_caption_duration_ms = 0U;
    finish_caption_locked();
}

static const char *caption_emotion(const char *word)
{
    static const struct { const char *tag, *alias; } emotions[] = {
        {"neutral", "中性"}, {"happy", "开心"}, {"laughing", "兴奋"}, {"relaxed", "温和"},
        {"loving", "安慰"}, {"thinking", "思考"}, {"surprised", "惊讶"}, {"confident", "严肃"},
        {"sleepy", "困倦"}, {"confused", "困惑"}, {"funny", NULL}, {"sad", NULL},
        {"angry", NULL}, {"crying", NULL}, {"embarrassed", NULL}, {"shocked", NULL},
        {"winking", NULL}, {"cool", NULL}, {"delicious", NULL}, {"kissy", NULL}, {"silly", NULL},
    };
    if (!word || !word[0]) return NULL;
    for (size_t i = 0; i < sizeof emotions / sizeof emotions[0]; ++i) {
        if (!strcmp(word, emotions[i].tag) || (emotions[i].alias && !strcmp(word, emotions[i].alias)))
            return emotions[i].tag;
    }
    return NULL;
}

static void caption_locked(const xiaotai_ai_wire_message_t *msg)
{
    const char *tag = caption_emotion(msg->emotion);
    if (!msg->text[0] && !msg->truncated && !tag) {
        if (msg->final) finish_caption_locked();
        return;
    }
    /* An unfinished replacement shares the sentence's emotion, not its text. */
    if (!g_live.ai_caption_open) g_live.snap.ai_emotion[0] = '\0';
    if (!g_live.ai_caption_open || !msg->pieces) {
        g_live.snap.ai_text[0] = '\0';
        g_live.ai_caption_cut = false;
    }
    g_live.ai_caption_open = !msg->final;
    const bool changed = tag && strcmp(tag, g_live.snap.ai_emotion);
    if (changed) live_copy_utf8(g_live.snap.ai_emotion, sizeof g_live.snap.ai_emotion, tag);

    /* After the first missing character no later fragment is a safe prefix. */
    const bool ignored = g_live.ai_caption_cut && !changed;
    if (msg->truncated) g_live.ai_caption_cut = true;
    if (!g_live.ai_caption_cut && msg->text[0]) {
        const size_t used = strlen(g_live.snap.ai_text);
        const size_t room = sizeof g_live.snap.ai_text - used;
        live_copy_utf8(g_live.snap.ai_text + used, room, msg->text);
        g_live.ai_caption_cut = strlen(msg->text) >= room;
    }
    if (msg->final) finish_caption_locked();
    if (!ignored) ++g_live.snap.ai_caption_seq;
}

void live_sess_clear_ai_protocol_locked(void)
{
    live_sess_cancel_ai_connect_timer_locked();
    live_sess_cancel_ai_handshake_timer_locked();
    g_live.ai_role_id[0] = '\0';
    g_live.ai_request_id[0] = '\0';
    g_live.ai_handshake_sent = false;
    g_live.ai_handshake_acked = false;
    clear_caption_locked();
    g_live.ai_round_started = false;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    g_live.ai_drain_deadline = 0;
    g_live.ai_await_begin = false;
    g_live.ai_interrupt_size = 0;
    xiaotai_live_wipe(g_live.ai_interrupt_packet, sizeof g_live.ai_interrupt_packet);
#endif
    g_live.ai_fail_pending = false;
    g_live.ai_fail_biz_gen = 0U;
    g_live.ai_fail_rtc_gen = 0U;
    g_live.ai_fail_stage = NULL;
    g_live.ai_fail_err = XIAOTAI_OK;
    g_live.ai_fail_stop_rtc = false;
    g_live.snap.ai_phase = XIAOTAI_UI_AI_IDLE;
    g_live.snap.ai_speaker = XIAOTAI_UI_SPEAKER_NONE;
    g_live.snap.ai_level = 0U;
}

static void format_ai_request_id(uint64_t rtc_gen, char out[XIAOTAI_AI_WIRE_REQUEST_ID_MAX])
{
    static const char hex[] = "0123456789abcdef";
    uint64_t x = ((uint64_t)xiaotai_time_us() << 16) ^ (rtc_gen * UINT64_C(0x9E3779B97F4A7C15));
    if (x == 0U) x = rtc_gen ? rtc_gen : 1U;
    for (unsigned i = 0U; i < 16U; ++i) {
        out[i] = hex[(x >> ((15U - i) * 4U)) & 0xFU];
    }
    out[16] = '\0';
}

static void fail_ai_session_owner(uint64_t biz_gen, uint64_t rtc_gen, const char *stage, xiaotai_err_t err,
                                  bool stop_rtc)
{
    bool matched = false;
    bool rtc_started = false;
    live_lock_acquire();
    if (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
        g_live.snap.ai.generation == biz_gen &&
        g_live.fg_rtc_gen == rtc_gen) {
        matched = true;
        rtc_started = g_live.fg_rtc_started;
        if (stop_rtc && rtc_gen != 0U && rtc_started && g_live.ai_io_running) {
            g_live.ai_cancel_drain_rtc_gen = rtc_gen;
        }
        g_live.fg_rtc_gen = 0U;
        g_live.fg_rtc_started = false;
        g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
        g_live.snap.ai.elapsed_s = 0U;
        g_live.ai_start_us = 0;
        g_live.fg_has_access = false;
        live_sess_clear_ai_protocol_locked();
        live_sess_clear_ai_handoff_locked();
        ++g_live.snap.last_failures;
        live_publish_locked();
    }
    live_lock_release();

    if (!matched) {
        live_diag_count_stale();
        return;
    }

    XIAOTAI_LOGW(LIVE_TAG, "ai %s failed: gen=%llu rtc_gen=%llu err=%d",
                 stage ? stage : "unknown", (unsigned long long)biz_gen, (unsigned long long)rtc_gen, (int)err);
    bool hold_lease_for_drain = false;
    if (rtc_gen != 0U) {
        (void)live_sess_stop_pump_if_running(rtc_gen);
        (void)live_sess_stop_media_for_gen(rtc_gen);
        if (stop_rtc && rtc_started) {
            const xiaotai_err_t rtc_err = live_sess_stop_cloud_rtc(rtc_gen);
            live_lock_acquire();
            if (rtc_err == XIAOTAI_ERR_BUSY) {
                g_live.draining_rtc_gen = rtc_gen;
                g_live.handover_drain_err = XIAOTAI_OK;
                if (g_live.fg_lease.active && !g_live.ai_io_stopping) {
                    g_live.fg_lease_draining_rtc_gen = rtc_gen;
                    hold_lease_for_drain = true;
                }
            } else {
                if (g_live.draining_rtc_gen == rtc_gen) {
                    g_live.draining_rtc_gen = 0U;
                    live_sess_cancel_rtc_drain_timer_if_idle_locked();
                }
                if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            }
            live_lock_release();
            if (rtc_err == XIAOTAI_ERR_BUSY) {
                live_sess_arm_rtc_drain_retry_owner(rtc_gen);
            }
        }
    }
    if (!hold_lease_for_drain) {
        live_sess_lease_release_owner(&g_live.fg_lease);
    }
}

void live_sess_flush_pending_ai_fail_owner(void)
{
    bool has_fail = false;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    const char *stage = NULL;
    xiaotai_err_t err = XIAOTAI_OK;
    bool stop_rtc = false;

    live_lock_acquire();
    if (g_live.ai_fail_pending) {
        has_fail = true;
        biz_gen = g_live.ai_fail_biz_gen;
        rtc_gen = g_live.ai_fail_rtc_gen;
        stage = g_live.ai_fail_stage;
        err = g_live.ai_fail_err;
        stop_rtc = g_live.ai_fail_stop_rtc;
        g_live.ai_fail_pending = false;
        g_live.ai_fail_biz_gen = 0U;
        g_live.ai_fail_rtc_gen = 0U;
        g_live.ai_fail_stage = NULL;
        g_live.ai_fail_err = XIAOTAI_OK;
        g_live.ai_fail_stop_rtc = false;
    }
    live_lock_release();

    if (has_fail) {
        fail_ai_session_owner(biz_gen, rtc_gen, stage, err, stop_rtc);
    }

    /* Owner safety net: if an earlier off-owner drain handoff hit a full
     * xiaotai_run queue, arm the 80ms drain retry timer here on owner. */
    live_sess_arm_drain_retry_owner();
}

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

static void ai_handoff_target_done_job(void *ctx)
{
    (void)ctx;
    live_sess_flush_pending_ai_handoff_target_owner();
}

void live_sess_ai_post_handoff_done_job_owner(void)
{
    bool need_post = false;
    live_lock_acquire();
    if (!g_live.ai_io_stopping && g_live.ai_handoff_done_pending && !g_live.ai_handoff_done_queued) {
        need_post = true;
    }
    live_lock_release();
    if (!need_post) return;
    /* Enqueue to the tail of the owner FIFO so any already-queued terminal bus
     * event (e.g. XIAOTAI_EVENT_CLOUD_SERVICE_RTC) always runs strictly before
     * evaluating ai_handoff_reply_failed (Memo #2). */
    if (xiaotai_run(ai_handoff_done_job, NULL) == XIAOTAI_OK) {
        live_lock_acquire();
        if (g_live.ai_handoff_done_pending) g_live.ai_handoff_done_queued = true;
        live_lock_release();
    } else {
        live_sess_arm_drain_retry_owner();
    }
}

void live_sess_ai_post_handoff_target_done_job_owner(void)
{
    bool need_post = false;
    live_lock_acquire();
    if (!g_live.ai_io_stopping && g_live.ai_handoff_target_done_pending && !g_live.ai_handoff_target_done_queued) {
        need_post = true;
    }
    live_lock_release();
    if (!need_post) return;
    if (xiaotai_run(ai_handoff_target_done_job, NULL) == XIAOTAI_OK) {
        live_lock_acquire();
        if (g_live.ai_handoff_target_done_pending) g_live.ai_handoff_target_done_queued = true;
        live_lock_release();
    } else {
        live_sess_arm_drain_retry_owner();
    }
}

static void post_ai_handoff_done(uint64_t biz_gen, uint64_t rtc_gen, bool reply_failed)
{
    live_lock_acquire();
    const bool match = !g_live.ai_io_stopping &&
                       g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING &&
                       g_live.snap.ai.generation == biz_gen &&
                       g_live.fg_rtc_gen == rtc_gen;
    if (match) {
        g_live.ai_handoff_done_pending = true;
        g_live.ai_handoff_done_queued = false;
        g_live.ai_handoff_reply_failed = reply_failed;
    }
    live_lock_release();

    if (!match || !xiaotai_framework_active()) return;

    const int64_t deadline = xiaotai_time_us() + 500000LL;
    for (;;) {
        if (xiaotai_run(ai_handoff_done_job, NULL) == XIAOTAI_OK) {
            live_lock_acquire();
            if (g_live.ai_handoff_done_pending) g_live.ai_handoff_done_queued = true;
            live_lock_release();
            return;
        }
        live_lock_acquire();
        const bool still_pending = g_live.ai_handoff_done_pending && !g_live.ai_io_stopping;
        live_lock_release();
        if (!still_pending || !xiaotai_framework_active()) return;
        if (xiaotai_time_us() >= deadline) {
            live_sess_request_drain_retry();
            return;
        }
        xiaotai_delay_ms(5U);
    }
}

static void post_ai_handoff_target_done(live_ai_handoff_kind_t kind, uint64_t biz_gen, uint64_t rtc_gen,
                                        uint64_t online_gen, xiaotai_err_t err, const char *stage,
                                        const char *call_room, const xiaotai_cloud_service_room *room,
                                        const xiaotai_cloud_service_access_ref *access_ref)
{
    bool post = false;
    live_lock_acquire();
    g_live.ai_handoff_target_inflight = false;
    if (!g_live.ai_io_stopping) {
        g_live.ai_handoff_target_done_pending = true;
        g_live.ai_handoff_target_done_queued = false;
        g_live.ai_handoff_target_kind = kind;
        g_live.ai_handoff_target_biz_gen = biz_gen;
        g_live.ai_handoff_target_rtc_gen = rtc_gen;
        g_live.ai_handoff_target_online_gen = online_gen;
        g_live.ai_handoff_target_err = err;
        g_live.ai_handoff_target_stage = stage;
        if (call_room && call_room[0]) {
            live_copy_utf8(g_live.ai_handoff_target_call_room, sizeof g_live.ai_handoff_target_call_room, call_room);
        } else {
            g_live.ai_handoff_target_call_room[0] = '\0';
        }
        if (room) g_live.ai_handoff_target_room = *room;
        else memset(&g_live.ai_handoff_target_room, 0, sizeof g_live.ai_handoff_target_room);
        if (access_ref) g_live.ai_handoff_target_access_ref = *access_ref;
        else memset(&g_live.ai_handoff_target_access_ref, 0, sizeof g_live.ai_handoff_target_access_ref);
        post = true;
    }
    live_lock_release();

    if (!post || !xiaotai_framework_active()) return;

    const int64_t deadline = xiaotai_time_us() + 500000LL;
    for (;;) {
        if (xiaotai_run(ai_handoff_target_done_job, NULL) == XIAOTAI_OK) {
            live_lock_acquire();
            if (g_live.ai_handoff_target_done_pending) g_live.ai_handoff_target_done_queued = true;
            live_lock_release();
            return;
        }
        live_lock_acquire();
        const bool still_pending = g_live.ai_handoff_target_done_pending && !g_live.ai_io_stopping;
        live_lock_release();
        if (!still_pending || !xiaotai_framework_active()) return;
        if (xiaotai_time_us() >= deadline) {
            live_sess_request_drain_retry();
            return;
        }
        xiaotai_delay_ms(5U);
    }
}

static void post_ai_io_fail(uint64_t biz_gen, uint64_t rtc_gen, const char *stage, xiaotai_err_t err, bool stop_rtc)
{
    /* Static failure slot inside g_live: zero heap allocation (immune to OOM). */
    live_lock_acquire();
    const bool match = !g_live.ai_io_stopping &&
                       g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
                       g_live.snap.ai.generation == biz_gen &&
                       g_live.fg_rtc_gen == rtc_gen;
    if (match) {
        g_live.ai_fail_pending = true;
        g_live.ai_fail_biz_gen = biz_gen;
        g_live.ai_fail_rtc_gen = rtc_gen;
        g_live.ai_fail_stage = stage;
        g_live.ai_fail_err = err;
        g_live.ai_fail_stop_rtc = stop_rtc;
    }
    live_lock_release();

    if (!match || !xiaotai_framework_active()) return;

    const int64_t deadline = xiaotai_time_us() + 500000LL;
    for (;;) {
        if (xiaotai_run(ai_io_fail_job, NULL) == XIAOTAI_OK) return;
        live_lock_acquire();
        const bool still_pending = g_live.ai_fail_pending &&
                                   g_live.ai_fail_biz_gen == biz_gen &&
                                   g_live.ai_fail_rtc_gen == rtc_gen &&
                                   !g_live.ai_io_stopping;
        live_lock_release();
        if (!still_pending || !xiaotai_framework_active() || xiaotai_time_us() >= deadline) {
            if (still_pending) {
                XIAOTAI_LOGW(LIVE_TAG, "ai %s fail owner notify deferred to watchdog: gen=%llu err=%d",
                             stage ? stage : "unknown", (unsigned long long)biz_gen, (int)err);
            }
            return;
        }
        xiaotai_delay_ms(5U);
    }
}

/* ------------------------------------------- AI worker operations */

static bool ai_start_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool match = !g_live.ai_io_stopping && g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
                       g_live.snap.ai.generation == op->biz_gen && g_live.fg_rtc_gen == op->rtc_gen;
    live_lock_release();
    return match;
}

void live_sess_ai_exec_io_op(live_ai_io_op_t *op)
{
    if (!op) return;
    live_busy_wait_t wait = {0};
    switch (op->kind) {
    case LIVE_AI_IO_CONNECT: {
        live_lock_acquire();
        const bool still_connecting = !g_live.ai_io_stopping &&
                                      g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                      g_live.snap.ai.generation == op->biz_gen &&
                                      g_live.fg_rtc_gen == op->rtc_gen;
        const bool behind_call = still_connecting && live_sess_call_end_pending_locked();
        live_lock_release();
        if (!still_connecting) return;
        if (behind_call) {
            /* Access asked for now goes away with the last call. Yield to other jobs. */
            xiaotai_delay_ms(20U);
            const xiaotai_err_t qerr = live_sess_enqueue_ai_io(op);
            if (qerr != XIAOTAI_OK) post_ai_io_fail(op->biz_gen, op->rtc_gen, "requeue", qerr, false);
            return;
        }

        xiaotai_cloud_service_access acc = {0};
        xiaotai_err_t cerr;
        do {
            cerr = op->cops.ai_access ? op->cops.ai_access(op->cs, &acc) : XIAOTAI_OK;
        } while (live_sess_busy_again(&wait, cerr, op, ai_start_current));
        if (cerr != XIAOTAI_OK) {
            post_ai_io_fail(op->biz_gen, op->rtc_gen, "ai_access", cerr, false);
            return;
        }

        char role_id[65] = {0};
        if (op->cops.ai_role_id) {
            xiaotai_err_t rerr;
            do {
                rerr = op->cops.ai_role_id(op->cs, acc.ref, role_id, sizeof role_id);
            } while (live_sess_busy_again(&wait, rerr, op, ai_start_current));
            if (rerr != XIAOTAI_OK) {
                XIAOTAI_LOGW(LIVE_TAG, "ai role_id read failed: gen=%llu err=%d", (unsigned long long)op->biz_gen,
                             (int)rerr);
                role_id[0] = '\0';
            }
        }

        uint64_t older_drain_gen = 0U;
        live_lock_acquire();
        const bool valid_before_rtc = !g_live.ai_io_stopping &&
                                      g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                      g_live.snap.ai.generation == op->biz_gen &&
                                      g_live.fg_rtc_gen == op->rtc_gen;
        if (valid_before_rtc) {
            g_live.fg_access_ref = acc.ref;
            g_live.fg_has_access = true;
            g_live.fg_rtc_started = true;
            live_copy_utf8(g_live.ai_role_id, sizeof g_live.ai_role_id, role_id);
            if (g_live.draining_rtc_gen != 0U && g_live.draining_rtc_gen < op->rtc_gen) {
                older_drain_gen = g_live.draining_rtc_gen;
            }
        }
        live_lock_release();
        if (!valid_before_rtc) {
            XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during ai_access: gen=%llu", (unsigned long long)op->biz_gen);
            return;
        }

        if (older_drain_gen != 0U) {
            live_sess_drain_cancelled_rtc_worker(op->cs, &op->cops, older_drain_gen);
            live_lock_acquire();
            const bool still_valid = !g_live.ai_io_stopping &&
                                     g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                     g_live.snap.ai.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
            live_lock_release();
            if (!still_valid) return;
        }

        do {
            cerr = op->cops.rtc_start ? op->cops.rtc_start(op->cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, op->rtc_gen)
                                      : XIAOTAI_OK;
        } while (live_sess_busy_again(&wait, cerr, op, ai_start_current));
        if (cerr != XIAOTAI_OK) {
            live_lock_acquire();
            const uint64_t pending_drain = g_live.draining_rtc_gen;
            live_lock_release();
            if (pending_drain != 0U) {
                live_sess_request_rtc_drain_retry(pending_drain);
            }
            post_ai_io_fail(op->biz_gen, op->rtc_gen, "rtc_start", cerr, false);
            return;
        }

        live_lock_acquire();
        const bool valid_after_rtc = !g_live.ai_io_stopping &&
                                     g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
                                     g_live.snap.ai.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
        if (valid_after_rtc) {
            live_sess_clear_older_draining_locked(op->rtc_gen);
        } else if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < op->rtc_gen) {
            g_live.draining_rtc_gen = op->rtc_gen;
        }
        live_lock_release();

        if (!valid_after_rtc) {
            XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during rtc_start: gen=%llu rtc_gen=%llu",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
            live_sess_drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
        }
        break;
    }
    case LIVE_AI_IO_HANDSHAKE: {
        live_lock_acquire();
        const bool still_waiting = !g_live.ai_io_stopping &&
                                   g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                   g_live.snap.ai.generation == op->biz_gen &&
                                   g_live.fg_rtc_gen == op->rtc_gen;
        live_lock_release();
        if (!still_waiting) {
            live_sess_post_op_drain_if_needed(op->cs, &op->cops, op->rtc_gen);
            return;
        }

        xiaotai_err_t serr = XIAOTAI_OK;
        if (op->cops.rtc_subscribe_audio) {
            do {
                serr = op->cops.rtc_subscribe_audio(op->cs, op->rtc_gen, XIAOTAI_AI_WIRE_STREAM, true);
            } while (live_sess_busy_again(&wait, serr, op, ai_start_current));
        }

        /* Re-verify cancellation AFTER rtc_subscribe_audio releases BUSINESS:
         * never send start_session for a hung-up session, and immediately issue
         * real RTC_IDLE drain so the old RTC cannot stay occupying the slot! */
        live_lock_acquire();
        const bool valid_after_sub = !g_live.ai_io_stopping &&
                                     g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                     g_live.snap.ai.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
        if (!valid_after_sub && !g_live.ai_io_stopping) {
            if (g_live.ai_cancel_drain_rtc_gen == op->rtc_gen) {
                g_live.ai_cancel_drain_rtc_gen = 0U;
            }
            if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < op->rtc_gen) {
                g_live.draining_rtc_gen = op->rtc_gen;
            }
        }
        live_lock_release();
        if (!valid_after_sub) {
            XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during rtc_subscribe_audio: gen=%llu rtc_gen=%llu",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
            live_sess_drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
            return;
        }
        if (serr != XIAOTAI_OK) {
            post_ai_io_fail(op->biz_gen, op->rtc_gen, "rtc_subscribe_audio", serr, true);
            return;
        }

        xiaotai_err_t cerr;
        do {
            cerr = op->cops.rtc_send_command
                       ? op->cops.rtc_send_command(op->cs, op->rtc_gen, op->word, op->payload, op->payload_len)
                       : XIAOTAI_ERR_NOT_SUPPORTED;
        } while (live_sess_busy_again(&wait, cerr, op, ai_start_current));

        live_lock_acquire();
        const bool valid_after_cmd = !g_live.ai_io_stopping &&
                                     g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
                                     g_live.snap.ai.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
        if (!valid_after_cmd && !g_live.ai_io_stopping) {
            if (g_live.ai_cancel_drain_rtc_gen == op->rtc_gen) {
                g_live.ai_cancel_drain_rtc_gen = 0U;
            }
            if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < op->rtc_gen) {
                g_live.draining_rtc_gen = op->rtc_gen;
            }
        }
        live_lock_release();
        if (!valid_after_cmd) {
            live_sess_drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
            return;
        }
        if (cerr != XIAOTAI_OK) {
            post_ai_io_fail(op->biz_gen, op->rtc_gen, "start_session_send", cerr, true);
            return;
        }
        XIAOTAI_LOGI(LIVE_TAG, "ai start_session sent: gen=%llu rtc_gen=%llu",
                     (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
        break;
    }
    case LIVE_AI_IO_SEND_CMD: {
        live_lock_acquire();
        const bool still_active = !g_live.ai_io_stopping &&
                                  g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
                                  g_live.snap.ai.generation == op->biz_gen &&
                                  g_live.fg_rtc_gen == op->rtc_gen;
        live_lock_release();
        if (!still_active) {
            live_sess_post_op_drain_if_needed(op->cs, &op->cops, op->rtc_gen);
            return;
        }

        if (op->cops.rtc_send_command) {
            const xiaotai_err_t cerr =
                op->cops.rtc_send_command(op->cs, op->rtc_gen, op->word, op->payload, op->payload_len);
            if (cerr != XIAOTAI_OK) {
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
                if (op->interrupt) post_ai_io_fail(op->biz_gen, op->rtc_gen, "interrupt_send", cerr, true);
#endif
                XIAOTAI_LOGW(LIVE_TAG, "ai command send failed: gen=%llu rtc_gen=%llu word=0x%lx err=%d",
                             (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen,
                             (unsigned long)op->word, (int)cerr);
            }
        }
        live_sess_post_op_drain_if_needed(op->cs, &op->cops, op->rtc_gen);
        break;
    }
    case LIVE_AI_IO_END_AND_STOP: {
        if (op->cs && op->cops.rtc_send_command && op->payload_len > 0U) {
            const xiaotai_err_t cerr =
                op->cops.rtc_send_command(op->cs, op->rtc_gen, op->word, op->payload, op->payload_len);
            if (cerr != XIAOTAI_OK) {
                XIAOTAI_LOGW(LIVE_TAG, "ai end_session send failed: gen=%llu rtc_gen=%llu err=%d",
                             (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)cerr);
            }
        }
        live_lock_acquire();
        if (g_live.ai_end_stop_rtc_gen == op->rtc_gen) {
            g_live.ai_end_stop_rtc_gen = 0U;
        }
        live_lock_release();
        if (op->cs && op->cops.rtc_start && op->rtc_gen != 0U) {
            live_sess_drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
        } else {
            live_sess_post_wire_drain_if_needed();
        }
        break;
    }
    case LIVE_AI_IO_TOOL_HANDOFF: {
        live_lock_acquire();
        const bool still_ending = !g_live.ai_io_stopping &&
                                  g_live.ai_handoff_pending &&
                                  g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING &&
                                  g_live.snap.ai.generation == op->biz_gen &&
                                  g_live.fg_rtc_gen == op->rtc_gen;
        live_lock_release();
        if (!still_ending) {
            live_sess_post_op_drain_if_needed(op->cs, &op->cops, op->rtc_gen);
            return;
        }
        bool reply_failed = false;
        if (op->payload_len > 0U) {
            const xiaotai_err_t rerr =
                (op->cs && op->cops.rtc_send_command)
                    ? op->cops.rtc_send_command(op->cs, op->rtc_gen, op->word, op->payload, op->payload_len)
                    : XIAOTAI_ERR_NOT_SUPPORTED;
            if (rerr != XIAOTAI_OK) {
                XIAOTAI_LOGW(LIVE_TAG, "ai tool reply send failed: gen=%llu rtc_gen=%llu err=%d",
                             (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)rerr);
                reply_failed = true;
            }
        }
        if (!reply_failed && op->cs && op->cops.rtc_send_command) {
            const xiaotai_err_t eerr = op->cops.rtc_send_command(
                op->cs, op->rtc_gen, XIAOTAI_AI_WIRE_COMMAND,
                (const uint8_t *)XIAOTAI_AI_WIRE_END_SESSION, sizeof(XIAOTAI_AI_WIRE_END_SESSION) - 1U);
            if (eerr != XIAOTAI_OK) {
                XIAOTAI_LOGW(LIVE_TAG, "ai handoff end_session send failed: gen=%llu rtc_gen=%llu err=%d",
                             (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)eerr);
            }
        }
        post_ai_handoff_done(op->biz_gen, op->rtc_gen, reply_failed);
        break;
    }
    case LIVE_CALL_DIAL: {
        bool valid = false;
        bool still_open_offline = false;
        live_lock_acquire();
        const bool same_dial = !g_live.ai_io_stopping &&
                               g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING &&
                               g_live.snap.call.generation == op->biz_gen;
        valid = same_dial && g_live.cloud_online && g_live.online_gen == op->online_gen &&
                !live_sess_deadline_expired(g_live.answer_deadline_us);
        still_open_offline = same_dial && !valid;
        if (!valid && !still_open_offline) g_live.ai_handoff_target_inflight = false;
        live_lock_release();
        if (!valid) {
            if (still_open_offline) {
                post_ai_handoff_target_done(op->wechat ? LIVE_AI_HANDOFF_WECHAT_CALL : LIVE_AI_HANDOFF_DEVICE_CALL,
                                            op->biz_gen, op->rtc_gen, op->online_gen, XIAOTAI_ERR_INVALID_STATE, "offline",
                                            NULL, NULL, NULL);
            }
            return;
        }
        char room[64] = {0};
        xiaotai_err_t err = XIAOTAI_ERR_NOT_SUPPORTED;
        if (op->wechat) {
            XIAOTAI_LOGI(LIVE_TAG, "wx dial gen=%llu %s", (unsigned long long)op->biz_gen,
                         op->video ? "video" : "audio");
            if (op->cs && op->cops.voip_cancel) {
                if (op->handoff.has_opaque_ref && op->cops.voip_call_by_ref) {
                    err = op->cops.voip_call_by_ref(op->cs, op->handoff.opaque_ref, op->dir, op->biz_gen);
                } else if (op->cops.voip_call) {
                    err = op->cops.voip_call(op->cs, &op->handoff.wechat_contact, op->dir, op->biz_gen);
                }
                if (err == XIAOTAI_OK) {
                    const live_sess_voip_attempt_t attempt = {op->cs, op->cops.voip_cancel, op->biz_gen};
                    live_lock_acquire();
                    const bool same_wx = !g_live.ai_io_stopping && g_live.cloud_online &&
                                         g_live.online_gen == op->online_gen && g_live.wechat &&
                                         !g_live.snap.call.incoming && g_live.snap.call.generation == op->biz_gen &&
                                         (g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING ||
                                          g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING ||
                                          g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING ||
                                          g_live.snap.call.state == XIAOTAI_UI_CALL_TALKING);
                    const bool peer_ended = g_live.snap.call.generation == op->biz_gen &&
                                            g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE &&
                                            (g_live.snap.call.end_reason == XIAOTAI_UI_PEER_CANCEL ||
                                             g_live.snap.call.end_reason == XIAOTAI_UI_PEER_REJECT ||
                                             g_live.snap.call.end_reason == XIAOTAI_UI_PEER_HANGUP);
                    if (same_wx) {
                        g_sess.outgoing = attempt;
                    } else if (!peer_ended) {
                        g_sess.cancel_pending = attempt;
                    }
                    live_lock_release();
                }
            }
        } else {
            if (op->cs && op->cops.call_request) {
                err = op->cops.call_request(op->cs, op->handoff.peer_id, op->video, room, sizeof room);
                if (err == XIAOTAI_OK && room[0] != '\0') {
                    live_lock_acquire();
                    const bool still_dial = !g_live.ai_io_stopping && g_live.cloud_online &&
                                            g_live.online_gen == op->online_gen &&
                                            g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING &&
                                            g_live.snap.call.generation == op->biz_gen;
                    live_lock_release();
                    if (!still_dial) {
                        /* Compensate immediately off-owner if user hung up, timed out,
                         * went offline, or reset while call_request was in-flight. */
                        if (op->cops.call_cancel) (void)op->cops.call_cancel(op->cs, room);
                        room[0] = '\0';
                        err = XIAOTAI_ERR_INVALID_STATE;
                    }
                }
            }
        }
        post_ai_handoff_target_done(op->wechat ? LIVE_AI_HANDOFF_WECHAT_CALL : LIVE_AI_HANDOFF_DEVICE_CALL,
                                    op->biz_gen, op->rtc_gen, op->online_gen, err, "dial", room, NULL, NULL);
        break;
    }
    case LIVE_AI_IO_HANDOFF_ROOM: {
        bool valid = false;
        bool still_open_offline = false;
        live_lock_acquire();
        const bool same_room = !g_live.ai_io_stopping &&
                               g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                               g_live.snap.room.generation == op->biz_gen &&
                               g_live.fg_rtc_gen == op->rtc_gen;
        valid = same_room && g_live.cloud_online && g_live.online_gen == op->online_gen;
        still_open_offline = same_room && !valid;
        if (!valid && !still_open_offline) g_live.ai_handoff_target_inflight = false;
        live_lock_release();
        if (!valid) {
            xiaotai_live_wipe(op->handoff.room_password, sizeof op->handoff.room_password);
            if (still_open_offline) {
                post_ai_handoff_target_done(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                            XIAOTAI_ERR_INVALID_STATE, "offline", NULL, NULL, NULL);
            }
            return;
        }
        xiaotai_cloud_service_room room = {0};
        xiaotai_cloud_service_access acc = {0};
        const char *stage = "join";
        xiaotai_err_t err = (op->cs && op->cops.room_join)
                                ? op->cops.room_join(op->cs, op->handoff.room_code, op->handoff.room_password)
                                : XIAOTAI_ERR_NOT_SUPPORTED;
        xiaotai_live_wipe(op->handoff.room_password, sizeof op->handoff.room_password);
        live_sess_room_log(stage, err);

        /* Re-verify cancellation/online_gen after room_join before calling room_assignment. */
        live_lock_acquire();
        const bool same_after_join = !g_live.ai_io_stopping &&
                                     g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                     g_live.snap.room.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
        valid = same_after_join && g_live.cloud_online && g_live.online_gen == op->online_gen;
        still_open_offline = same_after_join && !valid;
        if (!valid && !still_open_offline) g_live.ai_handoff_target_inflight = false;
        live_lock_release();
        if (!valid) {
            if (still_open_offline) {
                post_ai_handoff_target_done(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                            XIAOTAI_ERR_INVALID_STATE, "offline", NULL, NULL, NULL);
            }
            return;
        }

        if (err == XIAOTAI_OK) {
            stage = "assignment";
            err = (op->cs && op->cops.room_assignment) ? op->cops.room_assignment(op->cs, &room)
                                                       : XIAOTAI_ERR_NOT_SUPPORTED;
            live_sess_room_log(stage, err);
        }
        if (err == XIAOTAI_OK && (!room.assigned || !room.id[0] || strcmp(room.code, op->handoff.room_code) != 0)) {
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        }

        /* Re-verify cancellation/online_gen after room_assignment; NEVER write active_room
         * from worker (owner commits active_room only if still valid). Record pending room_id
         * privately so ROOM_CLOSED / ROOM_CANCEL during token fetch is immediately matched
         * (Memo #3). */
        bool already_closed = false;
        live_lock_acquire();
        const bool same_after_assign = !g_live.ai_io_stopping &&
                                       g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                       g_live.snap.room.generation == op->biz_gen &&
                                       g_live.fg_rtc_gen == op->rtc_gen;
        valid = same_after_assign && g_live.cloud_online && g_live.online_gen == op->online_gen;
        still_open_offline = same_after_assign && !valid;
        if (valid && err == XIAOTAI_OK) {
            already_closed = live_sess_room_id_closed_during_join_locked(op->rtc_gen, room.id);
            if (!already_closed) {
                live_copy_utf8(g_live.ai_handoff_target_pending_room_id,
                               sizeof g_live.ai_handoff_target_pending_room_id, room.id);
            }
        }
        if (!valid && !still_open_offline) g_live.ai_handoff_target_inflight = false;
        live_lock_release();
        if (!valid) {
            if (still_open_offline) {
                post_ai_handoff_target_done(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                            XIAOTAI_ERR_INVALID_STATE, "offline", NULL, NULL, NULL);
            }
            return;
        }
        if (already_closed) {
            post_ai_handoff_target_done(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                        XIAOTAI_ERR_INVALID_STATE, "closed", NULL, NULL, NULL);
            return;
        }

        if (err == XIAOTAI_OK) {
            xiaotai_cloud_service_link link = {.room = room};
            memcpy(link.session_id, op->handoff.room_session_id, sizeof link.session_id);
            stage = "token";
            err = (op->cs && op->cops.room_connect) ? op->cops.room_connect(op->cs, &link, &acc)
                                                    : XIAOTAI_ERR_NOT_SUPPORTED;
            live_sess_room_log(stage, err);
        }

        live_lock_acquire();
        const bool same_after_conn = !g_live.ai_io_stopping &&
                                     g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                     g_live.snap.room.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
        valid = same_after_conn && g_live.cloud_online && g_live.online_gen == op->online_gen;
        still_open_offline = same_after_conn && !valid;
        if (!valid && !still_open_offline) g_live.ai_handoff_target_inflight = false;
        live_lock_release();
        if (!valid && !still_open_offline) return;

        post_ai_handoff_target_done(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                    valid ? err : XIAOTAI_ERR_INVALID_STATE, valid ? stage : "offline", NULL, &room,
                                    &acc.ref);
        break;
    }
    default:
        break;
    }
}

/* ------------------------------------------- AI timers & lifecycle */

static void on_ai_connect_timeout(void *ctx)
{
    live_sess_flush_pending_ai_fail_owner();
    const uint32_t expected_lo = (uint32_t)(uintptr_t)ctx;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool rtc_started = false;
    bool timed_out = false;
    live_lock_acquire();
    if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
        g_live.fg_rtc_gen != 0U &&
        g_live.ai_connect_timer_gen == g_live.fg_rtc_gen &&
        (uint32_t)g_live.fg_rtc_gen == expected_lo &&
        !g_live.ai_handshake_sent) {
        g_live.ai_connect_timer_id = 0U;
        g_live.ai_connect_timer_gen = 0U;
        biz_gen = g_live.snap.ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        rtc_started = g_live.fg_rtc_started;
        timed_out = true;
    }
    live_lock_release();
    if (!timed_out) {
        live_diag_count_stale();
        return;
    }
    fail_ai_session_owner(biz_gen, rtc_gen, "connect_timeout", XIAOTAI_ERR_TIMEOUT, rtc_started);
}

static void on_ai_handshake_timeout(void *ctx)
{
    live_sess_flush_pending_ai_fail_owner();
    const uint32_t expected_lo = (uint32_t)(uintptr_t)ctx;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool timed_out = false;
    live_lock_acquire();
    if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
        g_live.fg_rtc_gen != 0U &&
        g_live.ai_handshake_timer_gen == g_live.fg_rtc_gen &&
        (uint32_t)g_live.fg_rtc_gen == expected_lo &&
        g_live.ai_handshake_sent &&
        !g_live.ai_handshake_acked) {
        g_live.ai_handshake_timer_id = 0U;
        g_live.ai_handshake_timer_gen = 0U;
        biz_gen = g_live.snap.ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        timed_out = true;
    }
    live_lock_release();
    if (!timed_out) {
        live_diag_count_stale();
        return;
    }
    fail_ai_session_owner(biz_gen, rtc_gen, "start_session_timeout", XIAOTAI_ERR_TIMEOUT, true);
}

void live_sess_continue_ai_with_lease_owner(uint64_t gen)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping || live_sess_system_busy_locked() ||
        g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_passive ||
        g_live.view_closing || g_live.view_waiting_drain ||
        (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE && g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_has_access = false;
    g_live.fg_rtc_started = false;
    live_sess_clear_ai_protocol_locked();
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

    XIAOTAI_LOGI(LIVE_TAG, "ai start: gen=%llu rtc_gen=%llu cloud=%u", (unsigned long long)gen,
                 (unsigned long long)rtc_gen, has_cloud ? 1U : 0U);

    const xiaotai_media_config_t mcfg = {
        .capture = true,
        .transmit = true,
        .decode_audio = true,
        .playback = true,
        .video = XIAOTAI_VIDEO_OFF,
    };
    xiaotai_media_status_t mst = XIAOTAI_MEDIA_OK;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const xiaotai_media_audio_pair_t formats = {XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET};
    mst = mops->prepare_audio ? mops->prepare_audio(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_BURST,
                                                    XIAOTAI_H264_LIVE, formats) : XIAOTAI_MEDIA_UNSUPPORTED;
#else
    if (mops->prepare_profile) mst = mops->prepare_profile(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE);
#endif
    if (mst == XIAOTAI_MEDIA_OK) {
        live_lock_acquire();
        g_live.media_started = true;
        g_live.media_gen = rtc_gen;
        live_lock_release();
        if (mops->start) mst = mops->start(rtc_gen);
    }
    if (mst != XIAOTAI_MEDIA_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "ai media start failed: gen=%llu rtc_gen=%llu status=%d",
                     (unsigned long long)gen, (unsigned long long)rtc_gen, (int)mst);
        (void)live_sess_stop_media_for_gen(rtc_gen);
        live_lock_acquire();
        g_live.fg_rtc_gen = 0U;
        g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
        live_sess_clear_ai_protocol_locked();
        if (mst == XIAOTAI_MEDIA_NO_MEMORY) g_live.snap.no_memory = 1U;
        ++g_live.snap.last_failures;
        live_publish_locked();
        live_lock_release();
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }

    if (has_cloud) {
        live_lock_acquire();
        const uint32_t conn_timeout =
            g_live.ai_connect_timeout_ms ? g_live.ai_connect_timeout_ms : LIVE_AI_CONNECT_TIMEOUT_MS;
        live_lock_release();

        uint32_t tid = 0U;
        const xiaotai_err_t terr =
            xiaotai_timer_start(conn_timeout, on_ai_connect_timeout, (void *)(uintptr_t)(uint32_t)rtc_gen, &tid);
        if (terr != XIAOTAI_OK) {
            fail_ai_session_owner(gen, rtc_gen, "connect_timer", terr, false);
            return;
        }
        bool armed = false;
        live_lock_acquire();
        if (g_live.snap.ai.generation == gen &&
            g_live.fg_rtc_gen == rtc_gen &&
            g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
            live_sess_cancel_ai_connect_timer_locked();
            g_live.ai_connect_timer_id = tid;
            g_live.ai_connect_timer_gen = rtc_gen;
            armed = true;
        }
        live_lock_release();
        if (!armed) {
            xiaotai_timer_cancel(tid);
            return;
        }

        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_CONNECT,
            .biz_gen = gen,
            .rtc_gen = rtc_gen,
            .cs = cs,
            .cops = cops,
        };
        const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
        if (qerr != XIAOTAI_OK) {
            fail_ai_session_owner(gen, rtc_gen, "async_connect_enqueue", qerr, false);
        }
    } else {
        live_lock_acquire();
        if (g_live.snap.ai.generation == gen) {
            g_live.ai_handshake_acked = true;
            g_live.snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
            g_live.snap.ai_phase = XIAOTAI_UI_AI_LISTENING;
            g_live.snap.ai_speaker = XIAOTAI_UI_SPEAKER_NONE;
            g_live.ai_start_us = xiaotai_time_us();
            ++g_live.snap.rounds;
            live_publish_locked();
        }
        live_lock_release();
    }
}

void live_sess_start_ai_owner(void)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping || live_sess_system_busy_locked() ||
        g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.pending_fg.lease.active || g_live.pending_dial.active ||
        (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE && g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        return;
    }
    const uint64_t gen = live_alloc_gen_locked();
    live_lock_release();

    const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK;
    const xiaotai_lease_request_t ai_req = {
        .name = "ai",
        .generation = gen,
        .resources = mask,
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
    };
    xiaotai_lease_key_t key = {0};
    const xiaotai_err_t lerr = xiaotai_lease_request(&ai_req, &key);
    if (lerr != XIAOTAI_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "ai lease request failed: gen=%llu err=%d", (unsigned long long)gen, (int)lerr);
        live_lock_acquire();
        ++g_live.snap.last_failures;
        live_publish_locked();
        live_lock_release();
        return;
    }
    xiaotai_lease_snapshot_t lsnap = {0};
    if (xiaotai_lease_snapshot(key, &lsnap) != XIAOTAI_OK) return;

    if (lsnap.held == mask && lsnap.pending == 0U) {
        live_lock_acquire();
        g_live.fg_lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = true};
        g_live.fg_lease_draining_rtc_gen = 0U;
        live_lock_release();
        live_sess_continue_ai_with_lease_owner(gen);
        return;
    }

    live_lock_acquire();
    g_live.pending_fg = (live_pending_fg_t){
        .kind = LIVE_PENDING_FG_AI,
        .lease = {.key = key, .mask = mask, .active = true, .granted = false},
        .biz_gen = gen,
    };
    live_publish_locked();
    live_lock_release();
}

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
/* The desk owner is the only thread allowed to cancel a turn or retire
 * the foreground session. In particular, never send a new command after
 * end_session. At that point a local cut completes the pending close. */
void live_local_interrupt_owner(uint64_t generation)
{
    if (!live_sess_enter_operation()) return;
    live_ai_io_op_t op = {.kind = LIVE_AI_IO_SEND_CMD, .biz_gen = generation,
                           .word = XIAOTAI_AI_WIRE_COMMAND, .interrupt = true};
    live_lock_acquire();
    bool valid = generation && g_live.snap.ai.generation == generation &&
                 g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.ai_handshake_acked &&
                 !g_live.ai_handoff_pending && g_live.fg_rtc_gen && !g_live.ai_io_stopping;
    const bool ending = valid && g_live.ai_drain_deadline;
    if (valid) {
        op.rtc_gen = g_live.fg_rtc_gen;
        op.cs = g_live.cloud_session;
        op.cops = g_live.cloud_ops;
        op.payload_len = g_live.ai_interrupt_size;
        memcpy(op.payload, g_live.ai_interrupt_packet, op.payload_len);
        clear_caption_locked();
        g_live.ai_await_begin = !ending;
        g_live.snap.ai_phase = XIAOTAI_UI_AI_LISTENING;
        g_live.snap.ai_speaker = XIAOTAI_UI_SPEAKER_NONE;
        live_publish_locked();
    }
    live_lock_release();
    if (valid) {
        const xiaotai_live_media_ops_t *media = live_media_ops();
        if (media->flush_playback) (void)media->flush_playback(op.rtc_gen);
        if (ending) {
            (void)live_sess_teardown_fg_activity_owner();
        } else {
            xiaotai_err_t err = op.cs && op.cops.rtc_send_command && op.payload_len
                ? live_sess_enqueue_ai_io(&op) : XIAOTAI_ERR_INVALID_STATE;
            if (err) fail_ai_session_owner(generation, op.rtc_gen, "interrupt", err, true);
        }
    }
    xiaotai_live_wipe(&op, sizeof op);
    live_sess_leave_operation();
}

void live_local_finish_ai_owner(void)
{
    live_lock_acquire();
    const int64_t deadline = g_live.ai_drain_deadline;
    const uint64_t rtc = g_live.fg_rtc_gen;
    const bool active = deadline && rtc && g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
                        !g_live.ai_handoff_pending && !g_live.ai_io_stopping;
    live_lock_release();
    if (!active || !live_sess_enter_operation()) return;
    const xiaotai_live_media_ops_t *media = live_media_ops();
    bool drained = false;
    uint64_t completed = 0;
    xiaotai_media_status_t rc = media->progress ? media->progress(rtc, true, &drained, &completed)
                                               : XIAOTAI_MEDIA_UNSUPPORTED;
    if (drained || (rc != XIAOTAI_MEDIA_OK && rc != XIAOTAI_MEDIA_BUSY) || xiaotai_time_us() >= deadline) {
        live_lock_acquire();
        bool same = g_live.fg_rtc_gen == rtc && g_live.ai_drain_deadline == deadline &&
                    g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE && !g_live.ai_handoff_pending;
        live_lock_release();
        if (same) (void)live_sess_teardown_fg_activity_owner();
    }
    live_sess_leave_operation();
}
#endif

void live_sess_ai_submit_action_owner(uint64_t generation)
{
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool ready = false;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    live_lock_acquire();
    if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
        g_live.snap.ai.generation == generation &&
        g_live.ai_handshake_acked) {
        biz_gen = g_live.snap.ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        ready = true;
        g_live.snap.ai_phase = XIAOTAI_UI_AI_THINKING;
        live_publish_locked();
    }
    live_lock_release();
    if (!ready) {
        live_diag_count_stale();
        return;
    }
    if (rtc_gen != 0U && cs && cops.rtc_send_command) {
        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_SEND_CMD,
            .biz_gen = biz_gen,
            .rtc_gen = rtc_gen,
            .word = XIAOTAI_AI_WIRE_COMMAND,
            .payload_len = sizeof(XIAOTAI_AI_WIRE_SUBMIT) - 1U,
            .cs = cs,
            .cops = cops,
        };
        memcpy(op.payload, XIAOTAI_AI_WIRE_SUBMIT, op.payload_len);
        const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
        if (qerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "ai submit_speech enqueue failed: gen=%llu err=%d",
                         (unsigned long long)biz_gen, (int)qerr);
        }
    }
}

void live_sess_ai_stop_action_owner(uint64_t generation)
{
    bool match = false;
    bool send_end = false;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    live_lock_acquire();
    if (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE && g_live.snap.ai.generation == generation) {
        match = true;
        biz_gen = g_live.snap.ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        send_end = g_live.ai_handshake_acked && rtc_gen != 0U && g_live.has_cloud_ops && cs != NULL &&
                   cops.rtc_send_command != NULL;
        if (send_end) {
            g_live.fg_rtc_gen = 0U;
            g_live.fg_rtc_started = false;
            g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
            g_live.snap.ai.elapsed_s = 0U;
            g_live.ai_start_us = 0;
            g_live.fg_has_access = false;
            live_sess_clear_ai_protocol_locked();
            live_sess_clear_ai_handoff_locked();
            live_publish_locked();
        } else {
            live_sess_clear_ai_handoff_locked();
        }
    }
    live_lock_release();
    if (!match) {
        live_diag_count_stale();
        return;
    }
    XIAOTAI_LOGI(LIVE_TAG, "ai stop: gen=%llu rtc_gen=%llu", (unsigned long long)biz_gen,
                 (unsigned long long)rtc_gen);
    if (send_end) {
        (void)live_sess_stop_pump_if_running(rtc_gen);
        (void)live_sess_stop_media_for_gen(rtc_gen);
        bool hold_lease_for_drain = false;
        live_lock_acquire();
        if (rtc_gen != 0U && !g_live.ai_io_stopping) {
            g_live.draining_rtc_gen = rtc_gen;
            g_live.ai_end_stop_rtc_gen = rtc_gen;
            if (g_live.fg_lease.active) {
                g_live.fg_lease_draining_rtc_gen = rtc_gen;
                hold_lease_for_drain = true;
            }
        }
        live_lock_release();
        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_END_AND_STOP,
            .biz_gen = biz_gen,
            .rtc_gen = rtc_gen,
            .word = XIAOTAI_AI_WIRE_COMMAND,
            .payload_len = sizeof(XIAOTAI_AI_WIRE_END_SESSION) - 1U,
            .cs = cs,
            .cops = cops,
        };
        memcpy(op.payload, XIAOTAI_AI_WIRE_END_SESSION, op.payload_len);
        if (live_sess_enqueue_ai_io(&op) == XIAOTAI_OK) {
            if (rtc_gen != 0U) {
                live_sess_arm_rtc_drain_retry_owner(rtc_gen);
            }
        } else {
            live_lock_acquire();
            if (g_live.ai_end_stop_rtc_gen == rtc_gen) g_live.ai_end_stop_rtc_gen = 0U;
            if (rtc_gen != 0U && g_live.ai_io_running) {
                g_live.ai_cancel_drain_rtc_gen = rtc_gen;
            }
            live_lock_release();
            const xiaotai_err_t rtc_err = live_sess_stop_cloud_rtc(rtc_gen);
            hold_lease_for_drain = false;
            live_lock_acquire();
            if (rtc_err == XIAOTAI_ERR_BUSY) {
                g_live.draining_rtc_gen = rtc_gen;
                if (g_live.fg_lease.active && !g_live.ai_io_stopping) {
                    g_live.fg_lease_draining_rtc_gen = rtc_gen;
                    hold_lease_for_drain = true;
                }
            } else {
                if (g_live.draining_rtc_gen == rtc_gen) {
                    g_live.draining_rtc_gen = 0U;
                    live_sess_cancel_rtc_drain_timer_if_idle_locked();
                }
                if (g_live.fg_lease_draining_rtc_gen == rtc_gen) g_live.fg_lease_draining_rtc_gen = 0U;
                if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            }
            live_lock_release();
            if (rtc_err == XIAOTAI_ERR_BUSY) {
                live_sess_arm_rtc_drain_retry_owner(rtc_gen);
            }
        }
        if (!hold_lease_for_drain) {
            live_sess_lease_release_owner(&g_live.fg_lease);
        }
    } else {
        (void)live_sess_teardown_fg_activity_owner();
    }
}

/* ------------------------------------------- AI voice intent handoff */

void live_sess_execute_ai_handoff_target_owner(const live_ai_handoff_t *handoff)
{
    if (!handoff || handoff->kind == LIVE_AI_HANDOFF_NONE) return;
    if (!live_sess_enter_operation()) return;

    if (handoff->kind == LIVE_AI_HANDOFF_DEVICE_CALL || handoff->kind == LIVE_AI_HANDOFF_WECHAT_CALL) {
        const bool wechat = handoff->kind == LIVE_AI_HANDOFF_WECHAT_CALL;
        const bool cancel_busy = wechat && live_sess_flush_voip_cancel() == XIAOTAI_ERR_BUSY;
        if (cancel_busy) live_sess_arm_drain_retry_owner();

        char peer_id[65] = {0};
        char peer_name[65] = {0};
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        uint64_t online = 0U;
        uint64_t gen = 0U;
        uint32_t timeout = 0U;
        bool use_caps = false;
        xiaotai_media_video_capabilities_t caps = {0};
        live_sess_video_query_t query = NULL;
        bool ready = false;

        live_lock_acquire();
        if (!g_live.ai_io_stopping && !live_sess_system_busy_locked() && g_live.cloud_online &&
            !g_live.ai_handoff_target_inflight && !g_live.ai_handoff_target_done_pending &&
            g_live.online_gen == handoff->online_gen &&
            g_live.has_cloud_ops && g_live.cloud_session != NULL &&
            !live_sess_foreground_open_locked() && !g_live.call_lease.active &&
            g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE &&
            g_live.snap.contacts_generation != 0U && g_live.snap.contacts_generation == handoff->book_gen &&
            (!wechat ? (handoff->device_index < g_live.snap.device_count && g_live.cloud_ops.call_request != NULL)
                     : (g_live.cloud_ops.voip_cancel != NULL &&
                        (handoff->has_opaque_ref ? g_live.cloud_ops.voip_call_by_ref != NULL
                                                 : g_live.cloud_ops.voip_call != NULL)))) {
            online = g_live.online_gen;
            use_caps = live_media_ops()->get_video_capabilities != NULL;
            caps = g_live.caps;
            if (wechat) {
                live_copy_utf8(peer_name, sizeof peer_name,
                               handoff->wechat_name[0] ? handoff->wechat_name : handoff->wechat_contact.name);
            } else {
                memcpy(peer_id, g_live.devices[handoff->device_index].id, sizeof peer_id);
                memcpy(peer_name, g_live.devices[handoff->device_index].name, sizeof peer_name);
            }
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
            gen = live_alloc_gen_locked();
            live_sess_remember_dial_locked(gen, peer_name[0] ? peer_name : peer_id, handoff->video);
            timeout = g_live.config.ring_timeout_ms;
            query = handoff->video ? live_media_ops()->get_preferred_video_mode : NULL;
            ready = true;
        }
        live_lock_release();

        if (!ready) {
            live_sess_leave_operation();
            return;
        }
        if (cancel_busy) {
            live_sess_publish_dial_failure(gen);
            live_sess_leave_operation();
            return;
        }

        uint8_t up = 0U, down = 0U;
        if (handoff->video) live_video_pair(caps, true, &up, &down);
        const xiaotai_video_mode_t mode = use_caps ? up : live_sess_preferred_video(query);
        const bool video = mode != XIAOTAI_VIDEO_OFF;
        live_sess_update_dial_video(gen, video);
        const uint8_t dir = down ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV
                                 : video ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY : XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO;

        const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK |
                              (video ? XIAOTAI_RESOURCE_CAMERA : 0U) |
                              (down ? XIAOTAI_RESOURCE_SCREEN : 0U);
        const xiaotai_lease_request_t call_req = {
            .name = "call",
            .generation = gen,
            .resources = mask,
            .may_preempt = true,
            .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
        };
        xiaotai_lease_key_t key = {0};
        if (xiaotai_lease_request(&call_req, &key) != XIAOTAI_OK) {
            live_sess_publish_dial_failure(gen);
            live_sess_leave_operation();
            return;
        }
        xiaotai_lease_snapshot_t lsnap = {0};
        if (xiaotai_lease_snapshot(key, &lsnap) != XIAOTAI_OK || lsnap.held != mask || lsnap.pending != 0U) {
            if (lsnap.pending != 0U) (void)xiaotai_lease_cancel(key);
            else if (lsnap.held != 0U) (void)xiaotai_lease_confirm_return(key, lsnap.held);
            live_sess_publish_dial_failure(gen);
            live_sess_leave_operation();
            return;
        }

        live_lock_acquire();
        if (g_live.ai_io_stopping || live_sess_system_busy_locked() || !g_live.cloud_online ||
            g_live.online_gen != online ||
            live_sess_foreground_open_locked() || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
            live_lock_release();
            (void)xiaotai_lease_confirm_return(key, mask);
            live_sess_leave_operation();
            return;
        }
        /* Write call state and deadline BEFORE starting the one-shot timer so
         * on_answer_timeout can never fire prematurely and drop the timeout. */
        g_sess.outgoing = (live_sess_voip_attempt_t){0};
        g_live.confirmed = false;
        g_live.voip_ref = (xiaotai_cloud_service_voip_ref){0};
        g_live.wechat = wechat;
        g_live.call_online = online;
        g_live.call_down = down;
        g_live.call_video_mode = mode;
        g_live.call_lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = true};
        g_live.call_lease_draining_rtc_gen = 0U;
        g_live.call_rtc_gen = 0U;
        g_live.answer_timer_id = 0U;
        g_live.answer_deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
        g_live.snap.no_memory = 0U;
        g_live.snap.call = (xiaotai_ui_call_t){
            .generation = gen,
            .state = XIAOTAI_UI_CALL_DIALING,
            .incoming = 0U,
            .ringing = 0U,
            .video = video ? 1U : 0U,
            .previous_released = 1U,
        };
        g_live.snap.call_is_wechat = wechat ? 1U : 0U;
        g_live.snap.call_mic_muted = 0U;
        g_live.snap.call_camera_off = 0U;
        g_live.snap.call_video_rotation = 0U;
        g_live.call_orig_video_dir =
            (video && down) ? XIAOTAI_UI_CALL_VIDEO_SENDRECV
            : video ? XIAOTAI_UI_CALL_VIDEO_SENDONLY
            : down ? XIAOTAI_UI_CALL_VIDEO_RECVONLY
                   : XIAOTAI_UI_CALL_VIDEO_NONE;
        g_live.snap.call_video_dir = g_live.call_orig_video_dir;
        g_live.call_talked = false;
        g_live.call_contact_index_valid = !wechat;
        g_live.call_contact_index = !wechat ? handoff->device_index : 0U;
        live_copy_utf8(g_live.snap.call.peer, sizeof g_live.snap.call.peer, peer_name[0] ? peer_name : peer_id);
        memcpy(g_live.call_peer_id, peer_id, sizeof g_live.call_peer_id);
        g_live.call_room[0] = '\0';
        g_live.ai_handoff_target_inflight = true;
        live_publish_locked();
        live_lock_release();

        live_ai_io_op_t op = {
            .kind = LIVE_CALL_DIAL,
            .biz_gen = gen,
            .rtc_gen = 0U,
            .online_gen = online,
            .wechat = wechat,
            .video = video,
            .dir = dir,
            .cs = cs,
            .cops = cops,
        };
        if (wechat) {
            op.handoff.has_opaque_ref = handoff->has_opaque_ref;
            op.handoff.opaque_ref = handoff->opaque_ref;
            op.handoff.wechat_contact = handoff->wechat_contact;
        } else {
            memcpy(op.handoff.peer_id, peer_id, sizeof op.handoff.peer_id);
        }

        live_sess_queue_dial_owner(&op, timeout);
        live_sess_leave_operation();
        return;
    }

    if (handoff->kind == LIVE_AI_HANDOFF_ROOM_JOIN) {
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        uint64_t online = 0U;
        uint64_t gen = 0U;
        uint32_t timeout = 0U;
        bool ready = false;

        live_lock_acquire();
        if (!g_live.ai_io_stopping && !live_sess_system_busy_locked() && g_live.cloud_online &&
            g_live.online_gen == handoff->online_gen &&
            g_live.has_cloud_ops && g_live.cloud_session != NULL &&
            g_live.cloud_ops.room_join != NULL && g_live.cloud_ops.room_assignment != NULL &&
            g_live.cloud_ops.room_connect != NULL && g_live.cloud_ops.rtc_start != NULL &&
            !live_sess_foreground_open_locked() && !g_live.fg_lease.active &&
            g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE) {
            online = g_live.online_gen;
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
            gen = live_alloc_gen_locked();
            timeout = g_live.config.answer_timeout_ms < 10000U ? g_live.config.answer_timeout_ms : 10000U;
            ready = true;
        }
        live_lock_release();

        if (!ready) {
            live_sess_leave_operation();
            return;
        }
        if (live_sess_flush_pending_room_drain() == XIAOTAI_ERR_BUSY) {
            live_lock_acquire();
            ++g_live.snap.last_failures;
            live_publish_locked();
            live_lock_release();
            live_sess_arm_drain_retry_owner();
            live_sess_room_log("drain", XIAOTAI_ERR_BUSY);
            live_sess_leave_operation();
            return;
        }

        const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK;
        const xiaotai_lease_request_t room_req = {
            .name = "room",
            .generation = gen,
            .resources = mask,
            .may_preempt = true,
            .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
        };
        xiaotai_lease_key_t key = {0};
        if (xiaotai_lease_request(&room_req, &key) != XIAOTAI_OK) {
            live_sess_leave_operation();
            return;
        }
        xiaotai_lease_snapshot_t lsnap = {0};
        if (xiaotai_lease_snapshot(key, &lsnap) != XIAOTAI_OK || lsnap.held != mask || lsnap.pending != 0U) {
            if (lsnap.pending != 0U) (void)xiaotai_lease_cancel(key);
            else if (lsnap.held != 0U) (void)xiaotai_lease_confirm_return(key, lsnap.held);
            live_sess_leave_operation();
            return;
        }

        char session_id[33];
        live_sess_format_session_id(gen, session_id);
        uint64_t rtc_gen = 0U;
        live_lock_acquire();
        if (g_live.ai_io_stopping || live_sess_system_busy_locked() || !g_live.cloud_online ||
            g_live.online_gen != online ||
            live_sess_foreground_open_locked() || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
            live_lock_release();
            (void)xiaotai_lease_confirm_return(key, mask);
            live_sess_leave_operation();
            return;
        }
        /* Write room state and deadline BEFORE starting the one-shot timer. */
        rtc_gen = live_alloc_rtc_gen_locked(gen);
        g_live.fg_lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = true};
        g_live.fg_lease_draining_rtc_gen = 0U;
        g_live.fg_rtc_gen = rtc_gen;
        g_live.fg_rtc_started = false;
        g_live.fg_has_access = false;
        g_live.mic_request = 1U;
        g_live.room_timer_id = 0U;
        g_live.room_deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
        g_live.snap.room.generation = gen;
        g_live.snap.room.state = XIAOTAI_UI_SESSION_CONNECTING;
        g_live.snap.room.elapsed_s = 0U;
        g_live.room_online = online;
        memcpy(g_live.room_session_id, session_id, sizeof g_live.room_session_id);
        live_copy_utf8(g_live.snap.room_code, sizeof g_live.snap.room_code, handoff->room_code);
        g_live.room_created_locally = false;
        xiaotai_live_wipe(g_live.room_local_password, sizeof g_live.room_local_password);
        g_live.ai_handoff_target_inflight = true;
        live_publish_locked();
        live_lock_release();

        uint32_t tid = 0U;
        if (xiaotai_timer_start(timeout, live_sess_room_timeout, (void *)(uintptr_t)rtc_gen, &tid) != XIAOTAI_OK) {
            live_lock_acquire();
            g_live.ai_handoff_target_inflight = false;
            live_lock_release();
            live_sess_fail_room_owner(rtc_gen, "timer", XIAOTAI_ERR_NO_MEM);
            live_sess_leave_operation();
            return;
        }
        live_lock_acquire();
        if (g_live.fg_rtc_gen == rtc_gen && g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING) {
            g_live.room_timer_id = tid;
            tid = 0U;
        }
        live_lock_release();
        if (tid != 0U) {
            xiaotai_timer_cancel(tid);
            live_sess_leave_operation();
            return;
        }

        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_HANDOFF_ROOM,
            .biz_gen = gen,
            .rtc_gen = rtc_gen,
            .online_gen = online,
            .cs = cs,
            .cops = cops,
        };
        memcpy(op.handoff.room_code, handoff->room_code, sizeof op.handoff.room_code);
        memcpy(op.handoff.room_password, handoff->room_password, sizeof op.handoff.room_password);
        memcpy(op.handoff.room_session_id, session_id, sizeof op.handoff.room_session_id);

        const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
        xiaotai_live_wipe(&op, sizeof op);
        if (qerr != XIAOTAI_OK) {
            live_lock_acquire();
            g_live.ai_handoff_target_inflight = false;
            live_lock_release();
            live_sess_fail_room_owner(rtc_gen, "join", qerr);
        } else {
            live_sess_arm_drain_retry_owner();
        }
        live_sess_leave_operation();
        return;
    }

    live_sess_leave_operation();
}

void live_sess_flush_pending_ai_handoff_target_owner(void)
{
    if (!live_sess_enter_operation()) return;

    bool has_done = false;
    live_ai_handoff_kind_t kind = LIVE_AI_HANDOFF_NONE;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    uint64_t online_gen = 0U;
    xiaotai_err_t err = XIAOTAI_OK;
    const char *stage = NULL;
    char call_room[64] = {0};
    xiaotai_cloud_service_room room = {0};
    xiaotai_cloud_service_access_ref access_ref = {0};

    live_lock_acquire();
    if (g_live.ai_handoff_target_done_pending) {
        has_done = true;
        kind = g_live.ai_handoff_target_kind;
        biz_gen = g_live.ai_handoff_target_biz_gen;
        rtc_gen = g_live.ai_handoff_target_rtc_gen;
        online_gen = g_live.ai_handoff_target_online_gen;
        err = g_live.ai_handoff_target_err;
        stage = g_live.ai_handoff_target_stage;
        memcpy(call_room, g_live.ai_handoff_target_call_room, sizeof call_room);
        room = g_live.ai_handoff_target_room;
        access_ref = g_live.ai_handoff_target_access_ref;
        live_sess_clear_ai_handoff_target_locked();
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
    }
    live_lock_release();

    if (!has_done) {
        live_sess_leave_operation();
        return;
    }

    if (kind == LIVE_AI_HANDOFF_WECHAT_CALL || kind == LIVE_AI_HANDOFF_DEVICE_CALL) {
        const bool wechat = kind == LIVE_AI_HANDOFF_WECHAT_CALL;
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        bool still_valid = false;
        bool release_stale_call = false;
        bool need_cancel_voip = false;
        bool need_cancel_device = false;
        uint64_t call_rtc = 0U;

        live_lock_acquire();
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        const bool same_call_open = !g_live.ai_io_stopping && g_live.snap.call.generation == biz_gen &&
                                    g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE;
        const bool same_wx_live = wechat && same_call_open && g_live.wechat && !g_live.snap.call.incoming &&
                                  g_live.cloud_online && g_live.online_gen == online_gen &&
                                  g_live.has_cloud_ops && cs != NULL &&
                                  (g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING ||
                                   g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING ||
                                   g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING ||
                                   g_live.snap.call.state == XIAOTAI_UI_CALL_TALKING);
        still_valid = wechat ? same_wx_live
                             : (same_call_open && g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING &&
                                g_live.cloud_online && g_live.online_gen == online_gen &&
                                g_live.has_cloud_ops && cs != NULL);
        const bool expired = same_call_open && g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING &&
                             live_sess_deadline_expired(g_live.answer_deadline_us);
        if (expired) still_valid = false;
        if (!still_valid) {
            /* If the call is still holding its pre-acquired ③ lease (e.g. offline or
             * online_gen changed while dial was in-flight), release it cleanly! */
            release_stale_call = same_call_open;
            const bool peer_ended = g_live.snap.call.generation == biz_gen &&
                                    g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE &&
                                    (g_live.snap.call.end_reason == XIAOTAI_UI_PEER_CANCEL ||
                                     g_live.snap.call.end_reason == XIAOTAI_UI_PEER_REJECT ||
                                     g_live.snap.call.end_reason == XIAOTAI_UI_PEER_HANGUP);
            if (wechat && err == XIAOTAI_OK && !peer_ended && g_live.has_cloud_ops && cs && cops.voip_cancel) {
                g_sess.cancel_pending = (live_sess_voip_attempt_t){cs, cops.voip_cancel, biz_gen};
                need_cancel_voip = true;
            } else if (!wechat && err == XIAOTAI_OK && call_room[0] != '\0' &&
                       g_live.has_cloud_ops && cs && cops.call_cancel) {
                need_cancel_device = true;
            }
        } else if (err == XIAOTAI_OK) {
            if (wechat) {
                g_sess.outgoing = (live_sess_voip_attempt_t){cs, cops.voip_cancel, biz_gen};
            } else if (call_room[0] && cops.rtc_start) {
                /* Resolve early peer signals before allocating or starting a call RTC. */
                for (unsigned i = 0; i < LIVE_DIAL_END_CAP; ++i) {
                    const live_dial_end_t *end = &g_live.dial_ends[i];
                    if (end->generation != biz_gen || end->online_gen != online_gen ||
                        strcmp(end->room, call_room)) continue;
                    const xiaotai_ui_call_reason_t reason = end->reason;
                    live_lock_release();
                    live_sess_finish_call_owner(biz_gen, reason, false);
                    live_sess_leave_operation();
                    return;
                }
                call_rtc = live_alloc_rtc_gen_locked(biz_gen);
                g_live.call_rtc_gen = call_rtc;
                live_copy_utf8(g_live.call_room, sizeof g_live.call_room, call_room);
                live_publish_locked();
            } else {
                err = XIAOTAI_ERR_INVALID_RESPONSE;
            }
        }
        live_lock_release();

        if (!still_valid) {
            if (release_stale_call) {
                live_sess_finish_call_owner(biz_gen, expired ? XIAOTAI_UI_ANSWER_TIMEOUT : XIAOTAI_UI_CLOUD_FAILED, true);
            }
            if (need_cancel_voip && live_sess_flush_voip_cancel() == XIAOTAI_ERR_BUSY) {
                live_sess_arm_drain_retry_owner();
            }
            if (need_cancel_device) {
                live_sess_add_call_notice(LIVE_NOTICE_END, cs, cops.call_cancel, call_room);
                live_sess_start_call_notices();
            }
            live_sess_leave_operation();
            return;
        }
        if (err != XIAOTAI_OK) {
            live_sess_finish_call_owner(biz_gen, XIAOTAI_UI_CLOUD_FAILED, true);
            live_sess_leave_operation();
            return;
        }
        if (!wechat && call_rtc != 0U) {
            (void)live_sess_recheck_draining_rtc_owner();
            if (cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, call_rtc) == XIAOTAI_OK) {
                live_lock_acquire();
                live_sess_clear_older_draining_locked(call_rtc);
                live_lock_release();
            } else {
                live_sess_finish_call_owner(biz_gen, XIAOTAI_UI_CLOUD_FAILED, true);
            }
        } else if (wechat) {
            /* Memo #1: voip_call has just released BUSINESS; if an early VOIP_ANSWERED
             * previously hit BUSY on voip_access, retry immediately now. */
            live_sess_retry_voip_access_owner();
        }
        live_sess_leave_operation();
        return;
    }

    if (kind == LIVE_AI_HANDOFF_ROOM_JOIN) {
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        bool still_valid = false;
        bool release_stale_room = false;
        bool version_ok = false;
        bool closed_during_join = false;

        live_lock_acquire();
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        const bool same_room_open = !g_live.ai_io_stopping &&
                                    g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                    g_live.snap.room.generation == biz_gen &&
                                    g_live.fg_rtc_gen == rtc_gen;
        still_valid = same_room_open && !live_sess_system_busy_locked() &&
                      g_live.cloud_online && g_live.online_gen == online_gen &&
                      g_live.has_cloud_ops && cs != NULL && cops.rtc_start != NULL;
        if (!still_valid) {
            release_stale_room = same_room_open;
        } else if (err == XIAOTAI_OK) {
            closed_during_join = live_sess_room_id_closed_during_join_locked(rtc_gen, room.id);
            version_ok = !closed_during_join && room.version >= g_live.assignment_version;
            if (version_ok) {
                g_live.active_room = room;
                g_live.assignment_version = room.version;
                live_copy_utf8(g_live.snap.room_code, sizeof g_live.snap.room_code, room.code);
                g_live.fg_access_ref = access_ref;
                g_live.fg_has_access = true;
                g_live.fg_rtc_started = true;
                live_publish_locked();
            }
        }
        live_lock_release();

        if (!still_valid) {
            if (release_stale_room) {
                live_sess_fail_room_owner(rtc_gen, stage ? stage : "offline",
                                          err != XIAOTAI_OK ? err : XIAOTAI_ERR_INVALID_STATE);
            }
            live_sess_leave_operation();
            return;
        }
        if (err != XIAOTAI_OK || !version_ok) {
            live_sess_fail_room_owner(rtc_gen, closed_during_join ? "closed" : (stage ? stage : "join"),
                                      err != XIAOTAI_OK ? err : XIAOTAI_ERR_INVALID_STATE);
            live_sess_leave_operation();
            return;
        }
        (void)live_sess_recheck_draining_rtc_owner();
        const xiaotai_err_t cerr = cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc_gen);
        live_sess_room_log("rtc", cerr);
        if (cerr != XIAOTAI_OK) {
            live_sess_fail_room_owner(rtc_gen, "rtc", cerr);
        } else {
            live_lock_acquire();
            live_sess_clear_older_draining_locked(rtc_gen);
            live_lock_release();
        }
        live_sess_leave_operation();
        return;
    }

    live_sess_leave_operation();
}

void live_sess_flush_pending_ai_handoff_owner(void)
{
    if (!live_sess_enter_operation()) return;

    bool has_done = false;
    bool restore_active = false;
    bool run_target = false;
    uint64_t old_rtc_gen = 0U;
    live_ai_handoff_t handoff = {0};

    live_lock_acquire();
    if (g_live.ai_handoff_done_pending) {
        g_live.ai_handoff_done_pending = false;
        g_live.ai_handoff_done_queued = false;
        const bool reply_failed = g_live.ai_handoff_reply_failed;
        g_live.ai_handoff_reply_failed = false;
        const bool ending_match = !g_live.ai_io_stopping &&
                                  g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING &&
                                  g_live.fg_rtc_gen != 0U &&
                                  (!g_live.ai_handoff_pending ||
                                   (g_live.snap.ai.generation == g_live.ai_handoff.biz_gen &&
                                    g_live.fg_rtc_gen == g_live.ai_handoff.rtc_gen));
        if (ending_match) {
            has_done = true;
            const bool cancelled = !g_live.ai_handoff_pending ||
                                   (g_live.ai_handoff_cancel_biz_gen != 0U &&
                                    g_live.ai_handoff_cancel_biz_gen == g_live.snap.ai.generation) ||
                                   g_live.ai_handoff.kind == LIVE_AI_HANDOFF_NONE;
            const bool remote_ended = g_live.ai_handoff_remote_ended ||
                                      (g_live.ai_handoff_remote_end_rtc_gen != 0U &&
                                       g_live.ai_handoff_remote_end_rtc_gen == g_live.fg_rtc_gen);
            const bool link_alive = !cancelled && !remote_ended &&
                                    g_live.cloud_online &&
                                    g_live.online_gen == g_live.ai_handoff.online_gen;
            if (reply_failed && link_alive) {
                restore_active = true;
                g_live.snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
                live_sess_clear_ai_handoff_locked();
                live_sess_cancel_rtc_drain_timer_if_idle_locked();
                live_publish_locked();
            } else {
                /* Either reply succeeded, OR AI_STOP/preemption cancelled, OR remote
                 * already ended/closed or went offline during ENDING: ALWAYS tear down
                 * AI to IDLE cleanly and NEVER bounce a dead session back to ACTIVE! */
                handoff = g_live.ai_handoff;
                old_rtc_gen = g_live.fg_rtc_gen;
                run_target = !reply_failed && link_alive;
                g_live.fg_rtc_gen = 0U;
                g_live.fg_rtc_started = false;
                g_live.fg_has_access = false;
                g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
                g_live.snap.ai.elapsed_s = 0U;
                g_live.ai_start_us = 0;
                live_sess_clear_ai_protocol_locked();
                live_sess_clear_ai_handoff_locked();
                live_sess_cancel_rtc_drain_timer_if_idle_locked();
                live_publish_locked();
            }
        } else {
            live_sess_clear_ai_handoff_locked();
            live_sess_cancel_rtc_drain_timer_if_idle_locked();
        }
    }
    live_lock_release();

    if (!has_done || restore_active) {
        xiaotai_live_wipe(&handoff, sizeof handoff);
        live_sess_leave_operation();
        return;
    }

    if (old_rtc_gen != 0U) {
        (void)live_sess_stop_pump_if_running(old_rtc_gen);
        (void)live_sess_stop_media_for_gen(old_rtc_gen);
        const xiaotai_err_t rtc_err = live_sess_stop_cloud_rtc(old_rtc_gen);
        if (rtc_err == XIAOTAI_ERR_BUSY) {
            live_lock_acquire();
            if (!g_live.ai_io_stopping) {
                g_live.draining_rtc_gen = old_rtc_gen;
                g_live.fg_lease_draining_rtc_gen = old_rtc_gen;
                if (run_target && g_live.cloud_online && g_live.online_gen == handoff.online_gen &&
                    !g_live.handover_pending && g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE) {
                    g_live.ai_handoff = handoff;
                    g_live.ai_handoff_wait_drain = true;
                }
            }
            live_lock_release();
            live_sess_arm_drain_retry_owner();
            xiaotai_live_wipe(&handoff, sizeof handoff);
            live_sess_leave_operation();
            return;
        }
        live_lock_acquire();
        if (g_live.draining_rtc_gen == old_rtc_gen) {
            g_live.draining_rtc_gen = 0U;
            live_sess_cancel_rtc_drain_timer_if_idle_locked();
        }
        if (g_live.ai_cancel_drain_rtc_gen == old_rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
        live_lock_release();
        /* Release the higher-priority "ai" lease AFTER pump/media/RTC teardown
         * and BEFORE acquiring "room" or "call". */
        live_sess_lease_release_owner(&g_live.fg_lease);
        if (rtc_err != XIAOTAI_OK && rtc_err != XIAOTAI_ERR_INVALID_STATE) {
            xiaotai_live_wipe(&handoff, sizeof handoff);
            live_sess_leave_operation();
            return;
        }
    } else {
        live_sess_lease_release_owner(&g_live.fg_lease);
    }

    if (run_target) {
        live_sess_execute_ai_handoff_target_owner(&handoff);
    }
    xiaotai_live_wipe(&handoff, sizeof handoff);
    live_sess_leave_operation();
}

/* ------------------------------------------- AI RTC events & 0x2100 wire */

bool live_sess_ai_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!(g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
          g_live.fg_rtc_gen != 0U &&
          g_live.fg_rtc_gen == ev->generation)) {
        return false;
    }
    const uint64_t biz_gen = g_live.snap.ai.generation;
    const uint8_t ai_state = g_live.snap.ai.state;
    const bool has_acc = g_live.fg_has_access;
    const xiaotai_cloud_service_access_ref ref = g_live.fg_access_ref;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    char device_id[65];
    char role_id[65];
    memcpy(device_id, g_live.device_id, sizeof device_id);
    memcpy(role_id, g_live.ai_role_id, sizeof role_id);
    const uint32_t hs_timeout =
        g_live.ai_handshake_timeout_ms ? g_live.ai_handshake_timeout_ms : LIVE_AI_HANDSHAKE_TIMEOUT_MS;
    live_lock_release();

    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY) {
        xiaotai_err_t cerr = XIAOTAI_OK;
        if (cs && cops.rtc_connect) {
            cerr = has_acc && live_sess_busy_can_run(LIVE_BUSY_CONNECT, ev->generation)
                       ? cops.rtc_connect(cs, ev->generation, ref) : XIAOTAI_ERR_INVALID_STATE;
        }
        if (live_sess_busy_later_owner(LIVE_BUSY_CONNECT, ev->generation, cerr)) return true;
        if (cerr != XIAOTAI_OK) {
            fail_ai_session_owner(biz_gen, ev->generation, "rtc_connect", cerr, true);
        }
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
        if (ai_state != XIAOTAI_UI_SESSION_CONNECTING) {
            return true;
        }
        if (!cs || !cops.rtc_send_command) {
            fail_ai_session_owner(biz_gen, ev->generation, "start_session_unsupported",
                                  XIAOTAI_ERR_NOT_SUPPORTED, true);
            return true;
        }
        char req_id[XIAOTAI_AI_WIRE_REQUEST_ID_MAX];
        format_ai_request_id(ev->generation, req_id);
        char req_buf[XIAOTAI_AI_WIRE_REQUEST_MAX];
        size_t req_len = 0U;
        const xiaotai_err_t werr =
            xiaotai_ai_wire_start(req_buf, sizeof req_buf, req_id, device_id, role_id, &req_len);
        if (werr != XIAOTAI_OK) {
            fail_ai_session_owner(biz_gen, ev->generation, "start_session_encode", werr, true);
            return true;
        }
        uint32_t tid = 0U;
        const xiaotai_err_t terr =
            xiaotai_timer_start(hs_timeout, on_ai_handshake_timeout,
                                (void *)(uintptr_t)(uint32_t)ev->generation, &tid);
        if (terr != XIAOTAI_OK) {
            fail_ai_session_owner(biz_gen, ev->generation, "start_session_timer", terr, true);
            return true;
        }
        bool armed = false;
        live_lock_acquire();
        if (g_live.snap.ai.generation == biz_gen &&
            g_live.fg_rtc_gen == ev->generation &&
            g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
            live_sess_cancel_ai_connect_timer_locked();
            live_sess_cancel_ai_handshake_timer_locked();
            g_live.ai_handshake_timer_id = tid;
            g_live.ai_handshake_timer_gen = ev->generation;
            memcpy(g_live.ai_request_id, req_id, sizeof g_live.ai_request_id);
            g_live.ai_handshake_sent = true;
            g_live.ai_handshake_acked = false;
            armed = true;
        }
        live_lock_release();
        if (!armed) {
            xiaotai_timer_cancel(tid);
            return true;
        }
        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_HANDSHAKE,
            .biz_gen = biz_gen,
            .rtc_gen = ev->generation,
            .word = XIAOTAI_AI_WIRE_COMMAND,
            .payload_len = req_len,
            .cs = cs,
            .cops = cops,
        };
        memcpy(op.payload, req_buf, req_len);
        const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
        if (qerr != XIAOTAI_OK) {
            fail_ai_session_owner(biz_gen, ev->generation, "start_session_enqueue", qerr, true);
        }
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED ||
               ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
        if (ai_state == XIAOTAI_UI_SESSION_ENDING) {
            /* Record that the remote RTC is dead so a reply-send failure
             * during ENDING never bounces the dead AI session back to ACTIVE! */
            live_lock_acquire();
            if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING &&
                g_live.snap.ai.generation == biz_gen &&
                g_live.fg_rtc_gen == ev->generation) {
                g_live.ai_handoff_remote_ended = true;
            }
            live_lock_release();
            return true;
        }
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED && ev->result == XIAOTAI_OK &&
            ai_state == XIAOTAI_UI_SESSION_ACTIVE) {
            XIAOTAI_LOGI(LIVE_TAG, "ai rtc closed normally: gen=%llu rtc_gen=%llu",
                         (unsigned long long)biz_gen, (unsigned long long)ev->generation);
            (void)live_sess_teardown_fg_activity_owner();
            return true;
        }
        if (ev->result != XIAOTAI_OK || ai_state == XIAOTAI_UI_SESSION_CONNECTING) {
            const xiaotai_err_t rerr = ev->result != XIAOTAI_OK ? ev->result : XIAOTAI_FAIL;
            fail_ai_session_owner(biz_gen, ev->generation, "rtc_ended", rerr, true);
        } else {
            XIAOTAI_LOGI(LIVE_TAG, "ai rtc ended normally: gen=%llu rtc_gen=%llu",
                         (unsigned long long)biz_gen, (unsigned long long)ev->generation);
            (void)live_sess_teardown_fg_activity_owner();
        }
    }
    return true;
}

bool live_normalize_contact_name(const char *src, char *dst, size_t cap)
{
    if (!src || !dst || cap == 0U) return false;
    size_t used = 0U;
    for (; *src != '\0'; ++src) {
        unsigned char c = (unsigned char)*src;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f') continue;
        if (used + 1U >= cap) return false;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32U);
        dst[used++] = (char)c;
    }
    dst[used] = '\0';
    return used > 0U;
}

static void send_ai_tool_error_owner(uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_ai_wire_message_t *msg,
                                     int32_t error_code, const char *status, const char *message)
{
    if (!msg || !msg->reply_required) return;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool ok_ctx = false;
    live_lock_acquire();
    if (!g_live.ai_io_stopping && g_live.has_cloud_ops && g_live.cloud_session &&
        g_live.cloud_ops.rtc_send_command &&
        g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
        g_live.snap.ai.generation == biz_gen &&
        g_live.fg_rtc_gen == rtc_gen) {
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        ok_ctx = true;
    }
    live_lock_release();
    if (!ok_ctx) return;

    live_ai_io_op_t op = {
        .kind = LIVE_AI_IO_SEND_CMD,
        .biz_gen = biz_gen,
        .rtc_gen = rtc_gen,
        .word = XIAOTAI_AI_WIRE_COMMAND,
        .cs = cs,
        .cops = cops,
    };
    size_t len = 0U;
    if (xiaotai_ai_wire_tool_reply((char *)op.payload, sizeof op.payload, msg, false, error_code, status,
                                   message, NULL, NULL, NULL, &len) != XIAOTAI_OK ||
        len == 0U) {
        return;
    }
    op.payload_len = len;
    (void)live_sess_enqueue_ai_io(&op);
}

static bool is_four_ascii_digits(const char *s)
{
    if (!s) return false;
    for (size_t i = 0U; i < XIAOTAI_UI_ROOM_PASSWORD_DIGITS; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return s[XIAOTAI_UI_ROOM_PASSWORD_DIGITS] == '\0';
}

static void handle_ai_tool_command_owner(uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_ai_wire_message_t *msg)
{
    if (!msg) return;

    switch (msg->tool_kind) {
    case XIAOTAI_AI_WIRE_TOOL_FORBIDDEN:
        XIAOTAI_LOGW(LIVE_TAG, "ai tool forbidden rejected: gen=%llu rtc_gen=%llu",
                     (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
        send_ai_tool_error_owner(biz_gen, rtc_gen, msg, -32003, "forbidden", "该操作不允许通过语音控制");
        return;
    case XIAOTAI_AI_WIRE_TOOL_INVALID:
        XIAOTAI_LOGW(LIVE_TAG, "ai tool invalid params rejected: gen=%llu rtc_gen=%llu",
                     (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
        send_ai_tool_error_owner(biz_gen, rtc_gen, msg, -32602, "invalid_params", "语音指令参数无效");
        return;
    case XIAOTAI_AI_WIRE_TOOL_UNKNOWN:
        send_ai_tool_error_owner(biz_gen, rtc_gen, msg, -32601, "unsupported", "不支持的设备动作");
        return;
    case XIAOTAI_AI_WIRE_TOOL_CALL_CONTACT:
    case XIAOTAI_AI_WIRE_TOOL_JOIN_ROOM:
        break;
    default:
        return;
    }

    live_ai_handoff_t handoff = {0};
    const char *err_status = NULL;
    const char *err_message = NULL;
    int32_t err_code = -32012;
    const char *reply_contact_type = NULL;
    char reply_target_id[65] = {0};
    char reply_matched_name[65] = {0};
    char reply_message[96] = {0};

    live_lock_acquire();
    const bool ai_ready = !g_live.ai_io_stopping &&
                          g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
                          g_live.snap.ai.generation == biz_gen &&
                          g_live.fg_rtc_gen == rtc_gen &&
                          g_live.ai_handshake_acked;
    if (!ai_ready) {
        live_lock_release();
        return;
    }
    if (g_live.ai_handoff_pending || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        err_status = "busy";
        err_message = "设备当前正忙，无法执行语音控制";
    } else if (!g_live.cloud_online || !g_live.has_cloud_ops || !g_live.cloud_session) {
        err_status = "offline";
        err_message = "设备当前未在线";
    } else if (msg->tool_kind == XIAOTAI_AI_WIRE_TOOL_CALL_CONTACT) {
        char wanted_name[65] = {0};
        const bool has_name = msg->target_name[0] != '\0' &&
                              live_normalize_contact_name(msg->target_name, wanted_name, sizeof wanted_name);
        const bool has_id = msg->target_id[0] != '\0';
        if (!has_name && !has_id) {
            err_code = -32602;
            err_status = "invalid_params";
            err_message = "缺少呼叫目标联系人";
        } else if (g_live.snap.contacts_generation == 0U) {
            err_status = "not_found";
            err_message = "联系人列表尚未同步";
        } else {
            size_t matches = 0U;
            bool matched_wechat = false;
            bool matched_by_name = false; /* not by an ID given as the name */
            uint16_t matched_idx = 0U;

            if (msg->channel != XIAOTAI_AI_WIRE_CHANNEL_WECHAT) {
                for (uint16_t i = 0U; i < g_live.snap.device_count; ++i) {
                    const live_device_entry_t *d = &g_live.devices[i];
                    bool hit = false;
                    bool by_name = false;
                    if (has_name) {
                        char norm[65] = {0};
                        by_name = live_normalize_contact_name(d->name, norm, sizeof norm) &&
                                  strcmp(norm, wanted_name) == 0;
                        hit = by_name || (!has_id && strcmp(d->id, msg->target_name) == 0);
                        if (hit && has_id && strcmp(d->id, msg->target_id) != 0) hit = false;
                    } else {
                        hit = strcmp(d->id, msg->target_id) == 0;
                    }
                    if (hit) {
                        ++matches;
                        if (matches == 1U) {
                            matched_wechat = false;
                            matched_by_name = by_name;
                            matched_idx = i;
                        }
                    }
                }
            }
            if (msg->channel != XIAOTAI_AI_WIRE_CHANNEL_DEVICE) {
                for (uint16_t j = 0U; j < g_live.wechat_entry_count; ++j) {
                    const live_wechat_entry_t *w = &g_live.wechats[j];
                    const char *id = has_id ? msg->target_id : msg->target_name;
                    const bool id_match = strcmp(w->id, id) == 0 ||
                                          (w->legacy_first && strcmp(g_live.first_wechat.wx_user_openid, id) == 0);
                    bool hit = id_match;
                    bool by_name = false;
                    if (has_name) {
                        char norm[65] = {0};
                        by_name = live_normalize_contact_name(w->display_name, norm, sizeof norm) &&
                                  strcmp(norm, wanted_name) == 0;
                        hit = has_id ? (by_name && id_match) : (by_name || id_match);
                    }
                    if (hit) {
                        ++matches;
                        if (matches == 1U) {
                            matched_wechat = true;
                            matched_by_name = by_name;
                            matched_idx = j;
                        }
                    }
                }
            }

            /* The book may hold more contacts than are kept here. */
            const bool left_out =
                matches == 1U && matched_by_name && !has_id &&
                ((msg->channel != XIAOTAI_AI_WIRE_CHANNEL_WECHAT &&
                  live_name_left_out(&g_live.left_out_devices, wanted_name)) ||
                 (msg->channel != XIAOTAI_AI_WIRE_CHANNEL_DEVICE &&
                  live_name_left_out(&g_live.left_out_wechats, wanted_name)));

            if (matches == 0U) {
                err_status = "not_found";
                err_message = "未找到这个联系人";
            } else if (matches > 1U || left_out) {
                err_status = "ambiguous_target";
                err_message = "找到多个同名联系人，请说明设备或微信联系人";
            } else if (matched_wechat) {
                const live_wechat_entry_t *w = &g_live.wechats[matched_idx];
                const bool can_opaque = w->has_opaque_ref && g_live.cloud_ops.voip_call_by_ref != NULL;
                const bool can_legacy = w->legacy_first && g_live.first_wechat.wx_user_openid[0] != '\0' &&
                                        g_live.cloud_ops.voip_call != NULL;
                if (!g_live.cloud_ops.voip_cancel || (!g_live.cloud_ops.voip_call && !g_live.cloud_ops.voip_call_by_ref)) {
                    err_status = "unsupported";
                    err_message = "当前不支持微信通话";
                } else if (!can_opaque && !can_legacy) {
                    err_status = "route_unavailable";
                    err_message = "该微信联系人缺少完整呼叫路由信息";
                } else {
                    const char *wname = w->display_name;
                    handoff.kind = LIVE_AI_HANDOFF_WECHAT_CALL;
                    handoff.biz_gen = biz_gen;
                    handoff.rtc_gen = rtc_gen;
                    handoff.book_gen = g_live.snap.contacts_generation;
                    handoff.online_gen = g_live.online_gen;
                    handoff.has_opaque_ref = can_opaque;
                    if (can_opaque) {
                        handoff.opaque_ref = w->opaque_ref;
                    } else {
                        handoff.wechat_contact = g_live.first_wechat;
                    }
                    live_copy_utf8(handoff.wechat_name, sizeof handoff.wechat_name, wname);
                    handoff.video = msg->media != XIAOTAI_AI_WIRE_MEDIA_AUDIO;
                    reply_contact_type = "wechat_voip";
                    live_copy_utf8(reply_matched_name, sizeof reply_matched_name, wname);
                    snprintf(reply_message, sizeof reply_message, "正在呼叫%s",
                             reply_matched_name[0] ? reply_matched_name : "微信联系人");
                }
            } else {
                const live_device_entry_t *d = &g_live.devices[matched_idx];
                if (d->online_known && !d->online) {
                    err_status = "offline";
                    err_message = "该设备联系人当前不在线";
                } else if (!g_live.cloud_ops.call_request || !g_live.cloud_ops.rtc_start) {
                    err_status = "unsupported";
                    err_message = "当前不支持设备通话";
                } else {
                    handoff.kind = LIVE_AI_HANDOFF_DEVICE_CALL;
                    handoff.biz_gen = biz_gen;
                    handoff.rtc_gen = rtc_gen;
                    handoff.book_gen = g_live.snap.contacts_generation;
                    handoff.online_gen = g_live.online_gen;
                    handoff.device_index = matched_idx;
                    handoff.video = false;
                    reply_contact_type = "device_call";
                    live_copy_utf8(reply_target_id, sizeof reply_target_id, d->id);
                    live_copy_utf8(reply_matched_name, sizeof reply_matched_name,
                                   d->name[0] ? d->name : d->id);
                    snprintf(reply_message, sizeof reply_message, "正在呼叫%s", reply_matched_name);
                }
            }
        }
    } else {
        /* XIAOTAI_AI_WIRE_TOOL_JOIN_ROOM: align strictly with ④a cloud_requests.c
         * contract which currently requires a 4-digit room password. Reject missing
         * password up front rather than replying ok and failing downstream. */
        if (!is_four_ascii_digits(msg->room_password)) {
            err_code = -32602;
            err_status = "password_required";
            err_message = "请提供 4 位数字房间密码";
        } else if (!g_live.cloud_ops.room_join || !g_live.cloud_ops.room_assignment ||
                   !g_live.cloud_ops.room_connect || !g_live.cloud_ops.rtc_start) {
            err_status = "unsupported";
            err_message = "当前不支持语音加入房间";
        } else {
            handoff.kind = LIVE_AI_HANDOFF_ROOM_JOIN;
            handoff.biz_gen = biz_gen;
            handoff.rtc_gen = rtc_gen;
            handoff.online_gen = g_live.online_gen;
            memcpy(handoff.room_code, msg->room_code, sizeof handoff.room_code);
            memcpy(handoff.room_password, msg->room_password, sizeof handoff.room_password);
            snprintf(reply_message, sizeof reply_message, "正在加入房间%s", handoff.room_code);
        }
    }

    if (err_status) {
        live_lock_release();
        send_ai_tool_error_owner(biz_gen, rtc_gen, msg, err_code, err_status, err_message);
        xiaotai_live_wipe(&handoff, sizeof handoff);
        return;
    }

    live_ai_io_op_t op = {
        .kind = LIVE_AI_IO_TOOL_HANDOFF,
        .biz_gen = biz_gen,
        .rtc_gen = rtc_gen,
        .word = XIAOTAI_AI_WIRE_COMMAND,
        .cs = g_live.cloud_session,
        .cops = g_live.cloud_ops,
    };

    if (msg->reply_required) {
        size_t reply_len = 0U;
        if (xiaotai_ai_wire_tool_reply((char *)op.payload, sizeof op.payload, msg, true, 0, "ok", reply_message,
                                       reply_contact_type, reply_target_id[0] ? reply_target_id : NULL,
                                       reply_matched_name[0] ? reply_matched_name : NULL, &reply_len) != XIAOTAI_OK ||
            reply_len == 0U) {
            live_lock_release();
            xiaotai_live_wipe(&handoff, sizeof handoff);
            return;
        }
        op.payload_len = reply_len;
    }

    g_live.ai_handoff = handoff;
    g_live.ai_handoff_pending = true;
    g_live.ai_handoff_done_pending = false;
    g_live.ai_handoff_reply_failed = false;
    g_live.ai_handoff_wait_drain = false;
    g_live.ai_handoff_remote_ended = false;
    g_live.snap.ai.state = XIAOTAI_UI_SESSION_ENDING;
    live_publish_locked();
    live_lock_release();

    const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
    xiaotai_live_wipe(&op, sizeof op);
    xiaotai_live_wipe(&handoff, sizeof handoff);
    if (qerr != XIAOTAI_OK) {
        live_lock_acquire();
        if (g_live.ai_handoff_pending && g_live.snap.ai.generation == biz_gen &&
            g_live.fg_rtc_gen == rtc_gen && g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING) {
            g_live.snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
            live_sess_clear_ai_handoff_locked();
            live_publish_locked();
        }
        live_lock_release();
        XIAOTAI_LOGW(LIVE_TAG, "ai tool handoff enqueue failed: gen=%llu err=%d",
                     (unsigned long long)biz_gen, (int)qerr);
        return;
    }
    /* Arm owner watchdog timer so a saturated xiaotai_run queue can never leave
     * the session wedged in ENDING once ai_io_worker completes. */
    live_sess_arm_drain_retry_owner();
    XIAOTAI_LOGI(LIVE_TAG, "ai tool handoff scheduled: gen=%llu rtc_gen=%llu kind=%d",
                 (unsigned long long)biz_gen, (unsigned long long)rtc_gen, (int)msg->tool_kind);
}

/* The last step of a start: the server has accepted, open the audio. */
void live_sess_ai_start_pump_owner(uint64_t rtc_gen)
{
    live_lock_acquire();
    const uint64_t biz_gen = g_live.snap.ai.generation;
    const bool waiting = g_live.fg_rtc_gen == rtc_gen && g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING;
    live_lock_release();
    if (!waiting) return;

    const xiaotai_err_t perr = live_sess_busy_can_run(LIVE_BUSY_PUMP, rtc_gen)
        ? live_sess_start_pump_for_gen(rtc_gen, LIVE_AUDIO_STREAM_AI, LIVE_VIDEO_STREAM_NONE)
        : XIAOTAI_ERR_INVALID_STATE;
    if (live_sess_busy_later_owner(LIVE_BUSY_PUMP, rtc_gen, perr)) return;
    if (perr != XIAOTAI_OK) {
        live_diag_record_media_failure(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_MEDIA_OK, XIAOTAI_OK, perr);
        fail_ai_session_owner(biz_gen, rtc_gen, "pump_start", perr, true);
        return;
    }
    bool activated = false;
    live_lock_acquire();
    if (g_live.snap.ai.generation == biz_gen &&
        g_live.fg_rtc_gen == rtc_gen &&
        g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
        g_live.ai_handshake_acked = true;
        g_live.ai_request_id[0] = '\0';
        g_live.ai_round_started = false;
        g_live.snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
        g_live.snap.ai_phase = XIAOTAI_UI_AI_LISTENING;
        g_live.snap.ai_speaker = XIAOTAI_UI_SPEAKER_NONE;
        g_live.ai_start_us = xiaotai_time_us();
        ++g_live.snap.rounds;
        live_publish_locked();
        activated = true;
    }
    live_lock_release();
    if (activated) {
        XIAOTAI_LOGI(LIVE_TAG, "ai start_session accepted: gen=%llu rtc_gen=%llu",
                     (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
    }
}

void live_sess_ai_on_rtc_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
    if (!live_sess_enter_operation()) return;

    uint64_t biz_gen = 0U;
    bool handshake_sent = false;
    bool handshake_acked = false;
    char req_id[XIAOTAI_AI_WIRE_REQUEST_ID_MAX] = {0};

    live_lock_acquire();
    if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_IDLE ||
        g_live.fg_rtc_gen == 0U ||
        g_live.fg_rtc_gen != ev->generation) {
        live_lock_release();
        live_diag_count_stale();
        live_sess_leave_operation();
        return;
    }
    biz_gen = g_live.snap.ai.generation;
    handshake_sent = g_live.ai_handshake_sent;
    handshake_acked = g_live.ai_handshake_acked;
    if (!handshake_acked) {
        memcpy(req_id, g_live.ai_request_id, sizeof req_id);
    }
    live_lock_release();

    /* Owner-serialized single decode buffer (avoids >1 KiB stack allocation). */
    static xiaotai_ai_wire_message_t s_wire_msg;
    const size_t size = ev->size <= XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX
                            ? (size_t)ev->size
                            : (size_t)XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    /* Serialized like s_wire_msg. Decode once, outside the business lock. */
    static ai_turn_workspace_t turn;
    ai_wire_read_turn((const char *)ev->data, size, handshake_acked ? NULL : req_id, &s_wire_msg, &turn);
#else
    xiaotai_ai_wire_read((const char *)ev->data, size, handshake_acked ? NULL : req_id, &s_wire_msg);
#endif

    switch (s_wire_msg.kind) {
    case XIAOTAI_AI_WIRE_ACCEPTED: {
        if (!handshake_sent || handshake_acked) {
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            xiaotai_live_wipe(turn.packet, sizeof turn.packet);
#endif
            live_sess_leave_operation();
            return;
        }
        live_lock_acquire();
        if (g_live.snap.ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
            live_sess_cancel_ai_handshake_timer_locked();
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            g_live.ai_interrupt_size = turn.size;
            if (turn.size) memcpy(g_live.ai_interrupt_packet, turn.packet, turn.size);
#endif
        }
        live_lock_release();
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        xiaotai_live_wipe(turn.packet, sizeof turn.packet);
#endif

        live_sess_ai_start_pump_owner(ev->generation);
        break;
    }
    case XIAOTAI_AI_WIRE_REFUSED:
        fail_ai_session_owner(biz_gen, ev->generation, "start_session_refused", XIAOTAI_ERR_INVALID_RESPONSE, true);
        break;
    case XIAOTAI_AI_WIRE_UNSUPPORTED:
        fail_ai_session_owner(biz_gen, ev->generation, "start_session_unsupported_audio",
                              XIAOTAI_ERR_NOT_SUPPORTED, true);
        break;
    case XIAOTAI_AI_WIRE_CAPTION:
        if (!handshake_acked || !s_wire_msg.from_ai) break;
        live_lock_acquire();
        if (g_live.snap.ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            if (g_live.ai_await_begin || g_live.ai_drain_deadline) {
                live_lock_release();
                break;
            }
#endif
            caption_locked(&s_wire_msg);
            g_live.snap.ai_phase = XIAOTAI_UI_AI_SPEAKING;
            g_live.snap.ai_speaker = XIAOTAI_UI_SPEAKER_ASSISTANT;
            live_publish_locked();
        }
        live_lock_release();
        break;
    case XIAOTAI_AI_WIRE_ROUND_START:
        if (!handshake_acked) break;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        /* A local tap and the worker sending it are separated by a
         * queue. Flush any tail admitted in between before BEGIN is
         * acknowledged to the transport. No device I/O under live_lock. */
        live_lock_acquire();
        bool cut = g_live.ai_await_begin && g_live.fg_rtc_gen == ev->generation;
        live_lock_release();
        if (cut && live_media_ops()->flush_playback)
            (void)live_media_ops()->flush_playback(ev->generation);
#endif
        live_lock_acquire();
        if (g_live.snap.ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            if (g_live.ai_await_begin) {
                g_live.ai_await_begin = false;
                live_publish_locked();
            }
#endif
            finish_caption_locked();
            if (g_live.ai_round_started) {
                ++g_live.snap.rounds;
                live_publish_locked();
            } else {
                g_live.ai_round_started = true;
            }
        }
        live_lock_release();
        break;
    case XIAOTAI_AI_WIRE_ROUND_END:
    case XIAOTAI_AI_WIRE_INTERRUPT:
        if (!handshake_acked) break;
        if (s_wire_msg.kind == XIAOTAI_AI_WIRE_INTERRUPT) {
            /* The owner holds this RTC generation until leave_operation. Never
             * wait for an in-flight output write under the business lock. */
            const xiaotai_live_media_ops_t *media = live_media_ops();
            if (media->flush_playback) {
                const xiaotai_media_status_t status = media->flush_playback(ev->generation);
                if (status != XIAOTAI_MEDIA_OK) XIAOTAI_LOGW(LIVE_TAG, "ai flush playback: %d", (int)status);
            }
        }
        live_lock_acquire();
        if (g_live.snap.ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            if (s_wire_msg.kind == XIAOTAI_AI_WIRE_INTERRUPT) g_live.ai_await_begin = true;
#endif
            if (s_wire_msg.kind == XIAOTAI_AI_WIRE_INTERRUPT) clear_caption_locked();
            else finish_caption_locked();
            g_live.snap.ai_phase = XIAOTAI_UI_AI_LISTENING;
            g_live.snap.ai_speaker = XIAOTAI_UI_SPEAKER_NONE;
            live_publish_locked();
        }
        live_lock_release();
        break;
    case XIAOTAI_AI_WIRE_END:
        XIAOTAI_LOGI(LIVE_TAG, "ai remote end_session: gen=%llu rtc_gen=%llu", (unsigned long long)biz_gen,
                     (unsigned long long)ev->generation);
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        if (handshake_acked) {
            live_lock_acquire();
            bool can_drain = g_live.fg_rtc_gen == ev->generation &&
                g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE && !g_live.ai_handoff_pending;
            if (can_drain && !g_live.ai_drain_deadline) {
                g_live.ai_drain_deadline = xiaotai_time_us() + 15000000;
                live_publish_locked();
            }
            live_lock_release();
            if (can_drain) {
                live_local_finish_ai_owner();
                break;
            }
        }
#endif
        (void)live_sess_teardown_fg_activity_owner();
        break;
    case XIAOTAI_AI_WIRE_INVALID:
        XIAOTAI_LOGW(LIVE_TAG, "ai invalid 0x2100 command: gen=%llu rtc_gen=%llu size=%u",
                     (unsigned long long)biz_gen, (unsigned long long)ev->generation, (unsigned)size);
        break;
    case XIAOTAI_AI_WIRE_METHOD:
        if (!handshake_acked) break;
        handle_ai_tool_command_owner(biz_gen, ev->generation, &s_wire_msg);
        break;
    case XIAOTAI_AI_WIRE_OTHER_REPLY:
    default:
        break;
    }
    xiaotai_live_wipe(s_wire_msg.room_password, sizeof s_wire_msg.room_password);
    live_sess_leave_operation();
}
