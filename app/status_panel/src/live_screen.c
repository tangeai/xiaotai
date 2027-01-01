// SPDX-License-Identifier: MIT
#include "live_screen_internal.h"
#include "../../ui_themes/ai_start_notice.h"
#include "xiaotai/product_policy.h"
#if defined(XIAOTAI_BRANDING_POLICY_HEADER) && defined(__has_include)
#if !__has_include(XIAOTAI_BRANDING_POLICY_HEADER)
#undef XIAOTAI_BRANDING_POLICY_HEADER
#endif
#endif
#ifdef XIAOTAI_BRANDING_POLICY_HEADER
#include XIAOTAI_BRANDING_POLICY_HEADER
#else
/* Standalone builds without a generated manifest use the zero policy. */
static const xiaotai_product_policy_t g_xiaotai_product_policy = {0};
#endif

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/key_gesture.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/os.h"

#define VOLUME_STEP 10U

/* The quad-state linker mapping selects live_screen:s_ui_app_screen by object and symbol. */
static xiaotai_live_screen_t s_ui_app_screen;

xiaotai_live_screen_t *panel_live_app_screen(void)
{
    return &s_ui_app_screen;
}

#if PANEL_PHONE
static bool call_answerable(const xiaotai_ui_call_t *call)
{
    return call->ringing != 0U && call->state <= XIAOTAI_UI_CALL_RINGING;
}
#endif

static bool remote_unbind(const xiaotai_ui_snapshot_t *snap)
{
    return snap->bind_reason == XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND &&
           (snap->binding.state == XIAOTAI_UI_UNBOUND ||
            (snap->binding.state == XIAOTAI_UI_BIND_WAITING && !snap->binding.code[0]));
}

/* For a local cancellation generation 0 has not started binding yet. */
static bool binding_cancelled(const xiaotai_ui_binding_t *binding)
{
    return binding->state == XIAOTAI_UI_UNBOUND && binding->generation != 0U;
}

static bool binding_is_foreground(const xiaotai_ui_binding_t *binding)
{
    const uint8_t state = binding->state;
    return state == XIAOTAI_UI_BIND_WAITING || state == XIAOTAI_UI_BIND_PENDING_CONFIRM ||
           state == XIAOTAI_UI_BIND_SAVING || state == XIAOTAI_UI_BIND_SAVE_FAILED ||
           state == XIAOTAI_UI_BIND_FAILED || binding_cancelled(binding);
}

static void build_title(xiaotai_live_screen_view_t *v, unsigned cols, const char *network)
{
    const xiaotai_branding_policy_t *brand = &g_xiaotai_product_policy.branding;
    const char *name = brand->display_name;
    if (!name || !*name) {
        snprintf(v->title, sizeof v->title, "%s%s", cols >= 20U ? "XIAOTAI 3.0  " : "", network);
        return;
    }
    if (panel_live_compact_text(name)) {
        if (strlen(name) + 2 + strlen(network) <= cols) {
            const size_t n = strlen(name);
            memcpy(v->title, name, n);
            memcpy(v->title + n, "  ", 2);
            memcpy(v->title + n + 2, network, strlen(network) + 1);
            return;
        }
    } else if (cols >= 20U) {
        /* The 5x7 font can use the product's ASCII hotspot prefix as a
         * short label. Preserve the network status and version when they fit. */
        const char *alias = brand->ap_ssid_prefix;
        if (alias && panel_live_compact_text(alias)) {
            size_t n = strlen(alias);
            if (n && alias[n - 1] == '-') --n;
            if (n && n + 2 + strlen(network) <= cols) {
                const char *version = n + 6 + strlen(network) <= cols ? " 3.0" : "";
                snprintf(v->title, sizeof v->title, "%.*s%s  %s", (int)n, alias, version, network);
                return;
            }
        }
    }
    snprintf(v->title, sizeof v->title, "%s", network);
}

const char *panel_live_bind_base_url(void)
{
    return g_xiaotai_product_policy.branding.bind_base_url;
}

static void build_compact_view(const xiaotai_live_screen_t *s, const xiaotai_ui_snapshot_t *snap,
                               xiaotai_live_screen_view_t *v)
{
    const char *network = snap->no_memory ? "LOW MEM" : snap->online ? "ONLINE" : "OFFLINE";
    build_title(v, panel_live_text_columns(s->config.width), network);
    if (snap->provisioning != XIAOTAI_UI_SETUP_OFF && !remote_unbind(snap)) {
        const char *status = "WI-FI SETUP";
        switch (snap->provisioning) {
        case XIAOTAI_UI_SETUP_CONNECTING: status = "WI-FI CONNECTING"; break;
        case XIAOTAI_UI_SETUP_REJECTED: status = "CHECK WI-FI SETTINGS"; break;
        case XIAOTAI_UI_SETUP_SAVING: status = "SAVING WI-FI"; break;
        case XIAOTAI_UI_SETUP_SAVE_FAILED: status = "SAVE FAILED - RETRY"; break;
        case XIAOTAI_UI_SETUP_DONE: status = "SAVED - RESTARTING"; break;
        default: break;
        }
        unsigned next = panel_live_wrap_lines(s, v, 0, 2, status);
        if (panel_live_compact_text(snap->setup_name)) next = panel_live_wrap_lines(s, v, next, 2, snap->setup_name);
        /* Keep the original address band when all three lines fit. */
        if (next < 3U && panel_live_text_columns(s->config.width) >= 16U) next = 3U;
        if (panel_live_compact_text(snap->setup_address)) panel_live_wrap_lines(s, v, next, XIAOTAI_LIVE_SCREEN_LINES, snap->setup_address);
    } else if (binding_is_foreground(&snap->binding) || remote_unbind(snap)) {
        if (remote_unbind(snap)) {
            v->remote_unbind = true;
            memcpy(v->lines[0].text, "设备已解绑，", sizeof "设备已解绑，");
            memcpy(v->lines[1].text, "正在获取", sizeof "正在获取");
            memcpy(v->lines[2].text, "绑定码", sizeof "绑定码");
            return;
        }
        const char *status = "BIND FAILED";
        switch (snap->binding.state) {
        case XIAOTAI_UI_UNBOUND: status = "BIND CANCELLED"; break;
        case XIAOTAI_UI_BIND_WAITING: status = "BIND CODE"; break;
        case XIAOTAI_UI_BIND_PENDING_CONFIRM: status = "PRESS TO CONFIRM"; break;
        case XIAOTAI_UI_BIND_SAVING: status = "SAVING IDENTITY"; break;
        case XIAOTAI_UI_BIND_SAVE_FAILED: status = "BIND SAVE FAILED"; break;
        default: break;
        }
        unsigned next = panel_live_wrap_lines(s, v, 0, 2, status);
        if (snap->binding.state == XIAOTAI_UI_BIND_WAITING) {
            const char *code = snap->binding.code;
            panel_live_wrap_lines(s, v, next, 1, code[0] ? code : "------");
            v->binding_code = strspn(code, "0123456789") == 6 && !code[6];
            if (v->binding_code && snap->bind_expiry_known) {
                if (snap->bind_remaining_s)
                    snprintf(v->lines[2].text, sizeof v->lines[2].text, "%" PRIu32 " S", snap->bind_remaining_s);
                else
                    memcpy(v->lines[2].text, "REFRESHING", sizeof "REFRESHING");
            }
        }
#if PANEL_PHONE
    } else if (snap->call.ringing || snap->call.state != XIAOTAI_UI_CALL_IDLE) {
        v->call_visible = true;
        const char *status = call_answerable(&snap->call) ? "INCOMING CALL" :
                             snap->call.state == XIAOTAI_UI_CALL_TALKING ? "IN CALL" : "CALL CONNECTING";
        const unsigned next = panel_live_wrap_lines(s, v, 0, 2, status);
        if (panel_live_compact_text(snap->call.peer)) panel_live_wrap_lines(s, v, next, 4, snap->call.peer);
#endif
#if XIAOTAI_FEATURE_ROOM
    } else if (snap->room.state != XIAOTAI_UI_SESSION_IDLE) {
        unsigned next = panel_live_wrap_lines(s, v, 0, 2, snap->ptt ? "ROOM TALK" : "ROOM");
        panel_live_wrap_lines(s, v, next, 1, snap->room_code);
#endif
#if XIAOTAI_FEATURE_AI_TALK
    } else if (snap->ai.state != XIAOTAI_UI_SESSION_IDLE) {
        v->ai_visible = true;
        const char *status = snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE ? "AI ACTIVE" :
                             snap->ai.state == XIAOTAI_UI_SESSION_ENDING ? "AI ENDING" : "AI CONNECTING";
        if (s->config.width == 128 && snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE) {
            if (snap->ai_phase == XIAOTAI_UI_AI_LISTENING) status = "AI LISTENING";
            if (snap->ai_phase == XIAOTAI_UI_AI_THINKING) status = "AI THINKING";
            if (snap->ai_phase == XIAOTAI_UI_AI_SPEAKING) status = "AI SPEAKING";
        }
        const unsigned next = panel_live_wrap_lines(s, v, 0, 2, status);
        if (panel_live_compact_text(snap->ai_text)) panel_live_wrap_lines(s, v, next, 5, snap->ai_text);
    } else if (s->ai_notice.reason) {
        panel_live_wrap_lines(s, v, 0, 1, AI_START_NOTICE_TITLE);
        panel_live_wrap_lines(s, v, 1, 1, ai_start_short_text(s->ai_notice.reason));
#endif
    } else {
        unsigned next = panel_live_wrap_lines(s, v, 0, 2, snap->binding.state == XIAOTAI_UI_BOUND ? "BOUND" : "NOT BOUND");
        (void)next;
#if XIAOTAI_FEATURE_AI_TALK
        if (snap->resident) panel_live_wrap_lines(s, v, next, 1, "AI IDLE");
#endif
        /* Include the minute in the existing dirty-frame key, never the seconds. */
        if (s->config.width == 128 && snap->binding.state == XIAOTAI_UI_BOUND) {
            xiaotai_clock_fields_t t;
            if (snap->time_synced && !xiaotai_clock_local(xiaotai_clock_unix_ms(), &t)) {
                snprintf(v->lines[2].text, sizeof v->lines[2].text, "%02u:%02u", t.hour, t.minute);
                snprintf(v->lines[3].text, sizeof v->lines[3].text, "%04d-%02u-%02u", t.year, t.month, t.day);
            } else {
                memcpy(v->lines[2].text, "--:--", sizeof "--:--");
            }
        }
    }
}

void panel_live_project(xiaotai_live_screen_t *screen, const xiaotai_ui_snapshot_t *snap,
                        xiaotai_live_screen_view_t *view)
{
    screen->last_snapshot = *snap;
    panel_live_filter(&screen->last_snapshot);
    if (!memchr(snap->binding.code, '\0', sizeof snap->binding.code))
        screen->last_snapshot.binding.code[0] = '\0';
#if XIAOTAI_FEATURE_AI_TALK
    ai_start_notice_update(&screen->ai_notice, &screen->last_snapshot, true, panel_live_monotonic_now_ms());
#endif
    build_compact_view(screen, &screen->last_snapshot, view);
}

static xiaotai_err_t adjust_volume(const xiaotai_ui_snapshot_t *snap, bool up, bool *acted)
{
    int next = snap->volume_percent + (up ? (int)VOLUME_STEP : -(int)VOLUME_STEP);
    if (next < 0) next = 0;
    if (next > 100) next = 100;
    if (snap->muted || next == snap->volume_percent) return XIAOTAI_OK;
    xiaotai_err_t err = panel_live_post_action(XIAOTAI_UI_SET_OUTPUT, 0, (uint16_t)next, snap->muted);
    if (acted && err == XIAOTAI_OK) *acted = true;
    return err;
}

#if XIAOTAI_FEATURE_AI_TALK
static xiaotai_err_t press_ai_key(const xiaotai_ui_snapshot_t *snap, bool *acted)
{
    /* Cancel a pending start through the same cooldown as other user exits.
     * Once connected, only interrupt speech and leave the session running. */
    if (snap->ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
        const xiaotai_err_t err = panel_live_end_by_user(XIAOTAI_UI_AI_STOP, snap->ai.generation, XIAOTAI_LIVE_KEY_PRESSED);
        if (!err && acted) *acted = true;
        return err;
    }
    if (snap->ai.state != XIAOTAI_UI_SESSION_ACTIVE || snap->ai_phase != XIAOTAI_UI_AI_SPEAKING ||
        !(snap->actions & (UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT))) return XIAOTAI_OK;
    const xiaotai_err_t err = panel_live_post_action(XIAOTAI_UI_AI_INTERRUPT, snap->ai.generation, 0U, 0U);
    if (!err && acted) *acted = true;
    return err;
}
#endif

xiaotai_err_t xiaotai_live_screen_key(xiaotai_live_screen_t *screen)
{
    if (!screen) return XIAOTAI_ERR_INVALID_ARG;
#if XIAOTAI_FEATURE_AI_TALK
    ui_notice_dismiss(&screen->ai_notice);
#endif
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = panel_live_snapshot(&snap);
    if (err != XIAOTAI_OK) return err;
    if (remote_unbind(&snap) || snap.binding.state == XIAOTAI_UI_BIND_WAITING) return XIAOTAI_OK;
    if (!snap.resident) return XIAOTAI_ERR_NOT_SUPPORTED;
#if PANEL_PHONE
    if (snap.call.ringing || snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        return panel_live_post_action(call_answerable(&snap.call) ? XIAOTAI_UI_ANSWER : XIAOTAI_UI_HANGUP, snap.call.generation,
                           0U, 0U);
    }
#endif
#if XIAOTAI_FEATURE_AI_TALK
    if (snap.ai.state != XIAOTAI_UI_SESSION_IDLE) return press_ai_key(&snap, NULL);
    return panel_live_post_action(XIAOTAI_UI_AI_START, 0U, 0U, 0U);
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

#if XIAOTAI_FEATURE_ROOM
static uint64_t s_ui_last_room_gen;
static uint64_t s_ui_room_hold_gen;
static uint64_t s_ui_room_press_gen;
#endif
static bool s_ui_app_foreground = true;
static bool s_ui_pending_release;
#if XIAOTAI_FEATURE_ROOM
static uint64_t s_ui_pending_release_gen;
#endif
static xiaotai_key_gesture_state_t s_ui_gesture;
#if PANEL_PHONE
static uint64_t s_ui_answered_gen; /* undeclared keys only: the call a press answered, and the latest press on it */
static uint32_t s_ui_answered_ms;
#endif

#if XIAOTAI_FEATURE_ROOM
static void clear_pending_release(void)
{
    s_ui_pending_release = false;
    s_ui_pending_release_gen = 0U;
}

static xiaotai_err_t post_room_listen_with_retry(uint64_t room_gen, bool *acted)
{
    if (room_gen == 0U) return XIAOTAI_OK;
    const xiaotai_err_t perr = panel_live_post_action(XIAOTAI_UI_ROOM_LISTEN, room_gen, 0U, 0U);
    if (perr == XIAOTAI_OK) {
        clear_pending_release();
        if (acted) *acted = true;
    } else if (perr == XIAOTAI_ERR_BUSY) {
        s_ui_pending_release = true;
        s_ui_pending_release_gen = room_gen;
    } else {
        clear_pending_release();
    }
    return perr;
}

static xiaotai_err_t service_pending_room_release(const xiaotai_ui_snapshot_t *snap, bool *acted)
{
    if (!s_ui_pending_release) return XIAOTAI_OK;
    if (snap->room.state != XIAOTAI_UI_SESSION_ACTIVE) {
        clear_pending_release();
        return XIAOTAI_OK;
    }
    if (s_ui_pending_release_gen != 0U && snap->room.generation != s_ui_pending_release_gen) {
        clear_pending_release();
        return XIAOTAI_OK;
    }
    if (s_ui_pending_release_gen == 0U && snap->ptt == 0U) {
        clear_pending_release();
        return XIAOTAI_OK;
    }
    return post_room_listen_with_retry(snap->room.generation, acted);
}

static void release_mic_on_background(xiaotai_live_screen_t *screen)
{
    const uint64_t held_gen = s_ui_room_hold_gen;
    xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = panel_live_snapshot(&snap);
    if (err != XIAOTAI_OK) {
        if (err == XIAOTAI_ERR_BUSY && !s_ui_pending_release) {
            uint64_t known_gen = held_gen;
            if (known_gen == 0U && screen && screen->last_snapshot.room.state == XIAOTAI_UI_SESSION_ACTIVE &&
                screen->last_snapshot.ptt != 0U) {
                known_gen = screen->last_snapshot.room.generation;
            }
            if (known_gen == 0U && s_ui_last_room_gen != 0U &&
                (screen == NULL || screen->last_snapshot.ptt != 0U)) {
                known_gen = s_ui_last_room_gen;
            }
            s_ui_pending_release = true;
            s_ui_pending_release_gen = known_gen;
        }
        s_ui_room_hold_gen = 0U;
        return;
    }
    s_ui_last_room_gen = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE) ? snap.room.generation : 0U;
    if (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE &&
        (snap.ptt || held_gen == snap.room.generation ||
         (s_ui_pending_release && (!s_ui_pending_release_gen || s_ui_pending_release_gen == snap.room.generation)))) {
        (void)post_room_listen_with_retry(snap.room.generation, NULL);
    } else {
        clear_pending_release();
    }
    s_ui_room_hold_gen = 0U;
}

void panel_live_retry_release(bool *acted)
{
    if (s_ui_pending_release) {
        xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
        if (panel_live_snapshot(&snap) == XIAOTAI_OK) {
            (void)service_pending_room_release(&snap, acted);
        }
    }
}
#endif

void panel_live_reset_keys(uint32_t declared_keys)
{
#if XIAOTAI_FEATURE_ROOM
    s_ui_last_room_gen = 0U;
    s_ui_room_hold_gen = 0U;
    s_ui_room_press_gen = 0U;
#endif
#if PANEL_PHONE
    s_ui_answered_gen = 0U;
#endif
    panel_live_reset_ended();
    s_ui_app_foreground = true;
    xiaotai_key_gesture_init(&s_ui_gesture, declared_keys);
#if XIAOTAI_FEATURE_ROOM
    clear_pending_release();
#endif
}

void panel_live_foreground(bool foreground, xiaotai_live_screen_t *screen)
{
    s_ui_app_foreground = foreground;
#if XIAOTAI_FEATURE_ROOM
    if (foreground) xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
    s_ui_room_press_gen = 0U;
    if (!foreground) release_mic_on_background(screen);
#else
    (void)screen;
#endif
}

#if PANEL_PHONE
/* Undeclared keys act on the press itself. The rest of a double click must not hang up the call it just answered. */
static xiaotai_err_t press_call(const xiaotai_ui_call_t *call, bool *acted)
{
    const uint32_t now_ms = panel_live_monotonic_now_ms();
    const bool answer = call_answerable(call);
    if (!answer && s_ui_answered_gen == call->generation &&
        (uint32_t)(now_ms - s_ui_answered_ms) < XIAOTAI_KEY_DOUBLE_WINDOW_MS) {
        s_ui_answered_ms = now_ms;
        return XIAOTAI_OK;
    }
    if (acted) *acted = true;
    const xiaotai_err_t err = answer ? panel_live_post_action(XIAOTAI_UI_ANSWER, call->generation, 0U, 0U)
                                     : panel_live_end_by_user(XIAOTAI_UI_HANGUP, call->generation, XIAOTAI_LIVE_KEY_PRESSED);
    if (answer && err == XIAOTAI_OK) {
        s_ui_answered_gen = call->generation;
        s_ui_answered_ms = now_ms;
    }
    return err;
}
#endif

static xiaotai_err_t dispatch_main_key(const xiaotai_live_screen_t *screen, uint32_t keys, bool *acted)
{
    const bool pressed = (keys & XIAOTAI_LIVE_KEY_PRESSED) != 0U;
#if XIAOTAI_FEATURE_ROOM
    const bool released = (keys & XIAOTAI_LIVE_KEY_RELEASED) != 0U;

    /* A fresh press immediately supersedes any stale pending release intent. */
    if (pressed && !released) {
        clear_pending_release();
    }
    if (!pressed && !released && !s_ui_pending_release) return XIAOTAI_OK;
#else
    (void)screen;
    if (!pressed) return XIAOTAI_OK;
#endif

    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = panel_live_snapshot(&snap);
    if (err != XIAOTAI_OK) {
#if XIAOTAI_FEATURE_ROOM
        if (released && err == XIAOTAI_ERR_BUSY) {
            /* Never discard KEY_RELEASED when snapshot read contends: retain
             * pending release locked to the last observed active room gen. */
            uint64_t known_gen = s_ui_last_room_gen;
            if (known_gen == 0U && screen != NULL && screen->drawn &&
                screen->last_snapshot.room.state == XIAOTAI_UI_SESSION_ACTIVE) {
                known_gen = screen->last_snapshot.room.generation;
            }
            s_ui_pending_release = true;
            s_ui_pending_release_gen = known_gen;
        }
#endif
        return err;
    }

#if XIAOTAI_FEATURE_ROOM
    s_ui_last_room_gen = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE) ? snap.room.generation : 0U;

    if (released || (!pressed && s_ui_pending_release)) {
        const bool is_retry = !released && s_ui_pending_release;
        if (snap.room.state != XIAOTAI_UI_SESSION_ACTIVE) {
            clear_pending_release();
            return XIAOTAI_OK;
        }
        if (is_retry && s_ui_pending_release_gen != 0U && snap.room.generation != s_ui_pending_release_gen) {
            /* Room changed generation: clear pending release, never affect new room. */
            clear_pending_release();
            return XIAOTAI_OK;
        }
        /* Never clear pending_release solely from transient snap.ptt == 0:
         * an earlier LISTEN1 + queued TALK2 in FIFO can momentarily show ptt==0
         * before TALK2 dequeues. Deliver one ROOM_LISTEN into FIFO to close. */
        const xiaotai_err_t perr = panel_live_post_action(XIAOTAI_UI_ROOM_LISTEN, snap.room.generation, 0U, 0U);
        if (perr == XIAOTAI_OK) {
            clear_pending_release();
            if (acted) *acted = true;
        } else if (perr == XIAOTAI_ERR_BUSY) {
            s_ui_pending_release = true;
            s_ui_pending_release_gen = snap.room.generation;
        } else {
            clear_pending_release();
        }
        return perr;
    }
#endif

    if (remote_unbind(&snap) || snap.binding.state == XIAOTAI_UI_BIND_WAITING) return XIAOTAI_OK;
    if (pressed && panel_live_drop_second_key(&snap, XIAOTAI_LIVE_KEY_PRESSED) == 0U) return XIAOTAI_OK;
#if XIAOTAI_FEATURE_ROOM
    if (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE && pressed) {
        const xiaotai_err_t perr = panel_live_post_action(XIAOTAI_UI_ROOM_TALK, snap.room.generation, 0U, 0U);
        if (perr == XIAOTAI_OK && acted) *acted = true;
        return perr;
    }
#endif
    if (!pressed) return XIAOTAI_OK;

    if (snap.binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM) {
        if (acted) *acted = true;
        return panel_live_post_action(XIAOTAI_UI_BIND_CONFIRM, snap.binding.generation, 0U, 0U);
    }
#if PANEL_PHONE
    if (snap.call.ringing || snap.call.state != XIAOTAI_UI_CALL_IDLE) return press_call(&snap.call, acted);
#endif
#if XIAOTAI_FEATURE_AI_TALK
    if (!snap.resident) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (snap.ai.state != XIAOTAI_UI_SESSION_IDLE) return press_ai_key(&snap, acted);
    if (acted) *acted = true;
    return panel_live_post_action(XIAOTAI_UI_AI_START, 0U, 0U, 0U);
#else
    return XIAOTAI_OK;
#endif
}

/* The binding page holds nothing a key could interrupt, except while saving.
 * A board with keys only has no other way out of it than retry, a new network or a reset. */
static bool binding_takes_keys(const xiaotai_ui_snapshot_t *snap)
{
    return snap->provisioning == XIAOTAI_UI_SETUP_OFF &&
           (snap->binding.state == XIAOTAI_UI_BIND_WAITING || snap->binding.state == XIAOTAI_UI_BIND_FAILED ||
            snap->binding.state == XIAOTAI_UI_BIND_SAVE_FAILED || binding_cancelled(&snap->binding));
}

static xiaotai_key_ctx_t snapshot_key_ctx(const xiaotai_ui_snapshot_t *snap)
{
    if (snap->provisioning != XIAOTAI_UI_SETUP_OFF) return XIAOTAI_KEY_CTX_PROVISIONING;
    if (binding_takes_keys(snap) || remote_unbind(snap)) return XIAOTAI_KEY_CTX_IDLE; /* the standby holds; see dispatch for clicks */
    if (snap->binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM) return XIAOTAI_KEY_CTX_BIND_CONFIRM;
    if (binding_is_foreground(&snap->binding)) return XIAOTAI_KEY_CTX_PROVISIONING;
#if PANEL_PHONE
    if (call_answerable(&snap->call)) return XIAOTAI_KEY_CTX_RINGING;
    if (snap->call.state != XIAOTAI_UI_CALL_IDLE) return XIAOTAI_KEY_CTX_IN_CALL;
#endif
#if XIAOTAI_FEATURE_ROOM
    if (snap->room.state == XIAOTAI_UI_SESSION_ACTIVE) return XIAOTAI_KEY_CTX_ROOM_ACTIVE;
    if (snap->room.state == XIAOTAI_UI_SESSION_CONNECTING) return XIAOTAI_KEY_CTX_ROOM_CONNECTING;
#endif
#if XIAOTAI_FEATURE_AI_TALK
    if (snap->ai.state != XIAOTAI_UI_SESSION_IDLE) return XIAOTAI_KEY_CTX_AI;
#endif
    return XIAOTAI_KEY_CTX_IDLE;
}

static xiaotai_err_t post_with_acted(uint8_t action, uint64_t generation, uint16_t value, uint8_t muted, bool *acted)
{
    const xiaotai_err_t err = panel_live_post_action(action, generation, value, muted);
    if (err == XIAOTAI_OK && acted) *acted = true;
    return err;
}

#if PANEL_PHONE || XIAOTAI_FEATURE_AI_TALK
static xiaotai_err_t end_by_key(uint8_t action, uint64_t generation, xiaotai_key_id_t key, bool *acted)
{
    const uint32_t edge = key == XIAOTAI_KEY_ID_CALL ? XIAOTAI_LIVE_KEY_CALL_PRESSED : XIAOTAI_LIVE_KEY_PRESSED;
    const xiaotai_err_t err = panel_live_end_by_user(action, generation, edge);
    if (err == XIAOTAI_OK && acted) *acted = true;
    return err;
}
#endif

#if XIAOTAI_FEATURE_WECHAT || XIAOTAI_FEATURE_CALL
static xiaotai_err_t dial_first_audio(const xiaotai_ui_snapshot_t *snap, bool *acted)
{
    if (!snap->contacts_generation || snap->view.state != XIAOTAI_UI_SESSION_IDLE) return XIAOTAI_OK;
#if XIAOTAI_FEATURE_WECHAT
    /* Only standby may use index zero on an empty book to request guidance. */
    const bool guide = !snap->device_count && snap->ai.state == XIAOTAI_UI_SESSION_IDLE;
    if ((snap->wechat_count || guide) && (snap->actions & (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL)))
        return post_with_acted(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap->contacts_generation, 0U, 0U, acted);
#endif
#if XIAOTAI_FEATURE_CALL
    if (!(snap->actions & (UINT64_C(1) << XIAOTAI_UI_DIAL))) return XIAOTAI_OK;
    for (uint16_t i = 0; i < snap->device_count; ++i) {
        xiaotai_ui_contact_t device = {0};
        const xiaotai_err_t err = xiaotai_ui_contact(snap->contacts_generation, i, &device);
        if (err) return err;
        if (!device.online_known || device.online)
            return post_with_acted(XIAOTAI_UI_DIAL, snap->contacts_generation, i, 0U, acted);
    }
#endif
    return XIAOTAI_OK;
}
#endif

static xiaotai_err_t dispatch_gesture_event(const xiaotai_ui_snapshot_t *snap, xiaotai_key_ctx_t ctx,
                                            const xiaotai_key_gesture_event_t *ev, bool *acted)
{
    switch (ev->kind) {
#if XIAOTAI_FEATURE_ROOM
    case XIAOTAI_KEY_GESTURE_HOLD_START: {
        if (!s_ui_app_foreground || snap->room.state != XIAOTAI_UI_SESSION_ACTIVE ||
            (s_ui_room_press_gen != 0U && s_ui_room_press_gen != snap->room.generation)) {
            xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
            return XIAOTAI_OK;
        }
        clear_pending_release();
        const xiaotai_err_t perr = post_with_acted(XIAOTAI_UI_ROOM_TALK, snap->room.generation, 0U, 0U, acted);
        s_ui_room_hold_gen = (perr == XIAOTAI_OK) ? snap->room.generation : 0U;
        return perr;
    }
    case XIAOTAI_KEY_GESTURE_HOLD_END: {
        const uint64_t hold_gen = s_ui_room_hold_gen;
        s_ui_room_hold_gen = 0U;
        if (snap->room.state != XIAOTAI_UI_SESSION_ACTIVE || hold_gen == 0U || snap->room.generation != hold_gen) {
            if (s_ui_pending_release &&
                (s_ui_pending_release_gen == 0U || s_ui_pending_release_gen == hold_gen)) {
                clear_pending_release();
            }
            return XIAOTAI_OK;
        }
        return post_room_listen_with_retry(hold_gen, acted);
    }
#endif
    case XIAOTAI_KEY_GESTURE_REPROVISION:
        return post_with_acted(XIAOTAI_UI_REPROVISION, 0U, 0U, 0U, acted);
    case XIAOTAI_KEY_GESTURE_FACTORY_RESET:
        return post_with_acted(XIAOTAI_UI_FACTORY_RESET, 0U, 0U, 0U, acted);
    default:
        break;
    }

    if (ev->key == XIAOTAI_KEY_ID_VOL_UP || ev->key == XIAOTAI_KEY_ID_VOL_DOWN) {
        if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT) {
            return adjust_volume(snap, ev->key == XIAOTAI_KEY_ID_VOL_UP, acted);
        }
        return XIAOTAI_OK;
    }

    if (remote_unbind(snap)) return XIAOTAI_OK;
    if (binding_takes_keys(snap)) {
        if (ev->key == XIAOTAI_KEY_ID_MAIN && ev->kind == XIAOTAI_KEY_GESTURE_SHORT &&
            snap->binding.state != XIAOTAI_UI_BIND_WAITING &&
            (!binding_cancelled(&snap->binding) || (snap->actions & (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY)))) {
            return post_with_acted(XIAOTAI_UI_BIND_RETRY, snap->binding.generation, 0U, 0U, acted);
        }
        return XIAOTAI_OK;
    }

    const bool main = ev->key == XIAOTAI_KEY_ID_MAIN;
    const bool single = ev->kind == XIAOTAI_KEY_GESTURE_SHORT;
    if (!main && ev->key != XIAOTAI_KEY_ID_CALL) return XIAOTAI_OK;
#if PANEL_PHONE
    if (ctx == XIAOTAI_KEY_CTX_RINGING) {
        if (single) return post_with_acted(XIAOTAI_UI_ANSWER, snap->call.generation, 0U, 0U, acted);
        if (ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE || ev->kind == XIAOTAI_KEY_GESTURE_LONG_700)
            return end_by_key(XIAOTAI_UI_REJECT, snap->call.generation, ev->key, acted);
    }
    if (ctx == XIAOTAI_KEY_CTX_IN_CALL && single)
        return end_by_key(XIAOTAI_UI_HANGUP, snap->call.generation, ev->key, acted);
#endif
#if XIAOTAI_FEATURE_WECHAT || XIAOTAI_FEATURE_CALL
    if (ctx == XIAOTAI_KEY_CTX_IDLE && ((main && ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE) || (!main && single)))
        return dial_first_audio(snap, acted);
#endif
    if (!main) return XIAOTAI_OK;
    if (ctx == XIAOTAI_KEY_CTX_BIND_CONFIRM && single)
        return post_with_acted(XIAOTAI_UI_BIND_CONFIRM, snap->binding.generation, 0U, 0U, acted);
#if XIAOTAI_FEATURE_AI_TALK
    if (ctx == XIAOTAI_KEY_CTX_AI) {
        if (ev->kind == XIAOTAI_KEY_GESTURE_LONG_700 ||
            (ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE && snap->ai.state == XIAOTAI_UI_SESSION_CONNECTING))
            return end_by_key(XIAOTAI_UI_AI_STOP, snap->ai.generation, ev->key, acted);
#if XIAOTAI_FEATURE_WECHAT || XIAOTAI_FEATURE_CALL
        if (ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE && snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE)
            return dial_first_audio(snap, acted);
#endif
        if (single) return press_ai_key(snap, acted);
    }
    if (ctx == XIAOTAI_KEY_CTX_IDLE && single) {
        if (!snap->resident) return XIAOTAI_ERR_NOT_SUPPORTED;
        return post_with_acted(XIAOTAI_UI_AI_START, 0U, 0U, 0U, acted);
    }
#endif
    return XIAOTAI_OK;
}

static xiaotai_err_t dispatch_explicit_keys(uint32_t declared_keys, uint32_t raw_keys, bool *acted)
{
    const uint32_t filtered = xiaotai_key_gesture_filter_keys(declared_keys, raw_keys);
    if (filtered == 0U && xiaotai_key_gesture_idle(&s_ui_gesture) && !s_ui_pending_release) {
        return XIAOTAI_OK;
    }

    const uint32_t now_ms = panel_live_monotonic_now_ms();
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = panel_live_snapshot(&snap);
    if (err != XIAOTAI_OK) {
        if (xiaotai_key_gesture_consume_busy(&s_ui_gesture, filtered, now_ms)) {
#if XIAOTAI_FEATURE_ROOM
            const uint64_t hold_gen = s_ui_room_hold_gen;
            s_ui_room_hold_gen = 0U;
            if (err == XIAOTAI_ERR_BUSY && hold_gen != 0U) {
                s_ui_pending_release = true;
                s_ui_pending_release_gen = hold_gen;
            }
#endif
        }
        return err;
    }

#if XIAOTAI_FEATURE_ROOM
    s_ui_last_room_gen = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE) ? snap.room.generation : 0U;

    /* Never let a room hold or <250ms residual press carried across a room
     * generation change or background state fire ROOM_TALK or release the new room's mic. */
    const bool room_active = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE);
    if (!s_ui_app_foreground || !room_active) {
        if (s_ui_room_hold_gen != 0U || s_ui_room_press_gen != 0U) {
            xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
            s_ui_room_hold_gen = 0U;
            s_ui_room_press_gen = 0U;
        }
    } else if ((s_ui_room_hold_gen != 0U && snap.room.generation != s_ui_room_hold_gen) ||
               (s_ui_room_press_gen != 0U && snap.room.generation != s_ui_room_press_gen)) {
        xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
        s_ui_room_hold_gen = 0U;
        s_ui_room_press_gen = 0U;
    }

    /* Always service a pending room release before spending another queue slot. */
    const xiaotai_err_t rerr = service_pending_room_release(&snap, acted);
    if (rerr != XIAOTAI_OK) {
        if (xiaotai_key_gesture_consume_busy(&s_ui_gesture, filtered, now_ms)) {
            const uint64_t hold_gen = s_ui_room_hold_gen;
            s_ui_room_hold_gen = 0U;
            if (rerr == XIAOTAI_ERR_BUSY && hold_gen != 0U && !s_ui_pending_release) {
                s_ui_pending_release = true;
                s_ui_pending_release_gen = hold_gen;
            }
        }
        return rerr;
    }

    const bool room_key_pressed =
        (filtered & (XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_PTT_PRESSED)) != 0U;
    if (room_active && room_key_pressed && s_ui_app_foreground &&
        !s_ui_gesture.slots[XIAOTAI_KEY_ID_MAIN].down &&
        !s_ui_gesture.slots[XIAOTAI_KEY_ID_PTT].down) {
        s_ui_room_press_gen = snap.room.generation;
    }
#endif

    const xiaotai_key_ctx_t ctx = snapshot_key_ctx(&snap);
    xiaotai_key_gesture_event_t events[XIAOTAI_KEY_EVENTS_MAX];
    const size_t n = xiaotai_key_gesture_step(&s_ui_gesture, panel_live_drop_second_key(&snap, filtered), now_ms, ctx, events,
                                              XIAOTAI_KEY_EVENTS_MAX);
#if XIAOTAI_FEATURE_ROOM
    if (!s_ui_gesture.slots[XIAOTAI_KEY_ID_MAIN].down &&
        !s_ui_gesture.slots[XIAOTAI_KEY_ID_PTT].down) {
        s_ui_room_press_gen = 0U;
    } else if (!s_ui_app_foreground && room_active) {
        xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
        s_ui_room_press_gen = 0U;
    }
#endif
    xiaotai_err_t first_err = XIAOTAI_OK;
    for (size_t i = 0U; i < n; ++i) {
        const xiaotai_err_t derr = dispatch_gesture_event(&snap, ctx, &events[i], acted);
        if (first_err == XIAOTAI_OK && derr != XIAOTAI_OK) first_err = derr;
    }
    return first_err;
}

xiaotai_err_t panel_live_key_edges(const xiaotai_live_screen_t *screen, uint32_t declared_keys,
                                   uint32_t keys, bool *acted)
{
    if ((declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) != 0U) {
        return dispatch_explicit_keys(declared_keys, keys, acted);
    }
    /* Legacy zero-initialized callers (declared_keys == 0U): preserve existing
     * main / vol_up / vol_down immediate edge behavior for zero regression. */
    /* Always service a pending room release before spending another queue slot. */
    xiaotai_err_t err = dispatch_main_key(screen, keys, acted);
    const bool up = (keys & XIAOTAI_LIVE_KEY_VOL_UP_PRESSED) != 0;
    const bool down = (keys & XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED) != 0;
    if (err != XIAOTAI_OK || up == down) return err;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    err = panel_live_snapshot(&snap);
    return err == XIAOTAI_OK ? adjust_volume(&snap, up, acted) : err;
}
