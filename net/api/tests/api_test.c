// SPDX-License-Identifier: MIT
/* The business API (xiaotai/api.h) on the host.
 * Over the port's host HTTP client with a scripted peer: login, profile,
 * contacts and report succeed with HTTP 200 and code 200, with the headers the
 * service checks; 401, 404, 500, a timeout, a body that is not JSON, a body
 * cut short, a body longer than the buffer and a business code other than 200
 * all fail and leave the caller's values as they were; HTTP 410 with code
 * 6006 is "not bound", code 40901 "the previous code is still valid".
 * The signature matches an independent HMAC-SHA256 computation. The grant
 * parser keeps, grants and refuses as the binding module did. The loopback
 * server answers the whole flow, refuses a wrong signature, fingerprint or
 * bearer, and plays every fault. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/api.h"
#include "xiaotai_http_host.h"

static int failures;

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

#define BASE "http://device.example.test"
#define CALL_BASE "http://call.example.test"
#define FINGERPRINT "AA:BB:CC:DD:EE:01"
#define KEEP "untouched"

static const xiaotai_api_auth_t AUTH = {
    .device_id = "dev-loop", .device_key = "loop-key-0123", .fingerprint = FINGERPRINT,
    .unix_s = 1700000000ULL, .nonce_high = 10, .nonce_low = 11,
};
static const xiaotai_api_auth_t FIRST = {.fingerprint = FINGERPRINT, .unix_s = 1700000000ULL};

/* ------------------------------------------------------------- the peer */

static struct {
    int status;
    const char *body;
    xiaotai_http_stage_t fail_stage;
    xiaotai_err_t error;
    size_t fail_after;
    /* what the last request carried */
    char url[256], path_seen[64], mac[32], signature[64], authorization[64], body_seen[64];
    bool post;
    unsigned requests;
} s_peer;

static const char *find_header(const xiaotai_http_host_request_t *request, const char *name)
{
    for (size_t i = 0; i < request->header_count; ++i)
        if (!strcmp(request->headers[i].name, name)) return request->headers[i].value;
    return "";
}

static void respond(void *ctx, const xiaotai_http_host_request_t *request, xiaotai_http_host_reply_t *reply)
{
    (void)ctx;
    ++s_peer.requests;
    snprintf(s_peer.url, sizeof s_peer.url, "%s", request->url);
    snprintf(s_peer.mac, sizeof s_peer.mac, "%s", find_header(request, "X-Mac"));
    snprintf(s_peer.signature, sizeof s_peer.signature, "%s", find_header(request, "X-Signature"));
    snprintf(s_peer.authorization, sizeof s_peer.authorization, "%s", find_header(request, "Authorization"));
    snprintf(s_peer.body_seen, sizeof s_peer.body_seen, "%.*s", (int)request->body_size,
             request->body ? (const char *)request->body : "");
    s_peer.post = request->method == XIAOTAI_HTTP_POST;
    reply->status = s_peer.status;
    reply->body = (const uint8_t *)s_peer.body;
    reply->body_size = strlen(s_peer.body);
    reply->content_length = (int64_t)reply->body_size;
    reply->fail_stage = s_peer.fail_stage;
    reply->error = s_peer.error;
    reply->fail_after_bytes = s_peer.fail_after;
}

static void peer(int status, const char *body)
{
    s_peer.status = status;
    s_peer.body = body;
    s_peer.fail_stage = XIAOTAI_HTTP_STAGE_NONE;
    s_peer.error = XIAOTAI_OK;
    s_peer.fail_after = 0;
}

static char s_buffer[512];
static const xiaotai_api_t HTTP = {.transport = xiaotai_api_http_transport, .body = s_buffer,
                                   .capacity = sizeof s_buffer, .timeout_ms = 2000};

/* The faults every request must survive, with the error each gives. */
typedef struct {
    const char *name;
    void (*set)(void);
    xiaotai_err_t expected;
} fault_case_t;

static void f401(void) { peer(401, "{\"code\":401,\"msg\":\"unauthorized\"}"); }
static void f404(void) { peer(404, "<html>404</html>"); }
static void f500(void) { peer(500, "{\"code\":500}"); }
static void ftimeout(void)
{
    peer(200, "{\"code\":200}");
    s_peer.fail_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    s_peer.error = XIAOTAI_ERR_TIMEOUT;
}
static void fjson(void) { peer(200, "{\"code\":200,\"data\":"); }
static void ftruncated(void)
{
    peer(200, "{\"code\":200,\"data\":{\"mqtt_token\":\"abcdefgh\",\"code\":\"1\",\"temp_token\":\"t\"}}");
    s_peer.fail_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    s_peer.error = XIAOTAI_FAIL;
    s_peer.fail_after = 20;
}
static char s_long[700];
static void flong(void) { peer(200, s_long); }
static void fcode(void) { peer(200, "{\"code\":500,\"data\":{}}"); }

static const fault_case_t FAULTS[] = {
    {"401", f401, XIAOTAI_FAIL},
    {"404", f404, XIAOTAI_FAIL},
    {"500", f500, XIAOTAI_FAIL},
    {"timeout", ftimeout, XIAOTAI_ERR_TIMEOUT},
    {"bad json", fjson, XIAOTAI_ERR_INVALID_RESPONSE},
    {"truncated", ftruncated, XIAOTAI_FAIL},
    {"too long", flong, XIAOTAI_ERR_INVALID_SIZE},
    {"code 500", fcode, XIAOTAI_FAIL},
};
#define FAULT_COUNT (sizeof FAULTS / sizeof FAULTS[0])

/* ------------------------------------------------------------- signature */

static void signature(void)
{
    xiaotai_api_signature_t sig;
    CHECK(xiaotai_api_sign(&AUTH, &sig) == XIAOTAI_OK);
    CHECK(!strcmp(sig.device, "dev-loop") && !strcmp(sig.stamp, "1700000000"));
    CHECK(!strcmp(sig.nonce, "0000000a0000000b"));
    CHECK(!strcmp(sig.signature, "Sxim17AbqfDEf6gxoWEjxyh09ZmuwpHKn4Z74VPRfcI="));
    xiaotai_api_auth_t bad = AUTH;
    bad.device_key = "";
    CHECK(xiaotai_api_sign(&bad, &sig) == XIAOTAI_ERR_INVALID_ARG && sig.signature[0] == '\0');
    bad = AUTH;
    bad.device_id = "has space";
    CHECK(xiaotai_api_sign(&bad, &sig) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_api_sign(&FIRST, &sig) == XIAOTAI_ERR_INVALID_ARG);

    int64_t code = 0;
    CHECK(xiaotai_api_code("{\"code\":200}", 12, &code) == XIAOTAI_OK && code == 200);
    CHECK(xiaotai_api_code("{\"code\":\"200\"}", 14, &code) == XIAOTAI_ERR_INVALID_RESPONSE);
    CHECK(xiaotai_api_code("[200]", 5, &code) == XIAOTAI_ERR_INVALID_RESPONSE);
    CHECK(xiaotai_api_code("{\"code\":2", 9, &code) == XIAOTAI_ERR_INVALID_RESPONSE);
}

/* ------------------------------------------------------------- requests */

static void login(void)
{
    char token[64] = KEEP;
    xiaotai_api_result_t r;
    peer(200, "{\"code\":200,\"msg\":\"ok\",\"data\":{\"mqtt_token\":\"session-abc\"}}");
    CHECK(xiaotai_api_login(&HTTP, BASE, &AUTH, token, sizeof token, &r) == XIAOTAI_OK);
    CHECK(!strcmp(token, "session-abc") && r.status == 200 && r.has_code && r.code == 200);
    CHECK(!strcmp(s_peer.url, BASE "/v1/device/token") && s_peer.post);
    CHECK(!strcmp(s_peer.mac, FINGERPRINT) && !strcmp(s_peer.signature, "Sxim17AbqfDEf6gxoWEjxyh09ZmuwpHKn4Z74VPRfcI="));
    CHECK(r.path && !strcmp(r.path, XIAOTAI_API_PATH_TOKEN));

    strcpy(token, KEEP);
    peer(200, "{\"code\":0,\"data\":{\"mqtt_token\":\"session-abc\"}}");
    CHECK(xiaotai_api_login(&HTTP, BASE, &AUTH, token, sizeof token, &r) == XIAOTAI_FAIL);
    CHECK(!strcmp(token, KEEP) && r.has_code && r.code == 0);
    peer(410, "{\"code\":6006,\"msg\":\"unbound\"}");
    CHECK(xiaotai_api_login(&HTTP, BASE, &AUTH, token, sizeof token, &r) == XIAOTAI_ERR_NOT_FOUND);
    CHECK(!strcmp(token, KEEP) && r.code == 6006);
    peer(200, "{\"code\":200,\"data\":{\"mqtt_token\":\"\"}}");
    CHECK(xiaotai_api_login(&HTTP, BASE, &AUTH, token, sizeof token, &r) == XIAOTAI_ERR_INVALID_RESPONSE);
    peer(200, "{\"code\":200,\"data\":{\"mqtt_token\":\"bad token\"}}");
    CHECK(xiaotai_api_login(&HTTP, BASE, &AUTH, token, sizeof token, &r) == XIAOTAI_ERR_INVALID_RESPONSE);
    CHECK(!strcmp(token, KEEP));
    for (size_t i = 0; i < FAULT_COUNT; ++i) {
        FAULTS[i].set();
        const xiaotai_err_t err = xiaotai_api_login(&HTTP, BASE, &AUTH, token, sizeof token, &r);
        if (err != FAULTS[i].expected || strcmp(token, KEEP)) {
            fprintf(stderr, "login %s: %d\n", FAULTS[i].name, (int)err);
            ++failures;
        }
    }
    /* refused before any request */
    const unsigned before = s_peer.requests;
    CHECK(xiaotai_api_login(&HTTP, BASE, &FIRST, token, sizeof token, &r) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_api_login(&HTTP, "https://device.example.test", &AUTH, token, sizeof token, &r) ==
          XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_api_login(&HTTP, BASE "/", &AUTH, token, sizeof token, &r) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_api_login(&HTTP, "http://bad host", &AUTH, token, sizeof token, &r) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(s_peer.requests == before && !strcmp(token, KEEP));
}

static void profile_and_contacts(void)
{
    static const char PROFILE[] = "{\"type\":\"device.profile\",\"chip_model\":\"esp32p4\"}";
    xiaotai_api_result_t r;
    peer(200, "{\"code\":200,\"data\":{}}");
    CHECK(xiaotai_api_profile(&HTTP, BASE, "session-abc", PROFILE, strlen(PROFILE), &r) == XIAOTAI_OK);
    CHECK(!strcmp(s_peer.url, BASE "/v1/device/profile") && !strcmp(s_peer.authorization, "Bearer session-abc"));
    CHECK(xiaotai_api_profile(&HTTP, BASE, "", PROFILE, strlen(PROFILE), &r) == XIAOTAI_ERR_INVALID_ARG);
    for (size_t i = 0; i < FAULT_COUNT; ++i) {
        FAULTS[i].set();
        const xiaotai_err_t err = xiaotai_api_profile(&HTTP, BASE, "session-abc", PROFILE, strlen(PROFILE), &r);
        if (err != FAULTS[i].expected) {
            fprintf(stderr, "profile %s: %d\n", FAULTS[i].name, (int)err);
            ++failures;
        }
    }

    static const char LIST[] = "{\"code\":200,\"data\":{\"contacts\":[]}}";
    size_t size = 99;
    static const char ZERO[] = "{\"code\":0,\"data\":{\"call_id\":\"legacy\"}}";
    peer(200, ZERO);
    CHECK(xiaotai_api_session(&HTTP, CALL_BASE, "/v1/voip/device/call", "session-abc", "{}", 2, &size, &r) ==
          XIAOTAI_FAIL);
    CHECK(!size && r.body_bytes == strlen(ZERO) && !memcmp(s_buffer, ZERO, r.body_bytes));
    peer(200, LIST);
    CHECK(xiaotai_api_contacts(&HTTP, CALL_BASE, "session-abc", &size, &r) == XIAOTAI_OK);
    CHECK(size == strlen(LIST) && !memcmp(s_buffer, LIST, size) && !s_peer.post);
    CHECK(!strcmp(s_peer.url, CALL_BASE "/v1/call/device/contacts"));
    /* the list's own envelope is its reader's: only the transport and the status fail here */
    for (size_t i = 0; i < FAULT_COUNT; ++i) {
        FAULTS[i].set();
        size = 99;
        const xiaotai_err_t err = xiaotai_api_contacts(&HTTP, CALL_BASE, "session-abc", &size, &r);
        const bool status_only = FAULTS[i].set == fjson || FAULTS[i].set == fcode;
        if (status_only ? (err != XIAOTAI_OK) : (err != FAULTS[i].expected || size != 0)) {
            fprintf(stderr, "contacts %s: %d\n", FAULTS[i].name, (int)err);
            ++failures;
        }
    }
}

static void report(void)
{
    xiaotai_api_binding_t binding;
    memset(&binding, 0, sizeof binding);
    strcpy(binding.code, KEEP);
    xiaotai_api_result_t r;
    peer(200, "{\"code\":200,\"data\":{\"code\":\"123456\",\"temp_token\":\"tt\",\"temp_client_id\":\"guest-1\"}}");
    CHECK(xiaotai_api_report(&HTTP, BASE, &FIRST, &binding, &r) == XIAOTAI_OK);
    CHECK(!strcmp(binding.code, "123456") && !strcmp(binding.temp_token, "tt") &&
          !strcmp(binding.temp_client_id, "guest-1"));
    CHECK(!strcmp(s_peer.body_seen, "{\"mac\":\"" FINGERPRINT "\"}") && s_peer.signature[0] == '\0');
    CHECK(xiaotai_api_report(&HTTP, BASE, &AUTH, &binding, &r) == XIAOTAI_OK && s_peer.signature[0] != '\0');

    strcpy(binding.code, KEEP);
    peer(200, "{\"code\":0,\"data\":{\"code\":\"123456\",\"temp_token\":\"tt\",\"temp_client_id\":\"guest-1\"}}");
    CHECK(xiaotai_api_report(&HTTP, BASE, &FIRST, &binding, &r) == XIAOTAI_FAIL && !strcmp(binding.code, KEEP));
    peer(200, "{\"code\":40901,\"msg\":\"code still valid\"}");
    CHECK(xiaotai_api_report(&HTTP, BASE, &FIRST, &binding, &r) == XIAOTAI_ERR_BUSY && !strcmp(binding.code, KEEP));
    peer(200, "{\"code\":200,\"data\":{\"code\":\"123456\",\"temp_token\":\"\",\"temp_client_id\":\"g\"}}");
    CHECK(xiaotai_api_report(&HTTP, BASE, &FIRST, &binding, &r) == XIAOTAI_ERR_INVALID_RESPONSE);
    peer(200, "{\"code\":200,\"data\":{\"code\":\"12345678901234567\",\"temp_token\":\"t\",\"temp_client_id\":\"g\"}}");
    CHECK(xiaotai_api_report(&HTTP, BASE, &FIRST, &binding, &r) == XIAOTAI_ERR_INVALID_RESPONSE);
    CHECK(!strcmp(binding.code, KEEP));
    for (size_t i = 0; i < FAULT_COUNT; ++i) {
        FAULTS[i].set();
        const xiaotai_err_t err = xiaotai_api_report(&HTTP, BASE, &FIRST, &binding, &r);
        if (err != FAULTS[i].expected || strcmp(binding.code, KEEP)) {
            fprintf(stderr, "report %s: %d\n", FAULTS[i].name, (int)err);
            ++failures;
        }
    }
}

/* ---------------------------------------------------------------- grant */

static xiaotai_api_grant_t grant(const char *json, char *id, char *key)
{
    return xiaotai_api_grant_parse("auth_grant", json, strlen(json), id, 65, key, 257);
}

static void grants(void)
{
    char id[65], key[257];
    CHECK(xiaotai_api_grant_parse("other", "{}", 2, id, sizeof id, key, sizeof key) == XIAOTAI_API_GRANT_OTHER);
    CHECK(grant("{\"type\":\"auth_grant\",\"payload\":{\"device_id\":\"d1\",\"device_key\":\"k1\"}}", id, key) ==
          XIAOTAI_API_GRANT_IDENTITY);
    CHECK(!strcmp(id, "d1") && !strcmp(key, "k1"));
    CHECK(grant("{\"type\":\"auth_grant\"}", id, key) == XIAOTAI_API_GRANT_KEEP && id[0] == '\0' && key[0] == '\0');
    CHECK(grant("{\"payload\":null}", id, key) == XIAOTAI_API_GRANT_KEEP);
    CHECK(grant("{\"payload\":\"\"}", id, key) == XIAOTAI_API_GRANT_KEEP);
    CHECK(grant("{\"payload\":{}}", id, key) == XIAOTAI_API_GRANT_KEEP);
    CHECK(grant("{\"payload\":\"x\"}", id, key) == XIAOTAI_API_GRANT_MALFORMED);
    CHECK(grant("{\"payload\":{\"device_id\":\"d1\"}}", id, key) == XIAOTAI_API_GRANT_MALFORMED);
    CHECK(grant("{\"payload\":{\"device_id\":\"d1\",\"device_key\":\"\"}}", id, key) == XIAOTAI_API_GRANT_MALFORMED);
    CHECK(grant("{\"payload\":{\"device_id\":1,\"device_key\":\"k\"}}", id, key) == XIAOTAI_API_GRANT_MALFORMED);
    CHECK(grant("{\"payload\":{\"device_id\":\"d1\",\"device_key\":\"k", id, key) == XIAOTAI_API_GRANT_MALFORMED);
    CHECK(id[0] == '\0' && key[0] == '\0');
}

/* ------------------------------------------------------------- loopback */

static void loopback(void)
{
    static char body[1536];
    xiaotai_api_loopback_t lb = {.device_id = "dev-loop", .device_key = "loop-key-0123",
                                 .fingerprint = FINGERPRINT, .session = "loop-session"};
    const xiaotai_api_t api = {.transport = xiaotai_api_loopback_transport, .transport_ctx = &lb, .body = body,
                               .capacity = sizeof body};
    xiaotai_api_binding_t binding;
    xiaotai_api_result_t r;
    CHECK(xiaotai_api_report(&api, BASE, &FIRST, &binding, &r) == XIAOTAI_OK && !strcmp(binding.code, "482913"));
    CHECK(lb.unsigned_reports == 1);
    char grant_text[256], id[65], key[257];
    size_t length = 0;
    CHECK(xiaotai_api_loopback_grant(&lb, grant_text, sizeof grant_text, &length) == XIAOTAI_OK);
    CHECK(xiaotai_api_grant_parse("auth_grant", grant_text, length, id, sizeof id, key, sizeof key) ==
          XIAOTAI_API_GRANT_IDENTITY);
    const xiaotai_api_auth_t auth = {.device_id = id, .device_key = key, .fingerprint = FINGERPRINT,
                                     .unix_s = 1700000123ULL, .nonce_high = 0xdeadbeef, .nonce_low = 7};
    char token[64];
    CHECK(xiaotai_api_login(&api, BASE, &auth, token, sizeof token, &r) == XIAOTAI_OK && !strcmp(token, "loop-session"));
    static const char PROFILE[] = "{\"type\":\"device.profile\"}";
    CHECK(xiaotai_api_profile(&api, BASE, token, PROFILE, strlen(PROFILE), &r) == XIAOTAI_OK);
    size_t size = 0;
    CHECK(xiaotai_api_contacts(&api, CALL_BASE, token, &size, &r) == XIAOTAI_OK && size > 100);
    xiaotai_api_ai_t ai;
    CHECK(xiaotai_api_ai_token(&api, CALL_BASE, token, &ai, &r) == XIAOTAI_OK && !strcmp(ai.peer, "agent-loopback") &&
          !strcmp(ai.token, "ai-loopback") && !strcmp(ai.role, "role-loopback") &&
          !strcmp(r.path, XIAOTAI_API_PATH_AI_TOKEN));
    size = 0;
    CHECK(xiaotai_api_session(&api, CALL_BASE, XIAOTAI_API_PATH_AI_TOKEN, token, NULL, 0, &size, &r) == XIAOTAI_OK &&
          size > 20 && r.status == 200 && r.has_code && r.code == 200);
    CHECK(xiaotai_api_session(&api, CALL_BASE, "/v1/no/such", token, "{}", 2, &size, &r) == XIAOTAI_FAIL &&
          r.status == 404 && size == 0);
    CHECK(xiaotai_api_session(&api, CALL_BASE, "relative", token, NULL, 0, &size, &r) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_api_report(&api, BASE, &auth, &binding, &r) == XIAOTAI_OK && lb.unsigned_reports == 1);
    CHECK(lb.refused == 0);
    strcpy(ai.peer, KEEP);
    CHECK(xiaotai_api_ai_token(&api, CALL_BASE, "other-session", &ai, &r) == XIAOTAI_FAIL && !strcmp(ai.peer, KEEP));
    lb.refused = 0;

    /* checks the service makes */
    xiaotai_api_auth_t wrong = auth;
    wrong.device_key = "another-key";
    CHECK(xiaotai_api_login(&api, BASE, &wrong, token, sizeof token, &r) == XIAOTAI_FAIL && r.status == 401);
    wrong = auth;
    wrong.fingerprint = "AA:BB:CC:DD:EE:02";
    CHECK(xiaotai_api_login(&api, BASE, &wrong, token, sizeof token, &r) == XIAOTAI_FAIL);
    CHECK(xiaotai_api_report(&api, BASE, &wrong, &binding, &r) == XIAOTAI_FAIL);
    CHECK(xiaotai_api_contacts(&api, CALL_BASE, "other-session", &size, &r) == XIAOTAI_FAIL);
    CHECK(xiaotai_api_profile(&api, BASE, "loop-session", "[1]", 3, &r) == XIAOTAI_FAIL);
    CHECK(lb.refused == 5);

    /* faults */
    static const xiaotai_err_t expected[XIAOTAI_API_FAULTS] = {
        XIAOTAI_OK, XIAOTAI_FAIL, XIAOTAI_FAIL, XIAOTAI_FAIL, XIAOTAI_ERR_TIMEOUT,
        XIAOTAI_ERR_INVALID_RESPONSE, XIAOTAI_FAIL, XIAOTAI_ERR_INVALID_SIZE, XIAOTAI_FAIL,
    };
    for (unsigned f = 0; f < XIAOTAI_API_FAULTS; ++f) {
        strcpy(token, KEEP);
        lb.fault = (xiaotai_api_fault_t)f;
        const xiaotai_err_t err = xiaotai_api_login(&api, BASE, &auth, token, sizeof token, &r);
        if (err != expected[f] || (f && strcmp(token, KEEP))) {
            fprintf(stderr, "loopback fault %u: %d\n", f, (int)err);
            ++failures;
        }
        CHECK(lb.fault == XIAOTAI_API_FAULT_NONE);
    }
}

static xiaotai_err_t redirected(void *ctx, const xiaotai_api_request_t *request, xiaotai_api_reply_t *reply)
{
    (void)ctx;
    (void)request;
    const char body[] = "{\"code\":6006}";
    reply->redirect = true;
    reply->status = 410;
    reply->size = sizeof body - 1;
    memcpy(reply->body, body, reply->size);
    return XIAOTAI_OK;
}

static void revocation(void)
{
    static const struct { int status; const char *body; xiaotai_err_t expected; } cases[] = {
        {410, "{\"code\":6006}", XIAOTAI_ERR_NOT_FOUND},
        {410, "{\"code\":6006.0}", XIAOTAI_FAIL},
        {410, "{\"code\":6006e0}", XIAOTAI_FAIL},
        {410, "{\"code\":\"6006\"}", XIAOTAI_FAIL},
        {410, "{\"code\":6006,\"co\\u0064e\":500}", XIAOTAI_FAIL},
        {410, "{\"code\":6006}junk", XIAOTAI_FAIL},
        {410, "{\"code\":6007}", XIAOTAI_FAIL},
        {410, "{}", XIAOTAI_FAIL},
        {401, "{\"code\":6006}", XIAOTAI_FAIL},
        {403, "{\"code\":6006}", XIAOTAI_FAIL},
        {404, "{\"code\":6006}", XIAOTAI_FAIL},
        {503, "{\"code\":6006}", XIAOTAI_FAIL},
    };
    char token[64] = KEEP;
    size_t n;
    xiaotai_api_ai_t ai;
    xiaotai_api_binding_t binding;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        peer(cases[i].status, cases[i].body);
        const xiaotai_err_t e = cases[i].expected;
        CHECK(xiaotai_api_login(&HTTP, BASE, &AUTH, token, sizeof token, NULL) == e && !strcmp(token, KEEP));
        CHECK(xiaotai_api_profile(&HTTP, BASE, KEEP, "{}", 2, NULL) == e);
        CHECK(xiaotai_api_contacts(&HTTP, BASE, KEEP, &n, NULL) == e && !n);
        CHECK(xiaotai_api_ai_token(&HTTP, BASE, KEEP, &ai, NULL) == e);
        CHECK(xiaotai_api_session(&HTTP, BASE, "/resource", KEEP, NULL, 0, &n, NULL) == e && !n);
        CHECK(xiaotai_api_report(&HTTP, BASE, &AUTH, &binding, NULL) == XIAOTAI_FAIL);
    }
    xiaotai_api_t redirect = HTTP;
    redirect.transport = redirected;
    CHECK(xiaotai_api_login(&redirect, BASE, &AUTH, token, sizeof token, NULL) == XIAOTAI_FAIL);
    CHECK(xiaotai_api_profile(&redirect, BASE, KEEP, "{}", 2, NULL) == XIAOTAI_FAIL);
    peer(410, "{\"code\":6006}");
    s_peer.fail_stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    s_peer.fail_after = strlen(s_peer.body);
    s_peer.error = XIAOTAI_ERR_TIMEOUT;
    CHECK(xiaotai_api_profile(&HTTP, BASE, KEEP, "{}", 2, NULL) == XIAOTAI_ERR_TIMEOUT);
}

int main(void)
{
    memset(s_long, 'x', sizeof s_long - 1U);
    xiaotai_http_host_set_responder(respond, NULL, true);
    signature();
    revocation();
    login();
    profile_and_contacts();
    report();
    grants();
    loopback();
    xiaotai_http_host_set_responder(NULL, NULL, true);
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    puts("api: all checks passed");
    return 0;
}
