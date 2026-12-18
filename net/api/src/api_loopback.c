// SPDX-License-Identifier: MIT
/* The loopback server of the business API (xiaotai/api.h): answers the four
 * requests locally, checks them as the service would, and plays the faults a
 * real network shows. Nothing is sent anywhere. */
#include "xiaotai/api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiaotai/json.h"

#define BIND_CODE "482913"
#define TEMP_TOKEN "loop-temp-token"
#define TEMP_CLIENT "loop-guest"

static const char CONTACTS[] =
    "{\"code\":200,\"data\":{\"contacts\":["
    "{\"type\":\"device\",\"device_id\":\"dev-kitchen\",\"remark\":\"Kitchen\",\"online\":true,"
    "\"number\":\"8001\"},"
    "{\"type\":\"voip\",\"device_id\":\"wx-alice\",\"name\":\"Alice\"},"
    "{\"type\":\"device\",\"device_id\":\"dev-study\",\"device_name\":\"Study\",\"online\":false},"
    "{\"type\":\"voip\",\"device_id\":\"wx-bob\",\"name\":\"Bob\"}]}}";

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
    const char *path = request->path;
    const bool post = request->method == XIAOTAI_API_POST;
    bool known = true, accepted = false, unsigned_report = false;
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
    } else if (!post && !strcmp(path, XIAOTAI_API_PATH_AI_TOKEN)) {
        accepted = bearer_ok(lb, request);
        snprintf(good, sizeof good,
                 "{\"code\":200,\"data\":{\"peer_id\":\"agent-loopback\",\"token\":\"ai-loopback\","
                 "\"role_id\":\"role-loopback\"}}");
    } else if (!post && !strcmp(path, XIAOTAI_API_PATH_CONTACTS)) {
        accepted = bearer_ok(lb, request);
        good[0] = '\0';
    } else {
        known = false;
    }
    const char *body = good[0] ? good : CONTACTS;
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
