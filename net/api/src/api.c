// SPDX-License-Identifier: MIT
#include "feature_defaults.h"
/* The device's HTTP business API (xiaotai/api.h): signature, envelopes, the
 * requests and the grant. Request scratch is wiped before release. */
#include "xiaotai/api.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/json.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"

#define GRANT_TYPE "auth_grant"

static void wipe(void *data, size_t size)
{
    volatile unsigned char *p = data;
    while (size--) *p++ = 0;
}

static bool printable(const char *text, size_t capacity)
{
    size_t n = 0;
    for (; text[n]; ++n) {
        if (n + 1U >= capacity || (unsigned char)text[n] < 0x21U || (unsigned char)text[n] > 0x7eU) return false;
    }
    return n > 0U;
}

/* --------------------------------------------------------------- signature */

static void base64_digest(const uint8_t digest[XIAOTAI_SHA256_BYTES], char out[45])
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t pos = 0;
    for (size_t i = 0; i < XIAOTAI_SHA256_BYTES; i += 3) {
        const uint32_t triple = ((uint32_t)digest[i] << 16) | ((uint32_t)digest[i + 1] << 8) |
                                (i + 2 < XIAOTAI_SHA256_BYTES ? digest[i + 2] : 0U);
        out[pos++] = alphabet[triple >> 18];
        out[pos++] = alphabet[(triple >> 12) & 63U];
        out[pos++] = alphabet[(triple >> 6) & 63U];
        out[pos++] = i + 2 < XIAOTAI_SHA256_BYTES ? alphabet[triple & 63U] : '=';
    }
    out[pos] = '\0';
}

/* Unsigned decimal, as the service reads the time stamp. */
static void decimal(uint64_t value, char *out)
{
    char digits[21];
    size_t n = 0;
    do {
        digits[n++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value);
    for (size_t i = 0; i < n; ++i) out[i] = digits[n - 1U - i];
    out[n] = '\0';
}

static bool has_identity(const xiaotai_api_auth_t *auth)
{
    return auth->device_id && auth->device_id[0];
}

xiaotai_err_t xiaotai_api_sign(const xiaotai_api_auth_t *auth, xiaotai_api_signature_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    wipe(out, sizeof *out);
    if (!auth || !auth->device_id || !auth->device_key || !printable(auth->device_id, XIAOTAI_API_DEVICE_ID_MAX) ||
        !printable(auth->device_key, XIAOTAI_API_DEVICE_KEY_MAX))
        return XIAOTAI_ERR_INVALID_ARG;
    strcpy(out->device, auth->device_id);
    decimal(auth->unix_s, out->stamp);
    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 8U; ++i) {
        out->nonce[i] = hex[(auth->nonce_high >> (28U - 4U * i)) & 15U];
        out->nonce[8U + i] = hex[(auth->nonce_low >> (28U - 4U * i)) & 15U];
    }
    out->nonce[16] = '\0';
    char text[sizeof out->device + sizeof out->stamp + sizeof out->nonce];
    const int n = snprintf(text, sizeof text, "%s%s%s", out->device, out->stamp, out->nonce);
    uint8_t digest[XIAOTAI_SHA256_BYTES];
    xiaotai_err_t err = (n < 0 || (size_t)n >= sizeof text) ? XIAOTAI_ERR_INVALID_SIZE
                        : xiaotai_hmac_sha256(auth->device_key, strlen(auth->device_key), text, (size_t)n, digest);
    if (err == XIAOTAI_OK) base64_digest(digest, out->signature);
    else wipe(out, sizeof *out);
    wipe(text, sizeof text);
    wipe(digest, sizeof digest);
    return err;
}

/* ---------------------------------------------------------------- envelopes */

typedef struct {
    xiaotai_json_token_t tokens[XIAOTAI_API_REPLY_TOKENS];
    xiaotai_json_doc_t doc;
} reply_doc_t;

static xiaotai_err_t open_envelope(const char *body, size_t size, reply_doc_t *r, int64_t *code)
{
    size_t count = 0;
    if (!body || !size ||
        xiaotai_json_parse(body, size, r->tokens, XIAOTAI_API_REPLY_TOKENS, &count, &r->doc) != XIAOTAI_OK ||
        r->tokens[0].type != XIAOTAI_JSON_OBJECT)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    /* The parser selects the first member. Never accept contradictory codes. */
    const int first = xiaotai_json_get(&r->doc, 0, "code");
    if (xiaotai_json_int(&r->doc, first, code) != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_RESPONSE;
    for (size_t i = (size_t)first + 1; i < count; ++i)
        if (r->tokens[i].parent == 0 && xiaotai_json_equals(&r->doc, (int)i, "code"))
            return XIAOTAI_ERR_INVALID_RESPONSE;
    return XIAOTAI_OK;
}

/* Keep the reply token table off the transport stack. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
xiaotai_err_t xiaotai_api_code(const char *body, size_t size, int64_t *code)
{
    reply_doc_t r;
    int64_t value = 0;
    const xiaotai_err_t err = open_envelope(body, size, &r, &value);
    if (err == XIAOTAI_OK && code) *code = value;
    return err;
}

/* The non-empty string at index into out; false (out wiped) otherwise. */
static bool take_string(const xiaotai_json_doc_t *doc, int index, char *out, size_t capacity)
{
    size_t length = 0;
    if (index >= 0 && doc->tokens[index].type == XIAOTAI_JSON_STRING &&
        xiaotai_json_string(doc, index, out, capacity, &length) == XIAOTAI_OK && length > 0U)
        return true;
    wipe(out, capacity);
    return false;
}

/* ------------------------------------------------------------------ exchange */

#define URL_MAX 448U

/* base + path into url. Bases are what service discovery admitted: "http://"
 * followed by printable characters without blanks, no trailing slash. */
static bool join_url(const char *base, const char *path, char *url, size_t capacity)
{
    if (!base || strncmp(base, "http://", 7) != 0 || !base[7] || !printable(base, capacity)) return false;
    const size_t b = strlen(base), p = strlen(path);
    if (base[b - 1] == '/' || b + p >= capacity) return false;
    memcpy(url, base, b);
    memcpy(url + b, path, p + 1U);
    return true;
}

static void result_reset(xiaotai_api_result_t *result, const char *path)
{
    memset(result, 0, sizeof *result);
    result->path = path;
}

typedef struct {
    xiaotai_api_request_t request;
    xiaotai_api_reply_t reply;
    xiaotai_api_header_t headers[2];
    char url[URL_MAX];
    char authorization[];
} request_scratch_t;

/* Signed requests supply their own headers. Bearer requests reserve only
 * the actual token length plus prefix and terminator after validation. */
static xiaotai_err_t exchange(const xiaotai_api_t *api, const char *base, const char *bearer,
                              const xiaotai_api_header_t *headers, size_t header_count,
                              const char *body, size_t body_size, xiaotai_api_result_t *result)
{
    if (!api || !api->transport || !api->body || !api->capacity)
        return result->transport = XIAOTAI_ERR_INVALID_ARG;

    const size_t bytes = sizeof(request_scratch_t) + (bearer ? sizeof("Bearer ") + strlen(bearer) : 0U);
    request_scratch_t *scratch = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, bytes);
    if (!scratch) return result->transport = XIAOTAI_ERR_NO_MEM;

    xiaotai_err_t err = XIAOTAI_ERR_INVALID_ARG;
    if (!join_url(base, result->path, scratch->url, sizeof scratch->url)) {
        result->transport = err;
        goto done;
    }
    if (bearer) {
        memcpy(scratch->authorization, "Bearer ", sizeof("Bearer ") - 1U);
        strcpy(scratch->authorization + sizeof("Bearer ") - 1U, bearer);
        scratch->headers[0] = (xiaotai_api_header_t){"Authorization", scratch->authorization};
        scratch->headers[1] = (xiaotai_api_header_t){"Content-Type", "application/json"};
        headers = scratch->headers;
        header_count = body ? 2U : 1U;
    }
    scratch->request = (xiaotai_api_request_t){
        .method = bearer && !body ? XIAOTAI_API_GET : XIAOTAI_API_POST,
        .url = scratch->url, .path = result->path, .headers = headers, .header_count = header_count,
        .body = body, .body_size = body_size, .timeout_ms = api->timeout_ms ? api->timeout_ms : XIAOTAI_API_TIMEOUT_MS,
    };
    xiaotai_api_reply_t *reply = &scratch->reply;
    *reply = (xiaotai_api_reply_t){.body = api->body, .capacity = api->capacity};
    err = api->transport(api->transport_ctx, &scratch->request, reply);
    result->transport = err;
    result->status = reply->status;
    result->body_bytes = reply->size > api->capacity ? api->capacity : reply->size;
    result->elapsed_ms = reply->elapsed_ms;
    if (err != XIAOTAI_ERR_TIMEOUT && err != XIAOTAI_ERR_INVALID_SIZE &&
        (err != XIAOTAI_OK || reply->redirect || reply->size > api->capacity))
        err = XIAOTAI_FAIL;

done:
    wipe(scratch, bytes);
    xiaotai_mem_free(scratch);
    if (err != XIAOTAI_OK) return err;
    result->has_code = xiaotai_api_code(api->body, result->body_bytes, &result->code) == XIAOTAI_OK;
    if (result->status == 410 && result->has_code && result->code == XIAOTAI_API_CODE_UNBOUND &&
        (bearer || !strcmp(result->path, XIAOTAI_API_PATH_TOKEN)))
        return XIAOTAI_ERR_NOT_FOUND;
    return XIAOTAI_OK;
}

/* HTTP 200 with business code 200. */
static xiaotai_err_t envelope_ok(const xiaotai_api_result_t *result)
{
    if (result->status != 200) return XIAOTAI_FAIL;
    if (!result->has_code) return XIAOTAI_ERR_INVALID_RESPONSE;
    return result->code == XIAOTAI_API_CODE_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static size_t signature_headers(const xiaotai_api_signature_t *sig, xiaotai_api_header_t *out)
{
    out[0] = (xiaotai_api_header_t){"X-Device-Id", sig->device};
    out[1] = (xiaotai_api_header_t){"X-Timestamp", sig->stamp};
    out[2] = (xiaotai_api_header_t){"X-Nonce", sig->nonce};
    out[3] = (xiaotai_api_header_t){"X-Signature", sig->signature};
    return 4;
}

static bool fingerprint_ok(const char *fingerprint)
{
    return fingerprint && printable(fingerprint, XIAOTAI_API_FINGERPRINT_MAX);
}

/* ------------------------------------------------------------------ requests */

/* Keep the reply tokens and scratch value off the HTTP transport's call stack. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static xiaotai_err_t decode_login(const char *body, size_t size, char *token, size_t capacity)
{
    reply_doc_t r;
    int64_t code = 0;
    if (open_envelope(body, size, &r, &code) != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_RESPONSE;
    char value[XIAOTAI_API_TOKEN_MAX];
    const int at = xiaotai_json_find(&r.doc, 0, "data.mqtt_token");
    if (!take_string(&r.doc, at, value, sizeof value) || !printable(value, capacity)) {
        wipe(value, sizeof value);
        return XIAOTAI_ERR_INVALID_RESPONSE;
    }
    strcpy(token, value);
    wipe(value, sizeof value);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_api_login(const xiaotai_api_t *api, const char *device_base, const xiaotai_api_auth_t *auth,
                                char *token, size_t capacity, xiaotai_api_result_t *result)
{
    xiaotai_api_result_t local;
    if (!result) result = &local;
    result_reset(result, XIAOTAI_API_PATH_TOKEN);
    if (!token || !capacity || !auth || !has_identity(auth) || !fingerprint_ok(auth->fingerprint))
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_api_signature_t sig;
    xiaotai_err_t err = xiaotai_api_sign(auth, &sig);
    if (err != XIAOTAI_OK) return err;
    xiaotai_api_header_t headers[6];
    const size_t n = signature_headers(&sig, headers);
    headers[n] = headers[n - 1U];
    headers[n - 1U] = (xiaotai_api_header_t){"X-Mac", auth->fingerprint};
    headers[n + 1U] = (xiaotai_api_header_t){"Content-Type", "application/json"};
    err = exchange(api, device_base, NULL, headers, n + 2U, NULL, 0, result);
    wipe(&sig, sizeof sig);
    if (err != XIAOTAI_OK) return err;
    err = envelope_ok(result);
    if (err != XIAOTAI_OK) return err;
    return decode_login(api->body, result->body_bytes, token, capacity);
}

static bool bearer_ok(const char *bearer)
{
    return bearer && printable(bearer, XIAOTAI_API_TOKEN_MAX);
}

xiaotai_err_t xiaotai_api_profile(const xiaotai_api_t *api, const char *device_base, const char *bearer,
                                  const char *json, size_t size, xiaotai_api_result_t *result)
{
    xiaotai_api_result_t local;
    if (!result) result = &local;
    result_reset(result, XIAOTAI_API_PATH_PROFILE);
    if (!json || !size || !bearer_ok(bearer)) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = exchange(api, device_base, bearer, NULL, 0, json, size, result);
    return err == XIAOTAI_OK ? envelope_ok(result) : err;
}

xiaotai_err_t xiaotai_api_contacts(const xiaotai_api_t *api, const char *call_base, const char *bearer, size_t *size,
                                   xiaotai_api_result_t *result)
{
#if CLOUD_CONTACTS
    xiaotai_api_result_t local;
    if (!result) result = &local;
    result_reset(result, XIAOTAI_API_PATH_CONTACTS);
    if (!size || !bearer_ok(bearer)) return XIAOTAI_ERR_INVALID_ARG;
    *size = 0;
    xiaotai_err_t err = exchange(api, call_base, bearer, NULL, 0, NULL, 0, result);
    if (err != XIAOTAI_OK) return err;
    if (result->status != 200) return XIAOTAI_FAIL;
    *size = result->body_bytes;
    return XIAOTAI_OK;
#else
    (void)api;
    (void)call_base;
    (void)bearer;
    if (size) *size = 0;
    if (result) memset(result, 0, sizeof *result);
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

#if XIAOTAI_FEATURE_AI_TALK
xiaotai_err_t cloud_decode_ai(const char *body, size_t size, xiaotai_api_ai_t *out)
{
    reply_doc_t r;
    int64_t code = 0;
    if (open_envelope(body, size, &r, &code) != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_RESPONSE;
    xiaotai_api_ai_t value;
    bool ok = take_string(&r.doc, xiaotai_json_find(&r.doc, 0, "data.peer_id"), value.peer, sizeof value.peer) &&
              printable(value.peer, sizeof value.peer) &&
              take_string(&r.doc, xiaotai_json_find(&r.doc, 0, "data.token"), value.token, sizeof value.token) &&
              printable(value.token, sizeof value.token);
    /* The role is optional: absent or empty is "", anything else printable. */
    if (ok && !take_string(&r.doc, xiaotai_json_find(&r.doc, 0, "data.role_id"), value.role, sizeof value.role))
        value.role[0] = '\0';
    else if (ok && !printable(value.role, sizeof value.role))
        ok = false;
    if (ok) *out = value;
    wipe(&value, sizeof value);
    return ok ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_RESPONSE;
}
#endif

xiaotai_err_t xiaotai_api_ai_token(const xiaotai_api_t *api, const char *ai_base, const char *bearer,
                                   xiaotai_api_ai_t *out, xiaotai_api_result_t *result)
{
#if XIAOTAI_FEATURE_AI_TALK
    xiaotai_api_result_t local;
    if (!result) result = &local;
    result_reset(result, XIAOTAI_API_PATH_AI_TOKEN);
    if (!out || !bearer_ok(bearer)) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = exchange(api, ai_base, bearer, NULL, 0, NULL, 0, result);
    if (err != XIAOTAI_OK) return err;
    err = envelope_ok(result);
    if (err != XIAOTAI_OK) return err;
    return cloud_decode_ai(api->body, result->body_bytes, out);
#else
    (void)api;
    (void)ai_base;
    (void)bearer;
    if (out) memset(out, 0, sizeof *out);
    if (result) memset(result, 0, sizeof *result);
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_api_session(const xiaotai_api_t *api, const char *base, const char *path, const char *bearer,
                                  const char *json, size_t json_size, size_t *size, xiaotai_api_result_t *result)
{
    xiaotai_api_result_t local;
    if (!result) result = &local;
    result_reset(result, path);
    if (!size || !path || path[0] != '/' || (json_size && !json) ||
        !bearer_ok(bearer))
        return XIAOTAI_ERR_INVALID_ARG;
    *size = 0;
    xiaotai_err_t err = exchange(api, base, bearer, NULL, 0, json, json_size, result);
    if (err != XIAOTAI_OK) return err;
    err = envelope_ok(result);
    if (err == XIAOTAI_OK) *size = result->body_bytes;
    return err;
}

xiaotai_err_t xiaotai_api_report(const xiaotai_api_t *api, const char *device_base, const xiaotai_api_auth_t *auth,
                                 xiaotai_api_binding_t *out, xiaotai_api_result_t *result)
{
    xiaotai_api_result_t local;
    if (!result) result = &local;
    result_reset(result, XIAOTAI_API_PATH_REPORT);
    if (!out || !auth || !fingerprint_ok(auth->fingerprint)) return XIAOTAI_ERR_INVALID_ARG;
    char body[sizeof("{\"mac\":\"\"}") + XIAOTAI_API_FINGERPRINT_MAX];
    xiaotai_json_writer_t writer;
    xiaotai_json_writer_init(&writer, body, sizeof body);
    xiaotai_json_object_begin(&writer, NULL);
    xiaotai_json_put_string(&writer, "mac", auth->fingerprint);
    xiaotai_json_object_end(&writer);
    size_t body_size = 0;
    if (xiaotai_json_writer_end(&writer, &body_size) != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_ARG;

    xiaotai_api_signature_t sig;
    xiaotai_api_header_t headers[5];
    size_t n = 0;
    if (has_identity(auth)) {
        const xiaotai_err_t err = xiaotai_api_sign(auth, &sig);
        if (err != XIAOTAI_OK) return err;
        n = signature_headers(&sig, headers);
    }
    headers[n++] = (xiaotai_api_header_t){"Content-Type", "application/json"};
    xiaotai_err_t err = exchange(api, device_base, NULL, headers, n, body, body_size, result);
    wipe(&sig, sizeof sig);
    if (err != XIAOTAI_OK) return err;
    if (result->status == 200 && result->has_code && result->code == XIAOTAI_API_CODE_CODE_ACTIVE)
        return XIAOTAI_ERR_BUSY;
    err = envelope_ok(result);
    if (err != XIAOTAI_OK) return err;

    reply_doc_t r;
    int64_t code = 0;
    if (open_envelope(api->body, result->body_bytes, &r, &code) != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_RESPONSE;
    static const char *const fields[] = {"code", "temp_token", "temp_client_id"};
    xiaotai_api_binding_t got;
    char *const slots[] = {got.code, got.temp_token, got.temp_client_id};
    const size_t sizes[] = {sizeof got.code, sizeof got.temp_token, sizeof got.temp_client_id};
    const int data = xiaotai_json_get(&r.doc, 0, "data");
    bool ok = data >= 0 && r.tokens[data].type == XIAOTAI_JSON_OBJECT;
    for (size_t i = 0; ok && i < 3; ++i) ok = take_string(&r.doc, xiaotai_json_get(&r.doc, data, fields[i]), slots[i], sizes[i]);
    if (ok) *out = got;
    wipe(&got, sizeof got);
    return ok ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_RESPONSE;
}

/* ------------------------------------------------------------------- grant */

xiaotai_api_grant_t xiaotai_api_grant_parse(const char *type, const char *json, size_t size, char *device_id,
                                            size_t id_capacity, char *device_key, size_t key_capacity)
{
    if (!type || strcmp(type, GRANT_TYPE) != 0) return XIAOTAI_API_GRANT_OTHER;
    if (!device_id || !id_capacity || !device_key || !key_capacity) return XIAOTAI_API_GRANT_MALFORMED;
    reply_doc_t r;
    size_t count = 0;
    xiaotai_api_grant_t kind = XIAOTAI_API_GRANT_MALFORMED;
    char id[XIAOTAI_API_DEVICE_ID_MAX], key[XIAOTAI_API_DEVICE_KEY_MAX];
    if (json && size &&
        xiaotai_json_parse(json, size, r.tokens, XIAOTAI_API_REPLY_TOKENS, &count, &r.doc) == XIAOTAI_OK &&
        r.tokens[0].type == XIAOTAI_JSON_OBJECT) {
        const int payload = xiaotai_json_get(&r.doc, 0, "payload");
        const uint8_t payload_type = payload >= 0 ? r.tokens[payload].type : 0U;
        if (payload < 0 || payload_type == XIAOTAI_JSON_NULL) {
            kind = XIAOTAI_API_GRANT_KEEP;
        } else if (payload_type == XIAOTAI_JSON_STRING) {
            if (r.tokens[payload].end == r.tokens[payload].start) kind = XIAOTAI_API_GRANT_KEEP;
        } else if (payload_type == XIAOTAI_JSON_OBJECT) {
            const int at_id = xiaotai_json_get(&r.doc, payload, "device_id");
            const int at_key = xiaotai_json_get(&r.doc, payload, "device_key");
            if (at_id < 0 && at_key < 0) {
                kind = XIAOTAI_API_GRANT_KEEP;
            } else if (take_string(&r.doc, at_id, id, sizeof id) && take_string(&r.doc, at_key, key, sizeof key) &&
                       printable(id, id_capacity) && printable(key, key_capacity)) {
                kind = XIAOTAI_API_GRANT_IDENTITY;
            }
        }
    }
    if (kind == XIAOTAI_API_GRANT_IDENTITY) {
        strcpy(device_id, id);
        strcpy(device_key, key);
    } else {
        wipe(device_id, id_capacity);
        wipe(device_key, key_capacity);
    }
    wipe(id, sizeof id);
    wipe(key, sizeof key);
    return kind;
}
