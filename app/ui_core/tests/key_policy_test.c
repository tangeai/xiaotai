// SPDX-License-Identifier: MIT
#include "xiaotai/key_gesture.h"
#include "xiaotai/framework.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai_selected_policy.h"
#undef NDEBUG
#include <assert.h>
#include <string.h>

const xiaotai_product_policy_t *key_profile;
static unsigned received, requests, beeps;
static xiaotai_key_gesture_state_t state;
static xiaotai_key_gesture_event_t event;

xiaotai_err_t xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    (void)data;
    (void)size;
    assert(!strcmp(name, "product.custom_action"));
    if (!strcmp(args->text, "beep")) {
        ++beeps;
        return XIAOTAI_OK;
    }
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

static size_t room_tick(uint32_t edges, uint32_t now)
{
    return xiaotai_key_gesture_step(&state, edges, now, XIAOTAI_KEY_CTX_ROOM_ACTIVE, &event, 1);
}

static void test_custom_room_hold(void)
{
    static const xiaotai_key_binding_rule_t rules[] = {
        {"room_active", "main", "double", NULL}, {"room_active", "main", "hold", "room_ptt"},
        {"room_active", "ptt", "hold", "custom:beep"},
    };
    static const xiaotai_product_policy_t profile = {
        .interaction = {.key_bindings = rules, .key_binding_count = 3, .key_timings.long_ms = 900}};
    boot(&profile);
    state.declared_keys |= XIAOTAI_LIVE_KEY_CAP_PTT;
    assert(room_tick(XIAOTAI_LIVE_KEY_PRESSED, 0) == 1);
    assert(!room_tick(XIAOTAI_LIVE_KEY_PTT_PRESSED, 10));
    assert(room_tick(XIAOTAI_LIVE_KEY_RELEASED, 20) == 1 && event.kind == XIAOTAI_KEY_GESTURE_HOLD_END);
    assert(!room_tick(0, 260) && !beeps);
    assert(!room_tick(0, 910) && beeps == 1);
    assert(!xiaotai_key_gesture_room_hold_active(&state));
    assert(!room_tick(XIAOTAI_LIVE_KEY_PTT_RELEASED, 920));

    /* A product override and the microphone release may be due in the same poll. */
    boot(&profile);
    state.declared_keys |= XIAOTAI_LIVE_KEY_CAP_PTT;
    beeps = 0;
    assert(room_tick(XIAOTAI_LIVE_KEY_PRESSED, 0) == 1);
    assert(!room_tick(XIAOTAI_LIVE_KEY_PTT_PRESSED, 10));
    assert(room_tick(XIAOTAI_LIVE_KEY_RELEASED, 910) == 1 && event.kind == XIAOTAI_KEY_GESTURE_HOLD_END);
    assert(beeps == 1 && !xiaotai_key_gesture_room_hold_active(&state));

    for (unsigned i = 0; i < 3; ++i) {
        boot(&profile);
        state.declared_keys |= XIAOTAI_LIVE_KEY_CAP_PTT;
        beeps = 0;
        assert(room_tick(XIAOTAI_LIVE_KEY_PRESSED, 0) == 1 && event.kind == XIAOTAI_KEY_GESTURE_HOLD_START);
        assert(!room_tick(XIAOTAI_LIVE_KEY_PTT_PRESSED, 10) && !beeps);
        assert(!room_tick(0, 260) && !beeps);
        assert(!room_tick(0, 909) && !beeps);
        assert(!room_tick(0, 910) && beeps == 1);
        if (i == 0) {
            assert(room_tick(XIAOTAI_LIVE_KEY_RELEASED, 920) == 1);
            assert(event.kind == XIAOTAI_KEY_GESTURE_HOLD_END && event.key == XIAOTAI_KEY_ID_MAIN);
        } else if (i == 1) {
            assert(xiaotai_key_gesture_consume_busy(&state, XIAOTAI_LIVE_KEY_RELEASED, 920));
        } else {
            assert(xiaotai_key_gesture_step(&state, 0, 920, XIAOTAI_KEY_CTX_RINGING, &event, 1) == 1);
            assert(event.kind == XIAOTAI_KEY_GESTURE_HOLD_END && event.key == XIAOTAI_KEY_ID_MAIN);
        }
        assert(!xiaotai_key_gesture_room_hold_active(&state));
        assert(!xiaotai_key_gesture_consume_busy(&state, XIAOTAI_LIVE_KEY_PTT_RELEASED, 930));
        assert(beeps == 1);
    }

    /* A custom main hold must not inherit the shared key's 250 ms threshold. */
    static const xiaotai_key_binding_rule_t custom = {"room_active", "main", "hold", "custom:beep"};
    static const xiaotai_product_policy_t main_only = {.interaction = {.key_bindings = &custom, .key_binding_count = 1}};
    boot(&main_only);
    beeps = 0;
    assert(!room_tick(XIAOTAI_LIVE_KEY_PRESSED, 0) && !beeps);
    assert(!room_tick(0, 250) && !beeps);
    assert(!room_tick(0, 700) && beeps == 1);
    assert(!xiaotai_key_gesture_room_hold_active(&state));
    assert(!room_tick(XIAOTAI_LIVE_KEY_RELEASED, 710));
}

static void test_deferred_room_hold(void)
{
    /* Main retains its double gesture. Independent PTT starts before main reaches long_ms. */
    static const xiaotai_key_binding_rule_t main_hold = {"room_active", "main", "hold", "room_ptt"};
    static const xiaotai_product_policy_t profile = {.interaction = {.key_bindings = &main_hold, .key_binding_count = 1}};
    boot(&profile);
    state.declared_keys |= XIAOTAI_LIVE_KEY_CAP_PTT;
    assert(!room_tick(XIAOTAI_LIVE_KEY_PRESSED, 0));
    assert(room_tick(XIAOTAI_LIVE_KEY_PTT_PRESSED, 10) == 1 && event.kind == XIAOTAI_KEY_GESTURE_HOLD_START);
    assert(!room_tick(0, 700));
    assert(!room_tick(XIAOTAI_LIVE_KEY_PTT_RELEASED, 710));
    assert(xiaotai_key_gesture_room_hold_active(&state));
    assert(room_tick(XIAOTAI_LIVE_KEY_RELEASED, 720) == 1 && event.kind == XIAOTAI_KEY_GESTURE_HOLD_END);
    assert(xiaotai_key_gesture_idle(&state));
}

static void test_ai_double_click(void)
{
    const xiaotai_key_binding_rule_t rule = {"ai", "main", "double", "call_first_audio"};
    const xiaotai_key_binding_rule_t disabled = {"ai", "main", "double", NULL};
    const xiaotai_product_policy_t profiles[] = {
        {0}, {.interaction = {.key_bindings = &disabled, .key_binding_count = 1}},
        {.interaction = {.key_bindings = &rule, .key_binding_count = 1}},
    };
    for (unsigned i = 0; i < 3; ++i) {
        boot(&profiles[i]);
        const xiaotai_key_ctx_t ctx = XIAOTAI_KEY_CTX_AI;
        assert(!xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_PRESSED, 0, ctx, &event, 1));
        assert(!xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_RELEASED, 50, ctx, &event, 1));
        assert(!xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_PRESSED, 100, ctx, &event, 1));
        assert(xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_RELEASED, 150, ctx, &event, 1) == (i == 2));
        if (i == 2) assert(event.kind == XIAOTAI_KEY_GESTURE_DOUBLE && event.key == XIAOTAI_KEY_ID_MAIN);
        assert(!xiaotai_key_gesture_step(&state, 0, 500, ctx, &event, 1));
        assert(!requests && xiaotai_key_gesture_idle(&state));
    }
}

int main(void)
{
    test_ai_double_click();
    test_deferred_room_hold();
    test_custom_room_hold();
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
    static const xiaotai_key_binding_rule_t room[] = {
        {"room_active", "main", "double", NULL}, {"room_active", "main", "hold", "room_ptt"},
        {"room_active", "ptt", "hold", "room_ptt"},
    };
    static const xiaotai_product_policy_t push = {.interaction = {.key_bindings = room, .key_binding_count = 3}};
    for (unsigned separate = 0; separate < 2; ++separate) {
        boot(&push);
        if (separate) state.declared_keys |= XIAOTAI_LIVE_KEY_CAP_PTT;
        const xiaotai_key_ctx_t ctx = XIAOTAI_KEY_CTX_ROOM_ACTIVE;
        assert(xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_PRESSED, 0, ctx, &event, 1) == 1);
        assert(event.kind == XIAOTAI_KEY_GESTURE_HOLD_START && event.key == XIAOTAI_KEY_ID_MAIN);
        assert(xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_RELEASED, 1, ctx, &event, 1) == 1);
        assert(event.kind == XIAOTAI_KEY_GESTURE_HOLD_END);
        assert(xiaotai_key_gesture_idle(&state));
        if (!separate) continue;
        assert(xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_PRESSED, 50, ctx, &event, 1) == 1);
        assert(!xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_PTT_PRESSED, 60, ctx, &event, 1));
        assert(!xiaotai_key_gesture_consume_busy(&state, XIAOTAI_LIVE_KEY_RELEASED, 70));
        assert(xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_PTT_RELEASED, 80, ctx, &event, 1) == 1);
        assert(event.kind == XIAOTAI_KEY_GESTURE_HOLD_END);
        xiaotai_key_gesture_event_t pair[2];
        assert(xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_PTT_PRESSED,
                                         100, ctx, pair, 2) == 1);
        assert(xiaotai_key_gesture_step(&state, 0, 150, XIAOTAI_KEY_CTX_RINGING, pair, 2) == 1);
        assert(pair[0].kind == XIAOTAI_KEY_GESTURE_HOLD_END);
    }
    /* An explicitly disabled independent hold cannot steal the main key release. */
    static const xiaotai_key_binding_rule_t only_main[] = {
        {"room_active", "main", "double", NULL}, {"room_active", "main", "hold", "room_ptt"},
        {"room_active", "ptt", "hold", NULL},
    };
    static const xiaotai_product_policy_t muted_ptt = {
        .interaction = {.key_bindings = only_main, .key_binding_count = 3}};
    boot(&muted_ptt);
    state.declared_keys |= XIAOTAI_LIVE_KEY_CAP_PTT;
    const xiaotai_key_ctx_t active = XIAOTAI_KEY_CTX_ROOM_ACTIVE;
    assert(xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_PRESSED, 0, active, &event, 1) == 1);
    assert(!xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_PTT_PRESSED, 10, active, &event, 1));
    assert(xiaotai_key_gesture_step(&state, XIAOTAI_LIVE_KEY_RELEASED, 20, active, &event, 1) == 1);
    assert(event.kind == XIAOTAI_KEY_GESTURE_HOLD_END);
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
