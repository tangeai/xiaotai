// SPDX-License-Identifier: MIT
/* This module supplies the selected product to the framework. The framework
 * owner makes decisions. Service workers exchange compressed media only. */
#include "assembly.h"
#include "xiaotai/live_assembly.h"
#include "internal.h"
#include "xiaotai/listener.h"
#include "xiaotai/vision.h"
#include "xiaotai/terminal_runtime.h"
#include "xiaotai_product_config.h"

static struct {
    const xiaotai_entry_options_t *options;
    bool sound, vision;
    uint32_t reported;
    int64_t next;
} run;

static int start_framework(uint32_t needs)
{
    static xiaotai_application_t companion;
    if (xiaotai_live_ui_app(&companion)) return 78;
    static const xiaotai_application_t *const apps[]={&companion};
    static const xiaotai_module_t *modules[2];
    size_t count=0;
    if (!run.options->offline) modules[count++]=xt_service_module();
    modules[count++]=xt_terminal_module();
    const xiaotai_framework_config_t cfg={.modules=modules,.module_count=count,
        .applications=apps,.application_count=1,.home=XIAOTAI_PRODUCT_HOME,
        .owner_stack_bytes=768*1024,.queue_depth=32,.available_needs=needs};
    return xiaotai_framework_start(&cfg);
}

bool companion_poll(uint8_t *brightness)
{
    if (xt_terminal_idle()) return false;
    int64_t now=xiaotai_time_us();
    if (!run.options->offline && now>=run.next) {
        AppUiSnapshot state;
        xiaotai_ui_companion_read(&(AppUiRead){.state=&state});
        if (state.settings.brightness_percent>=5 && state.settings.brightness_percent<=100)
            *brightness=(uint8_t)state.settings.brightness_percent;
        /* Published from grant until link and media teardown complete. */
        uint32_t generation=xt_service_poll(state.live.online,state.media_generation!=0);
        if (generation!=run.reported) {
            run.reported=generation;
            xt_terminal_network(generation,run.options->fingerprint);
        }
        run.next=now+200000;
    }
    return true;
}

static void release_media(void)
{
    if (run.vision) xt_vision_shutdown();
    if (run.sound) xt_listener_shutdown();
    app_video_stop();
    xt_stream_shutdown();
}

int companion_stop(void)
{
    xt_terminal_request_stop();
    int64_t until=xiaotai_time_us()+10000000;
    while (!xt_terminal_idle() && xiaotai_time_us()<until) xiaotai_delay_ms(10);
    if (!xt_terminal_idle()) {
        /* Buffers may still be loaned to a worker. Leave them for process exit. */
        fputs("shutdown timed out waiting for media or storage\n",stderr);
        return 75;
    }
    xt_service_quiesce();
    xiaotai_framework_reset();
    xt_service_reset();
    if (xt_service_stop()) {
        fputs("shutdown incomplete waiting for RTC stop\n",stderr);
        return 75;
    }
    xt_terminal_release();
    release_media();
    return 0;
}

int companion_start(const xiaotai_entry_options_t *o, const char *url, uint32_t needs)
{
    memset(&run,0,sizeof(run));
    run.options=o;
    if (xt_stream_init()) return 75;
    if (app_video_init(15)) {
        xt_stream_shutdown();
        return 75;
    }
    run.sound=!xt_listener_init();
    run.vision=!xt_vision_init();
    XtTerminalConfig product={.wifi=o->offline?NULL:xt_service_wifi(),
        .sound_monitor=run.sound,.vision_monitor=run.vision,
        .ring_timeout_ms=XIAOTAI_PRODUCT_RING_TIMEOUT_S*1000u};
#ifdef XT_WAKE_MODEL
    product.wakeword=run.sound && XIAOTAI_PRODUCT_VOICE_CONTROL;
#endif
    if (xt_terminal_prepare(&product)) goto monitors;
    if (xt_service_start(o, url, APP_VIDEO_MAX_JPEG)) goto release;
    if (start_framework(needs)) {
        xt_service_quiesce();
        xt_service_reset();
        if (xt_service_stop()) return 75;
        goto release;
    }
    if (o->probe) {
        AppUiSnapshot state;
        xiaotai_ui_companion_read(&(AppUiRead){.state=&state});
        if (state.live.revision && !state.live.online) return 0;
        return companion_stop()?75:78;
    }
    if (!xt_service_enable_station(o)) return 0;
    (void)companion_stop();
    return 75;
release:
    xt_terminal_release();
monitors:
    release_media();
    return 75;
}
