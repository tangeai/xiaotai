// SPDX-License-Identifier: MIT
/* Live business contract entry points (ui_contract.h + live_business.h):
 * registration, nonblocking consistent snapshots, contact/device book lookup,
 * local-only room password projection, strict request validation with local
 * vs external origin separation, and A0 callback-slot injection. */
#include "live_session_internal.h"
#include "../../call/src/cloud_link.h"
#include "live_ota.h"
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "local.h"
#endif

#include <string.h>

#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"

#define LIVE_BIZ_TAG "live_biz"

static live_state_t s_live;
static xiaotai_mutex_t s_live_lock;
static atomic_bool s_live_lock_ready;

live_state_t *live_state_ptr(void) { return &s_live; }

static const xiaotai_live_media_ops_t k_null_media_ops = {0};

void xiaotai_live_wipe(void *data, size_t size)
{
    volatile unsigned char *p = (volatile unsigned char *)data;
    if (!p) return;
    while (size--) *p++ = 0U;
}

void live_lock_ensure(void)
{
    if (!atomic_load(&s_live_lock_ready)) {
        if (xiaotai_mutex_init(&s_live_lock) == XIAOTAI_OK) {
            atomic_store(&s_live_lock_ready, true);
        }
    }
}

void live_lock_acquire(void)
{
    live_lock_ensure();
    (void)xiaotai_mutex_lock(&s_live_lock, XIAOTAI_WAIT_FOREVER);
}

bool live_lock_try_acquire(void)
{
    live_lock_ensure();
    return xiaotai_mutex_lock(&s_live_lock, 0U);
}

void live_lock_release(void) { xiaotai_mutex_unlock(&s_live_lock); }

const xiaotai_live_media_ops_t *live_media_ops(void)
{
    return g_live.has_custom_media ? &g_live.media_ops : &k_null_media_ops;
}

void live_copy_utf8(char *dst, size_t cap, const char *src)
{
    if (!dst || !cap) return;
    if (!src || !src[0]) {
        dst[0] = '\0';
        return;
    }
    size_t kept = 0U;
    while (src[kept]) {
        const unsigned char c = (unsigned char)src[kept];
        size_t step = 1U;
        if (c < 0x80U) step = 1U;
        else if ((c & 0xE0U) == 0xC0U) step = 2U;
        else if ((c & 0xF0U) == 0xE0U) step = 3U;
        else if ((c & 0xF8U) == 0xF0U) step = 4U;
        /* Verify continuation bytes do not cross NUL. */
        size_t ok = 1U;
        for (size_t j = 1U; j < step; ++j) {
            if (!src[kept + j]) {
                ok = 0U;
                break;
            }
        }
        if (!ok || kept + step >= cap) break;
        kept += step;
    }
    memcpy(dst, src, kept);
    dst[kept] = '\0';
}

uint64_t live_alloc_gen_locked(void)
{
    ++g_live.next_gen;
    if (g_live.next_gen == 0U) g_live.next_gen = 1U;
    return g_live.next_gen;
}

uint64_t live_alloc_rtc_gen_locked(uint64_t floor_gen)
{
    const uint64_t g = business_generation(floor_gen);
    g_live.next_rtc_gen = g;
    return g;
}

static bool fg_non_view_busy_locked(void)
{
    return g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
           g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
           g_live.pending_fg.lease.active ||
           g_live.pending_dial.active ||
           (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE && g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING);
}

static bool view_open_locked(void)
{
    return g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
           g_live.view_closing || g_live.view_waiting_drain;
}

void live_recompute_actions_locked(void)
{
    uint64_t mask = 0U;
    if (!g_live.registered || live_ota_held_locked()) {
        g_live.snap.actions = 0U;
        return;
    }
    mask |= (UINT64_C(1) << XIAOTAI_UI_SET_OUTPUT);

    const bool busy = fg_non_view_busy_locked();
    const bool view_open = view_open_locked();
    const bool sys_busy = g_live.system_resetting || g_live.reprovision_in_progress ||
                          g_live.sys_pending != LIVE_SYS_PENDING_NONE;
    mask |= UINT64_C(1) << XIAOTAI_UI_ROOM_SYNC;
    if (!sys_busy) {
        mask |= (UINT64_C(1) << XIAOTAI_UI_SETTING_SET);
        mask |= (UINT64_C(1) << XIAOTAI_UI_CONTACTS_REFRESH);
    }
    if (!busy && !sys_busy) {
        if (g_live.snap.contacts_generation && g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE) {
            mask |= UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL;
            mask |= UINT64_C(1) << XIAOTAI_UI_WECHAT_VIDEO_DIAL;
        }
        if (!g_live.snap.mic_muted) {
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
        if (g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE &&
            g_live.snap.contacts_generation != 0U && g_live.snap.device_count > 0U) {
            mask |= UINT64_C(1) << XIAOTAI_UI_DEVICE_VIDEO_SENDONLY;
            mask |= UINT64_C(1) << XIAOTAI_UI_DEVICE_VIDEO_SENDRECV;
            mask |= (UINT64_C(1) << XIAOTAI_UI_DIAL);
            mask |= (UINT64_C(1) << XIAOTAI_UI_VIDEO_DIAL);
        }
    }

    if (!g_live.system_resetting && g_live.sys_pending != LIVE_SYS_PENDING_FACTORY_RESET) {
        if (g_live.system_hooks.reprovision != NULL &&
            !g_live.reprovision_in_progress &&
            g_live.sys_pending == LIVE_SYS_PENDING_NONE &&
            g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_REPROVISION);
        }
        if (g_live.system_hooks.factory_reset != NULL) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET);
        }
    }

    if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE) {
        mask |= (UINT64_C(1) << XIAOTAI_UI_AI_SUBMIT);
        mask |= (UINT64_C(1) << XIAOTAI_UI_AI_STOP);
    } else if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING ||
               g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING) {
        mask |= (UINT64_C(1) << XIAOTAI_UI_AI_STOP);
    }

    if (!g_live.leaving && g_live.snap.room.state == XIAOTAI_UI_SESSION_ACTIVE) {
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_TALK);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_LISTEN);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_LEAVE);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_DISCONNECT);
    } else if (!g_live.leaving && g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING) {
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_LEAVE);
        mask |= (UINT64_C(1) << XIAOTAI_UI_ROOM_DISCONNECT);
    }

    if ((g_live.snap.view.state == XIAOTAI_UI_SESSION_ACTIVE ||
         g_live.snap.view.state == XIAOTAI_UI_SESSION_CONNECTING) &&
        !g_live.view_closing && !g_live.view_waiting_drain) {
        mask |= (UINT64_C(1) << XIAOTAI_UI_VIEW_CLOSE);
        mask |= (UINT64_C(1) << XIAOTAI_UI_VIEW_TALKBACK_STOP);
    }

    switch (g_live.snap.call.state) {
    case XIAOTAI_UI_CALL_RINGING:
        if (!sys_busy) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_ANSWER);
        }
        mask |= (UINT64_C(1) << XIAOTAI_UI_REJECT);
        break;
    case XIAOTAI_UI_CALL_TALKING:
        mask |= (UINT64_C(1) << XIAOTAI_UI_CALL_MIC_TOGGLE);
        if (g_live.snap.call.video != 0U) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE);
        }
        if (g_live.snap.call.video != 0U || g_live.call_down != 0U) {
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

    switch (g_live.snap.binding.state) {
    case XIAOTAI_UI_UNBOUND:
        /* Generation zero is initial setup, not a cancelled attempt. */
        if (g_live.snap.binding.generation != 0U && !sys_busy &&
            g_live.snap.provisioning == XIAOTAI_UI_SETUP_OFF)
            mask |= (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY);
        break;
    case XIAOTAI_UI_BIND_WAITING:
        mask |= (UINT64_C(1) << XIAOTAI_UI_BIND_CANCEL);
        if (g_live.snap.binding.code[0] != '\0') {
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
        if (g_live.snap.binding.delivery == XIAOTAI_UI_DELIVERY_UNKNOWN) {
            mask |= (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY);
        }
        break;
    default:
        break;
    }

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (!sys_busy && !g_live.local_stopping) mask |= live_local_actions_locked(busy || view_open);
    const uint64_t gen = g_live.snap.call.generation;
    const bool current = gen && g_live.inputs.call == gen && g_live.inputs.rtc == g_live.call_rtc_gen;
    if (gen && (g_live.queued_mic == gen || (current && g_live.inputs.muted != !!g_live.snap.call_mic_muted)))
        mask &= ~(UINT64_C(1) << XIAOTAI_UI_CALL_MIC_TOGGLE);
    if (gen && (g_live.queued_camera == gen || (current && g_live.inputs.off != !!g_live.snap.call_camera_off)))
        mask &= ~(UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE);
#endif
    g_live.snap.actions = mask;
}

static void advance_revision_locked(void)
{
    ++g_live.snap.revision;
    if (g_live.snap.revision == 0U) g_live.snap.revision = 1U;
}

void live_publish_locked(void)
{
    live_recompute_actions_locked();
    advance_revision_locked();
}

/* Publish only accepted output levels. A rejected change still refreshes
 * both views so a slider can return to its previous position. */
bool live_apply_output_owner(unsigned volume, bool muted)
{
    const xiaotai_live_media_ops_t *media = live_media_ops();
    const xiaotai_media_status_t status = media->set_output
        ? media->set_output(volume, muted) : XIAOTAI_MEDIA_UNSUPPORTED;
    live_lock_acquire();
    if (status == XIAOTAI_MEDIA_OK) {
        g_live.snap.volume_percent = g_live.settings_view.volume_percent = (uint8_t)volume;
        g_live.snap.muted = muted ? 1U : 0U;
        g_live.settings_view.speaker_enabled = muted ? 0U : 1U;
    }
    if (++g_live.snap.settings_revision == 0U) g_live.snap.settings_revision = 1U;
    live_publish_locked();
    live_lock_release();
    if (status != XIAOTAI_MEDIA_OK) XIAOTAI_LOGW(LIVE_BIZ_TAG, "output rejected: status=%d", (int)status);
    return status == XIAOTAI_MEDIA_OK;
}

void live_start_rejected_owner(const char *activity, xiaotai_err_t err)
{
    live_lock_acquire();
    ++g_live.snap.last_failures;
    live_publish_locked();
    live_lock_release();
    XIAOTAI_LOGW(LIVE_BIZ_TAG, "%s start rejected: err=%d", activity, (int)err);
}

static bool is_ascii_digits(const char *s, size_t n)
{
    if (s[n] != '\0') return false;
    for (size_t i = 0U; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

static bool bytes_are_zero(const void *data, size_t size)
{
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0U; i < size; ++i) {
        if (p[i] != 0U) return false;
    }
    return true;
}

static bool invite_is_zero(const xiaotai_ui_room_invite_t *inv)
{
    return bytes_are_zero(inv, sizeof(*inv));
}

static bool setting_value_valid(uint8_t key, uint16_t value)
{
    switch (key) {
    case XIAOTAI_UI_SETTING_VOLUME:
    case XIAOTAI_UI_SETTING_BRIGHTNESS:
        return value <= 100U;
    case XIAOTAI_UI_SETTING_SPEAKER_ENABLED:
    case XIAOTAI_UI_SETTING_MIC_ENABLED:
    case XIAOTAI_UI_SETTING_VOICE_GUIDE:
    case XIAOTAI_UI_SETTING_VOICE_WAKE:
    case XIAOTAI_UI_SETTING_AI_VISION:
        return value <= 1U;
    case XIAOTAI_UI_SETTING_MIC_SENSITIVITY:
        return value >= 1U && value <= 5U;
    case XIAOTAI_UI_SETTING_AUTO_SLEEP_S:
        return value == 0U || value == 60U || value == 300U || value == 600U || value == 1800U;
    case XIAOTAI_UI_SETTING_ACK_TONE:
        return value <= XIAOTAI_UI_ACK_TONE_MALE;
    case XIAOTAI_UI_SETTING_HOME_EMOTION:
        return value <= 22U;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    case XIAOTAI_UI_SETTING_WAKE_SENSITIVITY:
        return value >= 1U && value <= 100U;
#endif
    default:
        return false;
    }
}

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
static bool is_local_ui_action(uint8_t action)
{
    return action >= XIAOTAI_UI_AI_INTERRUPT && action <= XIAOTAI_UI_ALERT_DISARM;
}
#endif

static bool action_is_local_only(uint8_t action)
{
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (is_local_ui_action(action)) return action != XIAOTAI_UI_AI_INTERRUPT;
#endif
    return action == XIAOTAI_UI_BIND_CONFIRM ||
           action == XIAOTAI_UI_BIND_RETRY ||
           action == XIAOTAI_UI_BIND_CANCEL ||
           action == XIAOTAI_UI_BIND_REPLAY_CODE ||
           action == XIAOTAI_UI_REPROVISION ||
           action == XIAOTAI_UI_FACTORY_RESET;
}

static xiaotai_err_t validate_payload(const xiaotai_ui_request_t *req)
{
    for (size_t i = 0U; i < sizeof(req->reserved); ++i) {
        if (req->reserved[i] != 0U) return XIAOTAI_ERR_INVALID_ARG;
    }
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (is_local_ui_action(req->action)) {
        if ((req->muted && req->action != XIAOTAI_UI_SOUND_CONTROL) || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        return live_local_validate(req);
    }
#endif
    if (req->action < XIAOTAI_UI_AI_START || req->action > XIAOTAI_UI_OTA_RECHECK) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    switch (req->action) {
    case XIAOTAI_UI_OTA_CHECK:
    case XIAOTAI_UI_OTA_RECHECK:
    case XIAOTAI_UI_OTA_CONFIRM_INSTALL:
    case XIAOTAI_UI_OTA_CANCEL:
        if (req->value || req->muted || !invite_is_zero(&req->invite)) return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_AI_START:
    case XIAOTAI_UI_ROOM_SYNC:
    case XIAOTAI_UI_ROOM_JOIN:
    case XIAOTAI_UI_ROOM_JOIN_ASSIGNED:
    case XIAOTAI_UI_ROOM_CREATE_OPEN:
    case XIAOTAI_UI_VIEW_OPEN:
    case XIAOTAI_UI_CONTACTS_REFRESH:
    case XIAOTAI_UI_REPROVISION:
    case XIAOTAI_UI_FACTORY_RESET:
        if (req->generation != 0U || req->value != 0U || req->muted != 0U || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_ROOM_JOIN_INVITE:
        if (req->generation != 0U || req->value != 0U || req->muted != 0U)
            return XIAOTAI_ERR_INVALID_ARG;
        if (!is_ascii_digits(req->invite.code, XIAOTAI_UI_ROOM_CODE_DIGITS))
            return XIAOTAI_ERR_INVALID_ARG;
        if (!bytes_are_zero(req->invite.password, sizeof(req->invite.password)) &&
            !is_ascii_digits(req->invite.password, XIAOTAI_UI_ROOM_PASSWORD_DIGITS))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_ROOM_CREATE_PROTECTED:
        if (req->generation != 0U || req->value != 0U || req->muted != 0U)
            return XIAOTAI_ERR_INVALID_ARG;
        if (!bytes_are_zero(req->invite.code, sizeof(req->invite.code)))
            return XIAOTAI_ERR_INVALID_ARG;
        if (!bytes_are_zero(req->invite.password, sizeof(req->invite.password)) &&
            !is_ascii_digits(req->invite.password, XIAOTAI_UI_ROOM_PASSWORD_DIGITS))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_SET_OUTPUT:
        if (req->generation != 0U || req->value > 100U || req->muted > 1U || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_SETTING_SET:
        if (req->generation != 0U || !invite_is_zero(&req->invite) || !setting_value_valid(req->muted, req->value))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        if (req->generation == 0U || req->muted != 0U || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_DIAL:
    case XIAOTAI_UI_VIDEO_DIAL:
        if (req->generation == 0U || req->muted != 0U || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    case XIAOTAI_UI_AI_SUBMIT:
    case XIAOTAI_UI_AI_STOP:
    case XIAOTAI_UI_ANSWER:
    case XIAOTAI_UI_REJECT:
    case XIAOTAI_UI_HANGUP:
    case XIAOTAI_UI_CALL_MIC_TOGGLE:
    case XIAOTAI_UI_CALL_CAMERA_TOGGLE:
    case XIAOTAI_UI_CALL_VIDEO_ROTATE:
    case XIAOTAI_UI_ROOM_TALK:
    case XIAOTAI_UI_ROOM_LISTEN:
    case XIAOTAI_UI_ROOM_LEAVE:
    case XIAOTAI_UI_ROOM_DISCONNECT:
    case XIAOTAI_UI_VIEW_CLOSE:
    case XIAOTAI_UI_VIEW_TALKBACK_STOP:
    case XIAOTAI_UI_BIND_CONFIRM:
    case XIAOTAI_UI_BIND_RETRY:
    case XIAOTAI_UI_BIND_CANCEL:
    case XIAOTAI_UI_BIND_REPLAY_CODE:
        if (req->generation == 0U || req->value != 0U || req->muted != 0U || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        break;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t check_target_locked(const xiaotai_ui_request_t *req)
{
    if (!g_live.registered) return XIAOTAI_ERR_NOT_FOUND;
    const uint64_t bit = UINT64_C(1) << req->action;
    if ((g_live.snap.actions & bit) == 0U) return XIAOTAI_ERR_INVALID_STATE;
    switch (req->action) {
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        if (req->generation != g_live.snap.contacts_generation) return XIAOTAI_ERR_INVALID_STATE;
        if (g_live.snap.wechat_count == 0U) {
            if (req->value != 0U) return XIAOTAI_ERR_NOT_FOUND;
        } else if (req->value >= g_live.snap.wechat_count) {
            return XIAOTAI_ERR_NOT_FOUND;
        }
        break;
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_DIAL:
    case XIAOTAI_UI_VIDEO_DIAL:
        if (g_live.snap.contacts_generation == 0U || req->generation != g_live.snap.contacts_generation)
            return XIAOTAI_ERR_INVALID_STATE;
        if (req->value >= g_live.snap.device_count) return XIAOTAI_ERR_NOT_FOUND;
        break;
    case XIAOTAI_UI_AI_SUBMIT:
    case XIAOTAI_UI_AI_STOP:
        if (req->generation != g_live.snap.ai.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_ROOM_TALK:
    case XIAOTAI_UI_ROOM_LISTEN:
    case XIAOTAI_UI_ROOM_LEAVE:
    case XIAOTAI_UI_ROOM_DISCONNECT:
        if (req->generation != g_live.snap.room.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_VIEW_CLOSE:
    case XIAOTAI_UI_VIEW_TALKBACK_STOP:
        if (req->generation != g_live.snap.view.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_ANSWER:
    case XIAOTAI_UI_REJECT:
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        if (g_live.snap.call.state == XIAOTAI_UI_CALL_RINGING &&
            live_waiting_index_locked(req->generation) != LIVE_WAITING_CALLS) break;
#endif
        if (req->generation != g_live.snap.call.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_HANGUP:
    case XIAOTAI_UI_CALL_MIC_TOGGLE:
    case XIAOTAI_UI_CALL_CAMERA_TOGGLE:
    case XIAOTAI_UI_CALL_VIDEO_ROTATE:
        if (req->generation != g_live.snap.call.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_BIND_CONFIRM:
    case XIAOTAI_UI_BIND_RETRY:
    case XIAOTAI_UI_BIND_CANCEL:
    case XIAOTAI_UI_BIND_REPLAY_CODE:
        if (req->generation != g_live.snap.binding.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_SETTING_SET:
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        if (req->muted == 0U || req->muted > XIAOTAI_UI_SETTING_WAKE_SENSITIVITY) {
#else
        if (req->muted == 0U || req->muted > XIAOTAI_UI_SETTING_HOME_EMOTION) {
#endif
            return XIAOTAI_ERR_INVALID_ARG;
        }
        if ((g_live.settings_view.supported_mask & (UINT32_C(1) << req->muted)) == 0U) {
            return XIAOTAI_ERR_NOT_SUPPORTED;
        }
        break;
    default:
        break;
    }
    return XIAOTAI_OK;
}

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
/* Reserve one control on admission, including the interval before dispatch.
 * The independent hardware target takes over when the owner consumes it. */
static uint64_t *queued_input_locked(uint8_t action)
{
    if (action == XIAOTAI_UI_CALL_MIC_TOGGLE) return &g_live.queued_mic;
    if (action == XIAOTAI_UI_CALL_CAMERA_TOGGLE) return &g_live.queued_camera;
    return NULL;
}
#endif

static void owner_drain_queue(void *ctx)
{
    (void)ctx;
    for (;;) {
        live_queued_req_t item;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        xiaotai_ui_wifi_profile_t profile = {0};
#endif
        bool has = false;
        live_lock_acquire();
        if (g_live.q_count > 0U) {
            item = g_live.queue[g_live.q_head];
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            if (item.req.action == XIAOTAI_UI_WIFI_PROFILE) {
                profile = g_live.station_profile;
                xiaotai_live_wipe(&g_live.station_profile, sizeof g_live.station_profile);
                g_live.profile_pending = false;
            }
#endif
            xiaotai_live_wipe(&g_live.queue[g_live.q_head], sizeof(g_live.queue[g_live.q_head]));
            g_live.q_head = (g_live.q_head + 1U) % LIVE_QUEUE_CAP;
            --g_live.q_count;
            has = true;
        }
        const bool held = live_ota_held_locked();
        live_lock_release();
        if (!has) break;
        if (held) {
            live_diag_count_stale();
        } else
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        if (is_local_ui_action(item.req.action)) {
            live_lock_acquire();
            const bool current = (!item.external || !action_is_local_only(item.req.action)) &&
                                 check_target_locked(&item.req) == XIAOTAI_OK &&
                                 live_local_target_locked(&item.req, &profile) == XIAOTAI_OK;
            live_lock_release();
            if (current) live_local_dispatch_owner(&item.req, &profile);
        } else
#endif
        {
            live_session_dispatch_request(&item.req, item.external);
        }
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        if (item.req.action == XIAOTAI_UI_CALL_MIC_TOGGLE || item.req.action == XIAOTAI_UI_CALL_CAMERA_TOGGLE) {
            live_lock_acquire();
            uint64_t *slot = queued_input_locked(item.req.action);
            if (slot && *slot == item.req.generation) {
                *slot = 0;
                live_publish_locked();
            }
            live_lock_release();
        }
        xiaotai_live_wipe(&profile, sizeof profile);
#endif
        xiaotai_live_wipe(&item, sizeof item);
    }
}

static xiaotai_err_t post_impl(const xiaotai_ui_request_t *request, bool external,
                                const xiaotai_ui_wifi_profile_t *profile)
{
    if (!request) return XIAOTAI_ERR_INVALID_ARG;
    if (request->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (request->size != sizeof(*request)) return XIAOTAI_ERR_INVALID_SIZE;
    const bool ota = request->action >= XIAOTAI_UI_OTA_CHECK &&
                     request->action <= XIAOTAI_UI_OTA_RECHECK;
    if (ota && external) return XIAOTAI_ERR_NOT_ALLOWED;
    const xiaotai_err_t v = validate_payload(request);
    if (v != XIAOTAI_OK) return v;
    if (external && action_is_local_only(request->action))
        return XIAOTAI_ERR_NOT_ALLOWED;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (request->action == XIAOTAI_UI_WIFI_PROFILE) {
        if (!profile || !live_local_profile_valid(request, profile)) return XIAOTAI_ERR_INVALID_ARG;
        if (profile->security == XIAOTAI_UI_WIFI_WEP || profile->security >= XIAOTAI_UI_WIFI_ENTERPRISE)
            return XIAOTAI_ERR_NOT_SUPPORTED;
    } else if (profile) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
#else
    (void)profile;
#endif
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (ota) {
        const xiaotai_err_t result = live_ota_post_locked(request);
        live_lock_release();
        return result;
    }
    xiaotai_err_t err = check_target_locked(request);
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (err == XIAOTAI_OK && is_local_ui_action(request->action)) {
        /* A local action must not queue credentials after OTA takes the desk. */
        err = live_ota_held_locked() ? XIAOTAI_ERR_BUSY : live_local_target_locked(request, profile);
        if (err == XIAOTAI_OK && profile && g_live.profile_pending) err = XIAOTAI_ERR_BUSY;
    }
#endif
    if (err == XIAOTAI_OK) {
        if (g_live.q_count >= LIVE_QUEUE_CAP) {
            err = XIAOTAI_ERR_BUSY;
        } else {
            const size_t tail = (g_live.q_head + g_live.q_count) % LIVE_QUEUE_CAP;
            g_live.queue[tail].req = *request;
            g_live.queue[tail].external = external;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            if (profile) {
                g_live.station_profile = *profile;
                g_live.profile_pending = true;
            }
#endif
            ++g_live.q_count;
            const xiaotai_err_t run_err = xiaotai_run(owner_drain_queue, NULL);
            if (run_err != XIAOTAI_OK) {
                --g_live.q_count;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
                if (profile) {
                    xiaotai_live_wipe(&g_live.station_profile, sizeof g_live.station_profile);
                    g_live.profile_pending = false;
                }
#endif
                xiaotai_live_wipe(&g_live.queue[tail], sizeof(g_live.queue[tail]));
                err = run_err == XIAOTAI_ERR_NO_MEM ? XIAOTAI_ERR_BUSY : run_err;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            } else if (queued_input_locked(request->action)) {
                *queued_input_locked(request->action) = request->generation;
                live_publish_locked();
#endif
            } else if (request->action == XIAOTAI_UI_AI_STOP &&
                       g_live.ai_handoff_pending &&
                       g_live.ai_handoff.biz_gen == request->generation) {
                /* Atomically mark cancellation at enqueue time so an already-finishing
                 * ai_io_worker completion cannot beat the queued AI_STOP on owner. */
                g_live.ai_handoff_cancel_biz_gen = request->generation;
                g_live.ai_handoff.kind = LIVE_AI_HANDOFF_NONE;
                xiaotai_live_wipe(g_live.ai_handoff.room_password, sizeof g_live.ai_handoff.room_password);
            }
        }
    }
    live_lock_release();
    return err;
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request) { return post_impl(request, false, NULL); }
xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *request) { return post_impl(request, true, NULL); }

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
xiaotai_err_t xiaotai_ui_post_wifi_local(const xiaotai_ui_request_t *request,
                                          const xiaotai_ui_wifi_profile_t *profile)
{
    return profile ? post_impl(request, false, profile) : XIAOTAI_ERR_INVALID_ARG;
}
#endif

xiaotai_err_t xiaotai_live_register(const xiaotai_live_config_t *config)
{
    if (!config) return XIAOTAI_ERR_INVALID_ARG;
    if (config->version != XIAOTAI_LIVE_CONFIG_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (config->size != sizeof(*config)) return XIAOTAI_ERR_INVALID_SIZE;
    if (config->ring_timeout_ms == 0U || config->answer_timeout_ms == 0U) return XIAOTAI_ERR_INVALID_ARG;

    live_lock_acquire();
    if (g_live.registered) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    live_lock_release();

    const xiaotai_err_t sub_err =
        xiaotai_event_subscribe(XIAOTAI_EVENT_LEASE_CHANGED, live_session_on_lease_event, NULL);
    if (sub_err != XIAOTAI_OK && sub_err != XIAOTAI_ERR_INVALID_STATE) {
        return sub_err;
    }

    live_lock_acquire();
    if (g_live.registered) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    g_live.config = *config;
    g_live.registered = true;
    g_live.reg_boot_us = xiaotai_time_us();
    g_live.snap.version = XIAOTAI_UI_CONTRACT_VERSION;
    g_live.snap.size = sizeof(g_live.snap);
    unsigned vol = 60U;
    bool muted = false;
    if (live_media_ops()->get_output && live_media_ops()->get_output(&vol, &muted) == XIAOTAI_MEDIA_OK) {
        g_live.snap.volume_percent = (uint8_t)(vol > 100U ? 100U : vol);
        g_live.snap.muted = muted ? 1U : 0U;
    } else {
        g_live.snap.volume_percent = 60U;
        g_live.snap.muted = 0U;
    }
    if (g_live.snap.settings_revision == 0U) {
        g_live.settings_view = (xiaotai_ui_settings_view_t){
            .supported_mask =
                (1U << XIAOTAI_UI_SETTING_VOLUME) | (1U << XIAOTAI_UI_SETTING_SPEAKER_ENABLED) |
                (1U << XIAOTAI_UI_SETTING_MIC_ENABLED) | (1U << XIAOTAI_UI_SETTING_MIC_SENSITIVITY) |
                (1U << XIAOTAI_UI_SETTING_VOICE_GUIDE) | (1U << XIAOTAI_UI_SETTING_VOICE_WAKE) |
                (1U << XIAOTAI_UI_SETTING_BRIGHTNESS) | (1U << XIAOTAI_UI_SETTING_AUTO_SLEEP_S) |
                (1U << XIAOTAI_UI_SETTING_ACK_TONE) | (1U << XIAOTAI_UI_SETTING_AI_VISION) |
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
                (1U << XIAOTAI_UI_SETTING_WAKE_SENSITIVITY) |
#endif
                (1U << XIAOTAI_UI_SETTING_HOME_EMOTION),
            .auto_sleep_s = 300U,
            .volume_percent = g_live.snap.volume_percent,
            .speaker_enabled = g_live.snap.muted ? 0U : 1U,
            .mic_enabled = 1U,
            .mic_sensitivity = 3U,
            .voice_guide = 1U,
            .voice_wake = 1U,
            .brightness_percent = 80U,
            .ack_tone = (uint8_t)XIAOTAI_UI_ACK_TONE_FEMALE,
            .ai_vision = 0U,
            .home_emotion = 0U,
        };
        g_live.snap.settings_revision = 1U;
    }
    if (g_live.snap.network_revision == 0U) {
        g_live.network_view.signal_bars = XIAOTAI_UI_SIGNAL_DISCONNECTED;
        g_live.snap.wifi_signal_bars = XIAOTAI_UI_SIGNAL_DISCONNECTED;
        g_live.snap.network_revision = 1U;
    }
    if (g_live.snap.diag_revision == 0U) {
        xiaotai_firmware_t fw = {0};
        xiaotai_firmware(&fw);
        live_copy_utf8(g_live.diag_view.firmware_version, sizeof g_live.diag_view.firmware_version,
                       fw.version ? fw.version : "3.0.0-dev");
        live_copy_utf8(g_live.diag_view.device_id, sizeof g_live.diag_view.device_id, g_live.device_id);
        g_live.diag_view.has_external_mem = xiaotai_mem_has_external() ? 1U : 0U;
        g_live.snap.diag_revision = 1U;
    }
    if (g_live.snap.recent_calls_revision == 0U) {
        g_live.snap.recent_calls_revision = 1U;
    }
    live_publish_locked();
    live_lock_release();
    live_sess_schedule_passive_view_reconcile();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->version != XIAOTAI_UI_CONTRACT_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (out->size != sizeof(*out)) return XIAOTAI_ERR_INVALID_SIZE;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    xiaotai_ui_snapshot_t copy = g_live.snap;
    const int64_t now_us = xiaotai_time_us();
    if (copy.call.state == XIAOTAI_UI_CALL_TALKING && g_live.call_talk_start_us > 0 && now_us >= g_live.call_talk_start_us) {
        copy.call.talking_s = (uint32_t)((now_us - g_live.call_talk_start_us) / 1000000);
    }
    if (copy.ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.ai_start_us > 0 && now_us >= g_live.ai_start_us) {
        copy.ai.elapsed_s = (uint32_t)((now_us - g_live.ai_start_us) / 1000000);
    }
    if (copy.room.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.room_start_us > 0 && now_us >= g_live.room_start_us) {
        copy.room.elapsed_s = (uint32_t)((now_us - g_live.room_start_us) / 1000000);
    }
    if (copy.view.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.view_start_us > 0 && now_us >= g_live.view_start_us) {
        copy.view.elapsed_s = (uint32_t)((now_us - g_live.view_start_us) / 1000000);
    }
    /* Cache the last visible seconds. A read after several ticks publishes
     * just one revision, without changing the available actions. */
    if (copy.call.talking_s != g_live.snap.call.talking_s || copy.ai.elapsed_s != g_live.snap.ai.elapsed_s ||
        copy.room.elapsed_s != g_live.snap.room.elapsed_s || copy.view.elapsed_s != g_live.snap.view.elapsed_s) {
        g_live.snap.call.talking_s = copy.call.talking_s;
        g_live.snap.ai.elapsed_s = copy.ai.elapsed_s;
        g_live.snap.room.elapsed_s = copy.room.elapsed_s;
        g_live.snap.view.elapsed_s = copy.view.elapsed_s;
        advance_revision_locked();
        copy.revision = g_live.snap.revision;
    }
    if (copy.binding.state == XIAOTAI_UI_BIND_WAITING && g_live.bind_expiry_known) {
        copy.bind_expiry_known = 1U;
        copy.bind_total_s = g_live.bind_total_s;
        if (g_live.bind_deadline_us > now_us) {
            const int64_t rem_us = g_live.bind_deadline_us - now_us;
            copy.bind_remaining_s = (uint32_t)((rem_us + 999999LL) / 1000000LL);
        } else {
            copy.bind_remaining_s = 0U;
        }
    } else {
        copy.bind_expiry_known = 0U;
        copy.bind_remaining_s = 0U;
    }
    copy.time_synced = (g_live.wall_clock_synced || g_live.network_view.time_synced) ? 1U : 0U;
    live_lock_release();
    copy.version = XIAOTAI_UI_CONTRACT_VERSION;
    copy.size = sizeof(copy);
    *out = copy;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_contact(uint64_t generation, uint16_t index, xiaotai_ui_contact_t *out)
{
    if (!out || generation == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || g_live.snap.contacts_generation == 0U || generation != g_live.snap.contacts_generation) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (index >= g_live.snap.device_count) {
        live_lock_release();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    xiaotai_ui_contact_t copy = {0};
    copy.online_known = g_live.devices[index].online_known;
    copy.online = g_live.devices[index].online;
    memcpy(copy.name, g_live.devices[index].name, sizeof(copy.name));
    live_lock_release();
    *out = copy;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_find_device(uint64_t book_generation, const xiaotai_ui_device_id_t *id, uint16_t *out_index)
{
    if (!id || !out_index || book_generation == 0U) return XIAOTAI_ERR_INVALID_ARG;
    const size_t len = strnlen(id->text, sizeof(id->text));
    if (len == 0U || len == sizeof(id->text)) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || g_live.snap.contacts_generation == 0U ||
        book_generation != g_live.snap.contacts_generation) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    for (uint16_t i = 0U; i < g_live.snap.device_count; ++i) {
        if (strcmp(g_live.devices[i].id, id->text) == 0) {
            live_lock_release();
            *out_index = i;
            return XIAOTAI_OK;
        }
    }
    live_lock_release();
    return XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_ui_room_password_local(uint64_t room_generation, xiaotai_ui_room_password_t *out)
{
    if (out) xiaotai_live_wipe(out, sizeof(*out));
    if (!out || room_generation == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_intent_from_external()) return XIAOTAI_ERR_NOT_ALLOWED;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || g_live.snap.room.state != XIAOTAI_UI_SESSION_ACTIVE ||
        g_live.snap.room.generation != room_generation) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (!g_live.room_created_locally || g_live.room_local_password[0] == '\0') {
        live_lock_release();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    memcpy(out->digits, g_live.room_local_password, sizeof(out->digits));
    live_lock_release();
    return XIAOTAI_OK;
}

/* ------------------------------------------- assembly injection & helpers */

xiaotai_err_t xiaotai_live_business_install(xiaotai_live_snapshot_fn snapshot, const xiaotai_live_pump_t *pump)
{
    if (!snapshot || !pump || !pump->start || !pump->stop) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (xiaotai_framework_active()) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    live_lock_acquire();
    if (g_live.business_installed || xiaotai_framework_active()) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    g_live.net_snapshot_fn = snapshot;
    g_live.pump_ops = *pump;
    g_live.business_installed = true;
    live_lock_release();
    return XIAOTAI_OK;
}

void xiaotai_live_set_assembly(const xiaotai_live_assembly_hooks_t *hooks)
{
    live_lock_acquire();
    if (hooks) g_live.assembly = *hooks;
    else memset(&g_live.assembly, 0, sizeof g_live.assembly);
    live_lock_release();
}

void xiaotai_live_set_cloud(xiaotai_cloud_service_session *session, const xiaotai_live_cloud_ops_t *ops)
{
    live_lock_acquire();
    g_live.cloud_session = session;
    if (ops) {
        g_live.cloud_ops = *ops;
        g_live.has_cloud_ops = true;
    } else {
        memset(&g_live.cloud_ops, 0, sizeof g_live.cloud_ops);
        g_live.has_cloud_ops = false;
    }
    live_lock_release();
    live_sess_schedule_passive_view_reconcile();
}

void live_set_video_caps(xiaotai_media_video_capabilities_t caps)
{
    live_lock_acquire();
    g_live.caps = caps;
    if (g_live.registered) live_publish_locked();
    live_lock_release();
    live_sess_schedule_passive_view_reconcile();
}

void live_set_view_playback_capable(bool capable)
{
    live_lock_acquire();
    g_live.view_playback_disabled = !capable;
    live_lock_release();
}

void xiaotai_live_set_media(const xiaotai_live_media_ops_t *ops)
{
    xiaotai_media_video_capabilities_t caps = {0};
    if (ops && ops->get_video_capabilities) (void)ops->get_video_capabilities(&caps);
    live_lock_acquire();
    g_live.caps = caps;
    if (g_live.registered) live_publish_locked();
    if (ops) {
        g_live.media_ops = *ops;
        g_live.has_custom_media = true;
    } else {
        memset(&g_live.media_ops, 0, sizeof g_live.media_ops);
        g_live.has_custom_media = false;
    }
    live_lock_release();
    live_sess_schedule_passive_view_reconcile();
}

void xiaotai_live_set_bind_hooks(const xiaotai_live_bind_hooks_t *hooks)
{
    live_lock_acquire();
    if (hooks) g_live.bind_hooks = *hooks;
    else memset(&g_live.bind_hooks, 0, sizeof g_live.bind_hooks);
    live_lock_release();
}

void xiaotai_live_set_system_hooks(const xiaotai_live_system_hooks_t *hooks)
{
    live_lock_acquire();
    if (hooks) g_live.system_hooks = *hooks;
    else memset(&g_live.system_hooks, 0, sizeof g_live.system_hooks);
    if (g_live.registered) live_publish_locked();
    live_lock_release();
}

void xiaotai_live_notify_system_reset_failed(void)
{
    live_lock_acquire();
    if (g_live.registered && !g_live.ai_io_stopping && g_live.system_resetting) {
        g_live.system_resetting = false;
        ++g_live.snap.last_failures;
        live_publish_locked();
    }
    live_lock_release();
    live_sess_schedule_passive_view_reconcile();
}

void xiaotai_live_set_handover_defer(bool defer)
{
    live_lock_acquire();
    g_live.handover_defer = defer;
    live_lock_release();
}

void xiaotai_live_set_ai_connect_timeout_ms(uint32_t timeout_ms)
{
    live_lock_acquire();
    g_live.ai_connect_timeout_ms = timeout_ms;
    live_lock_release();
}

void xiaotai_live_set_ai_handshake_timeout_ms(uint32_t timeout_ms)
{
    live_lock_acquire();
    g_live.ai_handshake_timeout_ms = timeout_ms;
    live_lock_release();
}

xiaotai_err_t xiaotai_live_set_device_id(const char *device_id)
{
    live_lock_acquire();
    if (device_id && device_id[0] != '\0') {
        live_copy_utf8(g_live.device_id, sizeof g_live.device_id, device_id);
    } else {
        g_live.device_id[0] = '\0';
    }
    live_lock_release();
    return XIAOTAI_OK;
}

bool xiaotai_live_net_connected(void)
{
    live_lock_acquire();
    const bool connected = g_live.net_connected;
    live_lock_release();
    return connected;
}

bool xiaotai_live_cloud_online(void)
{
    live_lock_acquire();
    const bool online = g_live.cloud_online;
    live_lock_release();
    return online;
}

static void cancel_ai_handoff_on_offline_locked(void)
{
    /* A held start fails; the drain timer says so. Its invite code goes at once. */
    xiaotai_live_wipe(&g_live.held_start.item.req.invite, sizeof g_live.held_start.item.req.invite);
    g_live.held_start.deadline_us = 1;
    if (g_live.ai_handoff_wait_drain) {
        g_live.ai_handoff_wait_drain = false;
        xiaotai_live_wipe(&g_live.ai_handoff, sizeof g_live.ai_handoff);
    }
    if (g_live.ai_handoff_pending) {
        g_live.ai_handoff_remote_ended = true;
        g_live.ai_handoff.kind = LIVE_AI_HANDOFF_NONE;
        xiaotai_live_wipe(&g_live.ai_handoff.wechat_contact, sizeof g_live.ai_handoff.wechat_contact);
        xiaotai_live_wipe(g_live.ai_handoff.room_code, sizeof g_live.ai_handoff.room_code);
        xiaotai_live_wipe(g_live.ai_handoff.room_password, sizeof g_live.ai_handoff.room_password);
    }
}

static void invalidate_recent_call_indices_locked(void)
{
    bool changed = false;
    for (uint8_t i = 0U; i < g_live.snap.recent_calls_count && i < LIVE_MAX_RECENT_CALLS; ++i) {
        if (g_live.recent_calls[i].contact_index_valid != 0U || g_live.recent_calls[i].contact_index != 0U) {
            g_live.recent_calls[i].contact_index_valid = 0U;
            g_live.recent_calls[i].contact_index = 0U;
            changed = true;
        }
    }
    if (changed) {
        if (++g_live.snap.recent_calls_revision == 0U) g_live.snap.recent_calls_revision = 1U;
    }
}

static void wipe_wechat_routes_locked(void)
{
    xiaotai_live_wipe(&g_live.first_wechat, sizeof g_live.first_wechat);
    xiaotai_live_wipe(g_live.wechats, sizeof g_live.wechats);
    g_live.left_out_wechats.count = 0U;
}

/* Contacts and the assigned room belong to one online period. Wi-Fi loss clears
 * the online flag first, so the platform's own offline notice finds no change. */
static void drop_online_data_locked(void)
{
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    live_sess_drop_online_rings_locked();
#endif
    g_live.contacts_refresh = 0U;
    g_live.assignment_version = 0;
    if (g_live.snap.room.state == XIAOTAI_UI_SESSION_IDLE) g_live.snap.room_code[0] = 0;
    g_live.snap.contacts_generation = 0;
    g_live.snap.wechat_contacts_revision = 0U;
    g_live.snap.wechat_count = g_live.snap.device_count = 0;
    g_live.wechat_entry_count = 0U;
    wipe_wechat_routes_locked();
    g_live.left_out_devices.count = 0U;
    g_live.has_wechat = false;
    g_live.guide = 0;
    invalidate_recent_call_indices_locked();
}

/* Wi-Fi and the cloud login come back in either order, and a ringing call needs both. */
static void note_link_back_locked(void)
{
    if (g_live.net_connected && g_live.cloud_online) g_live.link_deadline_us = 0;
}

xiaotai_err_t xiaotai_live_set_online(bool online, uint64_t online_generation)
{
    const bool cloud_ok = online && online_generation != 0U;
    live_lock_acquire();
    const bool changed = g_live.cloud_online != cloud_ok || g_live.online_gen != (cloud_ok ? online_generation : 0U);
    if (changed) {
        drop_online_data_locked();
        g_live.view_passive_retry_count = 0U;
        g_live.view_passive_backoff_on_drain = false;
        g_live.view_passive_backoff_online_gen = 0U;
        cancel_ai_handoff_on_offline_locked();
    }
    g_live.cloud_online = cloud_ok;
    g_live.online_gen = cloud_ok ? online_generation : 0U;
    note_link_back_locked();
    g_live.snap.online = cloud_ok ? 1U : 0U;
    if (g_live.network_view.cloud_connected != g_live.snap.online) {
        g_live.network_view.cloud_connected = g_live.snap.online;
        if (++g_live.snap.network_revision == 0U) g_live.snap.network_revision = 1U;
    }
    live_publish_locked();
    live_lock_release();
    if (changed) {
        XIAOTAI_LOGI(LIVE_BIZ_TAG, "cloud online=%u gen=%llu", cloud_ok ? 1U : 0U,
                     (unsigned long long)(cloud_ok ? online_generation : 0U));
    }
    live_sess_schedule_passive_view_reconcile();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_resident(bool resident)
{
    live_lock_acquire();
    g_live.snap.resident = resident ? 1U : 0U;
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_contacts(const xiaotai_cloud_service_contact *items, size_t count)
{
    return xiaotai_live_set_book(items, count, NULL);
}

static uint32_t name_hash(const char *name)
{
    uint32_t hash = 2166136261U; /* FNV-1a */
    for (; *name != '\0'; ++name) hash = (hash ^ (unsigned char)*name) * 16777619U;
    return hash;
}

static void leave_out(live_left_out_t *list, const char *name)
{
    char norm[65] = {0};
    if (!live_normalize_contact_name(name, norm, sizeof norm) || list->count > LIVE_LEFT_OUT_MAX) return;
    if (list->count < LIVE_LEFT_OUT_MAX) list->names[list->count] = name_hash(norm);
    ++list->count;
}

bool live_name_left_out(const live_left_out_t *list, const char *normalized)
{
    if (list->count > LIVE_LEFT_OUT_MAX) return true;
    const uint32_t hash = name_hash(normalized);
    for (uint16_t i = 0U; i < list->count; ++i) {
        if (list->names[i] == hash) return true;
    }
    return false;
}

static bool contacts_online_locked(void)
{
    return g_live.registered && !g_live.ai_io_stopping && !g_live.system_resetting &&
           g_live.net_connected && g_live.cloud_online && g_live.online_gen;
}

uint64_t live_contacts_begin(uint64_t online_gen)
{
    live_lock_acquire();
    /* A reconnect can briefly restore the previous MQTT generation. A
     * disconnect invalidates this ticket even if that number is reused. */
    const uint64_t refresh = contacts_online_locked() && g_live.online_gen == online_gen
                                 ? live_alloc_gen_locked() : 0U;
    g_live.contacts_refresh = refresh;
    live_lock_release();
    return refresh;
}

void live_contacts_cancel(void)
{
    live_lock_acquire();
    g_live.contacts_refresh = 0U;
    live_lock_release();
}

static void copy_wechat_locked(const xiaotai_cloud_service_wechat_entry *entries, size_t count);

static uint64_t publish_book_locked(void)
{
    g_live.contacts_refresh = 0U;
    g_live.snap.contacts_generation = live_alloc_gen_locked();
    if (++g_live.snap.wechat_contacts_revision == 0U) g_live.snap.wechat_contacts_revision = 1U;
    invalidate_recent_call_indices_locked();
    live_publish_locked();
    return g_live.snap.contacts_generation;
}

static xiaotai_err_t set_book(const xiaotai_cloud_service_contact *items, size_t count,
                              const xiaotai_cloud_service_contact_stats *stats, uint64_t refresh,
                              const xiaotai_cloud_service_wechat_entry *entries, size_t wx_count)
{
    if ((count && !items) || (wx_count && !entries)) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    if (refresh && (!contacts_online_locked() || g_live.contacts_refresh != refresh)) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    memset(g_live.devices, 0, sizeof g_live.devices);
    wipe_wechat_routes_locked();
    g_live.left_out_devices.count = 0U;
    uint16_t devices = 0U;
    uint16_t wechat = 0U;
    uint16_t wechat_entries = 0U;
    uint16_t skipped = 0U;
    uint16_t dropped = 0U;
    const bool has_first_wx = stats && stats->has_first_wechat;
    if (has_first_wx) g_live.first_wechat = stats->first_wechat;
    for (size_t i = 0U; i < count; ++i) {
        if (items[i].source == XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT) {
            ++wechat;
            if (refresh) continue; /* Only use the opaque entries in the online book. */
            const size_t id_len = strnlen(items[i].id, sizeof(items[i].id));
            const bool id_ok = id_len > 0U && id_len < sizeof(items[i].id);
            if (id_ok && wechat_entries >= LIVE_MAX_WECHATS) {
                leave_out(&g_live.left_out_wechats, items[i].name);
                ++dropped;
            } else if (id_ok) {
                live_wechat_entry_t *dst = &g_live.wechats[wechat_entries];
                memcpy(dst->id, items[i].id, id_len + 1U);
                dst->legacy_first = wechat == 1U && has_first_wx;
                if (dst->legacy_first && !g_live.first_wechat.name[0]) {
                    live_copy_utf8(g_live.first_wechat.name, sizeof g_live.first_wechat.name, items[i].name);
                }
                live_copy_utf8(dst->display_name, sizeof dst->display_name,
                               dst->legacy_first ? g_live.first_wechat.name : items[i].name);
                dst->video_capable = true;
                ++wechat_entries;
            }
            continue;
        }
        if (items[i].source == XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE) {
            const size_t id_len = strnlen(items[i].id, sizeof(items[i].id));
            if (id_len == 0U || id_len == sizeof(items[i].id)) {
                ++skipped;
                continue;
            }
            if (devices < LIVE_MAX_DEVICES) {
                memcpy(g_live.devices[devices].id, items[i].id, id_len + 1U);
                live_copy_utf8(g_live.devices[devices].name, sizeof(g_live.devices[devices].name), items[i].name);
                g_live.devices[devices].online_known = items[i].online_known ? 1U : 0U;
                g_live.devices[devices].online = (items[i].online_known && items[i].online) ? 1U : 0U;
                ++devices;
            } else {
                leave_out(&g_live.left_out_devices, items[i].name);
                ++dropped;
            }
        } else {
            ++skipped;
        }
    }
    if (wechat_entries == 0U && has_first_wx) {
        g_live.wechats[0].legacy_first = true;
        live_copy_utf8(g_live.wechats[0].display_name, sizeof g_live.wechats[0].display_name,
                       stats->first_wechat.name);
        g_live.wechats[0].video_capable = true;
        wechat_entries = 1U;
    }
    g_live.wechat_entry_count = wechat_entries;
    g_live.snap.device_count = devices;
    g_live.has_wechat = has_first_wx;
    g_live.guide = 0;
    g_live.snap.wechat_count = stats ? (uint16_t)stats->wechat : wechat;
    if (refresh) copy_wechat_locked(entries, wx_count);
    const uint64_t book_gen = publish_book_locked();
    live_lock_release();
    XIAOTAI_LOGI(LIVE_BIZ_TAG, "contacts updated: gen=%llu devices=%u wechat=%u skipped=%u dropped=%u",
                 (unsigned long long)book_gen, (unsigned)devices, (unsigned)wechat, (unsigned)skipped,
                 (unsigned)dropped);
    return XIAOTAI_OK;
}

xiaotai_err_t live_contacts_commit(uint64_t refresh, const xiaotai_cloud_service_contact *items, size_t count,
                                  const xiaotai_cloud_service_wechat_entry *entries, size_t wx_count)
{
    if (!refresh) return XIAOTAI_ERR_INVALID_STATE;
    return set_book(items, count, NULL, refresh, entries, wx_count);
}

xiaotai_err_t xiaotai_live_set_book(const xiaotai_cloud_service_contact *items, size_t count,
                                    const xiaotai_cloud_service_contact_stats *stats)
{
    return set_book(items, count, stats, 0U, NULL, 0U);
}

xiaotai_err_t xiaotai_live_set_setup(uint8_t state, const char *ap_name, const char *address)
{
    if (state > XIAOTAI_UI_SETUP_DONE) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    g_live.snap.provisioning = state;
    if (state == XIAOTAI_UI_SETUP_OFF) {
        g_live.snap.setup_name[0] = '\0';
        g_live.snap.setup_address[0] = '\0';
    } else {
        live_copy_utf8(g_live.snap.setup_name, sizeof(g_live.snap.setup_name), ap_name ? ap_name : "");
        live_copy_utf8(g_live.snap.setup_address, sizeof(g_live.snap.setup_address), address ? address : "");
    }
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

static void copy_wechat_locked(const xiaotai_cloud_service_wechat_entry *entries, size_t count)
{
    uint16_t n = 0U;
    for (size_t i = 0U; i < count; ++i) {
        if (n >= LIVE_MAX_WECHATS) {
            leave_out(&g_live.left_out_wechats, entries[i].name);
            continue;
        }
        live_wechat_entry_t *dst = &g_live.wechats[n];
        dst->opaque_ref = entries[i].ref;
        live_copy_utf8(dst->display_name, sizeof dst->display_name, entries[i].name);
        dst->has_opaque_ref = (entries[i].ref.opaque[0] != 0U || entries[i].ref.opaque[1] != 0U);
        dst->video_capable = entries[i].video_capable;
        ++n;
    }
    g_live.wechat_entry_count = n;
    g_live.snap.wechat_count = n;
    g_live.has_wechat = (n > 0U);
    g_live.guide = 0U;
}

xiaotai_err_t xiaotai_live_set_wechat_entries(const xiaotai_cloud_service_wechat_entry *entries, size_t count)
{
    if (count > 0U && !entries) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    wipe_wechat_routes_locked();
    copy_wechat_locked(entries, count);
    publish_book_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_binding(const xiaotai_ui_binding_t *binding)
{
    if (!binding) return XIAOTAI_ERR_INVALID_ARG;
    if (binding->state > XIAOTAI_UI_BIND_FAILED || binding->delivery > XIAOTAI_UI_DELIVERY_CONFIRMED)
        return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    g_live.snap.binding = *binding;
    if (binding->state != XIAOTAI_UI_BIND_WAITING) {
        xiaotai_live_wipe(g_live.snap.binding.code, sizeof(g_live.snap.binding.code));
        g_live.bind_expiry_known = false;
        g_live.bind_deadline_us = 0;
        g_live.bind_total_s = 0U;
    } else {
        g_live.snap.binding.code[sizeof(g_live.snap.binding.code) - 1U] = '\0';
    }
    if (binding->state == XIAOTAI_UI_BOUND || binding->state == XIAOTAI_UI_UNBOUND) {
        const uint8_t bound_flag = (binding->state == XIAOTAI_UI_BOUND) ? 1U : 0U;
        if (g_live.diag_view.bound != bound_flag) {
            g_live.diag_view.bound = bound_flag;
            if (++g_live.snap.diag_revision == 0U) g_live.snap.diag_revision = 1U;
        }
    }
    live_publish_locked();
    live_lock_release();
    live_sess_schedule_passive_view_reconcile();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_binding_expiry(const xiaotai_cloud_service_expiry *expiry, uint8_t bind_reason)
{
    if (bind_reason > XIAOTAI_UI_BIND_REASON_NETWORK) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    g_live.snap.bind_reason = bind_reason;
    if (expiry && expiry->known) {
        const int64_t now_us = xiaotai_time_us();
        g_live.bind_expiry_known = true;
        g_live.bind_deadline_us = now_us + (int64_t)expiry->remaining_ms * 1000LL;
        const uint32_t rem_s = expiry->remaining_s ? expiry->remaining_s : (expiry->remaining_ms + 999U) / 1000U;
        g_live.bind_total_s = (uint16_t)(rem_s > UINT16_MAX ? UINT16_MAX : rem_s);
        g_live.snap.bind_expiry_known = 1U;
        g_live.snap.bind_remaining_s = rem_s;
        g_live.snap.bind_total_s = g_live.bind_total_s;
    } else {
        g_live.bind_expiry_known = false;
        g_live.bind_deadline_us = 0;
        g_live.bind_total_s = 0U;
        g_live.snap.bind_expiry_known = 0U;
        g_live.snap.bind_remaining_s = 0U;
        g_live.snap.bind_total_s = 0U;
    }
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_settings(const xiaotai_ui_settings_view_t *settings)
{
    if (!settings) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    g_live.settings_view = *settings;
    memset(g_live.settings_view.reserved, 0, sizeof g_live.settings_view.reserved);
    g_live.snap.volume_percent = settings->volume_percent > 100U ? 100U : settings->volume_percent;
    g_live.snap.muted = settings->speaker_enabled ? 0U : 1U;
    g_live.snap.mic_muted = settings->mic_enabled ? 0U : 1U;
    g_live.snap.ai_vision_active = settings->ai_vision ? 1U : 0U;
    g_live.snap.home_emotion_index = settings->home_emotion <= 22U ? settings->home_emotion : 0U;
    if (++g_live.snap.settings_revision == 0U) g_live.snap.settings_revision = 1U;
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_network_info(const xiaotai_ui_network_view_t *net)
{
    if (!net) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    g_live.network_view = *net;
    g_live.network_view.ssid[sizeof g_live.network_view.ssid - 1U] = '\0';
    g_live.network_view.ipv4[sizeof g_live.network_view.ipv4 - 1U] = '\0';
    g_live.network_view.mac[sizeof g_live.network_view.mac - 1U] = '\0';
    g_live.network_view.service_host[sizeof g_live.network_view.service_host - 1U] = '\0';
    g_live.snap.wifi_signal_bars = net->connected ? net->signal_bars : XIAOTAI_UI_SIGNAL_DISCONNECTED;
    g_live.snap.time_synced = (net->time_synced || g_live.wall_clock_synced) ? 1U : 0U;
    if (++g_live.snap.network_revision == 0U) g_live.snap.network_revision = 1U;
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_wall_clock(bool synced, int64_t unix_ms)
{
    live_lock_acquire();
    const bool valid = synced && unix_ms > 0;
    const bool prev_synced = g_live.wall_clock_synced;
    g_live.wall_clock_synced = valid;
    g_live.wall_clock_anchor_unix_s = valid ? (unix_ms / 1000LL) : 0LL;
    g_live.wall_clock_anchor_mono_us = valid ? xiaotai_time_us() : 0LL;
    g_live.network_view.time_synced = synced ? 1U : 0U;
    g_live.snap.time_synced = synced ? 1U : 0U;
    if (prev_synced != valid || g_live.snap.network_revision == 0U) {
        if (++g_live.snap.network_revision == 0U) g_live.snap.network_revision = 1U;
    }
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_diag_info(const xiaotai_ui_diag_view_t *diag)
{
    if (!diag) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    g_live.diag_view = *diag;
    g_live.diag_view.firmware_version[sizeof g_live.diag_view.firmware_version - 1U] = '\0';
    g_live.diag_view.device_id[sizeof g_live.diag_view.device_id - 1U] = '\0';
    g_live.diag_view.ai_role[sizeof g_live.diag_view.ai_role - 1U] = '\0';
    if (++g_live.snap.diag_revision == 0U) g_live.snap.diag_revision = 1U;
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_ai_caption(const char *text, const char *emotion)
{
    live_lock_acquire();
    if (text) {
        live_copy_utf8(g_live.snap.ai_text, sizeof(g_live.snap.ai_text), text);
        ++g_live.snap.ai_caption_seq;
    }
    if (emotion) live_copy_utf8(g_live.snap.ai_emotion, sizeof(g_live.snap.ai_emotion), emotion);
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
    g_live.snap.ai_phase = phase;
    g_live.snap.ai_speaker = speaker;
    g_live.snap.ai_level = level;
    g_live.snap.ai_caption_duration_ms = duration_ms;
    if (bump_caption_seq) ++g_live.snap.ai_caption_seq;
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_room_metrics(uint64_t room_generation, uint16_t members, const char *talker,
                                            uint32_t up, uint32_t down, uint32_t signal)
{
    live_lock_acquire();
    if (g_live.snap.room.state == XIAOTAI_UI_SESSION_IDLE || g_live.snap.room.generation != room_generation) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    g_live.snap.room_members = members;
    live_copy_utf8(g_live.snap.talker, sizeof(g_live.snap.talker), talker ? talker : "");
    g_live.snap.room_up = up;
    g_live.snap.room_down = down;
    g_live.snap.room_signal = signal;
    live_publish_locked();
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_refresh_net_snapshot(void)
{
    live_lock_acquire();
    const xiaotai_live_snapshot_fn installed_fn = g_live.net_snapshot_fn;
    const xiaotai_live_net_snapshot_fn legacy_fn = g_live.assembly.net_snapshot;
    void *ctx = g_live.assembly.net_ctx;
    live_lock_release();

    if (installed_fn) {
        xiaotai_live_network_t net = {0};
        const xiaotai_err_t err = installed_fn(&net);
        if (err != XIAOTAI_OK) return err;
        if (net.provisioning > XIAOTAI_UI_SETUP_DONE) return XIAOTAI_ERR_INVALID_RESPONSE;

        char safe_name[XIAOTAI_LIVE_SETUP_NAME_MAX];
        char safe_addr[XIAOTAI_LIVE_SETUP_ADDRESS_MAX];
        memcpy(safe_name, net.setup_name, sizeof safe_name);
        safe_name[sizeof(safe_name) - 1U] = '\0';
        memcpy(safe_addr, net.setup_address, sizeof safe_addr);
        safe_addr[sizeof(safe_addr) - 1U] = '\0';

        const bool link_ready = net.up && net.ipv4;
        live_lock_acquire();
        const bool link_changed = g_live.net_connected != link_ready;
        g_live.net_connected = link_ready;
        if (!link_ready) {
            g_live.cloud_online = false;
            g_live.online_gen = 0U;
            cancel_ai_handoff_on_offline_locked();
            drop_online_data_locked();
        }
        note_link_back_locked();
        /* Local Wi-Fi/IPv4 connectivity NEVER masquerades as cloud MQTT online. */
        g_live.snap.online = (link_ready && g_live.cloud_online) ? 1U : 0U;
        const uint8_t cloud_now = g_live.snap.online;
        g_live.snap.provisioning = net.provisioning;
        if (net.provisioning == XIAOTAI_UI_SETUP_OFF) {
            g_live.snap.setup_name[0] = '\0';
            g_live.snap.setup_address[0] = '\0';
        } else {
            live_copy_utf8(g_live.snap.setup_name, sizeof(g_live.snap.setup_name), safe_name);
            live_copy_utf8(g_live.snap.setup_address, sizeof(g_live.snap.setup_address), safe_addr);
        }
        live_publish_locked();
        live_lock_release();
        if (link_changed) {
            XIAOTAI_LOGI(LIVE_BIZ_TAG, "local net link=%u cloud_online=%u", link_ready ? 1U : 0U, (unsigned)cloud_now);
            live_sess_schedule_passive_view_reconcile();
        }
        if (link_changed && !link_ready) live_session_on_link_lost();
        return XIAOTAI_OK;
    }

    if (!legacy_fn) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_live_net_snapshot_t net = {0};
    const xiaotai_err_t err = legacy_fn(&net, ctx);
    if (err != XIAOTAI_OK) return err;
    if (net.setup_state > XIAOTAI_UI_SETUP_DONE) return XIAOTAI_ERR_INVALID_RESPONSE;
    live_lock_acquire();
    const bool link_lost = g_live.net_connected && !net.online;
    g_live.net_connected = net.online;
    if (!net.online) {
        g_live.cloud_online = false;
        g_live.online_gen = 0U;
        cancel_ai_handoff_on_offline_locked();
        drop_online_data_locked();
    }
    note_link_back_locked();
    g_live.snap.online = (net.online && g_live.cloud_online) ? 1U : 0U;
    g_live.snap.provisioning = net.setup_state;
    if (net.setup_state == XIAOTAI_UI_SETUP_OFF) {
        g_live.snap.setup_name[0] = '\0';
        g_live.snap.setup_address[0] = '\0';
    } else {
        live_copy_utf8(g_live.snap.setup_name, sizeof(g_live.snap.setup_name), net.setup_name);
        live_copy_utf8(g_live.snap.setup_address, sizeof(g_live.snap.setup_address), net.setup_address);
    }
    live_publish_locked();
    live_lock_release();
    live_sess_schedule_passive_view_reconcile();
    if (link_lost) live_session_on_link_lost();
    return XIAOTAI_OK;
}

static xiaotai_err_t lock_revision(uint64_t revision, const void *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (g_live.registered && g_live.snap.revision == revision) return XIAOTAI_OK;
    live_lock_release();
    return XIAOTAI_ERR_INVALID_STATE;
}

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
xiaotai_err_t xiaotai_ui_ringing_call(uint64_t revision, uint16_t index,
                                      xiaotai_ui_call_t *out, uint8_t *is_wechat)
{
    if (!revision || !out || !is_wechat) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = lock_revision(revision, out);
    if (err) return err;
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING || index > g_sess.waiting_count) {
        live_lock_release();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    const live_waiting_call_t *other = index ? &g_sess.waiting[index - 1U] : NULL;
    const xiaotai_ui_call_t call = other ? other->call : g_live.snap.call;
    const uint8_t wechat = other ? other->wechat : g_live.wechat;
    live_lock_release();
    *out = call;
    *is_wechat = wechat;
    return XIAOTAI_OK;
}
#endif

#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
xiaotai_err_t xiaotai_live_business_video_generation(uint64_t revision, bool view,
                                                       uint64_t business_generation, uint64_t *out)
{
    if (!business_generation) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = lock_revision(revision, out);
    if (err) return err;
    /* A view currently publishes the local camera only. Only a negotiated
     * receive direction of the primary call owns a remote picture. */
    bool active = !view && !g_live.ai_io_stopping && g_live.media_started && g_live.media_gen &&
                  g_live.call_rtc_gen == g_live.media_gen && g_live.call_down &&
                  g_live.snap.call.generation == business_generation &&
                  g_live.snap.call.state == XIAOTAI_UI_CALL_TALKING && g_live.snap.call.media_ready;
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
    if (g_live.snap.call.state >= XIAOTAI_UI_CALL_DIALING) {
        out->up_video = g_live.call_video_mode;
        out->down_video = g_live.call_down;
    } else if (g_live.snap.view.state == XIAOTAI_UI_SESSION_ACTIVE) {
        out->up_video = g_live.view_video_mode;
    }
    live_lock_release();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_room_member(uint64_t revision, uint16_t index, xiaotai_ui_room_member_t *out)
{
    xiaotai_err_t e = lock_revision(revision, out);
    if (e) return e;
    if (index >= g_live.member_count || index >= g_live.snap.room_members) e = XIAOTAI_ERR_NOT_FOUND;
    else *out = g_live.members[index];
    live_lock_release();
    return e;
}

/* ------------------------------------------- v3 on-demand read-only subviews */

xiaotai_err_t xiaotai_ui_settings_view(uint64_t revision, xiaotai_ui_settings_view_t *out)
{
    if (!out || revision == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || g_live.snap.settings_revision == 0U || g_live.snap.settings_revision != revision) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    xiaotai_ui_settings_view_t copy = g_live.settings_view;
    memset(copy.reserved, 0, sizeof copy.reserved);
    live_lock_release();
    *out = copy;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_network_view(uint64_t revision, xiaotai_ui_network_view_t *out)
{
    if (!out || revision == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || g_live.snap.network_revision == 0U || g_live.snap.network_revision != revision) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    xiaotai_ui_network_view_t copy = g_live.network_view;
    copy.cloud_connected = g_live.snap.online;
    copy.time_synced = (g_live.wall_clock_synced || copy.time_synced) ? 1U : 0U;
    live_lock_release();
    *out = copy;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_diag_view(uint64_t revision, xiaotai_ui_diag_view_t *out)
{
    if (!out || revision == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || g_live.snap.diag_revision == 0U || g_live.snap.diag_revision != revision) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    xiaotai_ui_diag_view_t copy = g_live.diag_view;
    const int64_t now_us = xiaotai_time_us();
    if (copy.uptime_s == 0U && g_live.reg_boot_us > 0 && now_us >= g_live.reg_boot_us) {
        copy.uptime_s = (uint32_t)((now_us - g_live.reg_boot_us) / 1000000LL);
    }
    if (!copy.device_id[0] && g_live.device_id[0]) {
        live_copy_utf8(copy.device_id, sizeof copy.device_id, g_live.device_id);
    }
    if (!copy.ai_role[0] && g_live.ai_role_id[0]) {
        live_copy_utf8(copy.ai_role, sizeof copy.ai_role, g_live.ai_role_id);
    }
    copy.bound = g_live.snap.binding.state == XIAOTAI_UI_BOUND ? 1U : copy.bound;
    copy.has_external_mem = xiaotai_mem_has_external() ? 1U : 0U;
    live_lock_release();
    *out = copy;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_wechat_contact(uint64_t revision, uint16_t index, xiaotai_ui_wechat_contact_t *out)
{
    if (!out || revision == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || g_live.snap.wechat_contacts_revision == 0U ||
        g_live.snap.wechat_contacts_revision != revision) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (index >= g_live.wechat_entry_count || index >= g_live.snap.wechat_count) {
        live_lock_release();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    xiaotai_ui_wechat_contact_t copy = {0};
    copy.video_capable = g_live.wechats[index].video_capable ? 1U : 0U;
    live_copy_utf8(copy.name, sizeof copy.name, g_live.wechats[index].display_name);
    live_lock_release();
    *out = copy;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_recent_call(uint64_t revision, uint16_t index, xiaotai_ui_recent_call_t *out)
{
    if (!out || revision == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (!g_live.registered || g_live.snap.recent_calls_revision == 0U ||
        g_live.snap.recent_calls_revision != revision) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (index >= g_live.snap.recent_calls_count || index >= LIVE_MAX_RECENT_CALLS) {
        live_lock_release();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    xiaotai_ui_recent_call_t copy = g_live.recent_calls[index];
    copy.reserved = 0U;
    live_lock_release();
    *out = copy;
    return XIAOTAI_OK;
}
