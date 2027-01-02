// SPDX-License-Identifier: MIT
#include "live_session_internal.h"
#include "call_video.h"
#include "live_ota.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"

#include <string.h>

#ifndef XIAOTAI_PRODUCT_VOICE_CONTROL
#define XIAOTAI_PRODUCT_VOICE_CONTROL 1
#endif

static live_view_model_t s_view;
#if XIAOTAI_FEATURE_AI_TALK
static atomic_uint s_contended_starts;
#endif

static xiaotai_err_t lock_revision(uint64_t revision, const void *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (g_live.registered && s_view.snap.revision == revision) return XIAOTAI_OK;
    live_lock_release();
    return XIAOTAI_ERR_INVALID_STATE;
}

#include "view_model_projection.inc"

const live_view_model_t *live_view_locked(void)
{
    return &s_view;
}

const xiaotai_ui_snapshot_t *live_snap_locked(void)
{
    return &s_view.snap;
}

void live_view_reset_locked(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    atomic_store(&s_contended_starts, 0U);
#endif
    xiaotai_live_wipe(&s_view, sizeof s_view);
}

static bool fg_non_view_busy_locked(void)
{
    return s_view.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
           s_view.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
           g_live.pending_fg.lease.active ||
           g_live.call.pending_dial.active ||
           (s_view.snap.call.state != XIAOTAI_UI_CALL_IDLE && s_view.snap.call.state != XIAOTAI_UI_CALL_RINGING);
}

static bool view_open_locked(void)
{
    return s_view.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
           g_live.view.close != VIEW_OPEN;
}

void live_view_set_actions_locked(uint64_t actions)
{
    s_view.snap.actions = actions & ~live_disabled_actions();
}

void live_recompute_actions_locked(void)
{
    uint64_t mask = 0U;
    if (!g_live.registered || live_ota_held_locked()) {
        s_view.snap.actions = 0U;
        return;
    }
    if (s_view.settings_view.supported_mask & (1U << XIAOTAI_UI_SETTING_VOLUME))
        mask |= (UINT64_C(1) << XIAOTAI_UI_SET_OUTPUT);

    const bool busy = fg_non_view_busy_locked();
    const bool view_open = view_open_locked();
    const bool sys_busy = g_live.system_action != SYS_IDLE ||
                          g_live.sys_pending != SYS_IDLE;
    mask |= UINT64_C(1) << XIAOTAI_UI_ROOM_SYNC;
    if (!sys_busy) {
        mask |= (UINT64_C(1) << XIAOTAI_UI_SETTING_SET);
        mask |= (UINT64_C(1) << XIAOTAI_UI_CONTACTS_REFRESH);
    }
    if (!busy && !sys_busy) {
        const bool can_dial = g_live.ai.transfer != AI_DRAIN && s_view.snap.contacts_generation &&
                              s_view.snap.call.state == XIAOTAI_UI_CALL_IDLE;
        if (can_dial) {
            mask |= UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL;
            mask |= UINT64_C(1) << XIAOTAI_UI_WECHAT_VIDEO_DIAL;
        }
        if (!s_view.snap.mic_muted) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_AI_START);
        }
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_INVITE);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_CREATE_OPEN);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_CREATE_PROTECTED);
        if (!view_open) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN);
        }
        if (can_dial && s_view.snap.device_count > 0U) {
            mask |= UINT64_C(1) << XIAOTAI_UI_DEVICE_VIDEO_SENDONLY;
            mask |= UINT64_C(1) << XIAOTAI_UI_DEVICE_VIDEO_SENDRECV;
            mask |= (UINT64_C(1) << XIAOTAI_UI_DIAL);
            mask |= (UINT64_C(1) << XIAOTAI_UI_VIDEO_DIAL);
        }
    }

    if (g_live.system_action != SYS_FACTORY_RESET && g_live.sys_pending != SYS_FACTORY_RESET) {
        if (g_live_variant.system_hooks.reprovision != NULL &&
            g_live.system_action != SYS_REPROVISION &&
            g_live.sys_pending == SYS_IDLE &&
            s_view.snap.call.state == XIAOTAI_UI_CALL_IDLE) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_REPROVISION);
        }
        if (g_live_variant.system_hooks.factory_reset != NULL) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET);
        }
    }

    if (s_view.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE) {
#if XIAOTAI_FEATURE_AI_TALK && CORE_ANY_CALL
        mask |= live_sess_ai_dial_actions_locked();
#endif
        if (live_sess_ai_can_interrupt_locked()) mask |= UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT;
        mask |= (UINT64_C(1) << XIAOTAI_UI_AI_SUBMIT);
        mask |= (UINT64_C(1) << XIAOTAI_UI_AI_STOP);
    } else if (s_view.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING ||
               s_view.snap.ai.state == XIAOTAI_UI_SESSION_ENDING) {
        mask |= (UINT64_C(1) << XIAOTAI_UI_AI_STOP);
    }

    if (g_live.room.phase != ROOM_LEAVING && s_view.snap.room.state == XIAOTAI_UI_SESSION_ACTIVE) {
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_TALK);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_LISTEN);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_LEAVE);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_DISCONNECT);
    } else if (g_live.room.phase != ROOM_LEAVING && s_view.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING) {
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_LEAVE);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_DISCONNECT);
    }

    if ((s_view.snap.view.state == XIAOTAI_UI_SESSION_ACTIVE ||
         s_view.snap.view.state == XIAOTAI_UI_SESSION_CONNECTING) &&
        g_live.view.close == VIEW_OPEN) {
        mask |= (UINT64_C(1) << XIAOTAI_UI_VIEW_CLOSE);
        mask |= (UINT64_C(1) << XIAOTAI_UI_VIEW_TALKBACK_STOP);
    }

    switch (s_view.snap.call.state) {
    case XIAOTAI_UI_CALL_RINGING:
        if (!sys_busy) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_ANSWER);
        }
        mask |= (UINT64_C(1) << XIAOTAI_UI_REJECT);
        break;
    case XIAOTAI_UI_CALL_TALKING:
        mask |= (UINT64_C(1) << XIAOTAI_UI_CALL_MIC_TOGGLE);
        if (g_live.call.video_mode != XIAOTAI_VIDEO_OFF && live_media_ops()->set_inputs) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE);
        }
        if (s_view.snap.call.video != 0U || g_live.call.down != 0U) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_CALL_VIDEO_ROTATE);
        }
        mask |= (UINT64_C(1) << XIAOTAI_UI_HANGUP);
        break;
    case XIAOTAI_UI_CALL_DIALING:
    case XIAOTAI_UI_CALL_ANSWERING:
    case XIAOTAI_UI_CALL_CONNECTING:
        mask |= (UINT64_C(1) << XIAOTAI_UI_HANGUP);
        break;
    default:
        break;
    }

    if (g_live_variant.account == ACCOUNT_REVOKED)
        mask &= (UINT64_C(1) << XIAOTAI_UI_SET_OUTPUT) | (UINT64_C(1) << XIAOTAI_UI_SETTING_SET) |
                (UINT64_C(1) << XIAOTAI_UI_REPROVISION) | (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET);

    switch (s_view.snap.binding.state) {
    case XIAOTAI_UI_UNBOUND:
        /* Generation zero is initial setup, not a cancelled attempt. */
        if (s_view.snap.binding.generation != 0U && !sys_busy &&
            s_view.snap.provisioning == XIAOTAI_UI_SETUP_OFF)
            mask |= (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY);
        break;
    case XIAOTAI_UI_BIND_WAITING:
        mask |= (UINT64_C(1) << XIAOTAI_UI_BIND_CANCEL);
        if (s_view.snap.binding.code[0] != '\0') {
            mask |= (UINT64_C(1) << XIAOTAI_UI_BIND_REPLAY_CODE);
        }
        break;
    case XIAOTAI_UI_BIND_PENDING_CONFIRM:
        mask |= (UINT64_C(1) << XIAOTAI_UI_BIND_CONFIRM);
        mask |= (UINT64_C(1) << XIAOTAI_UI_BIND_CANCEL);
        break;
    case XIAOTAI_UI_BIND_SAVE_FAILED:
    case XIAOTAI_UI_BIND_FAILED:
        mask |= (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY);
        break;
    case XIAOTAI_UI_BOUND:
        if (s_view.snap.binding.delivery == XIAOTAI_UI_DELIVERY_UNKNOWN) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY);
        }
        break;
    default:
        break;
    }

    mask = local_actions_locked(mask, sys_busy, busy || view_open);
    live_view_set_actions_locked(mask);
}

static void advance_revision_locked(void)
{
    ++s_view.snap.revision;
    if (s_view.snap.revision == 0U) s_view.snap.revision = 1U;
}

void live_publish_locked(void)
{
    live_recompute_actions_locked();
    advance_revision_locked();
}

/* A failed try-lock cannot wait for the owner or depend on queue capacity.
 * Fold all such attempts into the next read or start transition in O(1). */
#if XIAOTAI_FEATURE_AI_TALK
void live_view_ai_start_contended(void)
{
    atomic_fetch_add(&s_contended_starts, 1U);
}
#endif

static void flush_contended_starts_locked(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    const unsigned count = atomic_exchange(&s_contended_starts, 0U);
    if (!count) return;
    const uint64_t last = (uint64_t)s_view.snap.ai_start_error_seq + count;
    s_view.snap.ai_start_error_seq = (uint8_t)(1U + (last - 1U) % UINT8_MAX);
    /* Each repeated failure clears its predecessor before publishing. */
    s_view.snap.revision += 2ULL * (count - 1U);
    if (s_view.snap.ai_start_error) advance_revision_locked();
    s_view.snap.ai_start_error = XIAOTAI_UI_AI_START_ERROR_RESOURCE;
    advance_revision_locked();
#endif
}

/* The last failure outlives the session. Zero is reserved for the initial sequence. */
void live_view_ai_start_error_locked(xiaotai_ui_ai_start_error_t reason)
{
    flush_contended_starts_locked();
    if (reason == XIAOTAI_UI_AI_START_ERROR_NONE && !s_view.snap.ai_start_error) return;
    s_view.snap.ai_start_error = (uint8_t)reason;
    if (reason != XIAOTAI_UI_AI_START_ERROR_NONE && !++s_view.snap.ai_start_error_seq)
        s_view.snap.ai_start_error_seq = 1;
    advance_revision_locked();
}

void live_view_init_locked(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    atomic_store(&s_contended_starts, 0U);
#endif
    s_view.reg_boot_us = xiaotai_time_us();
    s_view.snap.version = XIAOTAI_UI_CONTRACT_VERSION;
    s_view.snap.size = sizeof(s_view.snap);
    unsigned vol = 60U;
    bool muted = false;
    if (live_media_ops()->get_output && live_media_ops()->get_output(&vol, &muted) == XIAOTAI_MEDIA_OK) {
        s_view.snap.volume_percent = (uint8_t)(vol > 100U ? 100U : vol);
        s_view.snap.muted = muted ? 1U : 0U;
    } else {
        s_view.snap.volume_percent = 60U;
        s_view.snap.muted = 0U;
    }
    if (s_view.snap.settings_revision == 0U) {
        s_view.settings_view = (xiaotai_ui_settings_view_t){
            .supported_mask =
                (1U << XIAOTAI_UI_SETTING_VOLUME) | (1U << XIAOTAI_UI_SETTING_SPEAKER_ENABLED) |
                (1U << XIAOTAI_UI_SETTING_MIC_ENABLED) | (1U << XIAOTAI_UI_SETTING_MIC_SENSITIVITY) |
                (1U << XIAOTAI_UI_SETTING_VOICE_GUIDE) | (1U << XIAOTAI_UI_SETTING_VOICE_WAKE) |
                (1U << XIAOTAI_UI_SETTING_BRIGHTNESS) | (1U << XIAOTAI_UI_SETTING_AUTO_SLEEP_S) |
                (1U << XIAOTAI_UI_SETTING_ACK_TONE) | (1U << XIAOTAI_UI_SETTING_AI_VISION) |
                LOCAL_SETTINGS_MASK |
                (1U << XIAOTAI_UI_SETTING_HOME_EMOTION),
            .auto_sleep_s = 300U,
            .volume_percent = s_view.snap.volume_percent,
            .speaker_enabled = s_view.snap.muted ? 0U : 1U,
            .mic_enabled = 1U,
            .mic_sensitivity = 3U,
            .voice_guide = 1U,
            .voice_wake = XIAOTAI_PRODUCT_VOICE_CONTROL ? 1U : 0U,
            .brightness_percent = 80U,
            .ack_tone = (uint8_t)XIAOTAI_UI_ACK_TONE_FEMALE,
            .ai_vision = 0U,
            .home_emotion = 0U,
        };
        s_view.snap.settings_revision = 1U;
    }
    if (s_view.snap.network_revision == 0U) {
        s_view.network_view.signal_bars = XIAOTAI_UI_SIGNAL_DISCONNECTED;
        s_view.snap.wifi_signal_bars = XIAOTAI_UI_SIGNAL_DISCONNECTED;
        s_view.snap.network_revision = 1U;
    }
    if (s_view.snap.diag_revision == 0U) {
        xiaotai_firmware_t fw = {0};
        xiaotai_firmware(&fw);
        live_copy_utf8(s_view.diag_view.firmware_version, sizeof s_view.diag_view.firmware_version,
                       fw.version && *fw.version ? fw.version : "unknown");
        live_copy_utf8(s_view.diag_view.device_id, sizeof s_view.diag_view.device_id, g_live.device_id);
        s_view.diag_view.has_external_mem = xiaotai_mem_has_external() ? 1U : 0U;
        s_view.snap.diag_revision = 1U;
    }
    if (s_view.snap.recent_calls_revision == 0U) {
        s_view.snap.recent_calls_revision = 1U;
    }
}

void live_view_output_locked(xiaotai_media_status_t status, unsigned volume, bool muted)
{
    if (status == XIAOTAI_MEDIA_OK) {
        s_view.snap.volume_percent = s_view.settings_view.volume_percent = (uint8_t)volume;
        s_view.snap.muted = muted ? 1U : 0U;
        s_view.settings_view.speaker_enabled = muted ? 0U : 1U;
    }
    if (++s_view.snap.settings_revision == 0U) s_view.snap.settings_revision = 1U;
}

void live_view_build_locked(xiaotai_ui_snapshot_t *copy)
{
    flush_contended_starts_locked();
    *copy = s_view.snap;
    const int64_t now_us = xiaotai_time_us();
    if (copy->call.state == XIAOTAI_UI_CALL_TALKING && g_live.call.talk_start_us > 0 && now_us >= g_live.call.talk_start_us) {
        copy->call.talking_s = (uint32_t)((now_us - g_live.call.talk_start_us) / 1000000);
    }
    if (copy->ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.ai.start_us > 0 && now_us >= g_live.ai.start_us) {
        copy->ai.elapsed_s = (uint32_t)((now_us - g_live.ai.start_us) / 1000000);
    }
    if (copy->room.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.room.start_us > 0 && now_us >= g_live.room.start_us) {
        copy->room.elapsed_s = (uint32_t)((now_us - g_live.room.start_us) / 1000000);
    }
    if (copy->view.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.view.start_us > 0 && now_us >= g_live.view.start_us) {
        copy->view.elapsed_s = (uint32_t)((now_us - g_live.view.start_us) / 1000000);
    }
    if (copy->binding.state == XIAOTAI_UI_BIND_WAITING && s_view.bind_expiry_known) {
        copy->bind_expiry_known = 1U;
        copy->bind_total_s = s_view.bind_total_s;
        if (s_view.bind_deadline_us > now_us) {
            const int64_t rem_us = s_view.bind_deadline_us - now_us;
            copy->bind_remaining_s = (uint32_t)((rem_us + 999999LL) / 1000000LL);
        } else {
            copy->bind_remaining_s = 0U;
        }
    } else {
        copy->bind_expiry_known = 0U;
        copy->bind_remaining_s = 0U;
    }
    /* Cache the last visible seconds. A read after several ticks publishes
     * just one revision, without changing the available actions. */
    if (copy->call.talking_s != s_view.snap.call.talking_s || copy->ai.elapsed_s != s_view.snap.ai.elapsed_s ||
        copy->room.elapsed_s != s_view.snap.room.elapsed_s || copy->view.elapsed_s != s_view.snap.view.elapsed_s ||
        copy->bind_remaining_s != s_view.snap.bind_remaining_s) {
        s_view.snap.call.talking_s = copy->call.talking_s;
        s_view.snap.ai.elapsed_s = copy->ai.elapsed_s;
        s_view.snap.room.elapsed_s = copy->room.elapsed_s;
        s_view.snap.view.elapsed_s = copy->view.elapsed_s;
        s_view.snap.bind_remaining_s = copy->bind_remaining_s;
        advance_revision_locked();
        copy->revision = s_view.snap.revision;
    }
    copy->time_synced = (s_view.wall_clock_synced || s_view.network_view.time_synced) ? 1U : 0U;
}

xiaotai_err_t xiaotai_live_set_binding(const xiaotai_ui_binding_t *binding)
{
    if (!binding) return XIAOTAI_ERR_INVALID_ARG;
    if (binding->state > XIAOTAI_UI_BIND_FAILED || binding->delivery > XIAOTAI_UI_DELIVERY_CONFIRMED)
        return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    const xiaotai_ui_binding_t *old = &s_view.snap.binding;
    const bool waiting = binding->state == XIAOTAI_UI_BIND_WAITING;
    if (waiting && old->state == binding->state && old->generation == binding->generation &&
        old->delivery == binding->delivery && !strncmp(old->code, binding->code, sizeof old->code)) {
        live_lock_release();
        return XIAOTAI_OK;
    }
    const uint32_t contact_epoch = live_contact_binding_locked(binding);
    const bool revoke = binding->state == XIAOTAI_UI_UNBOUND &&
                        s_view.snap.bind_reason == XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND &&
                        g_live_variant.account != ACCOUNT_REVOKED;
    /* Fence before dropping the lock for live_sess_revoke_owner(), including
     * a repeated UNBOUND snapshot carrying the first revocation reason. */
    if (revoke || old->state != binding->state ||
        (binding->state == XIAOTAI_UI_BOUND && old->generation != binding->generation))
        g_live_variant.account_epoch = live_alloc_gen_locked();
    if (revoke) {
        live_sess_hold_final_audio_locked(g_live.pump_gen ? g_live.pump_gen : g_live.media_gen);
        g_live_variant.account = ACCOUNT_REVOKED;
        live_view_forget_account_locked();
    }
    if (binding->state == XIAOTAI_UI_BOUND) g_live_variant.account = ACCOUNT_OPEN;
    if (binding->state != XIAOTAI_UI_UNBOUND && s_view.snap.bind_reason == XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND)
        s_view.snap.bind_reason = XIAOTAI_UI_BIND_REASON_NONE;
    s_view.snap.binding = *binding;
    if (binding->state != XIAOTAI_UI_BIND_WAITING) {
        xiaotai_live_wipe(s_view.snap.binding.code, sizeof(s_view.snap.binding.code));
    } else {
        s_view.snap.binding.code[sizeof(s_view.snap.binding.code) - 1U] = '\0';
    }
    /* A new attempt cannot inherit the previous code's deadline, even
     * between the state and expiry callbacks. */
    s_view.bind_expiry_known = false;
    s_view.bind_deadline_us = 0;
    s_view.bind_total_s = 0;
    s_view.snap.bind_expiry_known = 0;
    s_view.snap.bind_total_s = 0;
    s_view.snap.bind_remaining_s = 0;
    if (binding->state == XIAOTAI_UI_BOUND || binding->state == XIAOTAI_UI_UNBOUND) {
        const uint8_t bound_flag = (binding->state == XIAOTAI_UI_BOUND) ? 1U : 0U;
        if (s_view.diag_view.bound != bound_flag) {
            s_view.diag_view.bound = bound_flag;
            if (++s_view.snap.diag_revision == 0U) s_view.snap.diag_revision = 1U;
        }
    }
    live_publish_locked();
    live_lock_release();
    if (binding->state == XIAOTAI_UI_BIND_WAITING && xiaotai_on_owner()) live_guide_cancel_owner();
    if (contact_epoch) live_contact_derive_salt(contact_epoch);
    if (revoke) live_sess_revoke_owner();
    live_sess_schedule_passive_view_reconcile();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_binding_expiry(const xiaotai_cloud_service_expiry *expiry, uint8_t bind_reason)
{
    if (bind_reason > XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    const bool known = expiry && expiry->known;
    const int64_t deadline = known ? xiaotai_time_us() + (int64_t)expiry->remaining_ms * 1000 : 0;
    if (known == s_view.bind_expiry_known && (!known || deadline >= s_view.bind_deadline_us)) {
        if (s_view.snap.bind_reason != bind_reason) {
            s_view.snap.bind_reason = bind_reason;
            live_publish_locked();
        }
        live_lock_release();
        return XIAOTAI_OK;
    }
    s_view.snap.bind_reason = bind_reason;
    if (known) {
        s_view.bind_expiry_known = true;
        s_view.bind_deadline_us = deadline;
        const uint32_t rem_s = (uint32_t)((expiry->remaining_ms + 999ULL) / 1000U);
        s_view.bind_total_s = (uint16_t)(rem_s > UINT16_MAX ? UINT16_MAX : rem_s);
        s_view.snap.bind_expiry_known = 1U;
        s_view.snap.bind_remaining_s = rem_s;
        s_view.snap.bind_total_s = s_view.bind_total_s;
    } else {
        s_view.bind_expiry_known = false;
        s_view.bind_deadline_us = 0;
        s_view.bind_total_s = 0U;
        s_view.snap.bind_expiry_known = 0U;
        s_view.snap.bind_remaining_s = 0U;
        s_view.snap.bind_total_s = 0U;
    }
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_settings(const xiaotai_ui_settings_view_t *settings)
{
    if (!settings) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    s_view.settings_view = *settings;
    memset(s_view.settings_view.reserved, 0, sizeof s_view.settings_view.reserved);
    s_view.snap.volume_percent = settings->volume_percent > 100U ? 100U : settings->volume_percent;
    s_view.snap.muted = settings->speaker_enabled ? 0U : 1U;
    s_view.snap.mic_muted = settings->mic_enabled ? 0U : 1U;
    s_view.snap.ai_vision_active = settings->ai_vision ? 1U : 0U;
    s_view.snap.home_emotion_index = settings->home_emotion <= 22U ? settings->home_emotion : 0U;
    if (++s_view.snap.settings_revision == 0U) s_view.snap.settings_revision = 1U;
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_network_info(const xiaotai_ui_network_view_t *net)
{
    if (!net) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    if (!memcmp(&s_view.network_view, net, sizeof *net)) {
        live_lock_release();
        return XIAOTAI_OK;
    }
    s_view.network_view = *net;
    s_view.network_view.ssid[sizeof s_view.network_view.ssid - 1U] = '\0';
    s_view.network_view.ipv4[sizeof s_view.network_view.ipv4 - 1U] = '\0';
    s_view.network_view.mac[sizeof s_view.network_view.mac - 1U] = '\0';
    s_view.network_view.service_host[sizeof s_view.network_view.service_host - 1U] = '\0';
    s_view.snap.wifi_signal_bars = net->connected ? net->signal_bars : XIAOTAI_UI_SIGNAL_DISCONNECTED;
    s_view.snap.time_synced = (net->time_synced || s_view.wall_clock_synced) ? 1U : 0U;
    if (++s_view.snap.network_revision == 0U) s_view.snap.network_revision = 1U;
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_wall_clock(bool synced, int64_t unix_ms)
{
    live_lock_acquire();
    const bool valid = synced && unix_ms > 0;
    const bool prev_synced = s_view.wall_clock_synced;
    s_view.wall_clock_synced = valid;
    s_view.wall_clock_anchor_unix_s = valid ? (unix_ms / 1000LL) : 0LL;
    s_view.wall_clock_anchor_mono_us = valid ? xiaotai_time_us() : 0LL;
    s_view.network_view.time_synced = synced ? 1U : 0U;
    s_view.snap.time_synced = synced ? 1U : 0U;
    if (prev_synced != valid || s_view.snap.network_revision == 0U) {
        if (++s_view.snap.network_revision == 0U) s_view.snap.network_revision = 1U;
    }
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_diag_info(const xiaotai_ui_diag_view_t *diag)
{
    if (!diag) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    s_view.diag_view = *diag;
    s_view.diag_view.firmware_version[sizeof s_view.diag_view.firmware_version - 1U] = '\0';
    s_view.diag_view.device_id[sizeof s_view.diag_view.device_id - 1U] = '\0';
    s_view.diag_view.ai_role[sizeof s_view.diag_view.ai_role - 1U] = '\0';
    if (++s_view.snap.diag_revision == 0U) s_view.snap.diag_revision = 1U;
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_ai_caption(const char *text, const char *emotion)
{
    live_lock_acquire();
    if (text) {
        live_copy_utf8(s_view.snap.ai_text, sizeof(s_view.snap.ai_text), text);
        ++s_view.snap.ai_caption_seq;
    }
    if (emotion) live_copy_utf8(s_view.snap.ai_emotion, sizeof(s_view.snap.ai_emotion), emotion);
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_ai_state(uint8_t phase, uint8_t speaker, uint8_t level,
                                        uint32_t duration_ms, bool bump_caption_seq)
{
    if (phase > XIAOTAI_UI_AI_SPEAKING || speaker > XIAOTAI_UI_SPEAKER_USER || level > 3U)
        return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    s_view.snap.ai_phase = phase;
    s_view.snap.ai_speaker = speaker;
    s_view.snap.ai_level = level;
    s_view.snap.ai_caption_duration_ms = duration_ms;
    if (bump_caption_seq) ++s_view.snap.ai_caption_seq;
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

#if XIAOTAI_FEATURE_ROOM
/* The RTC owner posts cumulative values inline, without a heap payload.
 * Validate all three numbers before taking the projection lock. */
void live_view_room_audio(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (event->size) return;
    const char *p = event->args.text, *end = p + sizeof event->args.text;
    uint64_t values[3] = {0};
    for (unsigned i = 0; i < 3; ++i) {
        const uint64_t limit = i ? UINT32_MAX : UINT64_MAX;
        if (p == end || *p < '0' || *p > '9') return;
        do {
            const unsigned digit = (unsigned)(*p++ - '0');
            if (values[i] > (limit - digit) / 10) return;
            values[i] = values[i] * 10 + digit;
        } while (p < end && *p >= '0' && *p <= '9');
        if (p == end || *p++ != (i == 2 ? '\0' : ' ')) return;
    }
    live_lock_acquire();
    if (g_live.registered && !g_live.ai.io_stopping && g_live.room.phase == ROOM_ACTIVE &&
        values[0] && values[0] == g_live.fg_rtc_gen) {
        s_view.snap.room_up = (uint32_t)values[1];
        s_view.snap.room_down = (uint32_t)values[2];
        advance_revision_locked();
    }
    live_lock_release();
}
#endif

xiaotai_err_t xiaotai_live_set_room_metrics(uint64_t room_generation, uint16_t members, const char *talker,
                                            uint32_t up, uint32_t down, uint32_t signal)
{
    live_lock_acquire();
    if (s_view.snap.room.state == XIAOTAI_UI_SESSION_IDLE || s_view.snap.room.generation != room_generation) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    s_view.snap.room_members = members;
    live_copy_utf8(s_view.snap.talker, sizeof(s_view.snap.talker), talker ? talker : "");
    s_view.snap.room_up = up;
    s_view.snap.room_down = down;
    s_view.snap.room_signal = signal;
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
xiaotai_err_t xiaotai_live_business_video_generation(uint64_t revision, bool view,
                                                       uint64_t business_generation, uint64_t *out)
{
    if (!business_generation) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = lock_revision(revision, out);
    if (err) return err;
    /* A view currently publishes the local camera only. Only a negotiated
     * receive direction of the primary call owns a remote picture. */
    bool active = !view && !g_live.ai.io_stopping && g_live.media_gen &&
                  g_live.call.rtc_gen == g_live.media_gen && g_live.call.down &&
                  s_view.snap.call.generation == business_generation &&
                  s_view.snap.call.state == XIAOTAI_UI_CALL_TALKING && s_view.snap.call.media_ready;
    if (active) *out = g_live.media_gen;
    live_lock_release();
    return active ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}
#endif

xiaotai_err_t xiaotai_ui_wechat_view(uint64_t revision, xiaotai_ui_wechat_view_t *out)
{
    xiaotai_err_t e = lock_revision(revision, out);
    if (e) return e;
    out->guide = g_live.guide;
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_video_view(uint64_t revision, xiaotai_ui_video_view_t *out)
{
    xiaotai_err_t e = lock_revision(revision, out);
    if (e) return e;
    *out = (xiaotai_ui_video_view_t){g_live.caps.up_mask, g_live.caps.down_mask, g_live.caps.duplex_mask, 0, 0};
    if (s_view.snap.call.state >= XIAOTAI_UI_CALL_DIALING) {
        out->up_video = s_view.snap.call_camera_off ? XIAOTAI_VIDEO_OFF : g_live.call.video_mode;
        out->down_video = g_live.call.down;
    } else if (s_view.snap.view.state == XIAOTAI_UI_SESSION_ACTIVE) {
        out->up_video = g_live.view.video_mode;
    }
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_room_member(uint64_t revision, uint16_t index, xiaotai_ui_room_member_t *out)
{
    xiaotai_err_t e = lock_revision(revision, out);
    if (e) return e;
    if (index >= g_live.room.member_count || index >= s_view.snap.room_members) e = XIAOTAI_ERR_NOT_FOUND;
    else *out = g_live.room.members[index];
    live_lock_release();
    return e;
}

/* ------------------------------------------- v3 on-demand read-only subviews */

xiaotai_err_t xiaotai_ui_settings_view(uint64_t revision, xiaotai_ui_settings_view_t *out)
{
    if (!out || revision == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || s_view.snap.settings_revision == 0U || s_view.snap.settings_revision != revision) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    xiaotai_ui_settings_view_t copy = s_view.settings_view;
    memset(copy.reserved, 0, sizeof copy.reserved);
    live_lock_release();
    *out = copy;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_network_view(uint64_t revision, xiaotai_ui_network_view_t *out)
{
    if (!out || revision == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || s_view.snap.network_revision == 0U || s_view.snap.network_revision != revision) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    xiaotai_ui_network_view_t copy = s_view.network_view;
    copy.cloud_connected = s_view.snap.online;
    copy.time_synced = (s_view.wall_clock_synced || copy.time_synced) ? 1U : 0U;
    live_lock_release();
    *out = copy;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_diag_view(uint64_t revision, xiaotai_ui_diag_view_t *out)
{
    if (!out || revision == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || s_view.snap.diag_revision == 0U || s_view.snap.diag_revision != revision) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    xiaotai_ui_diag_view_t copy = s_view.diag_view;
    const int64_t now_us = xiaotai_time_us();
    if (copy.uptime_s == 0U && s_view.reg_boot_us > 0 && now_us >= s_view.reg_boot_us) {
        copy.uptime_s = (uint32_t)((now_us - s_view.reg_boot_us) / 1000000LL);
    }
    if (!copy.device_id[0] && g_live.device_id[0]) {
        live_copy_utf8(copy.device_id, sizeof copy.device_id, g_live.device_id);
    }
    if (!copy.ai_role[0] && g_live.ai.role_id[0]) {
        live_copy_utf8(copy.ai_role, sizeof copy.ai_role, g_live.ai.role_id);
    }
    copy.bound = s_view.snap.binding.state == XIAOTAI_UI_BOUND ? 1U : copy.bound;
    copy.has_external_mem = xiaotai_mem_has_external() ? 1U : 0U;
    live_lock_release();
    *out = copy;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_wechat_contact(uint64_t revision, uint16_t index, xiaotai_ui_wechat_contact_t *out)
{
    if (!out || revision == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || s_view.snap.wechat_contacts_revision == 0U ||
        s_view.snap.wechat_contacts_revision != revision) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (index >= g_live.wechat_entry_count || index >= s_view.snap.wechat_count) {
        live_lock_release();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    xiaotai_ui_wechat_contact_t copy = {0};
    copy.reserved[XIAOTAI_UI_WECHAT_VIDEO_DIR_INDEX] =
        live_video_direction(live_dial_video_locked(XIAOTAI_UI_WECHAT_VIDEO_DIAL, index));
    copy.video_capable = XIAOTAI_FEATURE_VIDEO_CALL && g_live.wechats[index].video_capable;
    live_copy_utf8(copy.name, sizeof copy.name, g_live.wechats[index].display_name);
    live_lock_release();
    *out = copy;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_recent_call(uint64_t revision, uint16_t index, xiaotai_ui_recent_call_t *out)
{
    if (!out || revision == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || s_view.snap.recent_calls_revision == 0U ||
        s_view.snap.recent_calls_revision != revision) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (index >= s_view.snap.recent_calls_count || index >= LIVE_MAX_RECENT_CALLS) {
        live_lock_release();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    xiaotai_ui_recent_call_t copy = s_view.recent_calls[index].row;
    copy.reserved = 0U;
    live_lock_release();
    *out = copy;
    return XIAOTAI_OK;
}

static bool rebind_recent_locked(live_recent_call_t *recent)
{
    xiaotai_ui_recent_call_t *row = &recent->row;
    const uint16_t count = row->is_wechat ? g_live.wechat_entry_count : s_view.snap.device_count;
    for (uint16_t i = 0U; recent->id[0] && i < count; ++i) {
        const char *id = row->is_wechat ? g_live.wechats[i].id : g_live.devices[i].id;
        if (strcmp(recent->id, id)) continue;
        const char *name = row->is_wechat ? g_live.wechats[i].display_name : g_live.devices[i].name;
        if (!row->is_wechat && !name[0]) name = id;
        if (row->contact_index_valid && row->contact_index == i && !strcmp(row->peer, name)) return false;
        row->contact_index_valid = 1U;
        row->contact_index = i;
        live_copy_utf8(row->peer, sizeof row->peer, name);
        return true;
    }
    /* Keep the historical name and identity if the contact disappeared. */
    if (!row->contact_index_valid && !row->contact_index) return false;
    row->contact_index_valid = 0U;
    row->contact_index = 0U;
    return true;
}

void live_view_rebind_recent_locked(void)
{
    /* Hangup resolves the captured peer ID against the then-current book. */
    g_live.call.contact_index_valid = false;
    g_live.call.contact_index = 0U;
    bool changed = false;
    for (uint8_t i = 0U; i < s_view.snap.recent_calls_count; ++i)
        changed |= rebind_recent_locked(&s_view.recent_calls[i]);
    if (changed && !++s_view.snap.recent_calls_revision) ++s_view.snap.recent_calls_revision;
}

void live_view_forget_account_locked(void)
{
    live_view_clear_book_locked();
    live_view_clear_caption_locked();
    xiaotai_live_wipe(s_view.recent_calls, sizeof s_view.recent_calls);
    s_view.snap.recent_calls_count = 0;
    if (!++s_view.snap.recent_calls_revision) ++s_view.snap.recent_calls_revision;
    xiaotai_live_wipe(s_view.snap.call.peer, sizeof s_view.snap.call.peer);
    xiaotai_live_wipe(s_view.snap.room_code, sizeof s_view.snap.room_code);
    xiaotai_live_wipe(s_view.snap.talker, sizeof s_view.snap.talker);
    s_view.snap.room_error = 0;
}

void live_view_clear_book_locked(void)
{
    g_live.contact_identity.book = LIVE_BOOK_UNAVAILABLE;
    if (s_view.snap.room.state == XIAOTAI_UI_SESSION_IDLE) s_view.snap.room_code[0] = 0;
    s_view.snap.contacts_generation = 0;
    s_view.snap.wechat_contacts_revision = 0U;
    s_view.snap.wechat_count = s_view.snap.device_count = 0;
}

void live_view_refresh_book_locked(void)
{
    s_view.snap.contacts_generation = live_alloc_gen_locked();
    if (++s_view.snap.wechat_contacts_revision == 0U) s_view.snap.wechat_contacts_revision = 1U;
    live_view_rebind_recent_locked();
}

void live_view_cloud_locked(bool cloud_ok)
{
    s_view.snap.online = cloud_ok ? 1U : 0U;
    if (s_view.network_view.cloud_connected != s_view.snap.online) {
        s_view.network_view.cloud_connected = s_view.snap.online;
        if (++s_view.snap.network_revision == 0U) s_view.snap.network_revision = 1U;
    }
}

bool live_view_setup_locked(uint8_t state, const char *ap_name, const char *address, uint8_t fault)
{
    const char *name = state != XIAOTAI_UI_SETUP_OFF && ap_name ? ap_name : "";
    const char *url = state != XIAOTAI_UI_SETUP_OFF && address ? address : "";
    if (s_view.snap.provisioning == state && s_view.snap.net_fault == fault &&
        !strcmp(s_view.snap.setup_name, name) && !strcmp(s_view.snap.setup_address, url)) return false;

    s_view.snap.provisioning = state;
    s_view.snap.net_fault = fault;
    live_copy_utf8(s_view.snap.setup_name, sizeof s_view.snap.setup_name, name);
    live_copy_utf8(s_view.snap.setup_address, sizeof s_view.snap.setup_address, url);
    return true;
}

void live_view_record_locked(const xiaotai_ui_recent_call_t *entry, const char *id)
{
    if (g_live_variant.account == ACCOUNT_REVOKED) return;
    const uint8_t prev_count = s_view.snap.recent_calls_count;
    const size_t keep = prev_count < LIVE_MAX_RECENT_CALLS ? (size_t)prev_count : (size_t)(LIVE_MAX_RECENT_CALLS - 1U);
    if (keep > 0U) {
        memmove(&s_view.recent_calls[1], &s_view.recent_calls[0], keep * sizeof s_view.recent_calls[0]);
    }
    live_recent_call_t *recent = &s_view.recent_calls[0];
    *recent = (live_recent_call_t){.row = *entry};
    live_copy_utf8(recent->id, sizeof recent->id, id);
    if (recent->id[0]) rebind_recent_locked(recent);
    s_view.snap.recent_calls_count = (uint8_t)(keep + 1U);
    if (!++s_view.snap.recent_calls_revision) ++s_view.snap.recent_calls_revision;
}

void live_view_finish_caption_locked(void)
{
    s_view.ai_caption_open = false;
    s_view.ai_caption_cut = false;
}

void live_view_clear_caption_locked(void)
{
    if (s_view.snap.ai_text[0] || s_view.snap.ai_emotion[0]) ++s_view.snap.ai_caption_seq;
    memset(s_view.snap.ai_text, 0, sizeof s_view.snap.ai_text);
    memset(s_view.snap.ai_emotion, 0, sizeof s_view.snap.ai_emotion);
    s_view.snap.ai_caption_duration_ms = 0U;
    live_view_finish_caption_locked();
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

bool live_view_caption_locked(const xiaotai_cloud_ai_caption *msg)
{
    const uint8_t speaker = msg->from_ai ? XIAOTAI_UI_SPEAKER_ASSISTANT : XIAOTAI_UI_SPEAKER_USER;
    const char *tag = msg->from_ai ? caption_emotion(msg->emotion) : NULL;
    if (!msg->text[0] && !msg->truncated && !tag) {
        if (msg->final && speaker == s_view.snap.ai_speaker) live_view_finish_caption_locked();
        return false;
    }
    /* A new speaker may start before the previous segment's final marker. */
    if (speaker != s_view.snap.ai_speaker) {
        live_view_finish_caption_locked();
        s_view.snap.ai_speaker = speaker;
        s_view.snap.ai_caption_duration_ms = 0U;
    }
    /* An unfinished replacement shares the sentence's emotion, not its text. */
    if (!s_view.ai_caption_open) s_view.snap.ai_emotion[0] = '\0';
    if (!s_view.ai_caption_open || !msg->pieces) {
        s_view.snap.ai_text[0] = '\0';
        s_view.ai_caption_cut = false;
    }
    s_view.ai_caption_open = !msg->final;
    const bool changed = tag && strcmp(tag, s_view.snap.ai_emotion);
    if (changed) live_copy_utf8(s_view.snap.ai_emotion, sizeof s_view.snap.ai_emotion, tag);

    /* After the first missing character no later fragment is a safe prefix. */
    const bool ignored = s_view.ai_caption_cut && !changed;
    if (msg->truncated) s_view.ai_caption_cut = true;
    if (!s_view.ai_caption_cut && msg->text[0]) {
        const size_t used = strlen(s_view.snap.ai_text);
        const size_t room = sizeof s_view.snap.ai_text - used;
        live_copy_utf8(s_view.snap.ai_text + used, room, msg->text);
        s_view.ai_caption_cut = strlen(msg->text) >= room;
    }
    if (msg->final) live_view_finish_caption_locked();
    if (!ignored) ++s_view.snap.ai_caption_seq;
    return !ignored;
}

void live_view_setting_locked(xiaotai_ui_setting_key_t key, uint16_t val)
{
    switch (key) {
    case XIAOTAI_UI_SETTING_MIC_ENABLED:
        s_view.settings_view.mic_enabled = (uint8_t)val;
        s_view.snap.mic_muted = val ? 0U : 1U;
        break;
    case XIAOTAI_UI_SETTING_MIC_SENSITIVITY:
        s_view.settings_view.mic_sensitivity = (uint8_t)val;
        break;
    case XIAOTAI_UI_SETTING_VOICE_GUIDE:
        s_view.settings_view.voice_guide = (uint8_t)val;
        break;
    case XIAOTAI_UI_SETTING_VOICE_WAKE:
        s_view.settings_view.voice_wake = (uint8_t)val;
        break;
    case XIAOTAI_UI_SETTING_BRIGHTNESS:
        s_view.settings_view.brightness_percent = (uint8_t)val;
        break;
    case XIAOTAI_UI_SETTING_AUTO_SLEEP_S:
        s_view.settings_view.auto_sleep_s = val;
        break;
    case XIAOTAI_UI_SETTING_ACK_TONE:
        s_view.settings_view.ack_tone = (uint8_t)val;
        break;
    case XIAOTAI_UI_SETTING_AI_VISION:
        s_view.settings_view.ai_vision = (uint8_t)val;
        s_view.snap.ai_vision_active = (uint8_t)val;
        break;
    case XIAOTAI_UI_SETTING_WAKE_SENSITIVITY:
        set_wake_sensitivity_locked(val);
        break;
    case XIAOTAI_UI_SETTING_HOME_EMOTION:
        s_view.settings_view.home_emotion = (uint8_t)val;
        s_view.snap.home_emotion_index = (uint8_t)val;
        break;
    default:
        break;
    }
    if (++s_view.snap.settings_revision == 0U) s_view.snap.settings_revision = 1U;
}

void live_view_dial_locked(uint64_t generation, bool video, bool wechat)
{
    if (!live_call_step(&s_view.snap.call.state, CALL_DIAL)) return;
    s_view.snap.call_is_wechat = wechat;
    s_view.snap.call = (xiaotai_ui_call_t){
        .generation = generation, .state = s_view.snap.call.state, .video = video, .previous_released = 1U,
    };
    s_view.snap.call_mic_muted = 0U;
    s_view.snap.call_camera_off = 0U;
    s_view.snap.call_video_rotation = 0U;
}

void live_view_ring_locked(uint64_t generation, uint8_t video, bool wechat)
{
    if (!live_call_step(&s_view.snap.call.state, CALL_RING)) return;
    s_view.snap.call_is_wechat = wechat;
    s_view.snap.call = (xiaotai_ui_call_t){
        .generation = generation, .state = s_view.snap.call.state, .incoming = 1U, .ringing = 1U,
        .video = video, .end_reason = XIAOTAI_UI_REASON_NONE, .second_reason = XIAOTAI_UI_REASON_NONE,
    };
    s_view.snap.no_memory = 0U;
    s_view.snap.call_mic_muted = 0U;
    s_view.snap.call_camera_off = 0U;
    s_view.snap.call_video_rotation = 0U;
    s_view.snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
}

void live_view_agree_video_locked(uint8_t dir)
{
    s_view.snap.call.video_dir = dir;
    s_view.snap.call_video_dir = dir;
}

void live_view_dial_failed_locked(uint64_t generation)
{
    s_view.snap.call = (xiaotai_ui_call_t){
        .generation = generation, .state = XIAOTAI_UI_CALL_IDLE, .end_reason = XIAOTAI_UI_CLOUD_FAILED,
    };
    s_view.snap.call_is_wechat = 0U;
    s_view.snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
    s_view.snap.no_memory = 0U;
}

void live_view_clear_room_metrics_locked(void)
{
    s_view.snap.room_members = 0U;
    s_view.snap.room_up = 0U;
    s_view.snap.room_down = 0U;
    s_view.snap.room_signal = 0U;
    s_view.snap.ptt = 0U;
    s_view.snap.room_has_password = 0U;
    s_view.snap.room_created_locally = 0U;
}

void live_view_set_call_locked(const xiaotai_ui_call_t *call)
{
    s_view.snap.call = *call;
}

void live_view_set_room_code_locked(const char *text)
{
    live_copy_utf8(s_view.snap.room_code, sizeof s_view.snap.room_code, text);
}

void live_view_set_peer_locked(const char *text)
{
    live_copy_utf8(s_view.snap.call.peer, sizeof s_view.snap.call.peer, text);
}

void live_view_restore_room_code_locked(const char *code)
{
    memcpy(s_view.snap.room_code, code, sizeof s_view.snap.room_code);
}

void live_view_clear_room_code_locked(void)
{
    s_view.snap.room_code[0] = '\0';
}

void live_view_clear_talker_locked(void)
{
    s_view.snap.talker[0] = '\0';
}

void live_view_count_last_failures_locked(void)
{
    ++s_view.snap.last_failures;
}

void live_view_count_rounds_locked(void)
{
    ++s_view.snap.rounds;
}

void live_view_count_busy_rejects_locked(void)
{
    ++s_view.snap.call.busy_rejects;
}

void live_view_set_ai_elapsed_s_locked(uint32_t value) { s_view.snap.ai.elapsed_s = value; }
void live_view_set_ai_generation_locked(uint64_t value) { s_view.snap.ai.generation = value; }
void live_view_set_ai_state_locked(uint8_t value) { s_view.snap.ai.state = value; }
void live_view_set_ai_level_locked(uint8_t value) { s_view.snap.ai_level = value; }
void live_view_set_ai_phase_locked(uint8_t value) { s_view.snap.ai_phase = value; }
void live_view_set_ai_speaker_locked(uint8_t value) { s_view.snap.ai_speaker = value; }
void live_view_set_call_cloud_connected_locked(uint8_t value) { s_view.snap.call.cloud_connected = value; }
void live_view_set_call_end_reason_locked(uint8_t value) { s_view.snap.call.end_reason = value; }
void live_view_set_call_media_ready_locked(uint8_t value) { s_view.snap.call.media_ready = value; }
void live_view_set_call_previous_released_locked(uint8_t value) { s_view.snap.call.previous_released = value; }
void live_view_set_call_ringing_locked(uint8_t value) { s_view.snap.call.ringing = value; }
void live_view_set_call_second_reason_locked(uint8_t value) { s_view.snap.call.second_reason = value; }
bool live_view_call_step_locked(live_call_event_t event)
{
    return live_call_step(&s_view.snap.call.state, event);
}
void live_view_set_call_talking_s_locked(uint32_t value) { s_view.snap.call.talking_s = value; }
void live_view_set_call_video_locked(uint8_t value) { s_view.snap.call.video = value; }
void live_view_set_call_is_wechat_locked(uint8_t value) { s_view.snap.call_is_wechat = value; }
void live_view_set_call_video_rotation_locked(uint8_t value) { s_view.snap.call_video_rotation = value; }
void live_view_set_device_count_locked(uint16_t value) { s_view.snap.device_count = value; }
void live_view_set_no_memory_locked(uint8_t value) { s_view.snap.no_memory = value; }
void live_view_set_online_locked(uint8_t value) { s_view.snap.online = value; }
void live_view_set_ptt_locked(uint8_t value) { s_view.snap.ptt = value; }
void live_view_set_resident_locked(uint8_t value) { s_view.snap.resident = value; }
void live_view_set_room_elapsed_s_locked(uint32_t value) { s_view.snap.room.elapsed_s = value; }
void live_view_set_room_generation_locked(uint64_t value) { s_view.snap.room.generation = value; }

/* Joining still projects as connecting. Keep the active view until leave
 * completes, with actions disabled by the private leaving phase. */
bool live_view_room_step_locked(live_room_event_t event)
{
    static const uint8_t projection[ROOM_PHASE_COUNT] = {
        [ROOM_IDLE] = XIAOTAI_UI_SESSION_IDLE,
        [ROOM_CONNECTING] = XIAOTAI_UI_SESSION_CONNECTING,
        [ROOM_JOINING] = XIAOTAI_UI_SESSION_CONNECTING,
        [ROOM_ACTIVE] = XIAOTAI_UI_SESSION_ACTIVE,
        [ROOM_LEAVING] = XIAOTAI_UI_SESSION_ACTIVE,
    };
    if (!live_room_step(&g_live.room.phase, event)) return false;
    if (event == ROOM_EXIT || event == ROOM_START) {
        s_view.snap.room_up = 0;
        s_view.snap.room_down = 0;
    }
    s_view.snap.room.state = projection[g_live.room.phase];
    return true;
}

void live_view_set_room_created_locally_locked(uint8_t value) { s_view.snap.room_created_locally = value; }
void live_view_set_room_error_locked(uint8_t value) { s_view.snap.room_error = value; }
void live_view_set_room_has_password_locked(uint8_t value) { s_view.snap.room_has_password = value; }
void live_view_set_room_members_locked(uint16_t value) { s_view.snap.room_members = value; }
void live_view_set_view_elapsed_s_locked(uint32_t value) { s_view.snap.view.elapsed_s = value; }
void live_view_set_view_generation_locked(uint64_t value) { s_view.snap.view.generation = value; }
void live_view_set_view_state_locked(uint8_t value) { s_view.snap.view.state = value; }
void live_view_set_view_talkback_locked(uint8_t value) { s_view.snap.view_talkback = value; }
void live_view_set_view_video_locked(uint8_t value) { s_view.snap.view_video = value; }
void live_view_set_wechat_count_locked(uint16_t value) { s_view.snap.wechat_count = value; }

#include "view_model_local.inc"
