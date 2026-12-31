// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/product_policy.h"

#if defined(__has_include)
#if __has_include("xiaotai_selected_policy.h")
#include "xiaotai_selected_policy.h"
#define HAS_GENERATED_POLICY 1
#elif defined(XIAOTAI_BRANDING_POLICY_HEADER)
#if __has_include(XIAOTAI_BRANDING_POLICY_HEADER)
/* A standalone panel may own the classifier and the generated product header. */
#include XIAOTAI_BRANDING_POLICY_HEADER
#define HAS_GENERATED_POLICY 1
#endif
#endif
#endif

#ifndef HAS_GENERATED_POLICY
/* Standalone builds have no generated product or extra link dependencies. */
static const xiaotai_product_policy_t g_xiaotai_product_policy = {0};
#endif

#include <string.h>
#include "xiaotai/key_gesture.h"

static inline uint32_t rescue_hold_ms(void)
{
    uint32_t ms = g_xiaotai_product_policy.interaction.rescue_key.hold_ms;
    return ms >= 5000 && ms <= 30000 ? ms : XIAOTAI_DEFAULT_RESCUE_HOLD_MS;
}

#define KEY_TIME(field, fallback) (g_xiaotai_product_policy.interaction.key_timings.field ? \
    g_xiaotai_product_policy.interaction.key_timings.field : (fallback))

static inline const xiaotai_key_binding_rule_t *binding(xiaotai_key_ctx_t ctx, xiaotai_key_id_t key,
                                                         xiaotai_key_gesture_kind_t kind)
{
    static const char *const states[] = {"idle", "ai", "ringing", "in_call", "room_active",
                                         "room_connecting", "bind_confirm", "provisioning"};
    static const char *const keys[] = {"main", "vol_up", "vol_down", "ptt", "call", "aux1", "aux2"};
    static const char *const gestures[] = {NULL, "short", "double", "long", "hold", "hold"};
    if ((unsigned)ctx >= sizeof states / sizeof *states || (unsigned)key >= XIAOTAI_KEY_ID_COUNT ||
        !kind || (unsigned)kind >= sizeof gestures / sizeof *gestures) return NULL;
    const xiaotai_interaction_policy_t *p = &g_xiaotai_product_policy.interaction;
    if (!p->key_bindings) return NULL;
    for (size_t i = 0; i < p->key_binding_count; ++i) {
        const xiaotai_key_binding_rule_t *r = &p->key_bindings[i];
        if (r->state && r->key && r->gesture && !strcmp(states[ctx], r->state) && !strcmp(keys[key], r->key) &&
            !strcmp(gestures[kind], r->gesture)) return r;
    }
    return NULL;
}

/* Bindings which need the owner's existing projection, release retry or
 * cooldown must go back through that owner with the original edge identity.
 * A zero policy never enables shortcuts or changes the PTT threshold. */
typedef struct {
    bool first_audio;
    bool interrupt;
    bool room_ptt;
} key_action_policy_t;

static inline key_action_policy_t key_actions(const xiaotai_key_binding_rule_t *rule)
{
    if (!rule || !rule->action) return (key_action_policy_t){.first_audio = false};
    return (key_action_policy_t){
        .first_audio = !strcmp(rule->action, "call_first_audio"),
        .interrupt = !strcmp(rule->action, "ai_interrupt"),
        .room_ptt = !strcmp(rule->action, "room_ptt"),
    };
}

/* An absent binding preserves the default. An explicit null or another
 * action must never acquire or prolong a room microphone hold. */
static inline bool room_ptt_binding(xiaotai_key_ctx_t ctx, xiaotai_key_id_t id,
                                    const xiaotai_key_binding_rule_t *hold)
{
    return ctx == XIAOTAI_KEY_CTX_ROOM_ACTIVE && (id == XIAOTAI_KEY_ID_MAIN || id == XIAOTAI_KEY_ID_PTT) &&
           (!hold || key_actions(hold).room_ptt);
}

static inline bool immediate_ptt(xiaotai_key_ctx_t ctx, xiaotai_key_id_t id)
{
    if (ctx != XIAOTAI_KEY_CTX_ROOM_ACTIVE) return false;
    if (id != XIAOTAI_KEY_ID_MAIN && id != XIAOTAI_KEY_ID_PTT) return false;
    const xiaotai_key_binding_rule_t *hold = binding(ctx, id, XIAOTAI_KEY_GESTURE_HOLD_START);
    if (!room_ptt_binding(ctx, id, hold)) return false;
    if (id == XIAOTAI_KEY_ID_PTT) return true;
    const xiaotai_key_binding_rule_t *twice = binding(ctx, id, XIAOTAI_KEY_GESTURE_DOUBLE);
    return hold && twice && !twice->action;
}

static inline bool owner_gesture(xiaotai_key_ctx_t ctx, xiaotai_key_gesture_event_t ev,
                                 const xiaotai_key_binding_rule_t *rule)
{
    const key_action_policy_t actions = key_actions(rule);
    const bool main = ev.key == XIAOTAI_KEY_ID_MAIN;
    if (main && ev.kind == XIAOTAI_KEY_GESTURE_DOUBLE &&
        (ctx == XIAOTAI_KEY_CTX_IDLE || ctx == XIAOTAI_KEY_CTX_AI))
        return actions.first_audio;
    if (ctx == XIAOTAI_KEY_CTX_IDLE && ev.key == XIAOTAI_KEY_ID_CALL && ev.kind == XIAOTAI_KEY_GESTURE_SHORT)
        return actions.first_audio;
    if (ctx == XIAOTAI_KEY_CTX_AI && main && ev.kind == XIAOTAI_KEY_GESTURE_SHORT)
        return actions.interrupt;
    if (ev.kind == XIAOTAI_KEY_GESTURE_HOLD_START || ev.kind == XIAOTAI_KEY_GESTURE_HOLD_END)
        return room_ptt_binding(ctx, ev.key, rule) || !rule;
    return !rule;
}

#ifdef HAS_GENERATED_POLICY
#include "xiaotai/framework.h"
#include "xiaotai/ui_contract.h"

/* Explicit overrides consume their gesture even when the queue is busy.
 * Never fall through to a different default action on failure. */
static inline void dispatch_binding(const char *action, xiaotai_key_gesture_kind_t kind)
{
    if (!action) return;
    const bool release = kind == XIAOTAI_KEY_GESTURE_HOLD_END;
    if (!strncmp(action, "custom:", 7)) {
        xiaotai_args_t args = {.value = 0};
        const size_t n = strlen(action + 7);
        if (!release && n && n < sizeof args.text) {
            memcpy(args.text, action + 7, n + 1);
            (void)xiaotai_event_emit("product.custom_action", &args, NULL, 0);
        }
        return;
    }
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    if (xiaotai_ui_snapshot(&snap)) return;
    xiaotai_ui_request_t req = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof req};
    if (!strcmp(action, "room_ptt") && (release || kind == XIAOTAI_KEY_GESTURE_HOLD_START)) {
        req.action = release ? XIAOTAI_UI_ROOM_LISTEN : XIAOTAI_UI_ROOM_TALK;
        req.generation = snap.room.generation;
    } else if (release) return;
    else if (!strcmp(action, "call_answer") || !strcmp(action, "call_reject") || !strcmp(action, "call_hangup")) {
        req.action = !strcmp(action, "call_answer") ? XIAOTAI_UI_ANSWER :
                     !strcmp(action, "call_reject") ? XIAOTAI_UI_REJECT : XIAOTAI_UI_HANGUP;
        req.generation = snap.call.generation;
    } else if (!strcmp(action, "ai_start") || !strcmp(action, "ai_talk")) req.action = XIAOTAI_UI_AI_START;
    else if (!strcmp(action, "ai_stop")) {
        req.action = XIAOTAI_UI_AI_STOP;
        req.generation = snap.ai.generation;
    } else if (!strcmp(action, "room_join")) req.action = XIAOTAI_UI_ROOM_JOIN_ASSIGNED;
    else if (!strcmp(action, "room_leave")) {
        req.action = XIAOTAI_UI_ROOM_LEAVE;
        req.generation = snap.room.generation;
    } else if (!strcmp(action, "bind_confirm")) {
        req.action = XIAOTAI_UI_BIND_CONFIRM;
        req.generation = snap.binding.generation;
    } else if (!strcmp(action, "reprovision")) req.action = XIAOTAI_UI_REPROVISION;
    else return;
    (void)xiaotai_ui_post(&req);
}
#endif
