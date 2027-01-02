// SPDX-License-Identifier: MIT
/* Live business contract entry points (ui_contract.h + live_business.h):
 * registration, nonblocking consistent snapshots, contact/device book lookup,
 * local-only room password projection, strict request validation with local
 * vs external origin separation, and A0 callback-slot injection. */
#include "live_policy.h"
#include "live_local_runtime.h"
#include "call_video.h"
#include "../../internal/rtc_generation.h"
#include "live_ota.h"
#include "live_local_queue.h"

#include <string.h>

#include "xiaotai/needs.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"

#define LIVE_BIZ_TAG "live_biz"

static live_state_t s_live;
live_variant_t g_live_variant;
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
    return g_live.has_custom_media ? &g_live_variant.media_ops : &k_null_media_ops;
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

/* Publish only accepted output levels. A rejected change still refreshes
 * both views so a slider can return to its previous position. */
bool live_apply_output_owner(unsigned volume, bool muted)
{
    const xiaotai_live_media_ops_t *media = live_media_ops();
    const xiaotai_media_status_t status = media->set_output
        ? media->set_output(volume, muted) : XIAOTAI_MEDIA_UNSUPPORTED;
    live_lock_acquire();
    live_view_output_locked(status, volume, muted);
    live_publish_locked();
    live_lock_release();
    if (status != XIAOTAI_MEDIA_OK) XIAOTAI_LOGW(LIVE_BIZ_TAG, "output rejected: status=%d", (int)status);
    return status == XIAOTAI_MEDIA_OK;
}

void live_start_rejected_owner(const char *activity, xiaotai_err_t err)
{
    live_lock_acquire();
    live_view_count_last_failures_locked();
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
    case XIAOTAI_UI_SETTING_WAKE_SENSITIVITY:
        return HAS_LOCAL_UI && value >= 1U && value <= 100U;
    default:
        return false;
    }
}

/* The local observation owner already persists output, brightness and wake
 * choices together with their consent state. Never create a second writer. */
static const char *const preference_keys[XIAOTAI_UI_SETTING_WAKE_SENSITIVITY + 1] = {
    [XIAOTAI_UI_SETTING_VOLUME] = HAS_LOCAL_UI ? NULL : "volume",
    [XIAOTAI_UI_SETTING_SPEAKER_ENABLED] = HAS_LOCAL_UI ? NULL : "muted",
    [XIAOTAI_UI_SETTING_VOICE_WAKE] = HAS_LOCAL_UI ? NULL : "voice_wake",
    [XIAOTAI_UI_SETTING_MIC_ENABLED] = "mic_enabled",
    [XIAOTAI_UI_SETTING_MIC_SENSITIVITY] = "mic_sensitivity",
    [XIAOTAI_UI_SETTING_VOICE_GUIDE] = "voice_guide",
    [XIAOTAI_UI_SETTING_AUTO_SLEEP_S] = "auto_sleep_s",
    [XIAOTAI_UI_SETTING_ACK_TONE] = "ack_tone",
    [XIAOTAI_UI_SETTING_AI_VISION] = "ai_vision",
    [XIAOTAI_UI_SETTING_HOME_EMOTION] = "home_emotion",
};

const char *live_preference_key(xiaotai_ui_setting_key_t key)
{
    return (unsigned)key <= XIAOTAI_UI_SETTING_WAKE_SENSITIVITY ? preference_keys[key] : NULL;
}

static uint32_t live_settings_mask(uint32_t needs)
{
    uint32_t mask = 0;
    if (needs & XIAOTAI_NEED_AUDIO_OUT)
        mask |= (1U << XIAOTAI_UI_SETTING_VOLUME) | (1U << XIAOTAI_UI_SETTING_SPEAKER_ENABLED) |
                (1U << XIAOTAI_UI_SETTING_VOICE_GUIDE) | (1U << XIAOTAI_UI_SETTING_ACK_TONE);
    if (needs & XIAOTAI_NEED_AUDIO_IN)
        mask |= (1U << XIAOTAI_UI_SETTING_MIC_ENABLED) | (1U << XIAOTAI_UI_SETTING_MIC_SENSITIVITY);
    if (needs & (XIAOTAI_NEED_PCM_IN | XIAOTAI_NEED_VOICE_COMMAND))
        mask |= (1U << XIAOTAI_UI_SETTING_VOICE_WAKE) | (1U << XIAOTAI_UI_SETTING_WAKE_SENSITIVITY);
    if (needs & XIAOTAI_NEED_CAMERA) mask |= 1U << XIAOTAI_UI_SETTING_AI_VISION;
    if (needs & XIAOTAI_NEED_DISPLAY) {
        mask |= (1U << XIAOTAI_UI_SETTING_AUTO_SLEEP_S) | (1U << XIAOTAI_UI_SETTING_HOME_EMOTION);
        /* The ordinary live display contract has no backlight control. */
        if (HAS_LOCAL_UI) mask |= 1U << XIAOTAI_UI_SETTING_BRIGHTNESS;
    }
    return mask;
}

/* Init only. Reads may wait for storage, never hold the live lock here. */
xiaotai_err_t live_restore_settings(uint32_t needs, live_preference_load_fn load)
{
    if (!load) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    g_live.ota_input = (needs & XIAOTAI_NEED_TOUCH) ? LIVE_OTA_TOUCH : LIVE_OTA_NO_TOUCH;
    const xiaotai_ui_settings_view_t initial = live_view_locked()->settings_view;
    const xiaotai_live_media_ops_t media = *live_media_ops();
    live_lock_release();
    xiaotai_ui_settings_view_t settings = initial;
    settings.supported_mask &= live_settings_mask(needs);
    for (unsigned key = 1; key <= XIAOTAI_UI_SETTING_WAKE_SENSITIVITY; ++key) {
        const char *name = preference_keys[key];
        if (!name || !(settings.supported_mask & (1U << key))) continue;
        int32_t value = 0;
        const xiaotai_err_t err = load(name, 0, &value);
        if (err == XIAOTAI_ERR_NOT_FOUND) continue;
        if (err || value < 0 || value > UINT16_MAX || !setting_value_valid(key, value)) {
            XIAOTAI_LOGW(LIVE_BIZ_TAG, "preference ignored: key=%s err=%d", name, (int)err);
            continue;
        }
        switch (key) {
        case XIAOTAI_UI_SETTING_VOLUME: settings.volume_percent = value; break;
        case XIAOTAI_UI_SETTING_SPEAKER_ENABLED: settings.speaker_enabled = !value; break;
        case XIAOTAI_UI_SETTING_MIC_ENABLED: settings.mic_enabled = value; break;
        case XIAOTAI_UI_SETTING_MIC_SENSITIVITY: settings.mic_sensitivity = value; break;
        case XIAOTAI_UI_SETTING_VOICE_GUIDE: settings.voice_guide = value; break;
        case XIAOTAI_UI_SETTING_VOICE_WAKE: settings.voice_wake = value; break;
        case XIAOTAI_UI_SETTING_AUTO_SLEEP_S: settings.auto_sleep_s = value; break;
        case XIAOTAI_UI_SETTING_ACK_TONE: settings.ack_tone = value; break;
        case XIAOTAI_UI_SETTING_AI_VISION: settings.ai_vision = value; break;
        case XIAOTAI_UI_SETTING_HOME_EMOTION: settings.home_emotion = value; break;
        default: break;
        }
    }
    if ((settings.volume_percent != initial.volume_percent || settings.speaker_enabled != initial.speaker_enabled) &&
        (!media.set_output || media.set_output(settings.volume_percent, !settings.speaker_enabled))) {
        XIAOTAI_LOGW(LIVE_BIZ_TAG, "stored output rejected");
        settings.volume_percent = initial.volume_percent;
        settings.speaker_enabled = initial.speaker_enabled;
    }
    return xiaotai_live_set_settings(&settings);
}

static bool is_local_ui_action(uint8_t action)
{
    return HAS_LOCAL_UI && action >= XIAOTAI_UI_NETWORK_RETRY && action <= XIAOTAI_UI_ALERT_DISARM;
}

static bool action_is_local_only(uint8_t action)
{
    if (is_local_ui_action(action)) return true;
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
    if (is_local_ui_action(req->action)) {
        if ((req->muted && req->action != XIAOTAI_UI_SOUND_CONTROL) || !invite_is_zero(&req->invite))
            return XIAOTAI_ERR_INVALID_ARG;
        return live_local_validate(req);
    }
    if (req->action < XIAOTAI_UI_AI_START || req->action > XIAOTAI_UI_AI_INTERRUPT) {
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
    case XIAOTAI_UI_AI_INTERRUPT:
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
    if ((live_snap_locked()->actions & bit) == 0U) return XIAOTAI_ERR_INVALID_STATE;
    switch (req->action) {
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        if (req->generation != live_snap_locked()->contacts_generation) return XIAOTAI_ERR_INVALID_STATE;
        if (live_snap_locked()->wechat_count == 0U) {
            if (req->value != 0U) return XIAOTAI_ERR_NOT_FOUND;
        } else if (req->value >= live_snap_locked()->wechat_count) {
            return XIAOTAI_ERR_NOT_FOUND;
        } else if (req->action == XIAOTAI_UI_WECHAT_VIDEO_DIAL &&
                   !live_video_direction(live_dial_video_locked(req->action, req->value)) && !live_audio_fallback()) {
            return XIAOTAI_ERR_NOT_SUPPORTED;
        }
        break;
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_DIAL:
    case XIAOTAI_UI_VIDEO_DIAL:
        if (live_snap_locked()->contacts_generation == 0U || req->generation != live_snap_locked()->contacts_generation)
            return XIAOTAI_ERR_INVALID_STATE;
        if (req->value >= live_snap_locked()->device_count) return XIAOTAI_ERR_NOT_FOUND;
        if (req->action != XIAOTAI_UI_DIAL && !live_audio_fallback() &&
            !live_video_direction(live_dial_video_locked(req->action, req->value)))
            return XIAOTAI_ERR_NOT_SUPPORTED;
        break;
    case XIAOTAI_UI_AI_INTERRUPT:
    case XIAOTAI_UI_AI_SUBMIT:
    case XIAOTAI_UI_AI_STOP:
        if (req->generation != live_snap_locked()->ai.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_ROOM_TALK:
    case XIAOTAI_UI_ROOM_LISTEN:
    case XIAOTAI_UI_ROOM_LEAVE:
    case XIAOTAI_UI_ROOM_DISCONNECT:
        if (req->generation != live_snap_locked()->room.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_VIEW_CLOSE:
    case XIAOTAI_UI_VIEW_TALKBACK_STOP:
        if (req->generation != live_snap_locked()->view.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_ANSWER:
    case XIAOTAI_UI_REJECT:
        if (live_snap_locked()->call.state == XIAOTAI_UI_CALL_RINGING &&
            live_has_waiting_call_locked(req->generation)) break;
        if (req->generation != live_snap_locked()->call.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_HANGUP:
    case XIAOTAI_UI_CALL_MIC_TOGGLE:
    case XIAOTAI_UI_CALL_CAMERA_TOGGLE:
    case XIAOTAI_UI_CALL_VIDEO_ROTATE:
        if (req->generation != live_snap_locked()->call.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_BIND_CONFIRM:
    case XIAOTAI_UI_BIND_RETRY:
    case XIAOTAI_UI_BIND_CANCEL:
    case XIAOTAI_UI_BIND_REPLAY_CODE:
        if (req->generation != live_snap_locked()->binding.generation) return XIAOTAI_ERR_INVALID_STATE;
        break;
    case XIAOTAI_UI_SETTING_SET:
        if (req->muted == 0U || req->muted > LAST_SETTING) {
            return XIAOTAI_ERR_INVALID_ARG;
        }
        if ((live_view_locked()->settings_view.supported_mask & (UINT32_C(1) << req->muted)) == 0U) {
            return XIAOTAI_ERR_NOT_SUPPORTED;
        }
        break;
    default:
        break;
    }
    return XIAOTAI_OK;
}

static void owner_drain_queue(void *ctx)
{
    (void)ctx;
    for (;;) {
        live_queued_req_t item;
        live_queue_profile_t profile = {0};
        bool has = false;
        bool stale_start = false;
        live_lock_acquire();
        const bool held = live_ota_held_locked();
#if XIAOTAI_FEATURE_AI_TALK && CORE_ANY_CALL
        const uint64_t dial_ai_gen = g_live.q_head == g_live.queued_dial.slot ? g_live.queued_dial.ai_gen : 0;
        if (held && dial_ai_gen) g_live.queued_dial.ai_gen = 0;
#endif
        if (g_live.q_count > 0U) {
            item = g_live.queue[g_live.q_head];
            /* An idle UI start must not outlive an intervening call, even
             * if the invitation was already cancelled. Starts explicitly
             * requested during ringing retain their normal arbitration. */
            const xiaotai_ui_call_t *call = &live_snap_locked()->call;
            stale_start = !item.external && item.req.action == XIAOTAI_UI_AI_START &&
                          item.call_state == XIAOTAI_UI_CALL_IDLE &&
                          (call->state != item.call_state || call->generation != item.call_gen);
            live_take_profile_locked(item.req.action, &profile);
            xiaotai_live_wipe(&g_live.queue[g_live.q_head], sizeof(g_live.queue[g_live.q_head]));
            g_live.q_head = (g_live.q_head + 1U) % LIVE_QUEUE_CAP;
            --g_live.q_count;
            has = true;
        }
#if XIAOTAI_FEATURE_AI_TALK
        if (has && held && item.req.action == XIAOTAI_UI_AI_START)
            live_view_ai_start_error_locked(XIAOTAI_UI_AI_START_ERROR_RESOURCE);
#endif
        live_lock_release();
        if (!has) break;
        if (held || stale_start) {
            live_diag_count_stale();
#if XIAOTAI_FEATURE_AI_TALK && CORE_ANY_CALL
        } else if (dial_ai_gen) {
            live_sess_ai_dial_owner(&item.req, dial_ai_gen);
#endif
        } else if (is_local_ui_action(item.req.action)) {
            live_lock_acquire();
            const bool current = (!item.external || !action_is_local_only(item.req.action)) &&
                                 check_target_locked(&item.req) == XIAOTAI_OK &&
                                 live_local_target_locked(&item.req, &profile) == XIAOTAI_OK;
            live_lock_release();
            if (current) live_local_dispatch_owner(&item.req, &profile);
        } else {
            live_session_dispatch_request(&item.req, item.external);
        }
        live_finish_input_owner(&item.req);
        if (HAS_LOCAL_UI) xiaotai_live_wipe(&profile, sizeof profile);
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
    if (live_action_disabled(request->action)) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_err_t profile_err = live_check_profile(request, profile);
    if (profile_err != XIAOTAI_OK) return profile_err;
    if (!live_lock_try_acquire()) {
#if XIAOTAI_FEATURE_AI_TALK
        if (request->action == XIAOTAI_UI_AI_START) live_view_ai_start_contended();
#endif
        return XIAOTAI_ERR_BUSY;
    }
    if (ota) {
        const xiaotai_err_t result = live_ota_post_locked(request);
        live_lock_release();
        return result;
    }
    xiaotai_err_t err = check_target_locked(request);
    uint64_t dial_ai_gen = 0;
#if XIAOTAI_FEATURE_AI_TALK && CORE_ANY_CALL
    if (!err && live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
        (request->action == XIAOTAI_UI_DIAL || request->action == XIAOTAI_UI_WECHAT_AUDIO_DIAL)) {
        dial_ai_gen = live_snap_locked()->ai.generation;
        err = g_live.queued_dial.ai_gen ? XIAOTAI_ERR_BUSY : live_sess_ai_dial_target_locked(request);
    }
#endif
#if XIAOTAI_FEATURE_AI_TALK
    const bool ai_start = request->action == XIAOTAI_UI_AI_START && g_live.registered;
    xiaotai_err_t queue_error = XIAOTAI_OK;
    if (ai_start) live_view_ai_start_error_locked(XIAOTAI_UI_AI_START_ERROR_NONE);
#endif
    if (err == XIAOTAI_ERR_NOT_SUPPORTED &&
        (request->action == XIAOTAI_UI_VIDEO_DIAL || request->action == XIAOTAI_UI_WECHAT_VIDEO_DIAL ||
         request->action == XIAOTAI_UI_DEVICE_VIDEO_SENDONLY || request->action == XIAOTAI_UI_DEVICE_VIDEO_SENDRECV)) {
        live_lock_release();
        XIAOTAI_LOGW(LIVE_BIZ_TAG, "无法发起视频通话，双方没有匹配的视频能力");
        return err;
    }
    if (err == XIAOTAI_OK && is_local_ui_action(request->action))
        err = live_admit_local_locked(request, profile);
    if (err == XIAOTAI_OK) {
        if (g_live.q_count >= LIVE_QUEUE_CAP) {
            err = XIAOTAI_ERR_BUSY;
        } else {
            const size_t tail = (g_live.q_head + g_live.q_count) % LIVE_QUEUE_CAP;
            g_live.queue[tail].req = *request;
            g_live.queue[tail].external = external;
            g_live.queue[tail].call_state = live_snap_locked()->call.state;
            g_live.queue[tail].call_gen = live_snap_locked()->call.generation;
            live_store_profile_locked(profile);
            ++g_live.q_count;
            const xiaotai_err_t run_err = xiaotai_run(owner_drain_queue, NULL);
            if (run_err != XIAOTAI_OK) {
#if XIAOTAI_FEATURE_AI_TALK
                queue_error = run_err;
#endif
                --g_live.q_count;
                if (profile) live_clear_profile_locked();
                xiaotai_live_wipe(&g_live.queue[tail], sizeof(g_live.queue[tail]));
                err = run_err == XIAOTAI_ERR_NO_MEM ? XIAOTAI_ERR_BUSY : run_err;
            } else if (dial_ai_gen) {
                g_live.queued_dial.ai_gen = dial_ai_gen;
                g_live.queued_dial.slot = tail;
            } else if (request->action == XIAOTAI_UI_AI_STOP &&
                       g_live.ai.transfer == AI_REPLY &&
                       g_live.ai.handoff.biz_gen == request->generation) {
                /* Atomically mark cancellation at enqueue time so an already-finishing
                 * ai_io_worker completion cannot beat the queued AI_STOP on owner. */
                g_live.ai.handoff_cancel_biz_gen = request->generation;
                g_live.ai.handoff.kind = LIVE_AI_HANDOFF_NONE;
                xiaotai_live_wipe(g_live.ai.handoff.room_password, sizeof g_live.ai.handoff.room_password);
            } else {
                live_reserve_input_locked(request);
            }
        }
    }
#if XIAOTAI_FEATURE_AI_TALK
    /* A disabled target or a full owner queue never reaches dispatch. */
    if (ai_start && err)
        live_view_ai_start_error_locked(err == XIAOTAI_ERR_INVALID_STATE || err == XIAOTAI_ERR_BUSY
                                            ? XIAOTAI_UI_AI_START_ERROR_RESOURCE : XIAOTAI_UI_AI_START_ERROR_OTHER);
#endif
    live_lock_release();
#if XIAOTAI_FEATURE_AI_TALK
    if (ai_start && err)
        XIAOTAI_LOGW(LIVE_BIZ_TAG, "ai start admission failed: err=%d queue=%d", (int)err, (int)queue_error);
#endif
    return err;
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request) { return post_impl(request, false, NULL); }
xiaotai_err_t xiaotai_ui_post_external(const xiaotai_ui_request_t *request) { return post_impl(request, true, NULL); }

xiaotai_err_t xiaotai_ui_post_wifi_local(const xiaotai_ui_request_t *request,
                                          const xiaotai_ui_wifi_profile_t *profile)
{
    if (!request || !profile) return XIAOTAI_ERR_INVALID_ARG;
    return HAS_LOCAL_UI ? post_impl(request, false, profile) : XIAOTAI_ERR_NOT_SUPPORTED;
}

#if XIAOTAI_FEATURE_LIVE_VIEW
/* The RTC owner queues this after CONNECTED and supplies only its generation.
 * The same transport can also serve a call or a control-only listener. */
static void view_stop(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    uint64_t rtc;
    if (!event || !event->data || event->size != sizeof rtc) return;
    memcpy(&rtc, event->data, sizeof rtc);
    if (!rtc || !live_sess_enter_operation()) return;
    live_lock_acquire();
    /* Inbound video can still be waiting for local capture to release the camera. */
    const bool deferred = g_live.view.role == VIEW_STANDBY && g_live.view.video_mode != XIAOTAI_VIDEO_OFF &&
                          live_watch_owned_locked();
    const bool match = g_live.fg_rtc_gen == rtc && g_live.view.close == VIEW_OPEN &&
                       (deferred || live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE);
    live_lock_release();
    if (match) live_sess_begin_view_teardown_owner();
    live_sess_leave_operation();
}
#endif

#if CORE_DEVICE_CALL
/* Detail is optional. Cache only an explicit peer close for the current
 * device call. The ordinary terminal event still owns teardown. */
static void call_end_detail(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    const xiaotai_cloud_service_rtc_ended_event *detail = event->data;
    if (!detail || event->size != sizeof *detail || detail->event.state != XIAOTAI_CLOUD_SERVICE_RTC_ENDED ||
        detail->event.result || detail->reason != XIAOTAI_CLOUD_SERVICE_RTC_END_REMOTE) return;
    live_lock_acquire();
    if (g_live.call.rtc_gen && g_live.call.rtc_gen == detail->event.generation && !live_snap_locked()->call_is_wechat)
        g_live.call.remote_end_rtc_gen = detail->event.generation;
    live_lock_release();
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

    xiaotai_err_t sub_err = xiaotai_event_subscribe(XIAOTAI_EVENT_LEASE_CHANGED, live_session_on_lease_event, NULL);
#if CORE_ANY_CALL || XIAOTAI_FEATURE_ROOM
    if (!sub_err)
        sub_err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_SIGNAL, live_session_on_rtc_signal, NULL);
#endif

#if XIAOTAI_FEATURE_LIVE_VIEW
    if (!sub_err)
        sub_err = XIAOTAI_EVENT_SUBSCRIBE_CONST("cloud.service.view_stop", view_stop, NULL);
#endif
#if XIAOTAI_FEATURE_ROOM
    if (!sub_err)
        sub_err = XIAOTAI_EVENT_SUBSCRIBE_CONST("cloud.service.room_audio", live_view_room_audio, NULL);
#endif
#if CORE_DEVICE_CALL
    if (!sub_err)
        sub_err = xiaotai_event_subscribe(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL, call_end_detail, NULL);
#endif
    if (sub_err != XIAOTAI_OK && sub_err != XIAOTAI_ERR_INVALID_STATE) {
        return sub_err;
    }

    live_lock_acquire();
    if (g_live.registered) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    g_live.config = *config;
    const xiaotai_call_policy_t *policy = &g_xiaotai_product_policy.call_policy;
    if (policy->has_ring_timeout_s) {
        const unsigned seconds = policy->ring_timeout_s;
        g_live.config.ring_timeout_ms = (seconds >= 5 && seconds <= 180 ? seconds :
                                         XIAOTAI_DEFAULT_RING_TIMEOUT_S) * 1000U;
    }
    g_live.registered = true;
    live_view_init_locked();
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
    xiaotai_ui_snapshot_t copy;
    live_view_build_locked(&copy);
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
    if (!g_live.registered || live_snap_locked()->contacts_generation == 0U || generation != live_snap_locked()->contacts_generation) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (index >= live_snap_locked()->device_count) {
        live_lock_release();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    xiaotai_ui_contact_t copy = {0};
    copy.video_dir = live_video_direction(live_dial_video_locked(XIAOTAI_UI_VIDEO_DIAL, index));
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
    if (!g_live.registered || live_snap_locked()->contacts_generation == 0U ||
        book_generation != live_snap_locked()->contacts_generation) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    for (uint16_t i = 0U; i < live_snap_locked()->device_count; ++i) {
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
    if (!g_live.registered || live_snap_locked()->room.state != XIAOTAI_UI_SESSION_ACTIVE ||
        live_snap_locked()->room.generation != room_generation) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (!live_snap_locked()->room_created_locally || g_live.room.local_password[0] == '\0') {
        live_lock_release();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    memcpy(out->digits, g_live.room.local_password, sizeof(out->digits));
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
    if (g_live_variant.account == ACCOUNT_REVOKED) live_ota_session_locked(session);
    if (g_live.cloud_session != session) g_live_variant.account_epoch = live_alloc_gen_locked();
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
    g_live.view.playback_disabled = !capable;
    live_lock_release();
}

void xiaotai_live_set_media(const xiaotai_live_media_ops_t *ops)
{
    xiaotai_media_video_capabilities_t caps = {0};
    if (ops && ops->get_video_capabilities) (void)ops->get_video_capabilities(&caps);
    live_lock_acquire();
    g_live.caps = caps;
    if (ops) {
        g_live_variant.media_ops = *ops;
        g_live.has_custom_media = true;
    } else {
        memset(&g_live_variant.media_ops, 0, sizeof g_live_variant.media_ops);
        g_live.has_custom_media = false;
    }
    if (g_live.registered) live_publish_locked();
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
    if (hooks) g_live_variant.system_hooks = *hooks;
    else memset(&g_live_variant.system_hooks, 0, sizeof g_live_variant.system_hooks);
    if (g_live.registered) live_publish_locked();
    live_lock_release();
}

void xiaotai_live_notify_system_reset_failed(void)
{
    live_lock_acquire();
    if (g_live.registered && !g_live.ai.io_stopping && g_live.system_action == SYS_FACTORY_RESET) {
        g_live.system_action = system_finish(g_live.system_action, SYS_FACTORY_RESET);
        live_view_count_last_failures_locked();
        live_publish_locked();
    }
    live_lock_release();
    live_sess_schedule_passive_view_reconcile();
}

void xiaotai_live_set_handover_defer(bool defer)
{
    live_lock_acquire();
    g_live.call.handover_defer = defer;
    live_lock_release();
}

void xiaotai_live_set_ai_connect_timeout_ms(uint32_t timeout_ms)
{
    live_lock_acquire();
    g_live.ai.connect_timeout_ms = timeout_ms;
    live_lock_release();
}

void xiaotai_live_set_ai_handshake_timeout_ms(uint32_t timeout_ms)
{
    live_lock_acquire();
    g_live.ai.handshake_timeout_ms = timeout_ms;
    live_lock_release();
}

xiaotai_err_t xiaotai_live_set_device_id(const char *device_id)
{
    live_lock_acquire();
    if (strcmp(g_live.device_id, device_id ? device_id : ""))
        g_live_variant.account_epoch = live_alloc_gen_locked();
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
    if (g_live.ai.transfer == AI_DRAIN) {
        g_live.ai.transfer = AI_FREE;
        xiaotai_live_wipe(&g_live.ai.handoff, sizeof g_live.ai.handoff);
    }
    if (g_live.ai.transfer == AI_REPLY) {
        g_live.ai.handoff_remote_ended = true;
        g_live.ai.handoff.kind = LIVE_AI_HANDOFF_NONE;
        xiaotai_live_wipe(&g_live.ai.handoff.wechat_contact, sizeof g_live.ai.handoff.wechat_contact);
        xiaotai_live_wipe(g_live.ai.handoff.room_code, sizeof g_live.ai.handoff.room_code);
        xiaotai_live_wipe(g_live.ai.handoff.room_password, sizeof g_live.ai.handoff.room_password);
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
    live_sess_drop_online_rings_locked();
    g_live.contacts_refresh = 0U;
    g_live.room.assignment_version = 0;
    live_view_clear_book_locked();
    g_live.wechat_entry_count = 0U;
    wipe_wechat_routes_locked();
    g_live.left_out_devices.count = 0U;
    g_live.has_wechat = false;
    g_live.guide = 0;
    live_view_rebind_recent_locked();
}

/* Wi-Fi and the cloud login come back in either order, and a ringing call needs both. */
static void note_link_back_locked(void)
{
    if (g_live.net_connected && g_live.cloud_online) g_live.call.link_deadline_us = 0;
}

xiaotai_err_t xiaotai_live_set_online(bool online, uint64_t online_generation)
{
    const bool cloud_ok = online && online_generation != 0U;
    live_lock_acquire();
    if (cloud_ok && g_live_variant.account == ACCOUNT_REVOKED) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    const bool changed = g_live.cloud_online != cloud_ok || g_live.online_gen != (cloud_ok ? online_generation : 0U);
    if (changed) {
        drop_online_data_locked();
        g_live.view.passive_retry_count = 0U;
        g_live.view.backoff_on_drain = false;
        g_live.view.passive_backoff_online_gen = 0U;
        cancel_ai_handoff_on_offline_locked();
    }
    /* Presence changes invalidate signal routes, not device room ownership. */
    if (cloud_ok) g_live_variant.login = online_generation;
    g_live.cloud_online = cloud_ok;
    g_live.online_gen = cloud_ok ? online_generation : 0U;
    note_link_back_locked();
    live_view_cloud_locked(cloud_ok);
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
    live_view_set_resident_locked(resident ? 1U : 0U);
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
    return g_live.registered && !g_live.ai.io_stopping && g_live.system_action != SYS_FACTORY_RESET &&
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

static bool same_video(xiaotai_cloud_service_peer_video a, xiaotai_cloud_service_peer_video b)
{
    return a.up_video == b.up_video && a.down_video == b.down_video;
}

#if XIAOTAI_FEATURE_WECHAT
/* Compare one normalized row at a time under the live lock. A successful
 * refresh rotates opaque routes even when the same people occupy every slot. */
static bool replace_wechat_locked(uint16_t index, const live_wechat_entry_t *next)
{
    live_wechat_entry_t *old = &g_live.wechats[index];
    const bool changed = strcmp(old->id, next->id) || strcmp(old->display_name, next->display_name) ||
                         old->video_capable != next->video_capable || !same_video(old->peer_video, next->peer_video) ||
                         old->bridge_up != next->bridge_up || old->bridge_down != next->bridge_down ||
                         old->legacy_first != next->legacy_first || old->has_opaque_ref != next->has_opaque_ref ||
                         (!next->id[0] && memcmp(&old->opaque_ref, &next->opaque_ref, sizeof next->opaque_ref));
    *old = *next;
    return changed;
}
#endif

static bool replace_device_locked(uint16_t index, const xiaotai_cloud_service_contact *item)
{
    live_device_entry_t *old = &g_live.devices[index];
    live_device_entry_t next = {
        .peer_video = item->peer_video, .online_known = item->online_known,
        .online = item->online_known && item->online,
    };
    strcpy(next.id, item->id);
    live_copy_utf8(next.name, sizeof next.name, item->name);
    const bool changed = strcmp(old->id, next.id) || strcmp(old->name, next.name) ||
                         old->online_known != next.online_known || old->online != next.online ||
                         !same_video(old->peer_video, next.peer_video);
    *old = next;
    return changed;
}

static uint64_t publish_book_locked(bool changed, uint16_t n, uint16_t total, bool has_wechat)
{
    changed |= n != g_live.wechat_entry_count || total != live_snap_locked()->wechat_count ||
               has_wechat != g_live.has_wechat;
    if (n < g_live.wechat_entry_count)
        xiaotai_live_wipe(g_live.wechats + n, (g_live.wechat_entry_count - n) * sizeof g_live.wechats[0]);
    g_live.wechat_entry_count = n;
    live_view_set_wechat_count_locked(total);
    g_live.has_wechat = has_wechat;
    g_live.contacts_refresh = 0U;
    g_live.guide = 0U;
    if (changed || !live_snap_locked()->contacts_generation) live_view_refresh_book_locked();
    live_publish_locked();
    return live_snap_locked()->contacts_generation;
}

#if XIAOTAI_FEATURE_WECHAT
/* The two provider arrays share platform order. The mixed list can end
 * before the route list. Never infer a missing ID from a name or a slot. */
static uint64_t publish_routes_locked(const xiaotai_cloud_service_contact *items, size_t count,
                                      const xiaotai_cloud_service_wechat_entry *entries, size_t routes,
                                      bool changed)
{
    size_t row = 0U;
    uint16_t n = 0U;
    g_live.left_out_wechats.count = 0U;
    xiaotai_live_wipe(&g_live.first_wechat, sizeof g_live.first_wechat);
    for (size_t i = 0U; i < routes; ++i) {
        if (n >= LIVE_MAX_WECHATS) {
            leave_out(&g_live.left_out_wechats, entries[i].name);
            continue;
        }
        live_wechat_entry_t next = {
            .opaque_ref = entries[i].ref, .peer_video = entries[i].peer_video,
            .has_opaque_ref = entries[i].ref.opaque[0] || entries[i].ref.opaque[1],
            .video_capable = entries[i].video_capable,
            .bridge_up = entries[i].video_capable ? entries[i].bridge_up : 0,
            .bridge_down = entries[i].video_capable ? entries[i].bridge_down : 0,
        };
        while (row < count && items[row].source != XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT) ++row;
        if (row < count) {
            if (memchr(items[row].id, 0, sizeof items[row].id)) strcpy(next.id, items[row].id);
            ++row;
        }
        live_copy_utf8(next.display_name, sizeof next.display_name, entries[i].name);
        changed |= replace_wechat_locked(n++, &next);
    }
    return publish_book_locked(changed, n, n, n > 0U);
}
#endif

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
    g_live.left_out_devices.count = 0U;
    g_live.left_out_wechats.count = 0U;
    uint16_t devices = 0U;
    uint16_t wechat = 0U;
#if XIAOTAI_FEATURE_WECHAT
    uint16_t wechat_entries = 0U;
#endif
    uint16_t skipped = 0U;
    uint16_t dropped = 0U;
    bool changed = false;
#if XIAOTAI_FEATURE_WECHAT
    const bool has_first_wx = stats && stats->has_first_wechat;
    if (!refresh) {
        if (has_first_wx) {
            /* Compare the private route separately from the display name,
             * which can fall back to the first row below. */
            changed = memcmp(&g_live.first_wechat, &stats->first_wechat,
                             offsetof(xiaotai_cloud_service_voip_contact, name)) != 0;
            g_live.first_wechat = stats->first_wechat;
        } else {
            xiaotai_live_wipe(&g_live.first_wechat, sizeof g_live.first_wechat);
        }
    }
#endif

    for (size_t i = 0U; i < count; ++i) {
        const bool id_ok = items[i].id[0] && memchr(items[i].id, 0, sizeof items[i].id);
        if (items[i].source == XIAOTAI_CLOUD_SERVICE_CONTACT_WECHAT) {
#if XIAOTAI_FEATURE_WECHAT
            ++wechat;
            if (!id_ok) ++skipped;
            if (refresh) continue;
            if (id_ok && wechat_entries >= LIVE_MAX_WECHATS) {
                leave_out(&g_live.left_out_wechats, items[i].name);
                ++dropped;
            } else if (id_ok) {
                live_wechat_entry_t next = {
                    .legacy_first = wechat == 1U && has_first_wx,
                    .peer_video = items[i].peer_video, .video_capable = true,
                };
                strcpy(next.id, items[i].id);
                if (next.legacy_first && !g_live.first_wechat.name[0])
                    live_copy_utf8(g_live.first_wechat.name, sizeof g_live.first_wechat.name, items[i].name);
                live_copy_utf8(next.display_name, sizeof next.display_name,
                               next.legacy_first ? g_live.first_wechat.name : items[i].name);
                changed |= replace_wechat_locked(wechat_entries++, &next);
            }
#endif

        } else if (items[i].source == XIAOTAI_CLOUD_SERVICE_CONTACT_DEVICE && id_ok) {
            if (devices < LIVE_MAX_DEVICES) {
                changed |= replace_device_locked(devices++, &items[i]);
            } else {
                leave_out(&g_live.left_out_devices, items[i].name);
                ++dropped;
            }
        } else {
            ++skipped;
        }
    }
#if XIAOTAI_FEATURE_WECHAT
    if (wechat_entries == 0U && has_first_wx) {
        live_wechat_entry_t first = {.legacy_first = true, .video_capable = true};
        live_copy_utf8(first.display_name, sizeof first.display_name, stats->first_wechat.name);
        changed |= replace_wechat_locked(wechat_entries++, &first);
    }
#endif

    const uint16_t previous = live_snap_locked()->device_count;
    changed |= devices != previous;
    if (devices < previous) memset(g_live.devices + devices, 0, (previous - devices) * sizeof g_live.devices[0]);
    live_view_set_device_count_locked(devices);
    /* The ticketed provider fills a mixed buffer of 64 without forwarding
     * its overflow stats. Exactly full cannot prove absence either. */
    const bool partial = dropped || skipped ||
        (stats && (stats->dropped || stats->count > count || stats->devices > devices)) ||
#if XIAOTAI_FEATURE_WECHAT
        (stats && stats->wechat != wechat_entries) ||
        (refresh && (wx_count != wechat || wx_count > LIVE_MAX_WECHATS)) ||
#endif
        (refresh && count >= 64U);
    const live_book_state_t book = partial ? LIVE_BOOK_PARTIAL : LIVE_BOOK_COMPLETE;
    changed |= g_live.contact_identity.book != book;
    g_live.contact_identity.book = book;
#if XIAOTAI_FEATURE_WECHAT
    const uint64_t book_gen = refresh ? publish_routes_locked(items, count, entries, wx_count, changed)
                                      : publish_book_locked(changed, wechat_entries,
                                                            stats ? (uint16_t)stats->wechat : wechat, has_first_wx);
#else
    const uint64_t book_gen = publish_book_locked(changed, 0, 0, false);
#endif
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

/* Keep readiness independent of the admitted ticket. Completion, failed
 * admission and preemption must never re-arm the current AP round. */
static bool guide_transition_locked(void)
{
    const xiaotai_ui_snapshot_t *s = live_snap_locked();
    const bool ready = s->provisioning == XIAOTAI_UI_SETUP_WAITING && s->setup_name[0] && s->setup_address[0];
    if (ready == (g_live.ap_guide != AP_GUIDE_OFF)) return false;
    g_live.ap_guide = ready ? AP_GUIDE_PENDING : AP_GUIDE_OFF;
    return g_live_variant.system_hooks.on_local_guide || g_live.guide_request;
}

static void guide_update_owner(void *ctx)
{
    (void)ctx;
    live_lock_acquire();
    if (g_live.ai.io_stopping || g_live.ap_guide == AP_GUIDE_ISSUED) {
        live_lock_release();
        return;
    }
    ++g_sess.view_depth;
    const bool start = g_live.ap_guide == AP_GUIDE_PENDING;
    const xiaotai_live_system_hooks_t hooks = g_live_variant.system_hooks;
    if (start) g_live.ap_guide = AP_GUIDE_ISSUED;
    live_lock_release();

    if (live_guide_cancel_owner() != GUIDE_PENDING && start && hooks.on_local_guide) {
        const uint64_t id = live_next_prompt_generation();
        const xiaotai_err_t err = hooks.on_local_guide(XIAOTAI_LIVE_GUIDE_AP_PROVISIONING, id, hooks.ctx);
        if (err) {
            XIAOTAI_LOGW(LIVE_BIZ_TAG, "AP guide unavailable (%d)", (int)err);
        } else {
            /* Reset can seal the session while admission runs unlocked.
             * Fence the queued step before yielding the owner or the view. */
            live_lock_acquire();
            const bool retire = g_live.ai.io_stopping || g_live.ap_guide != AP_GUIDE_ISSUED;
            if (retire) g_sess.guide_retiring = id;
            else g_live.guide_request = id;
            live_lock_release();
            if (retire) live_guide_cancel_owner();
        }
    }
    live_sess_leave_operation();
}

static void guide_update(bool changed)
{
    if (!changed) return;
    if (xiaotai_on_owner()) guide_update_owner(NULL);
    else if (xiaotai_run(guide_update_owner, NULL)) XIAOTAI_LOGW(LIVE_BIZ_TAG, "AP guide dispatch failed");
}

xiaotai_err_t xiaotai_live_set_setup(uint8_t state, const char *ap_name, const char *address)
{
    if (state > XIAOTAI_UI_SETUP_DONE) return XIAOTAI_ERR_INVALID_ARG;
    live_lock_acquire();
    live_view_setup_locked(state, ap_name, address, XIAOTAI_LIVE_NET_FAULT_NONE);
    const bool transition = guide_transition_locked();
    live_publish_locked();
    live_lock_release();
    guide_update(transition);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_set_wechat_entries(const xiaotai_cloud_service_wechat_entry *entries, size_t count)
{
    if (count > 0U && !entries) return XIAOTAI_ERR_INVALID_ARG;
#if XIAOTAI_FEATURE_WECHAT
    live_lock_acquire();
    /* Route-only updates do not establish a complete set of stable IDs. */
    if (g_live.contact_identity.book != LIVE_BOOK_UNAVAILABLE)
        g_live.contact_identity.book = LIVE_BOOK_PARTIAL;
    publish_routes_locked(NULL, 0U, entries, count, false);
    live_lock_release();
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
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

        net.setup_name[sizeof net.setup_name - 1U] = '\0';
        net.setup_address[sizeof net.setup_address - 1U] = '\0';
        const bool link_ready = net.up && net.ipv4;
        live_lock_acquire();
        const bool link_changed = g_live.net_connected != link_ready;
        const bool setup_changed = live_view_setup_locked(net.provisioning, net.setup_name, net.setup_address,
                                                          net.net_fault);
        if (!link_changed && !setup_changed && (link_ready || !g_live.cloud_online)) {
            live_lock_release();
            return XIAOTAI_OK;
        }
        g_live.net_connected = link_ready;
        if (!link_ready) {
            g_live.cloud_online = false;
            g_live.online_gen = 0U;
            cancel_ai_handoff_on_offline_locked();
            drop_online_data_locked();
        }
        note_link_back_locked();
        /* Local Wi-Fi/IPv4 connectivity NEVER masquerades as cloud MQTT online. */
        live_view_set_online_locked((link_ready && g_live.cloud_online) ? 1U : 0U);
        const uint8_t cloud_now = live_snap_locked()->online;
        const bool transition = guide_transition_locked();
        live_publish_locked();
        live_lock_release();
        guide_update(transition);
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
    live_view_set_online_locked((net.online && g_live.cloud_online) ? 1U : 0U);
    live_view_setup_locked(net.setup_state, net.setup_name, net.setup_address, XIAOTAI_LIVE_NET_FAULT_NONE);
    const bool transition = guide_transition_locked();
    live_publish_locked();
    live_lock_release();
    guide_update(transition);
    live_sess_schedule_passive_view_reconcile();
    if (link_lost) live_session_on_link_lost();
    return XIAOTAI_OK;
}
