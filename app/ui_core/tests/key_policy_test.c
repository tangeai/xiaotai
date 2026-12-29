// SPDX-License-Identifier: MIT
#include "xiaotai/key_gesture.h"
#include "xiaotai/framework.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai_selected_policy.h"
#include <assert.h>
#include <string.h>

const xiaotai_product_policy_t *key_profile;
static unsigned received, requests;
static xiaotai_key_gesture_state_t state;
static xiaotai_key_gesture_event_t event;

xiaotai_err_t xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    (void)data;
    (void)size;
    assert(!strcmp(name, "product.custom_action"));
    assert(!strcmp(args->text, received ? "trigger_alarm" : "unlock_door"));
    ++received;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    out->call.generation = 123;
    out->call.state = XIAOTAI_UI_CALL_RINGING;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *req)
{
    assert(req->action == XIAOTAI_UI_ANSWER && req->generation == 123);
    ++requests;
    return XIAOTAI_OK;
}

static size_t tick(uint32_t edges, uint32_t now)
{
    return xiaotai_key_gesture_step(&state, edges, now, XIAOTAI_KEY_CTX_IDLE, &event, 1);
}

static void boot(const xiaotai_product_policy_t *profile)
{
    key_profile = profile;
    xiaotai_key_gesture_init(&state, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
        XIAOTAI_LIVE_KEY_CAP_AUX1 | XIAOTAI_LIVE_KEY_CAP_AUX2 |
        XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN);
}

int main(void)
{
    static const xiaotai_product_policy_t companion = {0};
    static const xiaotai_product_policy_t care = {
        .interaction.rescue_key = {.mode = XIAOTAI_POLICY_DISABLED, .combo_mode = XIAOTAI_POLICY_DISABLED},
    };
    static const xiaotai_key_binding_rule_t bindings[] = {
        {"idle", "aux1", "short", "custom:unlock_door"}, {"idle", "aux2", "double", "custom:trigger_alarm"},
        {"idle", "main", "short", NULL}, {"ringing", "aux1", "long", "call_answer"},
    };
    static const xiaotai_product_policy_t doorbell = {.interaction = {
        .key_bindings = bindings, .key_binding_count = 4, .rescue_key.hold_ms = 6000,
        .key_timings = {.debounce_ms = 40, .long_ms = 900, .double_window_ms = 500},
    }};
    boot(&companion);
    assert(!tick(XIAOTAI_LIVE_KEY_PRESSED, 0) && !tick(0, 9999));
    assert(tick(0, 10000) == 1 && event.kind == XIAOTAI_KEY_GESTURE_FACTORY_RESET);
    boot(&care);
    assert(!tick(XIAOTAI_LIVE_KEY_PRESSED, 0) && !tick(0, 10000) && !tick(XIAOTAI_LIVE_KEY_RELEASED, 11000));
    assert(!tick(XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, 12000));
    assert(!tick(0, 18000));
    boot(&doorbell);
    assert(!tick(XIAOTAI_LIVE_KEY_PRESSED, 0) && !tick(0, 5999));
    assert(tick(0, 6000) == 1 && event.kind == XIAOTAI_KEY_GESTURE_FACTORY_RESET);
    boot(&doorbell);
    assert(!tick(XIAOTAI_LIVE_KEY_AUX1_PRESSED, 0) && !tick(XIAOTAI_LIVE_KEY_AUX1_RELEASED, 39));
    assert(!received && !tick(XIAOTAI_LIVE_KEY_AUX1_PRESSED, 100) && !tick(XIAOTAI_LIVE_KEY_AUX1_RELEASED, 140));
    assert(received == 1 && !tick(XIAOTAI_LIVE_KEY_AUX2_PRESSED, 200) && !tick(XIAOTAI_LIVE_KEY_AUX2_RELEASED, 250));
    assert(!tick(XIAOTAI_LIVE_KEY_AUX2_PRESSED, 690) && !tick(XIAOTAI_LIVE_KEY_AUX2_RELEASED, 740));
    assert(received == 2 && !tick(XIAOTAI_LIVE_KEY_PRESSED, 800) && !tick(XIAOTAI_LIVE_KEY_RELEASED, 900));
    assert(!tick(0, 1400));
    assert(!xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_AUX1_PRESSED, 1500, XIAOTAI_KEY_CTX_RINGING, &event, 1));
    assert(!xiaotai_key_gesture_step(&state, 0, 2399, XIAOTAI_KEY_CTX_RINGING, &event, 1) && !requests);
    assert(!xiaotai_key_gesture_step(&state, 0, 2400, XIAOTAI_KEY_CTX_RINGING, &event, 1) && requests == 1);
    return 0;
}
