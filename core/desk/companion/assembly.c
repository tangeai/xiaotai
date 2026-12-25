// SPDX-License-Identifier: MIT
/* Live application startup. The desktop sample's desk_assembly uses the
 * loopback transport and must not be linked into a network device. */
#include "assembly.h"
#include "xiaotai/app_start.h"
#include "xiaotai/companion_assembly.h"
#include "xiaotai/port/os.h"

/* One process, one invocation on the main task. Never publish these
 * command-line options to a device or a renderer. */
static const xiaotai_entry_options_t *options;
static int start_result;

void xiaotai_app_start(const char *url, void (*boot)(void))
{
    if (!options || start_result != -1) return;
    start_result = 78;
    if (boot) boot();
    uint32_t needs = 0;
    if (xt_device_prepare(&needs)) return;
    if (!options->offline && !options->probe && xt_device_recover()) {
        start_result = 75;
        return;
    }
    start_result = companion_start(options, url, needs);
}

static int serve(const xiaotai_entry_options_t *o)
{
    bool visible = !o->offline && !app_ui_start();
    int rc = o->listen(xt_console_request);
    if (!rc) {
        while (!o->quit()) {
            uint8_t brightness = 0;
            if (!companion_poll(&brightness)) break;
            if (visible && brightness) xt_device_brightness(brightness);
            unsigned delay = visible ? app_ui_tick() : 25;
            xiaotai_delay_ms(!delay ? 1 : delay < 25 ? delay : 25);
        }
        o->disconnect();
    }
    if (visible) app_ui_stop();
    return rc;
}

int xt_companion_run(const xiaotai_entry_options_t *o)
{
    if (!o || options || !o->quit) return 78;
    if (o->recover) return xt_device_recover();
    if (!o->probe && (!o->listen || !o->disconnect)) return 78;
    options = o;
    start_result = -1;
    xiaotai_app_start(NULL, NULL);
    int rc = start_result;
    if (!rc) {
        if (!o->probe) rc = serve(o);
        /* Do not tear down dependencies when the business still holds loans. */
        if (companion_stop()) rc = 75;
    }
    options = NULL;
    return rc;
}
