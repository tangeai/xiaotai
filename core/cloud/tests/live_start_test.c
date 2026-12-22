// SPDX-License-Identifier: MIT
/* Host regression tests for core/cloud/assembly/live_start.c:
 *   1. Exact 6-step startup order: boot() -> hal_live_prepare -> net_live_pump_get
 *      -> live_ui_install -> live_business_install -> net_live_module -> live_ui_app
 *      -> live_console_app -> xiaotai_framework_start.
 *   2. boot() runs once strictly before HAL prepare; boot == NULL safely skipped.
 *   3. Failure at ANY step aborts immediately without invoking subsequent steps.
 *   4. available_needs, modules (identity/net/live), applications (live_ui/live_console),
 *      and reserve_owner_terminal == true passed to xiaotai_framework_start.
 *   5. Real framework_start mounts identity + live modules (xiaotai_ui_snapshot,
 *      xiaotai_live_start_bind_fingerprint) and cleans up s_cloud_session on
 *      downstream app init failure with zero leaks under LSan. */
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "first_identity.h"
#include "live_binding.h"
#include "live_internal.h"
#include "live_start.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/identity.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/live_business.h"
#include "xiaotai/needs.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/os.h"
#include "xiaotai/preferences.h"
#include "xiaotai/presence.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai_clock_host.h"
#include "xiaotai_http_host.h"
#include "xiaotai_kv_host.h"
#include "xiaotai_mqtt_host.h"

enum {
    STEP_BOOT = 1,
    STEP_HAL_PREPARE,
    STEP_PUMP_GET,
    STEP_UI_INSTALL,
    STEP_BIZ_INSTALL,
    STEP_NET_MODULE,
    STEP_UI_APP,
    STEP_CONSOLE_APP,
    STEP_FW_START,
};

static int g_steps[16];
static size_t g_step_count;
static unsigned g_boot_calls;

static xiaotai_err_t g_prepare_err;
static xiaotai_err_t g_pump_err;
static xiaotai_err_t g_ui_install_err;
static xiaotai_err_t g_biz_install_err;
static xiaotai_err_t g_net_mod_err;
static xiaotai_err_t g_ui_app_err;
static xiaotai_err_t g_console_app_err;
static xiaotai_err_t g_fw_start_err;
static bool g_delegate_fw_start;
static bool g_fail_ui_app_init;

static uint32_t g_prepare_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY;
static xiaotai_live_display_t g_installed_display;
static xiaotai_live_snapshot_fn g_installed_snapshot;
static xiaotai_live_pump_t g_installed_pump;
static char g_captured_url[300];
static uint32_t g_fw_needs;
static size_t g_fw_module_count;
static size_t g_fw_app_count;
static bool g_fw_reserve_terminal;
static const char *g_fw_mod_names[4];
static const char *g_fw_app_names[4];
static unsigned g_net_init_calls;
static unsigned g_ui_init_calls;
static unsigned g_console_init_calls;

/* Production online / binding / presence chain telemetry */
static atomic_uint g_http_reports;
static atomic_uint g_http_logins;
static atomic_uint g_http_profiles;
static atomic_uint g_http_contacts;
static atomic_uint g_mqtt_creates_plain;
static atomic_uint g_mqtt_creates_opts;
static atomic_uint g_mqtt_publishes;
static atomic_uint g_presence_publishes;
static atomic_uint g_online_starts;
static atomic_uint g_online_stops;
static atomic_uint g_online_stop_ok;
static atomic_int g_fail_online_stop_busy;
static atomic_bool g_hold_session_destroy_busy;
static atomic_bool g_inject_signal_during_online_start;
static atomic_bool g_inject_signal_during_profile;
static atomic_bool g_profile_signal_injected;
static atomic_int g_fail_guest_publish_err;
static xiaotai_cloud_service_session *g_last_online_session;
static _Atomic uint64_t g_last_online_gen;
static atomic_bool g_send_bind_grant;
static const char k_bind_grant[] =
    "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"prod-dev-01\",\"device_key\":\"prod-secret-01\"}}";

static void prod_http_responder(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
                       "\"mqtt-srv\":\"mqtt://broker.test\"}";
    if (strstr(q->url, "/report")) {
        atomic_fetch_add(&g_http_reports, 1U);
        body = "{\"code\":200,\"data\":{\"code\":\"246810\",\"temp_client_id\":\"guest\",\"temp_token\":\"tok\"}}";
    } else if (strstr(q->url, "/token")) {
        atomic_fetch_add(&g_http_logins, 1U);
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"live-mqtt-token\"}}";
    } else if (strstr(q->url, "/profile")) {
        atomic_fetch_add(&g_http_profiles, 1U);
        if (atomic_load(&g_inject_signal_during_profile) && !atomic_exchange(&g_profile_signal_injected, true)) {
            const uint64_t og = atomic_load(&g_last_online_gen);
            if (og != 0U) {
                xiaotai_cloud_service_call_signal sig = {
                    .online_generation = og,
                    .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
                    .room_id = "room-window-01",
                    .caller_id = "peer-window-01",
                };
                (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &sig, sizeof(sig));
                xiaotai_delay_ms(30U);
            }
        }
        body = "{\"code\":200,\"data\":{}}";
    } else if (strstr(q->url, "/contacts")) {
        atomic_fetch_add(&g_http_contacts, 1U);
        body = "{\"code\":200,\"data\":{\"contacts\":["
               "{\"type\":\"device\",\"device_id\":\"peer-dev-01\",\"remark\":\"Kitchen\",\"online\":true}]}}";
    }
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
    r->status = 200;
}

xiaotai_err_t __real_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *, xiaotai_mqtt_t **);
xiaotai_err_t __wrap_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *c, xiaotai_mqtt_t **out)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_create(c, out);
    if (e == XIAOTAI_OK) {
        atomic_fetch_add(&g_mqtt_creates_plain, 1U);
        uint8_t qos = 1U;
        (void)xiaotai_mqtt_host_suback(*out, true, &qos, 1U);
        xiaotai_mqtt_host_puback(*out, true);
    }
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *,
                                                      const xiaotai_mqtt_create_options_t *, xiaotai_mqtt_t **);
xiaotai_err_t __wrap_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *c,
                                                      const xiaotai_mqtt_create_options_t *o, xiaotai_mqtt_t **out)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_create_with_options(c, o, out);
    if (e == XIAOTAI_OK) {
        atomic_fetch_add(&g_mqtt_creates_opts, 1U);
        uint8_t qos = 1U;
        (void)xiaotai_mqtt_host_suback(*out, true, &qos, 1U);
        xiaotai_mqtt_host_puback(*out, true);
    }
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_subscribe(xiaotai_mqtt_t *, const xiaotai_mqtt_topic_t *, size_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_subscribe(xiaotai_mqtt_t *c, const xiaotai_mqtt_topic_t *t, size_t n, int32_t *id)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_subscribe(c, t, n, id);
    if (e == XIAOTAI_OK && atomic_load(&g_send_bind_grant) && n == 1U && t && strstr(t->topic, "guest")) {
        size_t len = strlen(k_bind_grant);
        (void)xiaotai_mqtt_host_message(c, t->topic, k_bind_grant, len, 1, 5, false, false, &len, 1);
        (void)xiaotai_mqtt_host_flush(c, 500U);
    }
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_publish(xiaotai_mqtt_t *, const char *, const void *, size_t, uint8_t,
                                          xiaotai_mqtt_send_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_publish(xiaotai_mqtt_t *c, const char *topic, const void *data, size_t n, uint8_t qos,
                                          xiaotai_mqtt_send_t mode, int32_t *id)
{
    atomic_fetch_add(&g_mqtt_publishes, 1U);
    if (topic && strstr(topic, "guest")) {
        const int injected = atomic_exchange(&g_fail_guest_publish_err, 0);
        if (injected != 0) return (xiaotai_err_t)injected;
    }
    return __real_xiaotai_mqtt_publish(c, topic, data, n, qos, mode, id);
}

xiaotai_err_t __real_xiaotai_presence_publish(xiaotai_presence_t *p, const void *data, size_t size);
xiaotai_err_t __wrap_xiaotai_presence_publish(xiaotai_presence_t *p, const void *data, size_t size)
{
    atomic_fetch_add(&g_presence_publishes, 1U);
    return __real_xiaotai_presence_publish(p, data, size);
}

xiaotai_err_t __real_xiaotai_cloud_service_online_start(xiaotai_cloud_service_session *s, uint32_t timeout_ms);
xiaotai_err_t __wrap_xiaotai_cloud_service_online_start(xiaotai_cloud_service_session *s, uint32_t timeout_ms)
{
    g_last_online_session = s;
    atomic_fetch_add(&g_online_starts, 1U);
    const xiaotai_err_t err = __real_xiaotai_cloud_service_online_start(s, timeout_ms);
    if (err == XIAOTAI_OK) {
        uint64_t og = 0U;
        if (xiaotai_cloud_service_online_generation(s, &og) == XIAOTAI_OK) {
            atomic_store(&g_last_online_gen, og);
            if (atomic_exchange(&g_inject_signal_during_online_start, false) && og != 0U) {
                xiaotai_cloud_service_call_signal sig = {
                    .online_generation = og,
                    .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
                    .room_id = "room-handshake-01",
                    .caller_id = "peer-handshake-01",
                };
                (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &sig, sizeof(sig));
                xiaotai_delay_ms(20U);
            }
        }
    }
    return err;
}

xiaotai_err_t __real_xiaotai_cloud_service_online_stop(xiaotai_cloud_service_session *s);
xiaotai_err_t __wrap_xiaotai_cloud_service_online_stop(xiaotai_cloud_service_session *s)
{
    atomic_fetch_add(&g_online_stops, 1U);
    int left = atomic_load(&g_fail_online_stop_busy);
    while (left > 0) {
        if (atomic_compare_exchange_weak(&g_fail_online_stop_busy, &left, left - 1)) {
            return XIAOTAI_ERR_BUSY;
        }
    }
    if (atomic_load(&g_hold_session_destroy_busy)) {
        return XIAOTAI_ERR_BUSY;
    }
    const xiaotai_err_t e = __real_xiaotai_cloud_service_online_stop(s);
    if (e == XIAOTAI_OK) {
        atomic_fetch_add(&g_online_stop_ok, 1U);
    }
    return e;
}

xiaotai_err_t __real_xiaotai_cloud_service_session_destroy(xiaotai_cloud_service_session **s);
xiaotai_err_t __wrap_xiaotai_cloud_service_session_destroy(xiaotai_cloud_service_session **s)
{
    if (atomic_load(&g_hold_session_destroy_busy)) {
        return XIAOTAI_ERR_BUSY;
    }
    return __real_xiaotai_cloud_service_session_destroy(s);
}

static void record_step(int step)
{
    assert(g_step_count < sizeof(g_steps) / sizeof(g_steps[0]));
    g_steps[g_step_count++] = step;
}

static void reset_harness(void)
{
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    xiaotai_live_reset();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();

    memset(g_steps, 0, sizeof g_steps);
    g_step_count = 0U;
    g_boot_calls = 0U;

    g_prepare_err = XIAOTAI_OK;
    g_pump_err = XIAOTAI_OK;
    g_ui_install_err = XIAOTAI_OK;
    g_biz_install_err = XIAOTAI_OK;
    g_net_mod_err = XIAOTAI_OK;
    g_ui_app_err = XIAOTAI_OK;
    g_console_app_err = XIAOTAI_OK;
    g_fw_start_err = XIAOTAI_OK;
    g_delegate_fw_start = false;
    g_fail_ui_app_init = false;

    g_prepare_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY;
    memset(&g_installed_display, 0, sizeof g_installed_display);
    g_installed_snapshot = NULL;
    memset(&g_installed_pump, 0, sizeof g_installed_pump);
    memset(g_captured_url, 0, sizeof g_captured_url);
    g_fw_needs = 0U;
    g_fw_module_count = 0U;
    g_fw_app_count = 0U;
    g_fw_reserve_terminal = false;
    memset(g_fw_mod_names, 0, sizeof g_fw_mod_names);
    memset(g_fw_app_names, 0, sizeof g_fw_app_names);
    g_net_init_calls = 0U;
    g_ui_init_calls = 0U;
    g_console_init_calls = 0U;
    atomic_store(&g_http_reports, 0U);
    atomic_store(&g_http_logins, 0U);
    atomic_store(&g_http_profiles, 0U);
    atomic_store(&g_http_contacts, 0U);
    atomic_store(&g_mqtt_creates_plain, 0U);
    atomic_store(&g_mqtt_creates_opts, 0U);
    atomic_store(&g_mqtt_publishes, 0U);
    atomic_store(&g_presence_publishes, 0U);
    atomic_store(&g_online_starts, 0U);
    atomic_store(&g_online_stops, 0U);
    atomic_store(&g_online_stop_ok, 0U);
    atomic_store(&g_fail_online_stop_busy, 0);
    atomic_store(&g_hold_session_destroy_busy, false);
    atomic_store(&g_inject_signal_during_online_start, false);
    atomic_store(&g_inject_signal_during_profile, false);
    atomic_store(&g_profile_signal_injected, false);
    atomic_store(&g_fail_guest_publish_err, 0);
    g_last_online_session = NULL;
    atomic_store(&g_last_online_gen, 0U);
    atomic_store(&g_send_bind_grant, false);
    xiaotai_http_host_set_responder(NULL, NULL, false);
    xiaotai_clock_host_reset();
}

static void fake_boot(void)
{
    ++g_boot_calls;
    record_step(STEP_BOOT);
}

static xiaotai_err_t fake_present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *rgb565)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)rgb565;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_poll(xiaotai_live_input_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_pump_start(uint64_t g, uint8_t a, uint8_t v)
{
    (void)g;
    (void)a;
    (void)v;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_pump_stop(uint64_t g)
{
    (void)g;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_net_init(void)
{
    ++g_net_init_calls;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_ui_init(void)
{
    ++g_ui_init_calls;
    return g_fail_ui_app_init ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static xiaotai_err_t fake_console_init(void)
{
    ++g_console_init_calls;
    return XIAOTAI_OK;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return NULL; }

/* Linker-wrapped real symbols */
xiaotai_err_t __real_xiaotai_hal_live_prepare(uint32_t *available_needs, xiaotai_live_display_t *out);
xiaotai_err_t __wrap_xiaotai_hal_live_prepare(uint32_t *available_needs, xiaotai_live_display_t *out)
{
    (void)__real_xiaotai_hal_live_prepare;
    record_step(STEP_HAL_PREPARE);
    if (g_prepare_err != XIAOTAI_OK) return g_prepare_err;
    *available_needs = g_prepare_needs;
    *out = (xiaotai_live_display_t){
        .width = 320U,
        .height = 240U,
        .strip_rows = 16U,
        .present = fake_present,
        .poll = fake_poll,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t __real_xiaotai_net_live_pump_get(xiaotai_live_pump_t *out);
xiaotai_err_t __wrap_xiaotai_net_live_pump_get(xiaotai_live_pump_t *out)
{
    (void)__real_xiaotai_net_live_pump_get;
    record_step(STEP_PUMP_GET);
    if (g_pump_err != XIAOTAI_OK) return g_pump_err;
    *out = (xiaotai_live_pump_t){
        .start = fake_pump_start,
        .stop = fake_pump_stop,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t __real_xiaotai_live_business_install(xiaotai_live_snapshot_fn snapshot, const xiaotai_live_pump_t *pump);
xiaotai_err_t __wrap_xiaotai_live_business_install(xiaotai_live_snapshot_fn snapshot, const xiaotai_live_pump_t *pump)
{
    record_step(STEP_BIZ_INSTALL);
    if (g_biz_install_err != XIAOTAI_OK) return g_biz_install_err;
    g_installed_snapshot = snapshot;
    if (pump) g_installed_pump = *pump;
    return __real_xiaotai_live_business_install(snapshot, pump);
}

xiaotai_err_t __real_xiaotai_framework_start(const xiaotai_framework_config_t *config);
xiaotai_err_t __wrap_xiaotai_framework_start(const xiaotai_framework_config_t *config)
{
    record_step(STEP_FW_START);
    assert(config != NULL);
    g_fw_needs = config->available_needs;
    g_fw_module_count = config->module_count;
    g_fw_app_count = config->application_count;
    g_fw_reserve_terminal = config->reserve_owner_terminal;
    for (size_t i = 0U; i < config->module_count && i < 4U; ++i) {
        g_fw_mod_names[i] = config->modules[i] ? config->modules[i]->name : NULL;
    }
    for (size_t i = 0U; i < config->application_count && i < 4U; ++i) {
        g_fw_app_names[i] = config->applications[i] ? config->applications[i]->name : NULL;
    }
    if (g_fw_start_err != XIAOTAI_OK) return g_fw_start_err;
    if (g_delegate_fw_start) return __real_xiaotai_framework_start(config);
    return XIAOTAI_OK;
}

/* Direct test doubles for symbols outside xiaotai_live_start's link closure */
xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_live_network_t){
        .generation = 1U,
        .up = true,
        .ipv4 = true,
        .provisioning = XIAOTAI_UI_SETUP_OFF,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_module(const char *url, xiaotai_module_t *out)
{
    record_step(STEP_NET_MODULE);
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (g_net_mod_err != XIAOTAI_OK) return g_net_mod_err;
    if (url) {
        const size_t n = strnlen(url, sizeof(g_captured_url) - 1U);
        memcpy(g_captured_url, url, n);
        g_captured_url[n] = '\0';
    } else {
        g_captured_url[0] = '\0';
    }
    *out = (xiaotai_module_t){
        .name = "net",
        .needs = XIAOTAI_NEED_NETWORK,
        .init = fake_net_init,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display)
{
    record_step(STEP_UI_INSTALL);
    if (!display) return XIAOTAI_ERR_INVALID_ARG;
    if (g_ui_install_err != XIAOTAI_OK) return g_ui_install_err;
    g_installed_display = *display;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    record_step(STEP_UI_APP);
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (g_ui_app_err != XIAOTAI_OK) return g_ui_app_err;
    *out = (xiaotai_application_t){
        .name = "live_ui",
        .init = fake_ui_init,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *out)
{
    record_step(STEP_CONSOLE_APP);
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (g_console_app_err != XIAOTAI_OK) return g_console_app_err;
    *out = (xiaotai_application_t){
        .name = "live_console",
        .init = fake_console_init,
    };
    return XIAOTAI_OK;
}

static void test_exact_order_and_boot_once(void)
{
    reset_harness();
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(g_boot_calls == 1U);
    assert(g_step_count == 9U);
    assert(g_steps[0] == STEP_BOOT);
    assert(g_steps[1] == STEP_HAL_PREPARE);
    assert(g_steps[2] == STEP_PUMP_GET);
    assert(g_steps[3] == STEP_UI_INSTALL);
    assert(g_steps[4] == STEP_BIZ_INSTALL);
    assert(g_steps[5] == STEP_NET_MODULE);
    assert(g_steps[6] == STEP_UI_APP);
    assert(g_steps[7] == STEP_CONSOLE_APP);
    assert(g_steps[8] == STEP_FW_START);

    assert(g_installed_display.present == fake_present && g_installed_display.poll == fake_poll);
    assert(g_installed_snapshot == xiaotai_net_live_snapshot);
    assert(g_installed_pump.start == fake_pump_start && g_installed_pump.stop == fake_pump_stop);
    assert(strcmp(g_captured_url, "http://ep.example.test/services") == 0);
    assert(g_fw_needs == g_prepare_needs);
    assert(g_fw_reserve_terminal);
    assert(g_fw_module_count == 3U);
    assert(strcmp(g_fw_mod_names[0], "identity") == 0);
    assert(strcmp(g_fw_mod_names[1], "net") == 0);
    assert(strcmp(g_fw_mod_names[2], "live") == 0);
    assert(g_fw_app_count == 2U);
    assert(strcmp(g_fw_app_names[0], "live_ui") == 0);
    assert(strcmp(g_fw_app_names[1], "live_console") == 0);

    /* boot == NULL safely skipped, still runs steps 2..6 in order */
    reset_harness();
    xiaotai_esp_app_start(NULL, NULL);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(g_boot_calls == 0U);
    assert(g_step_count == 8U);
    assert(g_steps[0] == STEP_HAL_PREPARE);
    assert(g_steps[7] == STEP_FW_START);
}

static void test_step_failure_aborts_without_advancing(void)
{
    /* Fail at step 2: hal_live_prepare */
    reset_harness();
    g_prepare_err = XIAOTAI_FAIL;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_FAIL);
    assert(g_step_count == 2U && g_steps[0] == STEP_BOOT && g_steps[1] == STEP_HAL_PREPARE);

    /* Fail at step 3: net_live_pump_get */
    reset_harness();
    g_pump_err = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(g_step_count == 3U && g_steps[2] == STEP_PUMP_GET);

    /* Fail at step 4: live_ui_install */
    reset_harness();
    g_ui_install_err = XIAOTAI_ERR_INVALID_ARG;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_ARG);
    assert(g_step_count == 4U && g_steps[3] == STEP_UI_INSTALL);

    /* Fail at step 5: live_business_install */
    reset_harness();
    g_biz_install_err = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(g_step_count == 5U && g_steps[4] == STEP_BIZ_INSTALL);

    /* Fail at step 6a: net_live_module */
    reset_harness();
    g_net_mod_err = XIAOTAI_ERR_INVALID_ARG;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_ARG);
    assert(g_step_count == 6U && g_steps[5] == STEP_NET_MODULE);

    /* Fail at step 6b: live_ui_app */
    reset_harness();
    g_ui_app_err = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(g_step_count == 7U && g_steps[6] == STEP_UI_APP);

    /* Fail at step 6c: live_console_app */
    reset_harness();
    g_console_app_err = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(g_step_count == 8U && g_steps[7] == STEP_CONSOLE_APP);

    /* Fail at step 6d: framework_start */
    reset_harness();
    g_fw_start_err = XIAOTAI_ERR_NO_MEM;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_NO_MEM);
    assert(g_step_count == 9U && g_steps[8] == STEP_FW_START);
}

static void test_real_framework_mount_and_cleanup_on_failure(void)
{
    /* 1. Full real framework_start mounts identity + net + live + ui + console */
    reset_harness();
    g_delegate_fw_start = true;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(xiaotai_framework_active());
    assert(g_net_init_calls == 1U && g_ui_init_calls == 1U && g_console_init_calls == 1U);

    /* Calling xiaotai_esp_app_start while active must reject without calling boot() again */
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_ERR_INVALID_STATE);
    assert(g_boot_calls == 1U);

    /* UI snapshot works and reflects initial online projection from live_module_start */
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(snap)};
    assert(xiaotai_ui_snapshot(&snap) == XIAOTAI_OK);
    assert(snap.online == 1U);

    /* Real #152 production binding fingerprint wiring succeeds once MAC is known */
    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    assert(xiaotai_live_start_bind_fingerprint(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_live_start_bind_fingerprint(mac) == XIAOTAI_OK);

    /* 2. Downstream app init failure inside framework_start must clean up s_cloud_session (zero leaks) */
    reset_harness();
    g_delegate_fw_start = true;
    g_fail_ui_app_init = true;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_FAIL);
    assert(!xiaotai_framework_active());
    assert(xiaotai_live_start_bind_fingerprint(mac) == XIAOTAI_ERR_INVALID_STATE);

    reset_harness();
}

static bool wait_snap(bool (*pred)(const xiaotai_ui_snapshot_t *), xiaotai_ui_snapshot_t *out, uint32_t timeout_ms)
{
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000LL;
    while (xiaotai_time_us() < deadline) {
        xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(s)};
        if (xiaotai_ui_snapshot(&s) == XIAOTAI_OK && pred(&s)) {
            if (out) *out = s;
            return true;
        }
        xiaotai_delay_ms(5U);
    }
    return false;
}

static bool snap_pending_confirm(const xiaotai_ui_snapshot_t *s)
{
    return s->binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM && s->binding.generation != 0U;
}

static bool snap_resident_with_contacts(const xiaotai_ui_snapshot_t *s)
{
    return s->binding.state == XIAOTAI_UI_BOUND && s->online == 1U && s->resident == 1U && s->device_count == 1U;
}

static bool snap_ringing(const xiaotai_ui_snapshot_t *s)
{
    return s->call.state == XIAOTAI_UI_CALL_RINGING && s->call.ringing == 1U;
}

static bool snap_offline(const xiaotai_ui_snapshot_t *s)
{
    return s->online == 0U && s->resident == 0U;
}

static void test_production_online_binding_and_presence_chain(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_send_bind_grant, true);

    g_delegate_fw_start = true;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(xiaotai_framework_active());

    /* 1. Network up + station MAC triggers #152 first binding automatically when unbound. */
    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up_args = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up_args, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up_args, NULL, 0U) == XIAOTAI_OK);

    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_pending_confirm, &snap, 5000U));
    assert(atomic_load(&g_http_reports) >= 1U);

    /* 2. Local BIND_CONFIRM persists identity -> BOUND -> automatically logs in,
     * starts cloud online MQTT, publishes device.profile via xiaotai_presence_publish(),
     * and loads contacts into L2 business! */
    const xiaotai_ui_request_t confirm_req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof(confirm_req),
        .action = XIAOTAI_UI_BIND_CONFIRM,
        .generation = snap.binding.generation,
    };
    assert(xiaotai_ui_post(&confirm_req) == XIAOTAI_OK);
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));

    assert(atomic_load(&g_http_logins) == 1U);
    assert(atomic_load(&g_online_starts) == 1U);
    assert(atomic_load(&g_http_profiles) >= 1U);
    assert(atomic_load(&g_presence_publishes) >= 1U);
    assert(atomic_load(&g_http_contacts) >= 1U);
    assert(atomic_load(&g_mqtt_creates_plain) >= 1U);
    assert(atomic_load(&g_mqtt_creates_opts) >= 1U);
    assert(atomic_load(&g_mqtt_publishes) >= 2U);

    /* Duplicate net.up with same generation MUST be idempotent (no duplicate login/online_start). */
    assert(xiaotai_event_emit("net.up", &up_args, NULL, 0U) == XIAOTAI_OK);
    xiaotai_delay_ms(50U);
    assert(atomic_load(&g_http_logins) == 1U);
    assert(atomic_load(&g_online_starts) == 1U);

    /* 3. Presence reconnect (presence.changed value=1) re-publishes profile via xiaotai_presence_publish(). */
    const unsigned pub_before = atomic_load(&g_presence_publishes);
    const xiaotai_args_t pres_up = {.value = 1};
    assert(xiaotai_event_emit("presence.changed", &pres_up, NULL, 0U) == XIAOTAI_OK);
    const int64_t pub_deadline = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < pub_deadline && atomic_load(&g_presence_publishes) <= pub_before) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&g_presence_publishes) > pub_before);

    /* 4. Incoming cloud call signal feeds L2 business state machine -> RINGING. */
    uint64_t online_gen = 0U;
    assert(g_last_online_session != NULL);
    assert(xiaotai_cloud_service_online_generation(g_last_online_session, &online_gen) == XIAOTAI_OK && online_gen != 0U);
    xiaotai_cloud_service_call_signal sig = {
        .online_generation = online_gen,
        .kind = XIAOTAI_CLOUD_SERVICE_CALL_INCOMING,
        .room_id = "room-prod-01",
        .caller_id = "peer-dev-01",
    };
    assert(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &sig, sizeof(sig)) == XIAOTAI_OK);
    assert(wait_snap(snap_ringing, &snap, 3000U));

    /* 5. Network down stops cloud online session cleanly and clears online/resident. */
    assert(xiaotai_event_emit("net.down", NULL, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_offline, &snap, 5000U));
    assert(atomic_load(&g_online_stops) >= 1U);

    reset_harness();
}

static void install_bound_identity(void)
{
    assert(first_identity_install("prod-dev-01", "prod-secret-01") == XIAOTAI_OK);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    xiaotai_ui_binding_t b = {.state = XIAOTAI_UI_BOUND};
    assert(xiaotai_live_set_binding(&b) == XIAOTAI_OK);
}

/* P0-1: First call signal arriving immediately after online_start (while /profile HTTP
 * is still in flight) AND after presence.changed(0 -> 1) MUST NOT be dropped. */
static void test_p0_1_online_window_first_packet_not_dropped(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    atomic_store(&g_inject_signal_during_online_start, true);
    atomic_store(&g_inject_signal_during_profile, false);
    atomic_store(&g_profile_signal_injected, false);

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    /* Part 1: Signal emitted BEFORE online_start even returns MUST be buffered and ring! */
    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_ringing, &snap, 5000U));
    assert(!atomic_load(&g_inject_signal_during_online_start));
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));

    /* Hangup/reject first call so we return to IDLE before testing /profile & reconnect windows. */
    const xiaotai_ui_request_t reject_req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof(reject_req),
        .action = XIAOTAI_UI_REJECT,
        .generation = snap.call.generation,
    };
    assert(xiaotai_ui_post(&reject_req) == XIAOTAI_OK);
    const int64_t idle_deadline = xiaotai_time_us() + 3000000LL;
    while (xiaotai_time_us() < idle_deadline) {
        xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(s)};
        if (xiaotai_ui_snapshot(&s) == XIAOTAI_OK && s.call.state == XIAOTAI_UI_CALL_IDLE) break;
        xiaotai_delay_ms(5U);
    }

    /* Part 2: Reconnect window (presence.changed 0 -> 1) with signal arriving DURING /profile HTTP! */
    atomic_store(&g_inject_signal_during_profile, true);
    const xiaotai_args_t pres_down = {.value = 0};
    assert(xiaotai_event_emit("presence.changed", &pres_down, NULL, 0U) == XIAOTAI_OK);
    xiaotai_delay_ms(20U);
    atomic_store(&g_profile_signal_injected, false);
    const xiaotai_args_t pres_up = {.value = 1};
    assert(xiaotai_event_emit("presence.changed", &pres_up, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_ringing, &snap, 5000U));
    assert(atomic_load(&g_profile_signal_injected));

    reset_harness();
}

/* P0-2: online_stop returning BUSY must NOT lose pending-stop state or leave cloud_service
 * permanently stuck in BUSY; worker retries online_stop until clean and next net.up reconnects. */
static void test_p0_2_online_stop_busy_retry_and_recovery(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
    assert(atomic_load(&g_online_starts) == 1U);

    /* Inject 2 transient BUSY failures on online_stop during net.down. */
    atomic_store(&g_fail_online_stop_busy, 2);
    assert(xiaotai_event_emit("net.down", NULL, NULL, 0U) == XIAOTAI_OK);
    const int64_t stop_deadline = xiaotai_time_us() + 5000000LL;
    while (xiaotai_time_us() < stop_deadline && atomic_load(&g_online_stop_ok) < 1U) {
        xiaotai_delay_ms(10U);
    }
    assert(atomic_load(&g_online_stops) >= 3U);
    assert(atomic_load(&g_online_stop_ok) >= 1U);
    assert(wait_snap(snap_offline, &snap, 3000U));

    /* Subsequent net.up MUST cleanly login and restart online session (not stuck BUSY). */
    const xiaotai_args_t up2 = {.value = 2};
    assert(xiaotai_event_emit("net.live.mac", &up2, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up2, NULL, 0U) == XIAOTAI_OK);
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
    assert(atomic_load(&g_online_starts) == 2U);

    reset_harness();
}

/* P0-3 (production end-to-end): First bind saves identity durably, then guest ack publish
 * hits NOT_SENT (NO_MEM). Production live_start MUST recover cleanly into bound online mode
 * without getting permanently stuck in BUSY! */
static void test_p0_3_not_sent_receipt_unblocks_production_online(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    atomic_store(&g_send_bind_grant, true);
    atomic_store(&g_fail_guest_publish_err, (int)XIAOTAI_ERR_NO_MEM);

    g_delegate_fw_start = true;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_pending_confirm, &snap, 5000U));

    const xiaotai_ui_request_t confirm_req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof(confirm_req),
        .action = XIAOTAI_UI_BIND_CONFIRM,
        .generation = snap.binding.generation,
    };
    assert(xiaotai_ui_post(&confirm_req) == XIAOTAI_OK);

    /* Must recover and reach bound online + resident + contacts despite initial NOT_SENT! */
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));
    assert(atomic_load(&g_online_starts) == 1U);
    assert(atomic_load(&g_presence_publishes) >= 1U);

    reset_harness();
}

/* P0-4: Interruptible clock sync during 15s NTP stall (no 5s timeout + UAF on reset),
 * AND persistent BUSY during reset retains s_cloud_session handle instead of losing it. */
static void test_p0_4_clock_sync_interrupt_and_busy_handle_retention(void)
{
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    xiaotai_clock_host_reset();
    xiaotai_clock_host_hold(true);

    g_delegate_fw_start = true;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    const uint8_t mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};
    const xiaotai_args_t up1 = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);

    /* Wait until live_online_worker enters clock synchronization (stalled by hold=true). */
    const int64_t wait_dl = xiaotai_time_us() + 2000000LL;
    while (xiaotai_time_us() < wait_dl) {
        xiaotai_clock_stats_t cst = {0};
        xiaotai_clock_stats(&cst);
        if (cst.starts > 0U) break;
        xiaotai_delay_ms(5U);
    }

    /* Reset MUST interrupt clock wait promptly (< 2s, NOT wait 5s and destroy session under UAF). */
    const int64_t t0 = xiaotai_time_us();
    xiaotai_live_start_reset();
    const int64_t elapsed_us = xiaotai_time_us() - t0;
    assert(elapsed_us < 2000000LL);
    xiaotai_clock_host_hold(false);

    /* Part B: Persistent BUSY during reset must retain s_cloud_session (zero handle loss),
     * and once BUSY clears a second reset cleanly destroys it with zero LSan leaks. */
    reset_harness();
    xiaotai_kv_host_clear();
    xiaotai_http_host_set_responder(prod_http_responder, NULL, false);
    g_delegate_fw_start = true;
    xiaotai_esp_app_start("http://ep.example.test/services", fake_boot);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    install_bound_identity();

    assert(xiaotai_event_emit("net.live.mac", &up1, mac, sizeof(mac)) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up1, NULL, 0U) == XIAOTAI_OK);
    xiaotai_ui_snapshot_t snap = {0};
    assert(wait_snap(snap_resident_with_contacts, &snap, 5000U));

    atomic_store(&g_hold_session_destroy_busy, true);
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    /* Handle MUST still be retained (not nulled out -> bind_fingerprint does NOT return INVALID_STATE). */
    assert(xiaotai_live_start_bind_fingerprint(mac) != XIAOTAI_ERR_INVALID_STATE);

    atomic_store(&g_hold_session_destroy_busy, false);
    xiaotai_live_start_reset();
    /* Now cleanly reclaimed! */
    assert(xiaotai_live_start_bind_fingerprint(mac) == XIAOTAI_ERR_INVALID_STATE);

    reset_harness();
}

int main(int argc, char **argv)
{
    if (argc == 2) {
        if (strcmp(argv[1], "p0_1") == 0) { test_p0_1_online_window_first_packet_not_dropped(); return 0; }
        if (strcmp(argv[1], "p0_2") == 0) { test_p0_2_online_stop_busy_retry_and_recovery(); return 0; }
        if (strcmp(argv[1], "p0_3") == 0) { test_p0_3_not_sent_receipt_unblocks_production_online(); return 0; }
        if (strcmp(argv[1], "p0_4") == 0) { test_p0_4_clock_sync_interrupt_and_busy_handle_retention(); return 0; }
    }
    test_exact_order_and_boot_once();
    test_step_failure_aborts_without_advancing();
    test_real_framework_mount_and_cleanup_on_failure();
    test_production_online_binding_and_presence_chain();
    test_p0_1_online_window_first_packet_not_dropped();
    test_p0_2_online_stop_busy_retry_and_recovery();
    test_p0_3_not_sent_receipt_unblocks_production_online();
    test_p0_4_clock_sync_interrupt_and_busy_handle_retention();
    printf("cloud_live_start: PASS\n");
    return 0;
}
