// SPDX-License-Identifier: MIT
/* Live application startup. The desktop sample's desk_assembly uses the
 * loopback transport and must not be linked into a network device. */
#include "assembly.h"
#include "xiaotai/app_start.h"
#include "xiaotai/ui_surface.h"
#include "xiaotai/port/os.h"

/* One process, one invocation on the main task. Never publish these
 * command-line options to a device or a renderer. */
static const xiaotai_entry_options_t *options;
static int start_result;

static xiaotai_live_display_t input;

bool companion_begin(void)
{
    if (!options || start_result != -1) return false;
    start_result = 78;
    return true;
}

void companion_prepared(const char *url, uint32_t needs, const xiaotai_live_display_t *display)
{
    input = *display;
    if (!options->offline && !options->probe && xiaotai_live_device_recover()) {
        start_result = 75;
        return;
    }
    start_result = companion_start(options, url, needs);
}

static int serve(const xiaotai_entry_options_t *o)
{
    xiaotai_ui_surface_t surface = {0};
    bool opened = !o->offline && !xiaotai_live_surface_open(&surface);
    bool visible = opened && !app_ui_start(&surface, &input);
    if (opened && !visible) xiaotai_live_surface_close();
    int rc = o->listen(xt_console_request);
    if (!rc) {
        while (!o->quit()) {
            uint8_t brightness = 0;
            if (!companion_poll(&brightness)) break;
            if (visible && brightness && surface.ops.set_backlight)
                (void)surface.ops.set_backlight(surface.ctx, brightness);
            unsigned delay = visible ? app_ui_tick() : 25;
            xiaotai_delay_ms(!delay ? 1 : delay < 25 ? delay : 25);
        }
        o->disconnect();
    }
    if (visible) {
        app_ui_stop();
        xiaotai_live_surface_close();
    }
    return rc;
}

int xt_companion_run(const xiaotai_entry_options_t *o)
{
    if (!o || options || !o->quit) return 78;
    if (o->recover) return xiaotai_live_device_recover();
    if (!o->probe && (!o->listen || !o->disconnect)) return 78;
    options = o;
    start_result = -1;
    xiaotai_app_start(NULL, NULL);
    int rc = start_result < 0 ? 78 : start_result;
    if (!rc) {
        if (!o->probe) rc = serve(o);
        /* Do not tear down dependencies when the business still holds loans. */
        if (companion_stop()) rc = 75;
    }
    options = NULL;
    return rc;
}
