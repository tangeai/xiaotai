// SPDX-License-Identifier: MIT
#include "xiaotai/key_gesture.h"
#include "xiaotai/framework.h"
#include "xiaotai/ui_contract.h"
#include <assert.h>
#include <string.h>

static const char *expected_action;
static xiaotai_key_gesture_state_t state;
static xiaotai_key_gesture_event_t event;

xiaotai_err_t xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    assert(!strcmp(name, "product.custom_action") && !data && !size);
    assert(expected_action && !strcmp(args->text, expected_action));
    expected_action = NULL;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    (void)out;
    assert(0);
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request)
{
    (void)request;
    assert(0);
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

static size_t tick(uint32_t edge, uint32_t now)
{
    return xiaotai_key_gesture_step(&state, edge, now, XIAOTAI_KEY_CTX_IDLE, &event, 1);
}

static void init(void)
{
    xiaotai_key_gesture_init(&state, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
        XIAOTAI_LIVE_KEY_CAP_AUX1 | XIAOTAI_LIVE_KEY_CAP_AUX2);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const bool care = !strcmp(argv[1], "elderly-care");
    init();
    assert(!tick(XIAOTAI_LIVE_KEY_PRESSED, 0) && !tick(0, 9999));
    if (care) {
        assert(!tick(0, 10000) && !tick(XIAOTAI_LIVE_KEY_RELEASED, 11000));
    } else {
        assert(tick(0, 10000) == 1 && event.kind == XIAOTAI_KEY_GESTURE_FACTORY_RESET);
    }
    if (care || !strcmp(argv[1], "doorbell")) {
        init();
        expected_action = care ? "emergency_call" : "unlock_door";
        assert(!tick(XIAOTAI_LIVE_KEY_AUX1_PRESSED, 0) && !tick(XIAOTAI_LIVE_KEY_AUX1_RELEASED, 50));
        assert(!expected_action);
        expected_action = care ? "care_assist" : "trigger_alarm";
        assert(!tick(XIAOTAI_LIVE_KEY_AUX2_PRESSED, 100) && !tick(XIAOTAI_LIVE_KEY_AUX2_RELEASED, 150));
        assert(!expected_action);
    }
    return 0;
}
