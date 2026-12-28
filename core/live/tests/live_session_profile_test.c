// SPDX-License-Identifier: MIT
/* Exercise the production request queue without starting a radio or a room. */
#include "call_internal.h"

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "live_local_queue.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void (*queued)(void *);
static void *argument;
static bool fail_schedule;
static unsigned submitted, resets, joins;
static bool owner_active, drop_tail;
bool __wrap_xiaotai_framework_active(void) { return owner_active; }
void __wrap_live_observation_reset_owner(void) { assert(!owner_active); ++resets; }
void __wrap_sound_worker_shutdown(void) { assert(resets == joins + 1); ++joins; }

xiaotai_err_t __wrap_xiaotai_run(void (*fn)(void *), void *ctx)
{
    if (owner_active) {
        owner_active = false;
        return drop_tail ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
    }
    if (fail_schedule) return XIAOTAI_ERR_NO_MEM;
    assert(fn && !queued);
    queued = fn;
    argument = ctx;
    return XIAOTAI_OK;
}

static void run_pending(void)
{
    void (*fn)(void *) = queued;
    queued = NULL;
    assert(fn);
    fn(argument);
}

static void no_profile(void)
{
    const unsigned char *bytes = (const unsigned char *)&g_live_variant.station_profile;
    assert(!g_live_variant.profile_pending);
    for (size_t k = 0; k < sizeof g_live_variant.station_profile; ++k) assert(!bytes[k]);
}

static xiaotai_err_t station(const xiaotai_ui_request_t *req, const xiaotai_ui_wifi_profile_t *p)
{
    no_profile();
    live_lock_acquire();
    assert(req->action == XIAOTAI_UI_WIFI_PROFILE && req->generation == live_view_locked()->station.list_revision);
    live_lock_release();
    assert(p && p->security == XIAOTAI_UI_WIFI_WPA2_PSK && !strcmp(p->ssid, "实验室"));
    if (!submitted) {
        assert(req->value == XIAOTAI_UI_WIFI_JOIN && !strcmp(p->password, "本地输入"));
    } else {
        assert(req->value == XIAOTAI_UI_WIFI_FORGET && p->confirm_current && !p->password[0]);
    }
    ++submitted;
    return XIAOTAI_OK;
}

static bool ota_held;
bool __wrap_live_ota_held_locked(void) { return ota_held; }

int main(void)
{
    assert(!live_preference_key(XIAOTAI_UI_SETTING_VOLUME));
    assert(!live_preference_key(XIAOTAI_UI_SETTING_SPEAKER_ENABLED));
    assert(!live_preference_key(XIAOTAI_UI_SETTING_VOICE_WAKE));
    assert(!strcmp(live_preference_key(XIAOTAI_UI_SETTING_MIC_ENABLED), "mic_enabled"));
    live_lock_acquire();
    g_sess.waiting_count = 1;
    g_sess.waiting[0].call.generation = 7;
    assert(live_has_waiting_call_locked(7));
    assert(!live_has_waiting_call_locked(8));
    g_sess.waiting[0].wechat = true;
    g_sess.waiting[0].voip.reason = 42;
    live_sess_voip_rejection_t expired = {0};
    assert(!live_call_expire_waiting_locked(8, &expired));
    assert(!expired.reason && live_has_waiting_call_locked(7));
    assert(live_call_expire_waiting_locked(7, &expired));
    assert(expired.reason == 42 && !live_has_waiting_call_locked(7));
    assert(!live_call_expire_waiting_locked(7, &expired));
    live_lock_release();
    xiaotai_ui_request_t mic = {.action = XIAOTAI_UI_CALL_MIC_TOGGLE, .generation = 9};
    live_lock_acquire();
    live_reserve_input_locked(&mic);
    live_lock_release();
    assert(g_live_variant.queued_mic == 9 && !g_live_variant.queued_camera);
    --mic.generation;
    live_finish_input_owner(&mic);
    assert(g_live_variant.queued_mic == 9);
    ++mic.generation;
    live_finish_input_owner(&mic);
    assert(!g_live_variant.queued_mic);

    g_live.registered = true;
    g_live_variant.system_hooks.station_submit = station;
    live_station_t initial = {.wifi = {.list_revision = 7, .current_security = XIAOTAI_UI_WIFI_WPA2_PSK},
                              .link = {.ssid = "实验室"}};
    live_lock_acquire();
    live_view_station_locked(&initial);
    live_view_set_actions_locked(UINT64_MAX); /* Invalid IDs must fail even before looking at the mask. */
    live_lock_release();
    xiaotai_ui_request_t req = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof req,
                                .action = XIAOTAI_UI_WIFI_PROFILE, .generation = 7,
                                .value = XIAOTAI_UI_WIFI_JOIN};
    xiaotai_ui_wifi_profile_t p = {.security = XIAOTAI_UI_WIFI_WPA2_PSK, .ssid = "实验室",
                                   .password = "本地输入"};
    assert(xiaotai_ui_post_external(&req) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_post_wifi_local(&req, NULL) == XIAOTAI_ERR_INVALID_ARG);
    p.password[sizeof p.password - 1] = 'Z';
    assert(xiaotai_ui_post_wifi_local(&req, &p) == XIAOTAI_ERR_INVALID_ARG);
    p.password[sizeof p.password - 1] = 0;
    req.action = UINT8_MAX;
    assert(xiaotai_ui_post(&req) == XIAOTAI_ERR_INVALID_ARG);
    req.action = XIAOTAI_UI_WIFI_SCAN;
    req.generation = req.value = 0;
    assert(xiaotai_ui_post_external(&req) == XIAOTAI_ERR_NOT_ALLOWED);
    assert(xiaotai_ui_post_wifi_local(&req, &p) == XIAOTAI_ERR_INVALID_ARG);
    req.action = XIAOTAI_UI_AI_INTERRUPT;
    req.generation = 4;
    live_lock_acquire();
    live_view_set_ai_generation_locked(5);
    live_lock_release();
    assert(xiaotai_ui_post_external(&req) == XIAOTAI_ERR_INVALID_STATE);
    req.action = XIAOTAI_UI_WIFI_PROFILE;
    req.value = XIAOTAI_UI_WIFI_JOIN;
    assert(xiaotai_ui_post_wifi_local(&req, &p) == XIAOTAI_ERR_INVALID_STATE);
    req.generation = 7;
    fail_schedule = true;
    assert(xiaotai_ui_post_wifi_local(&req, &p) == XIAOTAI_ERR_BUSY);
    assert(!queued && !g_live.q_count);
    no_profile();

    fail_schedule = false;
    assert(!xiaotai_ui_post_wifi_local(&req, &p));
    assert(xiaotai_ui_post_wifi_local(&req, &p) == XIAOTAI_ERR_BUSY);
    ++initial.wifi.list_revision;
    live_lock_acquire();
    live_view_station_locked(&initial);
    live_lock_release();
    run_pending();
    assert(!submitted && !g_live.q_count);
    no_profile();
    req.generation = initial.wifi.list_revision;
    /* A queued credential must be wiped when an update takes ownership
     * before dispatch. There must be no stale attempt after the hold. */
    assert(!xiaotai_ui_post_wifi_local(&req, &p));
    ota_held = true;
    run_pending();
    assert(!submitted && !queued && !g_live.q_count);
    no_profile();
    assert(xiaotai_ui_post_wifi_local(&req, &p) == XIAOTAI_ERR_BUSY);
    no_profile();
    ota_held = false;
    const uint64_t wifi = (UINT64_C(1) << XIAOTAI_UI_NETWORK_RETRY) |
        (UINT64_C(1) << XIAOTAI_UI_WIFI_SCAN) | (UINT64_C(1) << XIAOTAI_UI_WIFI_PROFILE);
    const uint64_t private_actions = (UINT64_C(1) << XIAOTAI_UI_ALERT_ARM) |
        (UINT64_C(1) << XIAOTAI_UI_ALERT_DISARM) | (UINT64_C(1) << XIAOTAI_UI_OBSERVE) |
        (UINT64_C(1) << XIAOTAI_UI_SOUND_CONTROL);
    live_lock_acquire();
    g_live_variant.account = ACCOUNT_REVOKED;
    g_live.system_action = SYS_REPROVISION;
    live_publish_locked();
    assert(!(live_snap_locked()->actions & wifi));
    g_live.system_action = SYS_IDLE;
    live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
    live_publish_locked();
    assert(!(live_snap_locked()->actions & wifi));
    live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
    live_publish_locked();
    assert((live_snap_locked()->actions & wifi) == wifi);
    assert(!(live_snap_locked()->actions & private_actions));
    live_lock_release();
    assert(!xiaotai_ui_post_wifi_local(&req, &p));
    xiaotai_live_wipe(&p, sizeof p);
    run_pending();
    assert(submitted == 1 && !g_live.q_count);
    no_profile();

    req.value = XIAOTAI_UI_WIFI_FORGET;
    strcpy(p.ssid, "实验室");
    p.security = XIAOTAI_UI_WIFI_WPA2_PSK;
    assert(xiaotai_ui_post_wifi_local(&req, &p) == XIAOTAI_ERR_NOT_ALLOWED);
    p.confirm_current = 1;
    assert(!xiaotai_ui_post_wifi_local(&req, &p));
    run_pending();
    assert(submitted == 2 && !queued && !g_live.q_count);
    no_profile();
    /* Simulate exit before admission, then exit after an accepted tail job
     * was discarded. Both paths must retire readers before joining sound. */
    for (unsigned i = 0; i < 2; ++i) {
        live_lock_acquire();
        g_live_variant.local_stopping = false;
        live_view_set_sound_locked(&(xiaotai_ui_sound_view_t){0});
        live_lock_release();
        drop_tail = i != 0;
        owner_active = true;
        live_local_shutdown();
        assert(!owner_active && joins == i + 1);
    }
    g_live_variant.queued_mic = 12;
    g_live_variant.inputs.call = 34;
    g_live_variant.station_profile = p;
    g_live_variant.profile_pending = true;
    xiaotai_live_reset();
    no_profile();
    assert(!g_live_variant.queued_mic && !g_live_variant.inputs.call && !g_live_variant.local_stopping);
    assert(!g_live_variant.system_hooks.station_submit);
    puts("wifi request queue: local input, stale list, rollback, secret lifetime and confirmation passed");
    return 0;
}
#endif /* XIAOTAI_LIVE_LOCAL_UI */
