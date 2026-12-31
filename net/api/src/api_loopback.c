// SPDX-License-Identifier: MIT
/* The loopback server of the business API (xiaotai/api.h): answers the four
 * requests locally, checks them as the service would, and plays the faults a
 * real network shows. Nothing is sent anywhere. */
#include "xiaotai/api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cloud_codec.h"

#define BIND_CODE "482913"
#define TEMP_TOKEN "loop-temp-token"
#define TEMP_CLIENT "loop-guest"

#if CLOUD_CONTACTS
static const char CONTACTS[] =
    "{\"code\":200,\"data\":{\"contacts\":["
    "{\"type\":\"device\",\"device_id\":\"dev-kitchen\",\"remark\":\"Kitchen\",\"online\":true,"
    "\"number\":\"8001\"},"
#if XIAOTAI_FEATURE_WECHAT
    "{\"type\":\"voip\",\"device_id\":\"wx-alice\",\"name\":\"Alice\"},"
#endif
    "{\"type\":\"device\",\"device_id\":\"dev-study\",\"device_name\":\"Study\",\"online\":false}"
#if XIAOTAI_FEATURE_WECHAT
    ",{\"type\":\"voip\",\"device_id\":\"wx-bob\",\"name\":\"Bob\"}"
#endif
    "]}}";
#endif

static const char *header(const xiaotai_api_request_t *request, const char *name)
{
    for (size_t i = 0; i < request->header_count; ++i) {
        const char *a = request->headers[i].name, *b = name;
        while (*a && *b && (*a | 0x20) == (*b | 0x20)) ++a, ++b;
        if (!*a && !*b) return request->headers[i].value;
    }
    return NULL;
}

static bool equal(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}

/* The request carries a valid signature by the loopback's identity. */
static bool signed_by(const xiaotai_api_loopback_t *lb, const xiaotai_api_request_t *request)
{
    const char *device = header(request, "X-Device-Id"), *stamp = header(request, "X-Timestamp");
    const char *nonce = header(request, "X-Nonce"), *signature = header(request, "X-Signature");
    if (!equal(device, lb->device_id) || !stamp || !nonce || !signature || strlen(nonce) != 16U) return false;
    char high[9], low[9], *end = NULL;
    memcpy(high, nonce, 8);
    memcpy(low, nonce + 8, 8);
    high[8] = low[8] = '\0';
    const xiaotai_api_auth_t auth = {
        .device_id = lb->device_id, .device_key = lb->device_key,
        .unix_s = strtoull(stamp, &end, 10),
        .nonce_high = (uint32_t)strtoul(high, NULL, 16), .nonce_low = (uint32_t)strtoul(low, NULL, 16),
    };
    if (!end || *end) return false;
    xiaotai_api_signature_t expected;
    const bool ok = xiaotai_api_sign(&auth, &expected) == XIAOTAI_OK && equal(expected.signature, signature) &&
                    equal(expected.nonce, nonce) && equal(expected.stamp, stamp);
    memset(&expected, 0, sizeof expected);
    return ok;
}

static bool bearer_ok(const xiaotai_api_loopback_t *lb, const xiaotai_api_request_t *request)
{
    const char *value = header(request, "Authorization");
    return value && lb->session && !strncmp(value, "Bearer ", 7) && equal(value + 7, lb->session);
}

/* The body is one JSON object whose "mac" is the fingerprint. */
static bool report_body_ok(const xiaotai_api_loopback_t *lb, const xiaotai_api_request_t *request)
{
    char mac[XIAOTAI_API_FINGERPRINT_MAX];
    size_t length = 0;
    return request->body && request->body_size &&
           xiaotai_json_text_string(request->body, request->body_size, "mac", mac, sizeof mac, &length) == XIAOTAI_OK &&
           equal(mac, lb->fingerprint);
}

static bool json_object(const char *body, size_t size)
{
    size_t count = 0;
    return body && size && body[0] == '{' && xiaotai_json_parse(body, size, NULL, 0, &count, NULL) == XIAOTAI_OK;
}

/* Copies text into the reply as a complete response of status. */
static xiaotai_err_t answer(xiaotai_api_reply_t *reply, int status, const char *text, size_t size)
{
    reply->status = status;
    if (size > reply->capacity) {
        memcpy(reply->body, text, reply->capacity);
        reply->size = reply->capacity;
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    memcpy(reply->body, text, size);
    reply->size = size;
    return XIAOTAI_OK;
}

static xiaotai_err_t answer_text(xiaotai_api_reply_t *reply, int status, const char *text)
{
    return answer(reply, status, text, strlen(text));
}

static xiaotai_err_t fault(xiaotai_api_fault_t kind, const char *good, xiaotai_api_reply_t *reply)
{
    switch (kind) {
    case XIAOTAI_API_FAULT_401: return answer_text(reply, 401, "{\"code\":401,\"msg\":\"unauthorized\"}");
    case XIAOTAI_API_FAULT_404: return answer_text(reply, 404, "<html><body>404 Not Found</body></html>");
    case XIAOTAI_API_FAULT_500: return answer_text(reply, 500, "{\"code\":500,\"msg\":\"internal error\"}");
    case XIAOTAI_API_FAULT_TIMEOUT: reply->status = 0; reply->size = 0; return XIAOTAI_ERR_TIMEOUT;
    case XIAOTAI_API_FAULT_BAD_JSON: return answer_text(reply, 200, "<html>ok</html>");
    case XIAOTAI_API_FAULT_TRUNCATED: {
        const size_t half = strlen(good) / 2U;
        (void)answer(reply, 200, good, half < reply->capacity ? half : reply->capacity);
        return XIAOTAI_FAIL; /* the connection closed before the announced length */
    }
    case XIAOTAI_API_FAULT_OVERSIZE: {
        reply->status = 200;
        memset(reply->body, ' ', reply->capacity);
        reply->size = reply->capacity;
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    case XIAOTAI_API_FAULT_CODE: return answer_text(reply, 200, "{\"code\":500,\"msg\":\"busy\",\"data\":{}}");
    default: return XIAOTAI_FAIL;
    }
}

xiaotai_err_t xiaotai_api_loopback_transport(void *ctx, const xiaotai_api_request_t *request,
                                             xiaotai_api_reply_t *reply)
{
    xiaotai_api_loopback_t *lb = ctx;
    if (!lb || !request || !request->path || !reply || !reply->body || !reply->capacity)
        return XIAOTAI_ERR_INVALID_ARG;
    ++lb->requests;
    reply->redirect = false;
    reply->elapsed_ms = 1;

    char good[sizeof("{\"code\":200,\"data\":{\"code\":\"\",\"temp_token\":\"\",\"temp_client_id\":\"\"}}") +
              XIAOTAI_API_TOKEN_MAX + XIAOTAI_API_BIND_CODE_MAX + XIAOTAI_API_CLIENT_ID_MAX];
    good[0] = '\0';
    const char *path = request->path;
    const bool post = request->method == XIAOTAI_API_POST;
    bool known = true, accepted = false, unsigned_report = false;
    good[0] = 0;
    if (post && !strcmp(path, XIAOTAI_API_PATH_TOKEN)) {
        accepted = signed_by(lb, request) && equal(header(request, "X-Mac"), lb->fingerprint) && lb->session;
        if (accepted) snprintf(good, sizeof good, "{\"code\":200,\"data\":{\"mqtt_token\":\"%s\"}}", lb->session);
    } else if (post && !strcmp(path, XIAOTAI_API_PATH_REPORT)) {
        const bool is_signed = header(request, "X-Signature") != NULL;
        accepted = report_body_ok(lb, request) && (!is_signed || signed_by(lb, request));
        unsigned_report = accepted && !is_signed;
        snprintf(good, sizeof good,
                 "{\"code\":200,\"data\":{\"code\":\"" BIND_CODE "\",\"temp_token\":\"" TEMP_TOKEN
                 "\",\"temp_client_id\":\"" TEMP_CLIENT "\"}}");
    } else if (post && !strcmp(path, XIAOTAI_API_PATH_PROFILE)) {
        accepted = bearer_ok(lb, request) && json_object(request->body, request->body_size);
        snprintf(good, sizeof good, "{\"code\":200,\"data\":{}}");
#if XIAOTAI_FEATURE_AI_TALK
    } else if (!post && !strcmp(path, XIAOTAI_API_PATH_AI_TOKEN)) {
        accepted = bearer_ok(lb, request);
        snprintf(good, sizeof good,
                 "{\"code\":200,\"data\":{\"peer_id\":\"agent-loopback\",\"token\":\"ai-loopback\","
                 "\"role_id\":\"role-loopback\"}}");
#endif
#if CLOUD_CONTACTS
    } else if (!post && !strcmp(path, XIAOTAI_API_PATH_CONTACTS)) {
        accepted = bearer_ok(lb, request);
        good[0] = '\0';
#endif
    } else {
        known = false;
    }
#if CLOUD_CONTACTS
    const char *body = good[0] ? good : CONTACTS;
#else
    const char *body = good;
#endif
    const xiaotai_api_fault_t kind = lb->fault;
    lb->fault = XIAOTAI_API_FAULT_NONE;
    xiaotai_err_t err;
    if (kind != XIAOTAI_API_FAULT_NONE) err = fault(kind, body, reply);
    else if (!known) err = fault(XIAOTAI_API_FAULT_404, body, reply);
    else if (!accepted) {
        ++lb->refused;
        err = fault(XIAOTAI_API_FAULT_401, body, reply);
    } else {
        if (unsigned_report) ++lb->unsigned_reports;
        err = answer_text(reply, 200, body);
    }
    memset(good, 0, sizeof good);
    return err;
}

xiaotai_err_t xiaotai_api_loopback_grant(const xiaotai_api_loopback_t *loopback, char *out, size_t capacity,
                                         size_t *length)
{
    if (!loopback || !out || !capacity || !loopback->device_id || !loopback->device_key) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_json_writer_t writer;
    xiaotai_json_writer_init(&writer, out, capacity);
    xiaotai_json_object_begin(&writer, NULL);
    xiaotai_json_put_string(&writer, "type", "auth_grant");
    xiaotai_json_object_begin(&writer, "payload");
    xiaotai_json_put_string(&writer, "device_id", loopback->device_id);
    xiaotai_json_put_string(&writer, "device_key", loopback->device_key);
    xiaotai_json_object_end(&writer);
    xiaotai_json_object_end(&writer);
    const xiaotai_err_t err = xiaotai_json_writer_end(&writer, length);
    if (err != XIAOTAI_OK) out[0] = '\0';
    return err;
}

/* Offline diagnostics share the production profile encoder and contact parser.
 * No session, transport callbacks or borrowed addresses escape into the replay. */
typedef xiaotai_cloud_service_selftest_result Diagnostic;
typedef struct {
    Contact items[4];
    ContactStats stats;
} DemoBook;
typedef struct {
    Request request;
    char device[XIAOTAI_ENDPOINT_URL_MAX], call[XIAOTAI_ENDPOINT_URL_MAX];
    xiaotai_api_loopback_t server;
    xiaotai_api_t api;
    xiaotai_api_binding_t binding;
    Identity identity;
    char token[64];
#if CLOUD_CONTACTS
    DemoBook book, saved;
#endif
} Replay;

/* Native samples link no discovery client. Match endpoint_url.c's HTTP
 * grammar here, retaining only the authority for offline startup options.
 * Both option strings have already been bounded by the caller. */
static bool replay_alnum(unsigned char c)
{
    return (c >= '0' && c <= '9') || ((c | 32U) >= 'a' && (c | 32U) <= 'z');
}

static bool replay_base(const char *url, char *out)
{
    const char *p = url;
    for (const char *scheme = "http"; *scheme; ++scheme, ++p)
        if ((*p | 32) != *scheme)
            return false;
    if (*p == 's' || *p == 'S')
        ++p;
    if (strncmp(p, "://", 3))
        return false;
    const char *authority = p += 3;
    if (*p == '@') ++p; /* empty userinfo, as in the discovery parser */
    if (*p == '[') {
        const char *start = ++p;
        while (*p && strchr("0123456789abcdefABCDEF:.", *p))
            ++p;
        if (p == start)
            return false;
        if (*p == '%') {
            start = ++p;
            while (*p && (replay_alnum(*p) || strchr("%.-_~", *p)))
                ++p;
            if (p == start)
                return false;
        }
        if (*p++ != ']')
            return false;
    } else {
        const char *start = p;
        while (replay_alnum(*p) || *p == '.' || *p == '-')
            ++p;
        if (p == start)
            return false;
    }
    if (*p == ':') {
        unsigned port = 0;
        ++p;
        while (*p >= '0' && *p <= '9') {
            port = port * 10U + (unsigned)(*p++ - '0');
            if (port > 65535U)
                return false;
        }
        if (!port)
            return false;
    }
    if (*p && *p != '/')
        return false;
    for (const char *q = p; *q; ++q)
        if ((unsigned char)*q <= 32 || (unsigned char)*q >= 127 || strchr("?#\\", *q))
            return false;
    size_t n = (size_t)(p - authority);
    if (7 + n >= XIAOTAI_ENDPOINT_URL_MAX)
        return false;
    memcpy(out, "http://", 7);
    memcpy(out + 7, authority, n);
    out[7 + n] = 0;
    return true;
}

static bool replay_addresses(Replay *w, const Session *s, const xiaotai_cloud_service_session_options *opts)
{
    if (s) {
        /* C11 reads of const atomic members retain atomic_load's seq_cst order. */
        unsigned state = s->discovery;
        if (state == DISCOVERY_FAILED)
            return false;
        if (state == DISCOVERY_READY) {
            /* Discovery already normalized and validated each HTTP base.
             * READY publishes the immutable table, including NULL for a
             * rejected optional entry. Preserve paths on discovered bases. */
            for (size_t i = 0; i < s->data->services.count; ++i) {
                const xiaotai_service_t *entry = &s->data->services.services[i];
                if (!entry->url || strlen(entry->url) >= sizeof w->device)
                    continue;
                if (!strcmp(entry->name, "device"))
                    strcpy(w->device, entry->url);
                else if (!strcmp(entry->name, "call"))
                    strcpy(w->call, entry->url);
            }
            return *w->device != 0;
        }
        opts = &s->data->opts;
    }
    if (!opts) {
        strcpy(w->device, "http://device.example.test");
        strcpy(w->call, "http://call.example.test");
        return true;
    }
    if (!replay_base(*opts->override_base ? opts->override_base : opts->builtin_url, w->device))
        return false;
    strcpy(w->call, w->device);
    return true;
}

#if CLOUD_CONTACTS
static xiaotai_err_t replay_contacts(Replay *w)
{
    size_t n, count;
    Request *r = &w->request;
    xiaotai_err_t e = xiaotai_api_contacts(&w->api, w->call, w->token, &n, NULL);
    if (e)
        return e;
    if (xiaotai_json_parse(r->body, n, r->tokens, sizeof r->tokens / sizeof *r->tokens, &count, &r->doc))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    ContactStats stats = {.count = 0};
    e = read_contacts(&r->doc, w->book.items, 4, &stats);
    if (!e)
        w->book.stats = stats;
    return e;
}
#endif

static bool replay_faults(Replay *w, const xiaotai_api_auth_t *auth, Diagnostic *out)
{
    static const struct {
        xiaotai_api_fault_t fault;
        xiaotai_err_t expected;
    } cases[] = {
        {XIAOTAI_API_FAULT_401, XIAOTAI_FAIL},
        {XIAOTAI_API_FAULT_404, XIAOTAI_FAIL},
        {XIAOTAI_API_FAULT_500, XIAOTAI_FAIL},
        {XIAOTAI_API_FAULT_TIMEOUT, XIAOTAI_ERR_TIMEOUT},
        {XIAOTAI_API_FAULT_BAD_JSON, XIAOTAI_ERR_INVALID_RESPONSE},
        {XIAOTAI_API_FAULT_TRUNCATED, XIAOTAI_FAIL},
        {XIAOTAI_API_FAULT_OVERSIZE, XIAOTAI_ERR_INVALID_SIZE},
        {XIAOTAI_API_FAULT_CODE, XIAOTAI_FAIL},
    };
#if CLOUD_CONTACTS
    memcpy(&w->saved, &w->book, sizeof w->book);
#endif
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        xiaotai_err_t e;
#if CLOUD_CONTACTS
        w->server.fault = cases[i].fault;
        e = replay_contacts(w);
        // The contact decoder rejects a non-200 business code as an invalid envelope.
        xiaotai_err_t expected = cases[i].fault == XIAOTAI_API_FAULT_CODE
                                     ? XIAOTAI_ERR_INVALID_RESPONSE : cases[i].expected;
        if (w->server.fault == XIAOTAI_API_FAULT_NONE) {
            ++out->faults_total;
            if (e == expected && !memcmp(&w->saved, &w->book, sizeof w->book))
                ++out->faults_safe;
        }
#endif
        // Distinguish an erroneous successful write from the original token.
        strcpy(w->token, "kept");
        w->server.fault = cases[i].fault;
        e = xiaotai_api_login(&w->api, w->device, auth, w->token, sizeof w->token, NULL);
        if (w->server.fault == XIAOTAI_API_FAULT_NONE) {
            ++out->faults_total;
            if (e == cases[i].expected && !strcmp(w->token, "kept"))
                ++out->faults_safe;
        }
        strcpy(w->token, w->server.session);
    }
    const size_t expected = (CLOUD_CONTACTS ? 2U : 1U) * (sizeof cases / sizeof *cases);
    return out->faults_total == expected && out->faults_safe == expected;
}

static bool replay(Replay *w, const xiaotai_cloud_service_profile_fields *f, Diagnostic *out)
{
    static const char malformed[] = "{\"payload\":{\"device_id\":1}}";
    w->server = (xiaotai_api_loopback_t){.device_id = "loop-device", .device_key = "loop-device-key",
                                         .fingerprint = "02:00:00:00:00:01", .session = "loop-session-token",
                                         .fault = XIAOTAI_API_FAULT_TIMEOUT};
    w->api = (xiaotai_api_t){.transport = xiaotai_api_loopback_transport, .transport_ctx = &w->server,
                             .body = w->request.body, .capacity = sizeof w->request.body};
    xiaotai_api_auth_t auth = {.fingerprint = w->server.fingerprint, .unix_s = 1};
    ++out->bind_reports;
    if (xiaotai_api_report(&w->api, w->device, &auth, &w->binding, NULL) != XIAOTAI_ERR_TIMEOUT)
        return false;
    ++out->bind_reports;
    if (xiaotai_api_report(&w->api, w->device, &auth, &w->binding, NULL) ||
        strcmp(w->binding.code, "482913") || w->server.unsigned_reports != 1)
        return false;
    out->demo_code = 482913;
    Identity *id = &w->identity;
    size_t n;
    if (xiaotai_api_grant_parse("auth_grant", malformed, sizeof malformed - 1, id->device_id,
                                sizeof id->device_id, id->device_key, sizeof id->device_key) !=
            XIAOTAI_API_GRANT_MALFORMED ||
        xiaotai_api_loopback_grant(&w->server, w->request.body, sizeof w->request.body, &n) ||
        xiaotai_api_grant_parse("auth_grant", w->request.body, n, id->device_id, sizeof id->device_id,
                                id->device_key, sizeof id->device_key) != XIAOTAI_API_GRANT_IDENTITY)
        return false;
    out->granted = true;
    auth.device_id = id->device_id;
    auth.device_key = id->device_key;
    auth.nonce_high = 1;
    auth.nonce_low = 2;
    if (xiaotai_api_login(&w->api, w->device, &auth, w->token, sizeof w->token, NULL) ||
        strcmp(w->token, w->server.session))
        return false;
    out->logged_in = true;
    if (submit_profile(&w->api, w->device, w->token, f, &w->request, NULL))
        return false;
    out->profiled = true;
#if CLOUD_CONTACTS
    if (!*w->call || replay_contacts(w))
        return false;
    out->contacts = w->book.stats.count;
    out->devices = w->book.stats.devices;
    out->wechat = w->book.stats.wechat;
    if (out->devices != 2 || out->wechat != (XIAOTAI_FEATURE_WECHAT ? 2 : 0) ||
        out->contacts != out->devices + out->wechat) return false;
#endif
    return replay_faults(w, &auth, out);
}

xiaotai_err_t xiaotai_cloud_service_selftest(const Session *s, const xiaotai_cloud_service_session_options *opts,
                                             const xiaotai_cloud_service_profile_fields *f, Diagnostic *out)
{
    if (!out)
        return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    if (!f || (s && opts))
        return XIAOTAI_ERR_INVALID_ARG;
    if (field(f->version, sizeof f->version, false) || field(f->chip, sizeof f->chip, false) ||
        field(f->board, sizeof f->board, false) || field(f->hw_rev, sizeof f->hw_rev, false) ||
        field(f->family, sizeof f->family, false) ||
        (opts && (field(opts->override_base, sizeof opts->override_base, false) ||
                  field(opts->builtin_url, sizeof opts->builtin_url, false))))
        return XIAOTAI_ERR_INVALID_SIZE;
    if (s) {
        unsigned gate = s->gate;
        if (gate & DRAINING)
            return XIAOTAI_ERR_INVALID_STATE;
        if (gate & EXCLUSIVE)
            return XIAOTAI_ERR_BUSY;
    }
    Replay *w = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *w);
    if (!w)
        return XIAOTAI_ERR_NO_MEM;
    bool ok = replay_addresses(w, s, opts) && replay(w, f, out);
    out->requests = w->server.requests;
    out->refused = w->server.refused;
    erase(w, sizeof *w);
    xiaotai_mem_free(w);
    return ok && !out->refused ? XIAOTAI_OK : XIAOTAI_FAIL;
}
