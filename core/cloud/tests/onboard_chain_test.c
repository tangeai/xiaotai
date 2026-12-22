// SPDX-License-Identifier: MIT
/* Host peers for a blank device, grant storage and login after reboot. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/cloud_service.h"
#include "xiaotai_http_host.h"
#include "xiaotai_mqtt_host.h"
#include "identity_binding_fixture.h"
#include "xiaotai/framework.h"
#include "xiaotai/identity.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"
#include "xiaotai/preferences.h"
#include "xiaotai_kv_host.h"

#define CHECK(c)                                                                      \
    do {                                                                              \
        if (!(c)) {                                                                   \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);     \
            exit(1);                                                                  \
        }                                                                             \
    } while (0)

#define SPACE "xiaotai_id"   /* the product's own namespace */
#define OLD_SPACE "tirtc_cfg" /* the older firmware's, read only */
static const uint8_t MAC[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};

static xiaotai_err_t init_identity(void) { return xiaotai_engine_identity_init(); }

/* A (re)start: the framework with the identity engine on the product's namespace. */
static xiaotai_identity_state_t boot(void)
{
    static const xiaotai_module_t engine = {.name = "identity", .init = init_identity};
    static const xiaotai_module_t *const modules[] = {&engine};
    const xiaotai_framework_config_t framework = {.modules = modules, .module_count = 1};
    const xiaotai_identity_config_t config = {.layout = XIAOTAI_IDENTITY_LAYOUT_STRINGS, .space = SPACE};
    xiaotai_framework_reset();
    xiaotai_preferences_reset();
    xiaotai_identity_reset();
    CHECK(xiaotai_identity_configure(&config) == XIAOTAI_OK);
    CHECK(xiaotai_framework_start(&framework) == XIAOTAI_OK);
    return xiaotai_identity_state();
}

static xiaotai_signal_t s_saved;
static xiaotai_err_t s_save_result = XIAOTAI_FAIL;
static void saved(xiaotai_err_t result, void *ctx)
{
    (void)ctx;
    s_save_result = result;
    xiaotai_signal_give(&s_saved);
}

typedef xiaotai_mqtt_t Client;
static unsigned reports, logins, rejected, profiles;
#define SESSION_TOKEN "onboard-original-session"
static const char k_grant[] =
    "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"granted-device\",\"device_key\":\"granted-device-key\"}}";

bool __wrap_xiaotai_clock_synced(void) { return true; }

static const char *header(const xiaotai_http_host_request_t *q, const char *name)
{
    for (size_t i = 0; i < q->header_count; ++i)
        if (!strcmp(q->headers[i].name, name)) return q->headers[i].value;
    return "";
}

/* Recompute the signature from the wire fields and the peer's own grant.
 * Never use the key supplied by the caller of session_login. */
static bool signed_by_grantee(const xiaotai_http_host_request_t *q)
{
    static const char key[] = "granted-device-key";
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const char *device = header(q, "X-Device-Id");
    const char *stamp = header(q, "X-Timestamp");
    const char *nonce = header(q, "X-Nonce");
    const char *signature = header(q, "X-Signature");
    CHECK(!strcmp(device, "granted-device") && *stamp && strlen(nonce) == 16);
    CHECK(strlen(signature) == 44 && signature[43] == '=');
    char text[128];
    int n = snprintf(text, sizeof text, "%s%s%s", device, stamp, nonce);
    CHECK(n > 0 && (size_t)n < sizeof text);
    uint8_t digest[XIAOTAI_SHA256_BYTES];
    CHECK(xiaotai_hmac_sha256(key, sizeof key - 1, text, (size_t)n, digest) == XIAOTAI_OK);

    /* Compare the Base64 sextets, including the final zero-padded bits. */
    unsigned bits = 0, pending = 0;
    size_t pos = 0;
    for (size_t i = 0; i < sizeof digest; ++i) {
        bits = (bits << 8) | digest[i];
        pending += 8;
        while (pending >= 6) {
            pending -= 6;
            if (signature[pos++] != alphabet[(bits >> pending) & 63U]) return false;
        }
    }
    return signature[pos] == alphabet[(bits << (6 - pending)) & 63U];
}

static void respond(void *ctx, const xiaotai_http_host_request_t *q, xiaotai_http_host_reply_t *r)
{
    (void)ctx;
    r->status = 200;
    const char *body = "{\"device-srv\":\"http://dev.test\",\"call-srv\":\"http://call.test\","
                       "\"mqtt-srv\":\"mqtt://broker.test\"}";
    if (strstr(q->url, "/report")) {
        if (++reports == 1) {
            r->error = XIAOTAI_ERR_TIMEOUT;
            return;
        }
        body = "{\"code\":200,\"data\":{\"code\":\"654321\",\"temp_client_id\":\"guest\",\"temp_token\":\"tok\"}}";
    } else if (strstr(q->url, "/token")) {
        ++logins;
        if (signed_by_grantee(q)) {
            body = "{\"code\":200,\"data\":{\"mqtt_token\":\"" SESSION_TOKEN "\"}}";
        } else {
            ++rejected;
            r->status = 401;
            body = "{\"code\":401}";
        }
    } else if (strstr(q->url, "/profile")) {
        ++profiles;
        if (strcmp(header(q, "Authorization"), "Bearer " SESSION_TOKEN)) r->status = 401;
        body = r->status == 200 ? "{\"code\":200}" : "{\"code\":401}";
    }
    r->body = (const uint8_t *)body;
    r->body_size = strlen(body);
}

xiaotai_err_t __real_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *,
                                                      const xiaotai_mqtt_create_options_t *, Client **);
xiaotai_err_t __wrap_xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *c,
                                                      const xiaotai_mqtt_create_options_t *o, Client **out)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_create_with_options(c, o, out);
    if (!e) {
        uint8_t qos = 1U;
        CHECK(xiaotai_mqtt_host_suback(*out, true, &qos, 1U) == XIAOTAI_OK);
    }
    return e;
}

xiaotai_err_t __real_xiaotai_mqtt_subscribe(Client *, const xiaotai_mqtt_topic_t *, size_t, int32_t *);
xiaotai_err_t __wrap_xiaotai_mqtt_subscribe(Client *c, const xiaotai_mqtt_topic_t *t, size_t n, int32_t *id)
{
    xiaotai_err_t e = __real_xiaotai_mqtt_subscribe(c, t, n, id);
    if (!e) {
        size_t len = strlen(k_grant);
        CHECK(xiaotai_mqtt_host_message(c, t->topic, k_grant, len, 1, 5, false, false, &len, 1) == XIAOTAI_OK);
        CHECK(xiaotai_mqtt_host_flush(c, 500U) == XIAOTAI_OK);
    }
    return e;
}

int main(void)
{
    CHECK(xiaotai_kv_init() == XIAOTAI_OK);
    xiaotai_kv_host_clear();
    CHECK(xiaotai_signal_init(&s_saved) == XIAOTAI_OK);
    /* What an older firmware left in its namespace (another owner's entry). */
    CHECK(xiaotai_kv_set_str(OLD_SPACE, "endpoint", "older-value", 1000) == XIAOTAI_OK);

    /* 1. A blank board: nothing stored, so no login. */
    CHECK(boot() == XIAOTAI_IDENTITY_ABSENT);
    char fingerprint[XIAOTAI_IDENTITY_FINGERPRINT_MAX + 1];
    CHECK(xiaotai_identity_fingerprint(MAC, fingerprint, sizeof fingerprint) == XIAOTAI_OK);
    xiaotai_http_host_set_responder(respond, NULL, false);
    const xiaotai_cloud_service_session_options opt = {
        .override_base = "http://base.test", .bind_budget_ms = 10000, .cleanup_margin_ms = 1000,
    };
    xiaotai_cloud_service_session *session = NULL;
    CHECK(xiaotai_cloud_service_session_create(&opt, &session) == XIAOTAI_OK);
    xiaotai_cloud_service_login_fields login = {0};
    strcpy(login.fingerprint, fingerprint);
    CHECK(xiaotai_cloud_service_session_login(session, &login, 1000) != XIAOTAI_OK && !logins);

    /* 2. The first report times out. Retry and display the resulting code. */
    xiaotai_cloud_service_report_fields report = {0};
    strcpy(report.fingerprint, fingerprint);
    CHECK(xiaotai_cloud_service_bind_report(session, &report, 1000) == XIAOTAI_ERR_INVALID_RESPONSE);
    CHECK(xiaotai_cloud_service_bind_report(session, &report, 1000) == XIAOTAI_OK && reports == 2);
    char code[16];
    xiaotai_cloud_service_expiry expiry;
    CHECK(xiaotai_cloud_service_bind_code(session, code, sizeof code, &expiry) == XIAOTAI_OK);
    CHECK(!strcmp(code, "654321"));

    /* 3. Only the service interprets the grant. */
    xiaotai_cloud_service_bind_reason reason;
    xiaotai_cloud_service_grant_ref ref;
    CHECK(xiaotai_cloud_service_bind_open(session, 2000, &reason) == XIAOTAI_OK);
    CHECK(xiaotai_cloud_service_bind_receive(session, 2000, &ref, &reason) == XIAOTAI_OK);
    xiaotai_cloud_service_identity granted;
    CHECK(xiaotai_cloud_service_bind_read_identity(session, ref, &granted) == XIAOTAI_OK);
    CHECK(!strcmp(granted.device_id, "granted-device") && !strcmp(granted.device_key, "granted-device-key"));

    /* 4. Store only in the product namespace. */
    xiaotai_identity_t identity = {0};
    strcpy(identity.device_id, granted.device_id);
    strcpy(identity.device_key, granted.device_key);
    xiaotai_cloud_service_identity_clear(&granted);
    CHECK(xiaotai_identity_client_id(MAC, identity.client_id, sizeof identity.client_id) == XIAOTAI_OK);
    xiaotai_kv_host_fail_open_space(SPACE, XIAOTAI_FAIL);
    CHECK(identity_binding_fixture.install(identity.device_id, identity.device_key) != XIAOTAI_OK);
    CHECK(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
    xiaotai_kv_host_fail_open_space(NULL, XIAOTAI_OK);
    CHECK(xiaotai_identity_save(&identity, saved, NULL) == XIAOTAI_OK);
    CHECK(xiaotai_signal_take(&s_saved, 2000) && s_save_result == XIAOTAI_OK);
    CHECK(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    xiaotai_err_t close_result = XIAOTAI_ERR_BUSY;
    for (unsigned i = 0; i < 100 && close_result == XIAOTAI_ERR_BUSY; ++i) {
        close_result = xiaotai_cloud_service_bind_close(session);
        if (close_result == XIAOTAI_ERR_BUSY) xiaotai_delay_ms(10);
    }
    CHECK(close_result == XIAOTAI_OK);
    CHECK(xiaotai_cloud_service_session_destroy(&session) == XIAOTAI_OK);
    CHECK(xiaotai_kv_flush(1000) == XIAOTAI_OK);
    char kept[32] = "";
    CHECK(xiaotai_kv_get_str(OLD_SPACE, "endpoint", kept, sizeof kept, 1000) == XIAOTAI_OK && !strcmp(kept, "older-value"));
    char other[8];
    CHECK(xiaotai_kv_get_str(OLD_SPACE, "device_id", other, sizeof other, 1000) == XIAOTAI_ERR_NOT_FOUND);

    /* 5. A restart: the identity loads from storage and the signed login works. */
    CHECK(boot() == XIAOTAI_IDENTITY_VALID);
    xiaotai_identity_t loaded;
    CHECK(xiaotai_identity_get(&loaded) == XIAOTAI_OK && !strcmp(loaded.device_id, "granted-device"));
    CHECK(!strcmp(loaded.device_key, "granted-device-key"));
    CHECK(xiaotai_cloud_service_session_create(&opt, &session) == XIAOTAI_OK);
    strcpy(login.identity.device_id, loaded.device_id);
    strcpy(login.identity.device_key, loaded.device_key);
    CHECK(xiaotai_cloud_service_session_login(session, &login, 1000) == XIAOTAI_OK && logins == 1 && !rejected);
    strcpy(login.identity.device_key, "not-the-key");
    CHECK(xiaotai_cloud_service_session_login(session, &login, 1000) == XIAOTAI_FAIL && logins == 2 && rejected == 1);
    /* A refused login must leave the previous authenticated session usable. */
    const xiaotai_cloud_service_profile_fields profile = {.version = "3.0.0", .chip = "host", .board = "virtual"};
    CHECK(xiaotai_cloud_service_profile(session, &profile) == XIAOTAI_OK && profiles == 1);
    xiaotai_cloud_service_identity_clear(&login.identity);
    CHECK(xiaotai_cloud_service_session_destroy(&session) == XIAOTAI_OK);

    /* 6. Storage wiped: the fingerprint, from the MAC only, stays the same text. */
    xiaotai_kv_host_clear();
    char again[sizeof fingerprint];
    CHECK(boot() == XIAOTAI_IDENTITY_ABSENT);
    CHECK(xiaotai_identity_fingerprint(MAC, again, sizeof again) == XIAOTAI_OK && !strcmp(again, fingerprint));
    xiaotai_identity_wipe(&identity, sizeof identity);
    xiaotai_identity_wipe(&loaded, sizeof loaded);
    xiaotai_framework_reset();
    puts("onboard chain: OK");
    return 0;
}
