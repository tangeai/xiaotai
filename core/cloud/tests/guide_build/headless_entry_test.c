// SPDX-License-Identifier: MIT
/* Link the configured live archive. Only the external providers and the
 * framework clock/owner are stand-ins. No panel, video or console fallback. */
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "xiaotai/app_start.h"
#include "xiaotai/business_live.h"
#include "xiaotai/cloud_live.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/net_api_live.h"
#include "xiaotai/net_live.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_contract.h"

static uint32_t now, due, edge, polls, posts;
static xiaotai_timer_fn_t pending;
static void *timer_ctx;
static bool active, full, read_error, no_keys;
static xiaotai_err_t result;
static xiaotai_ui_request_t last;

int64_t xiaotai_time_us(void) { return (int64_t)now * 1000; }
bool xiaotai_framework_active(void) { return active; }

xiaotai_err_t xiaotai_timer_start(uint32_t delay, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    assert(active && !pending && fn && id && delay > 0);
    if (full) return XIAOTAI_ERR_NO_MEM;
    pending = fn;
    timer_ctx = ctx;
    due = now + delay;
    *id = 1;
    return XIAOTAI_OK;
}

static void step(uint32_t keys)
{
    assert(pending && due > now);
    now = due;
    edge = keys;
    xiaotai_timer_fn_t fire = pending;
    pending = NULL;
    fire(timer_ctx);
    assert(pending);
}

static xiaotai_err_t sample(xiaotai_live_input_t *out)
{
    ++polls;
    if (read_error) return XIAOTAI_ERR_TIMEOUT;
    out->keys = edge;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_live_prepare(uint32_t *needs, xiaotai_live_display_t *out)
{
    *needs = no_keys ? 0 : XIAOTAI_NEED_KEY;
    if (no_keys) {
        *out = (xiaotai_live_display_t){.declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT};
        return XIAOTAI_OK;
    }
    *out = (xiaotai_live_display_t){
        .poll = sample, .declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_snapshot(xiaotai_ui_snapshot_t *out)
{
    out->binding.state = XIAOTAI_UI_BOUND;
    out->online = true;
    out->contacts_generation = 7;
    out->actions = (UINT64_C(1) << XIAOTAI_UI_AI_START) | (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_ui_post(const xiaotai_ui_request_t *request)
{
    last = *request;
    ++posts;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    (void)name;
    (void)args;
    (void)data;
    (void)size;
    assert(0 && "unexpected custom key action");
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_framework_start(const xiaotai_framework_config_t *config)
{
    assert(!active && config->reserve_owner_terminal && config->application_count == 1);
    const xiaotai_application_t *ui = config->applications[0];
    assert(!strcmp(ui->name, "headless_key") && ui->init);
    active = true;
    xiaotai_err_t err = ui->init();
    if (err) active = false;
    if (!err && ui->start) ui->start();
    if (!err && ui->foreground) ui->foreground(true);
    return err;
}

xiaotai_err_t xiaotai_cloud_live_begin(const xiaotai_station_service_t *defaults)
{
    (void)defaults;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_live_prepare(const xiaotai_cloud_live_input_t *input,
                                         xiaotai_module_t *identity, xiaotai_module_t *live)
{
    assert(input->available_needs == (no_keys ? 0 : XIAOTAI_NEED_KEY));
    identity->name = "identity";
    live->name = "live";
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_live_finish(xiaotai_err_t err) { return result = err; }
xiaotai_err_t xiaotai_cloud_live_reset(void) { return active ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_OK; }
xiaotai_cloud_live_health_t xiaotai_cloud_live_health(void) { return (xiaotai_cloud_live_health_t){0}; }
xiaotai_live_boot_network_t xiaotai_net_live_boot_network(void) { return XIAOTAI_LIVE_BOOT_NET_NONE; }
xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *out) { (void)out; return XIAOTAI_ERR_NOT_SUPPORTED; }
xiaotai_err_t xiaotai_net_live_pump_get(xiaotai_live_pump_t *out) { (void)out; return XIAOTAI_OK; }

xiaotai_err_t xiaotai_live_business_install(xiaotai_live_snapshot_fn snapshot, const xiaotai_live_pump_t *pump)
{
    assert(snapshot && pump);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_module(const char *url, xiaotai_module_t *out)
{
    (void)url;
    out->name = "net";
    return XIAOTAI_OK;
}

static void stop(void)
{
    active = false;
    pending = NULL; /* Framework shutdown discards its timer table. */
    xiaotai_live_start_reset();
}

int main(void)
{
    no_keys = true;
    xiaotai_app_start(NULL, NULL);
    assert(result == XIAOTAI_ERR_NOT_SUPPORTED && !pending && !active);
    stop();
    no_keys = false;
    full = true;
    xiaotai_app_start(NULL, NULL);
    assert(result == XIAOTAI_ERR_NO_MEM && !pending && !active);
    stop();
    full = false;
    now = 2980;
    xiaotai_app_start(NULL, NULL);
    assert(!result && active && !polls);
    xiaotai_live_start_reset(); /* Active framework retains its input. */
    step(XIAOTAI_LIVE_KEY_PRESSED);
    assert(now == 2990 && !polls);
    step(XIAOTAI_LIVE_KEY_PRESSED);
    assert(now == 3000 && polls == 1);
    step(XIAOTAI_LIVE_KEY_RELEASED);
    for (unsigned i = 0; i < 32; ++i) step(0);
    assert(now == 3330 && !posts);
    step(0);
    assert(posts == 1 && last.action == XIAOTAI_UI_AI_START);
    step(XIAOTAI_LIVE_KEY_PRESSED);
    step(XIAOTAI_LIVE_KEY_RELEASED);
    for (unsigned i = 0; i < 30; ++i) step(0);
    step(XIAOTAI_LIVE_KEY_PRESSED);
    step(XIAOTAI_LIVE_KEY_RELEASED);
    assert(posts == 2 && last.action == XIAOTAI_UI_WECHAT_AUDIO_DIAL && last.generation == 7);
    for (unsigned i = 0; i < 34; ++i) step(0);
    assert(posts == 2);

    step(XIAOTAI_LIVE_KEY_PRESSED);
    step(XIAOTAI_LIVE_KEY_RELEASED);
    read_error = true;
    step(0);
    read_error = false;
    for (unsigned i = 0; i < 34; ++i) step(0);
    assert(posts == 2);
    step(XIAOTAI_LIVE_KEY_PRESSED);
    step(XIAOTAI_LIVE_KEY_RELEASED);
    stop();
    xiaotai_app_start(NULL, NULL);
    assert(!result && active);
    for (unsigned i = 0; i < 34; ++i) step(0);
    assert(posts == 2);
    stop();
    return 0;
}
