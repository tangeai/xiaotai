// SPDX-License-Identifier: MIT
/* A product whose earlier firmware kept the binding as one 322-byte record in
 * its own namespace starts through the real xiaotai_app_start():
 *   - a record that reads is used as it is: signed login with the spelling and
 *     the client id the platform knows, no first binding, not one byte rewritten;
 *   - a record that does not read is never bound over and never overwritten;
 *   - an empty device binds and stores the same record in the same place;
 *   - an unbind and a factory reset erase that record alone.
 * live_start.c is compiled into this executable with the product's three
 * XIAOTAI_LIVE_LEGACY_* definitions. Built without them, the same source is
 * the counter-example: the record is not looked at. */
#include <assert.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/live_provider.h"
#include "live_start.h"
#include "xiaotai/app_start.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/framework.h"
#include "xiaotai/identity.h"
#include "xiaotai/console_live.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/net_api_live.h"
#include "xiaotai/net_live.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/live_business.h"
#include "xiaotai/needs.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"
#include "xiaotai/preferences.h"
#include "xiaotai/ui_contract.h"
#include "xiaotai_clock_host.h"
#include "xiaotai_http_host.h"
#include "xiaotai_kv_host.h"
#include "xiaotai_mqtt_host.h"

enum { RECORD_ID_BYTES = 65, RECORD_BYTES = 322, KV_WAIT_MS = 1000, QUIET_MS = 500, REACH_MS = 5000 };

#define OLD_SPACE "oldfw"
#define OLD_KEY "identity"
#define OLD_ID "old-dev-01"
#define OLD_SECRET "old-secret-01"
#define NEW_ID "new-dev-02"
#define NEW_SECRET "new-secret-02"

static const uint8_t k_mac[6] = {0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU};

/* ------------------------------------------------------------ external peers */

static atomic_uint g_reports, g_logins, g_unbound_logins_left;
/* Written by the worker before the matching counter advances. */
static char g_login_device[80], g_login_mac[32], g_report_body[512], g_login_client_id[80];

static void copy_text(char *out, size_t capacity, const char *text)
{
    (void)snprintf(out, capacity, "%s", text ? text : "");
}

static void platform(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
                       "\"mqtt-srv\":\"mqtt://broker.test\"}";
    r->status = 200;
    if (strstr(q->url, "/report")) {
        const size_t n = q->body_size < sizeof(g_report_body) ? q->body_size : sizeof(g_report_body) - 1U;
        if (q->body) memcpy(g_report_body, q->body, n);
        g_report_body[q->body ? n : 0U] = '\0';
        atomic_fetch_add(&g_reports, 1U);
        body = "{\"code\":200,\"data\":{\"code\":\"246810\",\"temp_client_id\":\"guest\",\"temp_token\":\"tok\"}}";
    } else if (strstr(q->url, "/token")) {
        for (size_t i = 0U; i < q->header_count; ++i) {
            if (strcmp(q->headers[i].name, "X-Device-Id") == 0) {
                copy_text(g_login_device, sizeof g_login_device, q->headers[i].value);
            } else if (strcmp(q->headers[i].name, "X-Mac") == 0) {
                copy_text(g_login_mac, sizeof g_login_mac, q->headers[i].value);
            }
        }
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"live-mqtt-token\"}}";
        if (atomic_load(&g_unbound_logins_left) != 0U) {
            atomic_fetch_sub(&g_unbound_logins_left, 1U);
            r->status = 410;
            body = "{\"code\":6006,\"msg\":\"unbound\"}";
        }
        atomic_fetch_add(&g_logins, 1U);
    } else if (strstr(q->url, "/profile")) {
        body = "{\"code\":200,\"data\":{}}";
    } else if (strstr(q->url, "/contacts")) {
        body = "{\"code\":200,\"data\":{\"contacts\":[]}}";
    }
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
}

static void broker_accept(xiaotai_mqtt_t *client)
{
    const uint8_t qos = 1U;
    (void)xiaotai_mqtt_host_suback(client, true, &qos, 1U);
    xiaotai_mqtt_host_puback(client, true);
}

/* The client id is not part of the login request: the session keeps it for the
 * real-time transport, so it is read where the startup code hands it over. */
xiaotai_err_t __real_xiaotai_cloud_service_session_login_with_client_id(xiaotai_cloud_service_session *,
                                                                        const xiaotai_cloud_service_login_fields *,
                                                                        const char *, uint32_t);
xiaotai_err_t __wrap_xiaotai_cloud_service_session_login_with_client_id(xiaotai_cloud_service_session *session,
                                                                        const xiaotai_cloud_service_login_fields *in,
                                                                        const char *client_id, uint32_t timeout_ms)
{
    copy_text(g_login_client_id, sizeof g_login_client_id, client_id);
    return __real_xiaotai_cloud_service_session_login_with_client_id(session, in, client_id, timeout_ms);
}

xiaotai_err_t __real_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *, xiaotai_mqtt_t **);
xiaotai_err_t __wrap_xiaotai_mqtt_create(const xiaotai_mqtt_config_t *config, xiaotai_mqtt_t **out)
{
    const xiaotai_err_t err = __real_xiaotai_mqtt_create(config, out);
    if (err == XIAOTAI_OK) broker_accept(*out);
    return err;
}

xiaotai_err_t __real_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *,
                                                      const xiaotai_mqtt_create_options_t *, xiaotai_mqtt_t **);
xiaotai_err_t __wrap_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *config,
                                                      const xiaotai_mqtt_create_options_t *options,
                                                      xiaotai_mqtt_t **out)
{
    const xiaotai_err_t err = __real_xiaotai_mqtt_create_with_options(config, options, out);
    if (err == XIAOTAI_OK) broker_accept(*out);
    return err;
}

/* The user confirms in the app as soon as the device waits for its grant. */
xiaotai_err_t __real_xiaotai_mqtt_subscribe(xiaotai_mqtt_t *, const xiaotai_mqtt_topic_t *, size_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_subscribe(xiaotai_mqtt_t *client, const xiaotai_mqtt_topic_t *topics, size_t count,
                                            int32_t *id)
{
    static const char grant[] = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"" NEW_ID
                                "\",\"device_key\":\"" NEW_SECRET "\"}}";
    const xiaotai_err_t err = __real_xiaotai_mqtt_subscribe(client, topics, count, id);
    if (err == XIAOTAI_OK && count == 1U && topics && strstr(topics->topic, "guest")) {
        const size_t size = sizeof(grant) - 1U;
        (void)xiaotai_mqtt_host_message(client, topics->topic, grant, size, 1, 5, false, false, &size, 1);
        (void)xiaotai_mqtt_host_flush(client, 500U);
    }
    return err;
}

/* ------------------------------------------------- the rest of the product */

static xiaotai_err_t no_present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *rgb565)
{
    (void)x; (void)y; (void)w; (void)h; (void)rgb565;
    return XIAOTAI_OK;
}

static xiaotai_err_t no_input(xiaotai_live_input_t *out)
{
    memset(out, 0, sizeof *out);
    return XIAOTAI_OK;
}

static xiaotai_err_t pump_start(uint64_t generation, uint8_t audio, uint8_t video)
{
    (void)generation; (void)audio; (void)video;
    return XIAOTAI_OK;
}

static xiaotai_err_t pump_stop(uint64_t generation)
{
    (void)generation;
    return XIAOTAI_OK;
}

/* The network owner forgets its own entries; not simulated here, so whatever
 * disappears from the namespace was erased by the code under test. */
static void net_reprovision(const xiaotai_args_t *args, void *ctx)
{
    (void)ctx;
    const xiaotai_args_t done = {.value = args ? args->value : 0};
    const int32_t code = (int32_t)XIAOTAI_OK;
    (void)xiaotai_event_emit("net.live.reprovision.done", &done, &code, sizeof code);
}

static xiaotai_err_t net_init(void)
{
    return xiaotai_intent_handle_ex("net.live.reprovision", net_reprovision, NULL, XIAOTAI_INTENT_LOCAL);
}

static xiaotai_err_t app_init(void) { return XIAOTAI_OK; }

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return NULL; }

xiaotai_err_t xiaotai_hal_live_prepare(uint32_t *available_needs, xiaotai_live_display_t *out)
{
    *available_needs = XIAOTAI_NEED_NETWORK | XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY;
    *out = (xiaotai_live_display_t){
        .width = 320U, .height = 240U, .strip_rows = 16U, .present = no_present, .poll = no_input};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_pump_get(xiaotai_live_pump_t *out)
{
    *out = (xiaotai_live_pump_t){.start = pump_start, .stop = pump_stop};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_boot_wifi_saved(bool *out)
{
    *out = true;
    return XIAOTAI_OK;
}

xiaotai_live_boot_network_t xiaotai_net_live_boot_network(void)
{
    return XIAOTAI_LIVE_BOOT_NET_SAVED;
}

xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *out)
{
    *out = (xiaotai_live_network_t){
        .generation = 1U, .up = true, .ipv4 = true, .provisioning = XIAOTAI_UI_SETUP_OFF};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_module(const char *url, xiaotai_module_t *out)
{
    (void)url;
    *out = (xiaotai_module_t){.name = "net", .needs = XIAOTAI_NEED_NETWORK, .init = net_init};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display)
{
    (void)display;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *source)
{
    (void)source;
    return XIAOTAI_OK;
}

void xiaotai_live_ui_reset(void) { assert(!xiaotai_framework_active()); }

xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    *out = (xiaotai_application_t){.name = "live_ui", .init = app_init};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *out)
{
    *out = (xiaotai_application_t){.name = "live_console", .init = app_init};
    return XIAOTAI_OK;
}

/* ------------------------------------------------------------------ harness */

/* Power off: everything but persistent storage is forgotten. */
static void power_off(void)
{
    xiaotai_live_start_reset();
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    xiaotai_live_reset();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();
    xiaotai_http_host_set_responder(NULL, NULL, false);
    xiaotai_clock_host_reset();
    atomic_store(&g_reports, 0U);
    atomic_store(&g_logins, 0U);
    atomic_store(&g_unbound_logins_left, 0U);
    g_login_device[0] = g_login_mac[0] = g_report_body[0] = g_login_client_id[0] = '\0';
}

static void blank_device(void)
{
    power_off();
    xiaotai_kv_host_clear();
    assert(xiaotai_kv_init() == XIAOTAI_OK);
}

static void power_on(void)
{
    xiaotai_http_host_set_responder(platform, NULL, false);
    xiaotai_app_start("http://ep.example.test/services", NULL);
    assert(xiaotai_live_start_last_error() == XIAOTAI_OK);
    assert(xiaotai_framework_active());
}

static void network_up(void)
{
    const xiaotai_args_t up = {.value = 1};
    assert(xiaotai_event_emit("net.live.mac", &up, k_mac, sizeof k_mac) == XIAOTAI_OK);
    assert(xiaotai_event_emit("net.up", &up, NULL, 0U) == XIAOTAI_OK);
}

static xiaotai_err_t read_snapshot(xiaotai_ui_snapshot_t *out,
                                   xiaotai_err_t (*read_once)(xiaotai_ui_snapshot_t *),
                                   int64_t (*now_us)(void), int64_t timeout_us)
{
    const int64_t deadline = now_us() + timeout_us;
    do {
        const xiaotai_err_t err = read_once(out);
        if (err != XIAOTAI_ERR_BUSY || now_us() >= deadline) return err;
        xiaotai_delay_ms(1U);
    } while (now_us() < deadline);
    return XIAOTAI_ERR_BUSY;
}

static xiaotai_ui_snapshot_t snapshot(void)
{
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
    const xiaotai_err_t err = read_snapshot(&s, xiaotai_ui_snapshot, xiaotai_time_us, 100000LL);
    if (err != XIAOTAI_OK) fprintf(stderr, "xiaotai_ui_snapshot failed: %d\n", (int)err);
    assert(err == XIAOTAI_OK);
    return s;
}

/* Each scripted read consumes one millisecond regardless of host scheduling. */
static unsigned snapshot_calls;
static unsigned busy_reads;
static xiaotai_err_t snapshot_result;

static int64_t scripted_time_us(void)
{
    return snapshot_calls * 1000LL;
}

static xiaotai_err_t scripted_snapshot(xiaotai_ui_snapshot_t *out)
{
    assert(out->version == XIAOTAI_UI_CONTRACT_VERSION && out->size == sizeof *out);
    if (++snapshot_calls <= busy_reads) return XIAOTAI_ERR_BUSY;
    if (snapshot_result == XIAOTAI_OK) out->online = 1U;
    return snapshot_result;
}

static void test_snapshot_retry(void)
{
    xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
    snapshot_calls = 0U;
    busy_reads = 1U;
    snapshot_result = XIAOTAI_OK;
    assert(read_snapshot(&s, scripted_snapshot, scripted_time_us, 2000LL) == XIAOTAI_OK);
    assert(snapshot_calls == 2U && s.online == 1U);

    snapshot_calls = 0U;
    busy_reads = 2U; /* A third read would succeed, but is already too late. */
    assert(read_snapshot(&s, scripted_snapshot, scripted_time_us, 2000LL) == XIAOTAI_ERR_BUSY);
    assert(snapshot_calls == 2U);

    snapshot_calls = 0U;
    busy_reads = 0U;
    snapshot_result = XIAOTAI_ERR_INVALID_STATE;
    assert(read_snapshot(&s, scripted_snapshot, scripted_time_us, 2000LL) == XIAOTAI_ERR_INVALID_STATE);
    assert(snapshot_calls == 1U);
}

static bool resident(void)
{
    const xiaotai_ui_snapshot_t s = snapshot();
    return s.binding.state == XIAOTAI_UI_BOUND && s.online == 1U && s.resident == 1U;
}

static bool reach(bool (*reached)(void))
{
    const int64_t deadline = xiaotai_time_us() + (int64_t)REACH_MS * 1000LL;
    while (xiaotai_time_us() < deadline) {
        if (reached()) return true;
        xiaotai_delay_ms(5U);
    }
    return false;
}

static bool holds(const char *space, const char *key, const void *expected, size_t expected_size)
{
    uint8_t data[400];
    size_t size = sizeof data;
    return xiaotai_kv_get_blob_strict(space, key, data, &size, KV_WAIT_MS) == XIAOTAI_OK && size == expected_size &&
           memcmp(data, expected, size) == 0;
}

/* As the earlier firmware may have left it: bytes behind a terminator are not
 * necessarily zero, and rewriting them would already be a change. */
static void make_record(uint8_t record[RECORD_BYTES], const char *id, const char *secret, uint8_t fill)
{
    memset(record, fill, RECORD_BYTES);
    memcpy(record, id, strlen(id) + 1U);
    memcpy(record + RECORD_ID_BYTES, secret, strlen(secret) + 1U);
}

static void store(const char *key, const void *data, size_t size)
{
    assert(xiaotai_kv_set(OLD_SPACE, key, data, size, KV_WAIT_MS) == XIAOTAI_OK);
}

static void pass(const char *name)
{
    printf("  [pass] %s\n", name);
    (void)fflush(stdout);
}

#ifdef XIAOTAI_LIVE_LEGACY_IDENTITY_SPACE

/* Another owner's entry in the same namespace. */
static const uint8_t k_wifi[98] = {'h', 'o', 'm', 'e', 0, 0x5AU, [97] = 0xA5U};

static bool absent(const char *space, const char *key)
{
    uint8_t byte;
    size_t size = sizeof byte;
    return xiaotai_kv_get_blob_strict(space, key, &byte, &size, KV_WAIT_MS) == XIAOTAI_ERR_NOT_FOUND;
}

static void assert_known_to_platform(const char *device_id)
{
    assert(strcmp(g_login_device, device_id) == 0);
    assert(strcmp(g_login_mac, "aa:bb:cc:dd:ee:ff") == 0);
    assert(strcmp(g_login_client_id, "mini-aabbccddeeff") == 0);
}

static void test_valid(void)
{
    uint8_t record[RECORD_BYTES];
    make_record(record, OLD_ID, OLD_SECRET, 0xC3U);
    blank_device();
    store(OLD_KEY, record, sizeof record);
    store("wifi", k_wifi, sizeof k_wifi);

    power_on();
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    assert(xiaotai_identity_matches(OLD_ID, OLD_SECRET));
    network_up();
    assert(reach(resident));
    assert_known_to_platform(OLD_ID);
    assert(atomic_load(&g_reports) == 0U);
    assert(holds(OLD_SPACE, OLD_KEY, record, sizeof record));
    assert(holds(OLD_SPACE, "wifi", k_wifi, sizeof k_wifi));
    power_off();
    pass("valid");
}

/* Started on something it cannot read, the device neither binds nor logs in,
 * and a save from any caller is refused. */
static void assert_left_alone(void)
{
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_UNREADABLE);
    network_up();
    xiaotai_delay_ms(QUIET_MS);
    assert(atomic_load(&g_reports) == 0U);
    assert(atomic_load(&g_logins) == 0U);
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_UNREADABLE);
    const xiaotai_identity_t other = {.device_id = NEW_ID, .device_key = NEW_SECRET};
    assert(xiaotai_identity_save(&other, NULL, NULL) == XIAOTAI_ERR_INVALID_STATE);
}

static void unreadable_blob(const void *data, size_t size)
{
    blank_device();
    store(OLD_KEY, data, size);
    power_on();
    assert_left_alone();
    assert(holds(OLD_SPACE, OLD_KEY, data, size));
    power_off();
}

static void test_wrong_size(void)
{
    uint8_t data[RECORD_BYTES + 1U] = {0};
    make_record(data, OLD_ID, OLD_SECRET, 0U);
    unreadable_blob(data, RECORD_BYTES - 1U);
    unreadable_blob(data, RECORD_BYTES + 1U);
    pass("wrong_size");
}

static void test_unterminated(void)
{
    uint8_t record[RECORD_BYTES];
    make_record(record, OLD_ID, OLD_SECRET, 0U);
    memset(record, 'd', RECORD_ID_BYTES);
    unreadable_blob(record, sizeof record);
    make_record(record, OLD_ID, OLD_SECRET, 0U);
    memset(record + RECORD_ID_BYTES, 'k', RECORD_BYTES - RECORD_ID_BYTES);
    unreadable_blob(record, sizeof record);
    pass("unterminated");
}

static void test_wrong_type(void)
{
    blank_device();
    assert(xiaotai_kv_set_str(OLD_SPACE, OLD_KEY, "not a record", KV_WAIT_MS) == XIAOTAI_OK);
    power_on();
    assert_left_alone();
    char text[32];
    assert(xiaotai_kv_get_str_strict(OLD_SPACE, OLD_KEY, text, sizeof text, KV_WAIT_MS) == XIAOTAI_OK);
    assert(strcmp(text, "not a record") == 0);
    power_off();
    pass("wrong_type");
}

/* The record is intact; only this boot could not read it. */
static void test_storage_failure(void)
{
    uint8_t record[RECORD_BYTES];
    make_record(record, OLD_ID, OLD_SECRET, 0U);
    for (int whole_space = 0; whole_space < 2; ++whole_space) {
        blank_device();
        store(OLD_KEY, record, sizeof record);
        if (whole_space) {
            xiaotai_kv_host_fail_open_space(OLD_SPACE, XIAOTAI_FAIL);
        } else {
            xiaotai_kv_host_fail_key(OLD_KEY, XIAOTAI_FAIL);
        }
        power_on();
        assert_left_alone();
        power_off();
        xiaotai_kv_host_fail_open_space(NULL, XIAOTAI_OK);
        xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
        assert(holds(OLD_SPACE, OLD_KEY, record, sizeof record));

        power_on();
        assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
        network_up();
        assert(reach(resident));
        assert_known_to_platform(OLD_ID);
        assert(atomic_load(&g_reports) == 0U);
        power_off();
    }
    pass("storage_failure");
}

static void assert_bound_in_old_place(void)
{
    uint8_t record[RECORD_BYTES];
    make_record(record, NEW_ID, NEW_SECRET, 0U);
    assert(atomic_load(&g_reports) >= 1U);
    assert(strstr(g_report_body, "aa:bb:cc:dd:ee:ff"));
    assert_known_to_platform(NEW_ID);
    assert(xiaotai_identity_matches(NEW_ID, NEW_SECRET));
    assert(holds(OLD_SPACE, OLD_KEY, record, sizeof record));
    assert(absent("tirtc_cfg", "device_id"));
    assert(absent("tirtc_cfg", "secret"));
    assert(absent("tirtc_cfg", "client_id"));
    assert(absent("tirtc_cfg", "identity_v1"));
}

static void test_empty(void)
{
    blank_device();
    power_on();
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
    network_up();
    assert(reach(resident));
    assert_bound_in_old_place();
    power_off();

    power_on();
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    network_up();
    assert(reach(resident));
    assert_known_to_platform(NEW_ID);
    assert(atomic_load(&g_reports) == 0U);
    power_off();
    pass("empty");
}

/* The old record signs the replacement request. The neighbouring entry
 * survives, and the accepted replacement uses the same layout. */
static void test_unbound_by_platform(void)
{
    uint8_t record[RECORD_BYTES];
    make_record(record, OLD_ID, OLD_SECRET, 0U);
    blank_device();
    store(OLD_KEY, record, sizeof record);
    store("wifi", k_wifi, sizeof k_wifi);
    atomic_store(&g_unbound_logins_left, 1U);
    power_on();
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    network_up();
    assert(reach(resident));
    assert(atomic_load(&g_logins) == 2U);
    assert_bound_in_old_place();
    assert(holds(OLD_SPACE, "wifi", k_wifi, sizeof k_wifi));
    power_off();
    pass("unbound_by_platform");
}

static bool reset_offered(void)
{
    return resident() && (snapshot().actions & (UINT64_C(1) << XIAOTAI_UI_FACTORY_RESET)) != 0U;
}

static void test_factory_reset(void)
{
    uint8_t record[RECORD_BYTES];
    make_record(record, OLD_ID, OLD_SECRET, 0U);
    blank_device();
    store(OLD_KEY, record, sizeof record);
    store("wifi", k_wifi, sizeof k_wifi);
    power_on();
    network_up();
    assert(reach(reset_offered));

    xiaotai_restart_hold(); /* keep this process; the request itself is what counts */
    const xiaotai_ui_request_t reset = {
        .version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof reset, .action = XIAOTAI_UI_FACTORY_RESET};
    assert(xiaotai_ui_post(&reset) == XIAOTAI_OK);
    assert(reach(xiaotai_restart_pending));
    assert(absent(OLD_SPACE, OLD_KEY));
    assert(holds(OLD_SPACE, "wifi", k_wifi, sizeof k_wifi));
    power_off();
    xiaotai_restart_release();

    power_on();
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
    power_off();
    pass("factory_reset");
}

static const struct {
    const char *name;
    void (*run)(void);
} k_cases[] = {
    {"valid", test_valid},
    {"wrong_size", test_wrong_size},
    {"unterminated", test_unterminated},
    {"wrong_type", test_wrong_type},
    {"storage_failure", test_storage_failure},
    {"empty", test_empty},
    {"unbound_by_platform", test_unbound_by_platform},
    {"factory_reset", test_factory_reset},
};

#else

/* Every other product: the record in that namespace is somebody else's data. */
static void test_ignored(void)
{
    uint8_t record[RECORD_BYTES];
    make_record(record, OLD_ID, OLD_SECRET, 0U);
    blank_device();
    store(OLD_KEY, record, sizeof record);
    power_on();
    assert(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
    network_up();
    assert(reach(resident));
    assert(atomic_load(&g_reports) >= 1U);
    assert(strstr(g_report_body, "AA:BB:CC:DD:EE:FF"));
    assert(strcmp(g_login_device, NEW_ID) == 0);
    assert(strcmp(g_login_mac, "AA:BB:CC:DD:EE:FF") == 0);
    assert(strncmp(g_login_client_id, "mini-", 5U) != 0);
    char text[XIAOTAI_IDENTITY_DEVICE_ID_MAX + 1U];
    assert(xiaotai_kv_get_str("tirtc_cfg", "device_id", text, sizeof text, KV_WAIT_MS) == XIAOTAI_OK);
    assert(strcmp(text, NEW_ID) == 0);
    assert(holds(OLD_SPACE, OLD_KEY, record, sizeof record));
    power_off();
    pass("ignored");
}

static const struct {
    const char *name;
    void (*run)(void);
} k_cases[] = {{"ignored", test_ignored}};

#endif

int main(int argc, char **argv)
{
    test_snapshot_retry();
    unsigned ran = 0U;
    for (size_t i = 0U; i < sizeof(k_cases) / sizeof(k_cases[0]); ++i) {
        if (argc == 2 && strcmp(argv[1], k_cases[i].name) != 0) continue;
        k_cases[i].run();
        ++ran;
    }
    return ran != 0U ? 0 : 2;
}
