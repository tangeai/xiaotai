// SPDX-License-Identifier: MIT
/* Input-only provider of ui_live.h, selected instead of the status panel.
 * Installation and reset are serialized around the framework lifetime. */
#include "headless_key.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_live.h"
#include "xiaotai_selected_policy.h"

enum { POLL_MS = 10 };
static bool installed;
static xiaotai_live_display_t input;
static headless_key_t key;

static void poll_main(void *ctx);

static xiaotai_err_t schedule_poll(void)
{
    /* The owner removes each one-shot before invoking it. Framework
     * shutdown discards the table, so no timer id crosses a restart. */
    uint32_t id;
    return xiaotai_timer_start(POLL_MS, poll_main, NULL, &id);
}

static void poll_main(void *ctx)
{
    (void)ctx;
    if (!installed || !xiaotai_framework_active()) return;
    /* Reuse the freed slot before dispatch. Idle samples expire a pending
     * click, and a failed read resets the gesture, not the polling loop. */
    if (schedule_poll() != XIAOTAI_OK) return;
    const uint32_t now = (uint32_t)(xiaotai_time_us() / 1000);
    (void)headless_key_poll(&key, &g_xiaotai_product_policy.interaction, &input, now, false);
}

static xiaotai_err_t init_keys(void)
{
    if (!installed) return XIAOTAI_ERR_INVALID_STATE;
    if (!input.poll || !(input.declared_keys & XIAOTAI_LIVE_KEY_CAP_MAIN)) return XIAOTAI_ERR_NOT_SUPPORTED;
    /* The first timer is fallible. Propagate exhaustion through app init,
     * before the framework can announce a working foreground. */
    return schedule_poll();
}

xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display)
{
    const uint32_t keys = XIAOTAI_LIVE_KEY_CAP_MAIN | XIAOTAI_LIVE_KEY_CAP_VOL_UP |
                          XIAOTAI_LIVE_KEY_CAP_VOL_DOWN | XIAOTAI_LIVE_KEY_CAP_PTT |
                          XIAOTAI_LIVE_KEY_CAP_CALL | XIAOTAI_LIVE_KEY_CAP_AUX1 | XIAOTAI_LIVE_KEY_CAP_AUX2;
    if (!display || (display->declared_keys & ~(keys | XIAOTAI_LIVE_KEY_CAPS_EXPLICIT)) ||
        (display->declared_keys && !(display->declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT)) ||
        (!display->poll && (display->declared_keys & keys))) return XIAOTAI_ERR_INVALID_ARG;
    if (display->present) {
        if (!display->width || !display->height || !display->strip_rows || display->strip_rows > display->height)
            return XIAOTAI_ERR_INVALID_ARG;
    } else if (display->width || display->height || display->strip_rows || display->swap_bytes) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (installed || xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    input = *display;
    installed = true;
    return XIAOTAI_OK;
}

bool xiaotai_live_ui_installed(xiaotai_live_display_t *out)
{
    if (installed && out) *out = input;
    return installed;
}

void xiaotai_live_ui_reset(void)
{
    if (xiaotai_framework_active()) return;
    installed = false;
    input = (xiaotai_live_display_t){.width = 0};
    key = (headless_key_t){.ready = false};
}

xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    *out = (xiaotai_application_t){.name = XIAOTAI_PRODUCT_HOME, .init = init_keys};
    return XIAOTAI_OK;
}
