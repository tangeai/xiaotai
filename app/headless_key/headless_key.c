// SPDX-License-Identifier: MIT
#include "headless_key.h"
#include "xiaotai/ui_contract.h"
#include <string.h>

static bool context(const xiaotai_ui_snapshot_t *ui, xiaotai_key_ctx_t *ctx)
{
    if (ui->provisioning != XIAOTAI_UI_SETUP_OFF ||
        (ui->binding.state != XIAOTAI_UI_UNBOUND && ui->binding.state != XIAOTAI_UI_BOUND) ||
        ui->room.state != XIAOTAI_UI_SESSION_IDLE || ui->view.state != XIAOTAI_UI_SESSION_IDLE) return false;
    if (ui->call.state != XIAOTAI_UI_CALL_IDLE) {
        if (!ui->call_is_wechat || ui->call.video || !ui->call.generation ||
            ui->call_video_dir != XIAOTAI_UI_CALL_VIDEO_NONE ||
            ui->call.video_dir != XIAOTAI_UI_CALL_VIDEO_NONE ||
            ui->call.state > XIAOTAI_UI_CALL_TALKING) return false;
        *ctx = ui->call.state == XIAOTAI_UI_CALL_RINGING ? XIAOTAI_KEY_CTX_RINGING : XIAOTAI_KEY_CTX_IN_CALL;
        return true;
    }
    if (ui->ai.state == XIAOTAI_UI_SESSION_IDLE) {
        *ctx = XIAOTAI_KEY_CTX_IDLE;
        return true;
    }
    *ctx = XIAOTAI_KEY_CTX_AI;
    return ui->ai.generation && (ui->ai.state == XIAOTAI_UI_SESSION_ACTIVE ||
                                 ui->ai.state == XIAOTAI_UI_SESSION_CONNECTING);
}

static xiaotai_err_t post(const xiaotai_ui_snapshot_t *ui, uint8_t action, uint64_t generation)
{
    if (!(ui->actions & (UINT64_C(1) << action))) return XIAOTAI_OK;
    const xiaotai_ui_request_t request = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(request),
        .action = action, .generation = generation
    };
    return xiaotai_ui_post(&request);
}

static xiaotai_err_t dispatch(const xiaotai_interaction_policy_t *policy, const xiaotai_ui_snapshot_t *ui,
                              xiaotai_key_ctx_t ctx, bool twice)
{
    /* A missing or explicitly unbound gesture has no fallback. In particular,
     * never infer a dial target or turn a disabled double into a single. */
    static const struct {
        xiaotai_key_ctx_t ctx;
        bool twice;
        const char *state, *action;
        uint8_t command;
    } allowed[] = {
        {XIAOTAI_KEY_CTX_IDLE, true, "idle", "call_first_wechat", XIAOTAI_UI_WECHAT_AUDIO_DIAL},
        {XIAOTAI_KEY_CTX_IDLE, false, "idle", "ai_start", XIAOTAI_UI_AI_START},
        {XIAOTAI_KEY_CTX_AI, true, "ai", "call_first_wechat", XIAOTAI_UI_WECHAT_AUDIO_DIAL},
        {XIAOTAI_KEY_CTX_AI, false, "ai", "ai_stop", XIAOTAI_UI_AI_STOP},
        {XIAOTAI_KEY_CTX_RINGING, false, "ringing", "call_answer", XIAOTAI_UI_ANSWER},
        {XIAOTAI_KEY_CTX_RINGING, true, "ringing", "call_reject", XIAOTAI_UI_REJECT},
        {XIAOTAI_KEY_CTX_IN_CALL, false, "in_call", "call_hangup", XIAOTAI_UI_HANGUP}
    };
    for (size_t i = 0; i < sizeof(allowed) / sizeof(allowed[0]); ++i) {
        if (allowed[i].ctx != ctx || allowed[i].twice != twice) continue;
        for (size_t j = 0; j < policy->key_binding_count; ++j) {
            const xiaotai_key_binding_rule_t *r = &policy->key_bindings[j];
            if (!r->state || !r->key || !r->gesture) continue;
            if (strcmp(r->state, allowed[i].state) || strcmp(r->key, "main") ||
                strcmp(r->gesture, twice ? "double" : "short")) continue;
            if (!r->action || strcmp(r->action, allowed[i].action)) return XIAOTAI_OK;
            /* Index zero belongs to the WeChat channel. The owner validates
             * the book and independently binds any AI transfer to its session. */
            if (allowed[i].command == XIAOTAI_UI_WECHAT_AUDIO_DIAL)
                return post(ui, allowed[i].command, ui->contacts_generation);
            uint64_t generation = ctx == XIAOTAI_KEY_CTX_IDLE ? 0 :
                                  ctx == XIAOTAI_KEY_CTX_AI ? ui->ai.generation : ui->call.generation;
            return post(ui, allowed[i].command, generation);
        }
    }
    return XIAOTAI_OK;
}

/* This profile compares two debounced releases, inclusive. The common
 * gesture step resolves the second press, so the two must not run in tandem. */
static xiaotai_key_gesture_kind_t advance(xiaotai_key_slot_t *slot, const xiaotai_key_timings_t *timing,
                                          uint32_t now, uint32_t edges)
{
    const uint32_t long_ms = timing->long_ms ? timing->long_ms : XIAOTAI_KEY_LONG_MS;
    const uint32_t window = timing->double_window_ms ? timing->double_window_ms : XIAOTAI_KEY_DOUBLE_WINDOW_MS;

    /* A fresh press cannot extend an already expired click. Keep that
     * press for its own release even when this poll emits the old click. */
    const bool expired = !slot->down && slot->pending_click && now - slot->released_at_ms > window;
    if (expired) slot->pending_click = false;
    if (edges == XIAOTAI_LIVE_KEY_PRESSED && !slot->down) {
        slot->down = true;
        slot->pressed_at_ms = now;
    }
    if (slot->down) {
        if (now - slot->pressed_at_ms >= long_ms) {
            *slot = (xiaotai_key_slot_t){.down = false};
        } else if (edges == XIAOTAI_LIVE_KEY_RELEASED) {
            slot->down = false;
            if (slot->pending_click && now - slot->released_at_ms <= window) {
                slot->pending_click = false;
                return XIAOTAI_KEY_GESTURE_DOUBLE;
            }
            slot->released_at_ms = now;
            slot->pending_click = true;
        }
    }
    return expired ? XIAOTAI_KEY_GESTURE_SHORT : XIAOTAI_KEY_GESTURE_NONE;
}

xiaotai_err_t headless_key_poll(headless_key_t *key, const xiaotai_interaction_policy_t *policy,
                                const xiaotai_live_display_t *input, uint32_t uptime_ms, bool wake)
{
    if (!key) return XIAOTAI_ERR_INVALID_ARG;
    if (!input || !policy || (policy->key_binding_count && !policy->key_bindings)) {
        key->main = (xiaotai_key_slot_t){.down = false};
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (!key->ready && uptime_ms < 3000U) return XIAOTAI_OK;
    key->ready = true; /* Don't re-enter the startup guard on counter wrap. */
    xiaotai_live_input_t sample = {.keys = 0};
    if (input->poll) {
        xiaotai_err_t rc = input->poll(&sample);
        if (rc != XIAOTAI_OK) {
            key->main = (xiaotai_key_slot_t){.down = false};
            return rc;
        }
    }
    const uint32_t declared_keys = input->poll ? input->declared_keys : 0;
    const uint32_t mask = XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED;
    uint32_t edges = xiaotai_key_gesture_filter_keys(declared_keys, sample.keys) & mask;
    const uint32_t required = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN;
    if (edges == mask || (declared_keys & required) != required) {
        key->main = (xiaotai_key_slot_t){.down = false};
        if (!wake) return XIAOTAI_OK;
    }
    bool pending = key->main.down || key->main.pending_click;
    if (!pending && !wake && edges != XIAOTAI_LIVE_KEY_PRESSED) return XIAOTAI_OK;

    xiaotai_ui_snapshot_t ui = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(ui)};
    xiaotai_err_t err = xiaotai_ui_snapshot(&ui);
    xiaotai_key_ctx_t ctx;
    if (err != XIAOTAI_OK || !context(&ui, &ctx)) {
        key->main = (xiaotai_key_slot_t){.down = false};
        return err;
    }
    if (pending && (key->context != ctx || key->ai_generation != ui.ai.generation ||
                    key->call_generation != ui.call.generation)) {
        const bool was_down = key->main.down;
        key->main = (xiaotai_key_slot_t){.down = false};
        if (was_down) edges = 0;
    }
    if (wake && ctx == XIAOTAI_KEY_CTX_IDLE && !ui.mic_muted &&
        policy->voice.enabled_mode == XIAOTAI_POLICY_ENABLED) {
        key->main = (xiaotai_key_slot_t){.down = false};
        return post(&ui, XIAOTAI_UI_AI_START, 0);
    }
    key->context = ctx;
    key->ai_generation = ui.ai.generation;
    key->call_generation = ui.call.generation;
    const bool press = edges == XIAOTAI_LIVE_KEY_PRESSED && !key->main.down;
    xiaotai_key_gesture_kind_t kind = advance(&key->main, &policy->key_timings, uptime_ms, edges);
    /* A book change invalidates only the shortcut. Keep timing both
     * releases so a canceled double cannot become a single AI stop. */
    if (press && !key->main.pending_click) {
        key->dial_book = ui.contacts_generation;
        key->binding_state = ui.binding.state;
        key->binding_generation = ui.binding.generation;
    }
    if (!ui.online || key->dial_book != ui.contacts_generation ||
        key->binding_state != ui.binding.state || key->binding_generation != ui.binding.generation ||
        ui.bind_reason == XIAOTAI_UI_BIND_REASON_REMOTE_UNBIND ||
        !(ui.actions & (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL)) ||
        (ctx == XIAOTAI_KEY_CTX_AI && (ui.ai.state != XIAOTAI_UI_SESSION_ACTIVE || !ui.wechat_count)))
        key->dial_book = 0;
    if (kind == XIAOTAI_KEY_GESTURE_DOUBLE && (ctx == XIAOTAI_KEY_CTX_IDLE || ctx == XIAOTAI_KEY_CTX_AI) &&
        !key->dial_book) return XIAOTAI_OK;
    if (kind == XIAOTAI_KEY_GESTURE_NONE) return XIAOTAI_OK;
    return dispatch(policy, &ui, ctx, kind == XIAOTAI_KEY_GESTURE_DOUBLE);
}
