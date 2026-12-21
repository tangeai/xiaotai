// SPDX-License-Identifier: MIT
/* A blank board's binding, end to end on the host: nothing stored, login
 * refused; the unsigned binding report (one lost, retried) shows a code; a
 * malformed grant and another message are ignored; the grant's identity is
 * saved into the product's own namespace (never into the older firmware's
 * namespace it may only read); after a restart the stored identity loads and
 * the signed login goes through. The fingerprint is the same text before and
 * after storage is wiped (it comes from the MAC only). Wi-Fi provisioning
 * itself (portal and serial submissions stored) is covered by net/tests
 * (net_provision, net_serial, net_portal). Against the HTTP API's loopback
 * server: nothing leaves the process. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/cloud.h"
#include "identity_binding_fixture.h"
#include "xiaotai/framework.h"
#include "xiaotai/identity.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/os.h"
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
    static char body[1536];
    xiaotai_api_loopback_t lb = {.device_id = "granted-device", .device_key = "granted-device-key",
                                 .fingerprint = fingerprint, .session = "session-token"};
    const xiaotai_cloud_t cloud = {
        .api = {.transport = xiaotai_api_loopback_transport, .transport_ctx = &lb, .body = body,
                .capacity = sizeof body},
        .device_base = "http://device.example.test",
        .call_base = "http://call.example.test",
    };
    char token[XIAOTAI_API_TOKEN_MAX] = "";
    const xiaotai_api_auth_t none = {.fingerprint = fingerprint, .unix_s = 1766000000};
    CHECK(xiaotai_api_login(&cloud.api, cloud.device_base, &none, token, sizeof token, NULL) != XIAOTAI_OK);
    CHECK(!token[0]);

    /* 2. The binding code: the first unsigned report is lost and retried. */
    static xiaotai_cloud_bind_t bind;
    uint32_t now = 0;
    xiaotai_cloud_bind_start(&bind, now, 4);
    lb.fault = XIAOTAI_API_FAULT_TIMEOUT;
    for (unsigned guard = 0; guard < 16U && bind.phase == XIAOTAI_CLOUD_BIND_REPORTING; ++guard, now += 250U)
        if (xiaotai_cloud_bind_due(&bind, now)) (void)xiaotai_cloud_bind_step(&cloud, &bind, &none, now, NULL);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_SHOWING && bind.reports == 2U && lb.unsigned_reports == 1U);
    CHECK(strlen(bind.binding.code) >= 4U);

    /* 3. Only the first usable grant counts. */
    static const char MALFORMED[] = "{\"type\":\"auth_grant\",\"payload\":{\"device_id\":7}}";
    static const char OTHER[] = "{\"type\":\"call_incoming\"}";
    CHECK(xiaotai_cloud_bind_grant(&bind, "auth_grant", MALFORMED, sizeof MALFORMED - 1U) ==
          XIAOTAI_API_GRANT_MALFORMED);
    CHECK(xiaotai_cloud_bind_grant(&bind, "call_incoming", OTHER, sizeof OTHER - 1U) == XIAOTAI_API_GRANT_OTHER);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_SHOWING && bind.malformed == 1U);
    char grant[256];
    size_t length = 0;
    CHECK(xiaotai_api_loopback_grant(&lb, grant, sizeof grant, &length) == XIAOTAI_OK);
    CHECK(xiaotai_cloud_bind_grant(&bind, "auth_grant", grant, length) == XIAOTAI_API_GRANT_IDENTITY);
    CHECK(bind.phase == XIAOTAI_CLOUD_BIND_BOUND && !strcmp(bind.device_id, "granted-device"));

    /* 4. Stored into the product's namespace; the older one is untouched. */
    xiaotai_identity_t identity = {0};
    snprintf(identity.device_id, sizeof identity.device_id, "%s", bind.device_id);
    snprintf(identity.device_key, sizeof identity.device_key, "%s", bind.device_key);
    CHECK(xiaotai_identity_client_id(MAC, identity.client_id, sizeof identity.client_id) == XIAOTAI_OK);
    xiaotai_kv_host_fail_open_space(SPACE, XIAOTAI_FAIL);
    CHECK(identity_binding_fixture.install(identity.device_id, identity.device_key) != XIAOTAI_OK);
    CHECK(xiaotai_identity_state() == XIAOTAI_IDENTITY_ABSENT);
    xiaotai_kv_host_fail_open_space(NULL, XIAOTAI_OK);
    CHECK(xiaotai_identity_save(&identity, saved, NULL) == XIAOTAI_OK);
    CHECK(xiaotai_signal_take(&s_saved, 2000) && s_save_result == XIAOTAI_OK);
    CHECK(xiaotai_identity_state() == XIAOTAI_IDENTITY_VALID);
    xiaotai_cloud_bind_stop(&bind);
    CHECK(xiaotai_kv_flush(1000) == XIAOTAI_OK);
    char kept[32] = "";
    CHECK(xiaotai_kv_get_str(OLD_SPACE, "endpoint", kept, sizeof kept, 1000) == XIAOTAI_OK && !strcmp(kept, "older-value"));
    char other[8];
    CHECK(xiaotai_kv_get_str(OLD_SPACE, "device_id", other, sizeof other, 1000) == XIAOTAI_ERR_NOT_FOUND);

    /* 5. A restart: the identity loads from storage and the signed login works. */
    CHECK(boot() == XIAOTAI_IDENTITY_VALID);
    xiaotai_identity_t loaded;
    CHECK(xiaotai_identity_get(&loaded) == XIAOTAI_OK && !strcmp(loaded.device_id, "granted-device"));
    const xiaotai_api_auth_t auth = {.device_id = loaded.device_id, .device_key = loaded.device_key,
                                     .fingerprint = fingerprint, .unix_s = 1766000100,
                                     .nonce_high = 1U, .nonce_low = 2U};
    CHECK(xiaotai_api_login(&cloud.api, cloud.device_base, &auth, token, sizeof token, NULL) == XIAOTAI_OK);
    CHECK(!strcmp(token, "session-token"));
    /* A wrong key is refused and leaves the token alone. */
    const xiaotai_api_auth_t wrong = {.device_id = loaded.device_id, .device_key = "not-the-key",
                                      .fingerprint = fingerprint, .unix_s = 1766000100};
    const unsigned refused = lb.refused;
    CHECK(xiaotai_api_login(&cloud.api, cloud.device_base, &wrong, token, sizeof token, NULL) != XIAOTAI_OK);
    CHECK(lb.refused == refused + 1U && !strcmp(token, "session-token"));

    /* 6. Storage wiped: the fingerprint, from the MAC only, stays the same text. */
    xiaotai_kv_host_clear();
    char again[sizeof fingerprint];
    CHECK(boot() == XIAOTAI_IDENTITY_ABSENT);
    CHECK(xiaotai_identity_fingerprint(MAC, again, sizeof again) == XIAOTAI_OK && !strcmp(again, fingerprint));
    xiaotai_identity_wipe(&identity, sizeof identity);
    xiaotai_identity_wipe(&loaded, sizeof loaded);
    xiaotai_framework_reset();
    printf("onboard chain: OK (%u requests, %u refused on purpose)\n", lb.requests, lb.refused);
    return 0;
}
