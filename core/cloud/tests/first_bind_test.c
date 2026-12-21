// SPDX-License-Identifier: MIT
#include "first_bind.h"
#include "first_identity.h"
#include "xiaotai/framework.h"
#include "xiaotai/identity.h"
#include "xiaotai/preferences.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"
#include "xiaotai_kv_host.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mqtt_host.h"
#include <assert.h>
#include <stdatomic.h>
#include <string.h>

typedef xiaotai_cloud_service_session Session;
typedef xiaotai_mqtt_t Client;
static Client *guest;
static atomic_uint opens, publishes, logins;
static atomic_bool drop, disconnect_now, replay;
static const char grant[] = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"fixture\",\"device_key\":\"test\"}}";
static const char *frame = grant;

bool __wrap_xiaotai_clock_synced(void) { return true; }

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    const char *body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
                       "\"mqtt-srv\":\"mqtt://broker.test\"}";
    if (strstr(q->url, "/report"))
        body = "{\"code\":200,\"data\":{\"code\":\"123456\",\"temp_client_id\":\"guest\",\"temp_token\":\"test\"}}";
    if (strstr(q->url, "/token")) {
        assert(xiaotai_identity_matches("fixture", "test"));
        logins++;
        body = "{\"code\":200,\"data\":{\"mqtt_token\":\"test\"}}";
    }
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
    r->status = 200;
}

xiaotai_err_t __real_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *,
    const xiaotai_mqtt_create_options_t *, Client **);
xiaotai_err_t __wrap_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *c,
    const xiaotai_mqtt_create_options_t *o, Client **out)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_create_with_options(c, o, out);
    if (!e) {
        opens++;
        guest = *out;
        uint8_t qos = 1;
        assert(!xiaotai_mqtt_host_suback(guest, true, &qos, 1));
    }
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_subscribe(Client *, const xiaotai_mqtt_topic_t *, size_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_subscribe(Client *c, const xiaotai_mqtt_topic_t *t, size_t n, int32_t *id)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_subscribe(c, t, n, id);
    if (!replay) return e;
    size_t len = strlen(frame);
    assert(!xiaotai_mqtt_host_message(c, t->topic, frame, len, 1, 5, false, false, &len, 1));
    assert(!xiaotai_mqtt_host_flush(c, 500));
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_publish(Client *, const char *, const void *, size_t, uint8_t,
                                          xiaotai_mqtt_send_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_publish(Client *c, const char *topic, const void *data, size_t n, uint8_t qos,
                                          xiaotai_mqtt_send_t mode, int32_t *id)
{
    assert(xiaotai_identity_matches("fixture", "test"));
    publishes++;
    xiaotai_mqtt_host_puback(c, !drop && !disconnect_now);
    xiaotai_err_t e = __real_xiaotai_mqtt_publish(c, topic, data, n, qos, mode, id);
    if (disconnect_now) assert(!xiaotai_mqtt_host_disconnect(c));
    return e;
}

static atomic_bool stop_failed;
xiaotai_err_t __real_xiaotai_mqtt_wait_stopped(Client *, xiaotai_mqtt_stop_ticket_t, uint32_t);
xiaotai_err_t __wrap_xiaotai_mqtt_wait_stopped(Client *c, xiaotai_mqtt_stop_ticket_t ticket, uint32_t ms)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_wait_stopped(c, ticket, ms);
    if (e == XIAOTAI_FAIL) stop_failed = true;
    return e;
}

static unsigned commits(void)
{
    xiaotai_kv_host_counts_t counts;
    xiaotai_kv_host_counts(&counts);
    return counts.commits;
}

static atomic_bool reject_commit, bad_readback;
xiaotai_err_t __real_xiaotai_kv_backend_commit(uint32_t handle);
xiaotai_err_t __wrap_xiaotai_kv_backend_commit(uint32_t handle)
{
    if (reject_commit) return XIAOTAI_FAIL;
    return __real_xiaotai_kv_backend_commit(handle);
}

xiaotai_err_t __real_xiaotai_kv_get_str(const char *, const char *, char *, size_t, uint32_t);
xiaotai_err_t __wrap_xiaotai_kv_get_str(const char *space, const char *key, char *out, size_t cap, uint32_t ms)
{
    xiaotai_err_t err = __real_xiaotai_kv_get_str(space, key, out, cap, ms);
    if (!err && bad_readback && !strcmp(key, "secret")) {
        assert(commits() == 1 && xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
        out[0] ^= 1;
    }
    return err;
}

static void boot(bool bound)
{
    static const xiaotai_module_t module = {.name = "identity", .init = xiaotai_engine_identity_init};
    static const xiaotai_module_t *const modules[] = {&module};
    const xiaotai_framework_config_t fw = {.modules = modules, .module_count = 1};
    const xiaotai_identity_config_t config = {.layout = XIAOTAI_IDENTITY_LAYOUT_STRINGS, .space = "fixture"};
    xiaotai_framework_reset();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();
    assert(!xiaotai_identity_configure(&config));
    assert(!xiaotai_framework_start(&fw));
    assert(xiaotai_identity_matches("fixture", "test") == bound);
}

static Session *session(void)
{
    Session *s = NULL;
    const xiaotai_cloud_service_session_options config = {
        .override_base = "http://base.test", .bind_budget_ms = 10000, .cleanup_margin_ms = 1000};
    assert(!xiaotai_cloud_service_session_create(&config, &s));
    return s;
}

static void release(first_bind_t *b)
{
    Session *s = b->session;
    for (int i = 0; i < 1000 && first_bind_close(b) == XIAOTAI_ERR_BUSY; i++) xiaotai_delay_ms(1);
    for (int i = 0; i < 1000 && s; i++) {
        if (xiaotai_cloud_service_session_destroy(&s)) xiaotai_delay_ms(1);
    }
    assert(!s);
}

static first_bind_t worker(void)
{
    return first_bind_init(first_identity_read, first_identity_install, first_identity_check);
}

static first_bind_t start(void)
{
    first_bind_t b = worker();
    char code[16];
    assert(!first_bind_start(&b, session(), "fixture", code, sizeof code, 500));
    assert(!strcmp(code, "123456"));
    size_t len = strlen(frame);
    assert(!xiaotai_mqtt_host_message(guest, "device/guest/cmd", frame, len, 1, 5, false, false, &len, 1));
    assert(!xiaotai_mqtt_host_flush(guest, 500));
    return b;
}

static void restart_login(void)
{
    boot(true);
    first_bind_t b = worker();
    Session *s = session();
    unsigned before = logins;
    assert(!first_bind_login(&b, s, "fixture", 500));
    assert(logins == before + 1 && b.delivery == XIAOTAI_CLOUD_SERVICE_NOT_SENT);
    release(&b);
}

static void normal(bool already_saved, bool conflict)
{
    xiaotai_kv_host_clear();
    boot(false);
    unsigned prior = publishes;
    if (conflict)
        frame = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"different\",\"device_key\":\"test\"}}";
    first_bind_t b = start();
    assert(!first_bind_receive(&b, 500));
    frame = grant;
    assert(!commits() && publishes == prior);
    if (already_saved) {
        /* Another attempt completed while this grant awaited approval. */
        xiaotai_identity_t saved = {.device_id = "fixture", .device_key = "test"};
        assert(!first_identity_install(saved.device_id, saved.device_key));
        xiaotai_identity_wipe(&saved, sizeof saved);
    }
    if (conflict) {
        assert(first_bind_save(&b, true) == XIAOTAI_ERR_INVALID_RESPONSE);
        assert(b.reason == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH);
        assert(first_bind_confirm(&b, 500) == XIAOTAI_ERR_INVALID_STATE);
        assert(publishes == prior);
    } else {
        assert(!first_bind_save(&b, true) && commits() == 1 && publishes == prior);
        assert(first_bind_save(&b, true) == XIAOTAI_ERR_INVALID_STATE);
        assert(!first_bind_confirm(&b, 500));
        assert(b.delivery == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED);
        assert(first_bind_confirm(&b, 500) == XIAOTAI_ERR_INVALID_STATE);
        assert(first_bind_retry(&b, 500) == XIAOTAI_ERR_INVALID_STATE && publishes == prior + 1);
    }
    xiaotai_kv_host_counts_t counts;
    xiaotai_kv_host_counts(&counts);
    assert(counts.writes == 4 && counts.commits == 1);
    release(&b);
    restart_login();
}

static void recovery(bool pending, bool conflict)
{
    xiaotai_kv_host_clear();
    boot(false);
    first_bind_t b = start();
    assert(!first_bind_receive(&b, 500));
    unsigned prior = publishes, connections = opens;
    stop_failed = false;
    xiaotai_mqtt_host_fail_stop(guest, false);
    if (pending) {
        assert(!xiaotai_mqtt_host_disconnect(guest));
    } else {
        assert(!first_bind_save(&b, true));
        disconnect_now = true;
        assert(first_bind_confirm(&b, 500) == XIAOTAI_FAIL);
        disconnect_now = false;
        assert(b.delivery == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
        prior++;
    }
    for (int i = 0; i < 1000 && !stop_failed; i++) xiaotai_delay_ms(1);
    assert(stop_failed);
    assert(first_bind_retry(&b, 500) == XIAOTAI_ERR_BUSY && opens == connections);
    if (!pending) assert(b.delivery == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
    if (conflict) frame = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"fixture\",\"device_key\":\"other\"}}";
    replay = true;
    xiaotai_mqtt_host_allow_retry(guest);
    xiaotai_err_t e = XIAOTAI_ERR_BUSY;
    for (int i = 0; i < 1000 && e == XIAOTAI_ERR_BUSY; i++) {
        xiaotai_delay_ms(1);
        e = first_bind_retry(&b, 500);
    }
    replay = false;
    frame = grant;
    assert(opens == connections + 1);
    if (conflict) {
        assert(e == XIAOTAI_ERR_INVALID_RESPONSE && b.reason == XIAOTAI_CLOUD_SERVICE_BIND_IDENTITY_MISMATCH);
        assert(publishes == prior && b.delivery == XIAOTAI_CLOUD_SERVICE_UNKNOWN);
    } else {
        assert(!e);
        if (pending) {
            assert(!commits() && publishes == prior);
            assert(!first_bind_save(&b, true));
            assert(!first_bind_confirm(&b, 500));
        }
        assert(b.delivery == XIAOTAI_CLOUD_SERVICE_BROKER_CONFIRMED);
        assert(first_bind_retry(&b, 500) == XIAOTAI_ERR_INVALID_STATE && publishes == prior + 1);
    }
    assert(commits() == 1);
    release(&b);
    restart_login();
}

int main(void)
{
    assert(!xiaotai_kv_init());
    xiaotai_http_host_set_responder(respond, NULL, true);
    xiaotai_kv_host_clear();
    boot(false);
    first_bind_t disconnected = {0};
    char code[16];
    Session *s = session();
    assert(first_bind_start(&disconnected, s, "fixture", code, sizeof code, 500) == XIAOTAI_ERR_INVALID_STATE);
    first_bind_t missing_install = first_bind_init(first_identity_read, NULL, first_identity_check);
    assert(first_bind_start(&missing_install, s, "fixture", code, sizeof code, 500) == XIAOTAI_ERR_INVALID_STATE);
    assert(!opens && !commits() && !publishes);
    assert(!xiaotai_cloud_service_session_destroy(&s));
    frame = "{\"type\":\"auth_grant\"}";
    first_bind_t b = start();
    assert(first_bind_receive(&b, 500) != XIAOTAI_OK);
    assert(!commits() && !publishes);
    release(&b);
    frame = grant;
    for (int fault = 0; fault < 6; fault++) {
        xiaotai_kv_host_clear();
        boot(false);
        b = start();
        assert(!first_bind_receive(&b, 500));
        assert(first_bind_confirm(&b, 500) == XIAOTAI_ERR_INVALID_STATE);
        if (fault == 1) xiaotai_kv_host_fail(XIAOTAI_FAIL);
        if (fault == 2) xiaotai_kv_host_fail_key("secret", XIAOTAI_FAIL);
        if (fault == 3) xiaotai_kv_host_fail_open_space("fixture", XIAOTAI_FAIL);
        reject_commit = fault == 4;
        bad_readback = fault == 5;
        assert(first_bind_save(&b, fault != 0) != XIAOTAI_OK);
        reject_commit = bad_readback = false;
        assert(b.storage_failed == (fault != 0));
        assert(!publishes && xiaotai_identity_state() != XIAOTAI_IDENTITY_VALID);
        assert(first_bind_confirm(&b, 500) == XIAOTAI_ERR_INVALID_STATE);
        release(&b);
        xiaotai_kv_host_fail(XIAOTAI_OK);
        xiaotai_kv_host_fail_key(NULL, XIAOTAI_OK);
        xiaotai_kv_host_fail_open_space(NULL, XIAOTAI_OK);
        b = start();
        assert(!first_bind_receive(&b, 500));
        assert(!first_bind_save(&b, true) && commits() == 1);
        release(&b); /* power loss before confirmation */
        restart_login();
        assert(!publishes);
    }
    xiaotai_kv_host_clear();
    boot(false);
    b = start();
    assert(!first_bind_receive(&b, 500));
    assert(!first_bind_save(&b, true) && commits() == 1 && !publishes);
    drop = true;
    assert(first_bind_confirm(&b, 100) == XIAOTAI_ERR_TIMEOUT);
    drop = false;
    assert(b.delivery == XIAOTAI_CLOUD_SERVICE_UNKNOWN && publishes == 1);
    assert(first_bind_confirm(&b, 500) == XIAOTAI_ERR_INVALID_STATE && publishes == 1);
    release(&b);
    restart_login();
    normal(false, false);
    normal(true, false);
    normal(true, true);
    recovery(true, false);
    recovery(false, false);
    recovery(false, true);
    xiaotai_framework_reset();
    return 0;
}
