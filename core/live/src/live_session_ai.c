// SPDX-License-Identifier: MIT
#include "live_session_internal.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/ai_wire.h"
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "ai_interrupt.h"
#include "local.h"
#endif
#include "xiaotai/port/log.h"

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
    if (!g_live.ai.io_stopping && g_live.has_cloud_ops && g_live.cloud_session &&
        g_live.cloud_ops.rtc_send_command &&
        live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE &&
        live_snap_locked()->ai.generation == biz_gen &&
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
    const bool ai_ready = !g_live.ai.io_stopping &&
                          live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
                          live_snap_locked()->ai.generation == biz_gen &&
                          g_live.fg_rtc_gen == rtc_gen &&
                          ai_handshake_complete(g_live.ai.phase);
    if (!ai_ready) {
        live_lock_release();
        return;
    }
    if (g_live.ai.transfer == AI_REPLY || !ai_can_handoff(g_live.ai.phase,
            live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE)) {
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
        } else if (live_snap_locked()->contacts_generation == 0U) {
            err_status = "not_found";
            err_message = "联系人列表尚未同步";
        } else {
            size_t matches = 0U;
            bool matched_wechat = false;
            bool matched_by_name = false; /* not by an ID given as the name */
            uint16_t matched_idx = 0U;
            xiaotai_cloud_service_peer_match first = {0};

            if (msg->channel != XIAOTAI_AI_WIRE_CHANNEL_WECHAT) {
                for (uint16_t i = 0U; i < live_snap_locked()->device_count; ++i) {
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
                const char *id = has_id ? msg->target_id : msg->target_name;
                if (g_live.cloud_ops.match_peer) first = g_live.cloud_ops.match_peer(&g_live.first_wechat, id);
                for (uint16_t j = 0U; j < g_live.wechat_entry_count; ++j) {
                    const live_wechat_entry_t *w = &g_live.wechats[j];
                    const bool id_match = strcmp(w->id, id) == 0 || (w->legacy_first && first.matches);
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
                const bool can_legacy = w->legacy_first && first.routable && g_live.cloud_ops.voip_call;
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
                    handoff.book_gen = live_snap_locked()->contacts_generation;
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
                    handoff.book_gen = live_snap_locked()->contacts_generation;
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

    g_live.ai.handoff = handoff;
    g_live.ai.transfer = AI_REPLY;
    g_live.ai.reply = AI_EMPTY;
    g_live.ai.handoff_reply_failed = false;
    g_live.ai.handoff_remote_ended = false;
    live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ENDING);
    live_publish_locked();
    live_lock_release();

    const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
    xiaotai_live_wipe(&op, sizeof op);
    xiaotai_live_wipe(&handoff, sizeof handoff);
    if (qerr != XIAOTAI_OK) {
        live_lock_acquire();
        if (g_live.ai.transfer == AI_REPLY && live_snap_locked()->ai.generation == biz_gen &&
            g_live.fg_rtc_gen == rtc_gen && live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING) {
            live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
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
    const uint64_t biz_gen = live_snap_locked()->ai.generation;
    const bool waiting = g_live.fg_rtc_gen == rtc_gen && live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING;
    live_lock_release();
    if (!waiting) return;

    const xiaotai_err_t perr = live_sess_busy_can_run(LIVE_BUSY_PUMP, rtc_gen)
        ? live_sess_start_pump_for_gen(rtc_gen, LIVE_AUDIO_STREAM_AI, LIVE_VIDEO_STREAM_NONE)
        : XIAOTAI_ERR_INVALID_STATE;
    if (live_sess_busy_later_owner(LIVE_BUSY_PUMP, rtc_gen, perr)) return;
    if (perr != XIAOTAI_OK) {
        live_diag_record_media_failure(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_MEDIA_OK, XIAOTAI_OK, perr);
        live_sess_fail_ai_session_owner(biz_gen, rtc_gen, "pump_start", perr, true);
        return;
    }
    bool activated = false;
    live_lock_acquire();
    if (live_snap_locked()->ai.generation == biz_gen &&
        g_live.fg_rtc_gen == rtc_gen &&
        live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
        (void)ai_step(&g_live.ai.phase, AI_ACCEPT);
        g_live.ai.request_id[0] = '\0';
        g_live.ai.round_started = false;
        live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
        live_view_set_ai_phase_locked(XIAOTAI_UI_AI_LISTENING);
        live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
        g_live.ai.start_us = xiaotai_time_us();
        live_view_count_rounds_locked();
        live_publish_locked();
        activated = true;
    }
    live_lock_release();
    if (activated) {
        XIAOTAI_LOGI(LIVE_TAG, "ai start_session accepted: gen=%llu rtc_gen=%llu",
                     (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
    }
}

static void handle_caption_locked(const xiaotai_ai_wire_message_t *msg)
{
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if ((msg->from_ai && g_live.ai.phase == AI_CUT) || g_live.ai.drain_deadline) return;
#endif
    if (!live_view_caption_locked(msg)) return;
    /* Recognition updates the transcript independently of playback. */
    if (msg->from_ai) {
        (void)ai_step(&g_live.ai.phase, AI_CAPTION);
        live_view_set_ai_phase_locked(XIAOTAI_UI_AI_SPEAKING);
    }
    live_publish_locked();
}

void live_sess_ai_on_rtc_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
    if (!live_sess_enter_operation()) return;

    uint64_t biz_gen = 0U;
    bool handshake_sent = false;
    bool handshake_acked = false;
    char req_id[XIAOTAI_AI_WIRE_REQUEST_ID_MAX] = {0};

    live_lock_acquire();
    if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_IDLE ||
        g_live.fg_rtc_gen == 0U ||
        g_live.fg_rtc_gen != ev->generation) {
        live_lock_release();
        live_diag_count_stale();
        live_sess_leave_operation();
        return;
    }
    biz_gen = live_snap_locked()->ai.generation;
    handshake_sent = g_live.ai.phase != AI_CONNECTING;
    handshake_acked = ai_handshake_complete(g_live.ai.phase);
    if (!handshake_acked) {
        memcpy(req_id, g_live.ai.request_id, sizeof req_id);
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
        if (live_snap_locked()->ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
            live_sess_cancel_ai_handshake_timer_locked();
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            g_live.ai.interrupt_size = turn.size;
            if (turn.size) memcpy(g_live.ai.interrupt_packet, turn.packet, turn.size);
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
        live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_refused", XIAOTAI_ERR_INVALID_RESPONSE, true);
        break;
    case XIAOTAI_AI_WIRE_UNSUPPORTED:
        live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_unsupported_audio",
                              XIAOTAI_ERR_NOT_SUPPORTED, true);
        break;
    case XIAOTAI_AI_WIRE_CAPTION:
        if (!handshake_acked) break;
        live_lock_acquire();
        if (live_snap_locked()->ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
            handle_caption_locked(&s_wire_msg);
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
        bool cut = g_live.ai.phase == AI_CUT && g_live.fg_rtc_gen == ev->generation;
        live_lock_release();
        if (cut && live_media_ops()->flush_playback)
            (void)live_media_ops()->flush_playback(ev->generation);
#endif
        live_lock_acquire();
        if (live_snap_locked()->ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            if (g_live.ai.phase == AI_CUT) {
                (void)ai_step(&g_live.ai.phase, AI_BEGIN);
                live_publish_locked();
            }
#endif
            live_view_finish_caption_locked();
            if (g_live.ai.round_started) {
                live_view_count_rounds_locked();
                live_publish_locked();
            } else {
                g_live.ai.round_started = true;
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
        if (live_snap_locked()->ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            if (s_wire_msg.kind == XIAOTAI_AI_WIRE_INTERRUPT)
                (void)ai_step(&g_live.ai.phase, AI_INTERRUPT);
            else
#endif
                (void)ai_step(&g_live.ai.phase, AI_END_ROUND);
            if (s_wire_msg.kind == XIAOTAI_AI_WIRE_INTERRUPT) {
                live_view_clear_caption_locked();
                live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
            } else {
                live_view_finish_caption_locked();
            }
            live_view_set_ai_phase_locked(XIAOTAI_UI_AI_LISTENING);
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
                live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.ai.transfer != AI_REPLY;
            if (can_drain && !g_live.ai.drain_deadline) {
                g_live.ai.drain_deadline = xiaotai_time_us() + 15000000;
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
        XIAOTAI_LOGW(LIVE_TAG, "ai invalid command: gen=%llu rtc_gen=%llu size=%u",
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
