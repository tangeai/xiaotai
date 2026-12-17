// SPDX-License-Identifier: MIT
/* Discovery URL and discovery documents (xiaotai/discovery.h).
 *
 * Documents are read without a token table: the JSON library validates the
 * whole text first (its counting mode: strict syntax, nesting at most
 * XIAOTAI_JSON_DEPTH_MAX), then the top-level members of the validated object
 * are walked here and every key and value is handed back to the library as a
 * one-token document, so escapes are decoded by one implementation. Framing
 * follows deployed firmware's strict parse: a NUL byte anywhere refuses the
 * text, a UTF-8 byte-order mark is skipped in texts of 4 bytes or more, and
 * bytes 0x01..0x20 around the value count as blanks. */
#include "xiaotai/discovery.h"

#include <string.h>

#include "xiaotai/json.h"
#include "xiaotai/port/http.h"

/* ---------------------------------------------------------- discovery URL */

xiaotai_err_t xiaotai_endpoint_base(const char *base, char *out, size_t capacity)
{
    char normalized[XIAOTAI_ENDPOINT_BASE_MAX + 1U];
    /* A separate buffer first: callers may normalize in place. */
    if (!base || strlen(base) > XIAOTAI_ENDPOINT_BASE_MAX ||
        xiaotai_endpoint_http(base, true, normalized, sizeof normalized) != XIAOTAI_OK) {
        if (out && capacity > 0) out[0] = '\0';
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (!out) return XIAOTAI_OK;
    const size_t length = strlen(normalized);
    if (length >= capacity) {
        if (capacity > 0) out[0] = '\0';
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    memcpy(out, normalized, length + 1U);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_discovery_url(const char *override_base, const char *builtin_url, char *out, size_t capacity,
                                    bool *overridden)
{
    if (overridden) *overridden = false;
    if (!out || capacity == 0) return XIAOTAI_ERR_INVALID_ARG;
    out[0] = '\0';
    if (override_base && override_base[0]) {
        char base[XIAOTAI_ENDPOINT_BASE_MAX + 1U];
        const xiaotai_err_t err = xiaotai_endpoint_base(override_base, base, sizeof base);
        if (err != XIAOTAI_OK) return XIAOTAI_ERR_INVALID_ARG;
        if (overridden) *overridden = true;
        return xiaotai_endpoint_join(base, XIAOTAI_DISCOVERY_SUFFIX, out, capacity);
    }
    if (!builtin_url) return XIAOTAI_ERR_NOT_FOUND;
    char check[XIAOTAI_ENDPOINT_URL_MAX];
    /* A built-in URL that is not admissible counts as none. */
    if (xiaotai_endpoint_http(builtin_url, false, check, sizeof check) != XIAOTAI_OK) return XIAOTAI_ERR_NOT_FOUND;
    const size_t length = strlen(check);
    if (length >= capacity) return XIAOTAI_ERR_INVALID_SIZE;
    memcpy(out, check, length + 1U);
    return XIAOTAI_OK;
}

/* ------------------------------------------------------------ JSON walking */

typedef struct {
    const char *text;
    size_t length;
} object_t;

/* The validated top-level object of json[0, size), or false. */
static bool object_text(const char *json, size_t size, object_t *out)
{
    if (!json || size == 0 || memchr(json, '\0', size) != NULL) return false;
    size_t start = 0, end = size;
    if (size >= 4 && memcmp(json, "\xEF\xBB\xBF", 3) == 0) start = 3;
    while (start < end && (unsigned char)json[start] <= 0x20U) ++start;
    while (end > start && (unsigned char)json[end - 1] <= 0x20U) --end;
    if (start == end || json[start] != '{') return false;
    size_t count = 0;
    if (xiaotai_json_parse(json + start, end - start, NULL, 0, &count, NULL) != XIAOTAI_OK) return false;
    out->text = json + start;
    out->length = end - start;
    return true;
}

/* The walkers below run on validated JSON only. */
static size_t skip_blank(const char *t, size_t n, size_t i)
{
    while (i < n && (t[i] == ' ' || t[i] == '\t' || t[i] == '\n' || t[i] == '\r')) ++i;
    return i;
}

/* i at an opening quote; the index after the closing quote. */
static size_t skip_string(const char *t, size_t n, size_t i)
{
    ++i;
    while (i < n && t[i] != '"') i += t[i] == '\\' ? 2U : 1U;
    return i < n ? i + 1 : n;
}

static size_t skip_value(const char *t, size_t n, size_t i)
{
    if (i >= n) return n;
    if (t[i] == '"') return skip_string(t, n, i);
    if (t[i] == '{' || t[i] == '[') {
        size_t depth = 0;
        while (i < n) {
            const char c = t[i];
            if (c == '"') {
                i = skip_string(t, n, i);
                continue;
            }
            if (c == '{' || c == '[') ++depth;
            else if ((c == '}' || c == ']') && --depth == 0) return i + 1;
            ++i;
        }
        return n;
    }
    while (i < n && t[i] != ',' && t[i] != '}' && t[i] != ']' && t[i] != ' ' && t[i] != '\t' && t[i] != '\n' &&
           t[i] != '\r')
        ++i;
    return i;
}

typedef struct {
    size_t key, key_end, value, value_end;
} member_t;

/* Next top-level member at *cursor (initially 0, the object's '{'). */
static bool next_member(const object_t *object, size_t *cursor, member_t *member)
{
    const char *t = object->text;
    const size_t n = object->length;
    size_t i = *cursor;
    if (i == 0) {
        i = skip_blank(t, n, 1);
    } else {
        i = skip_blank(t, n, i);
        if (i >= n || t[i] != ',') return false;
        i = skip_blank(t, n, i + 1);
    }
    if (i >= n || t[i] != '"') return false;
    member->key = i;
    member->key_end = skip_string(t, n, i);
    i = skip_blank(t, n, member->key_end);
    i = skip_blank(t, n, i + 1); /* past ':' */
    member->value = i;
    member->value_end = skip_value(t, n, i);
    *cursor = member->value_end;
    return true;
}

/* A string value (with its quotes) decoded into out. */
static xiaotai_err_t text_read(const char *json, size_t size, char *out, size_t capacity)
{
    xiaotai_json_token_t token;
    xiaotai_json_doc_t doc;
    size_t count = 0;
    if (size < 2 || json[0] != '"' || xiaotai_json_parse(json, size, &token, 1, &count, &doc) != XIAOTAI_OK ||
        count != 1)
        return XIAOTAI_ERR_INVALID_ARG;
    return xiaotai_json_string(&doc, 0, out, capacity, NULL);
}

/* ---------------------------------------------------------------- documents */

static bool name_valid(const char *name)
{
    if (!name[0]) return false;
    for (size_t i = 0; name[i]; ++i) {
        const char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    }
    return true;
}

static const xiaotai_service_t *find(const xiaotai_discovery_t *d, const char *name)
{
    for (size_t i = 0; i < d->count; ++i)
        if (!strcmp(d->services[i].name, name)) return &d->services[i];
    return NULL;
}

static bool listed(const char *name, const char *const *required, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        if (required[i] && !strcmp(name, required[i])) return true;
    return false;
}

static const char *keep(xiaotai_discovery_t *d, const char *value)
{
    const size_t size = strlen(value) + 1U;
    if (size > sizeof d->text - d->used) return NULL;
    char *at = d->text + d->used;
    memcpy(at, value, size);
    d->used += size;
    return at;
}

xiaotai_err_t xiaotai_discovery_parse(const char *json, size_t size, const char *const *required, size_t required_count,
                                      xiaotai_discovery_t *out)
{
    if (!out || (required_count && !required)) return XIAOTAI_ERR_INVALID_ARG;
    out->count = 0;
    out->rejected = 0;
    out->used = 0;
    object_t object;
    if (!object_text(json, size, &object)) return XIAOTAI_ERR_INVALID_ARG;
    size_t cursor = 0;
    member_t m;
    while (next_member(&object, &cursor, &m)) {
        /* "<name>-srv": anything else (or a key that does not fit) is not a service. */
        char name[XIAOTAI_DISCOVERY_NAME_MAX + 4U];
        if (text_read(object.text + m.key, m.key_end - m.key, name, sizeof name) != XIAOTAI_OK) continue;
        const size_t n = strlen(name);
        if (n <= 4U || strcmp(name + n - 4U, "-srv")) continue;
        name[n - 4U] = '\0';
        if (!name_valid(name) || find(out, name)) continue; /* the first of two equal names counts */
        if (out->count == XIAOTAI_DISCOVERY_SERVICES_MAX) return XIAOTAI_ERR_INVALID_SIZE;
        char url[XIAOTAI_ENDPOINT_URL_MAX];
        const char *value = object.text + m.value;
        const size_t value_size = m.value_end - m.value;
        xiaotai_err_t err = text_read(value, value_size, url, sizeof url);
        if (err == XIAOTAI_OK) {
            err = !strcmp(name, "mqtt") ? xiaotai_endpoint_mqtt(url, false, url, sizeof url)
                                        : xiaotai_endpoint_http(url, true, url, sizeof url);
        }
        if (err != XIAOTAI_OK) {
            if (listed(name, required, required_count)) return XIAOTAI_FAIL;
            ++out->rejected;
        }
        const char *stored_name = keep(out, name);
        const char *stored_url = err == XIAOTAI_OK ? keep(out, url) : NULL;
        if (!stored_name || (err == XIAOTAI_OK && !stored_url)) return XIAOTAI_ERR_INVALID_SIZE;
        out->services[out->count++] = (xiaotai_service_t){.name = stored_name, .url = stored_url};
    }
    for (size_t i = 0; i < required_count; ++i) {
        const xiaotai_service_t *service = required[i] ? find(out, required[i]) : NULL;
        if (!service || !service->url) return XIAOTAI_ERR_NOT_FOUND;
    }
    return XIAOTAI_OK;
}

const char *xiaotai_discovery_find(const xiaotai_discovery_t *discovery, const char *name)
{
    if (!discovery || !name) return NULL;
    const xiaotai_service_t *service = find(discovery, name);
    return service ? service->url : NULL;
}

/* ------------------------------------------------------------------ fetching */

xiaotai_err_t xiaotai_discovery_fetch(const char *url, uint32_t timeout_ms, const char *const *required,
                                      size_t required_count, char *body, size_t capacity, xiaotai_discovery_t *out,
                                      xiaotai_discovery_result_t *result)
{
    xiaotai_discovery_result_t local;
    if (!result) result = &local;
    memset(result, 0, sizeof *result);
    char address[XIAOTAI_ENDPOINT_URL_MAX];
    if (!body || !capacity || !out || xiaotai_endpoint_http(url, false, address, sizeof address) != XIAOTAI_OK) {
        result->transport = XIAOTAI_ERR_INVALID_ARG;
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (capacity > XIAOTAI_DISCOVERY_DOCUMENT_MAX) capacity = XIAOTAI_DISCOVERY_DOCUMENT_MAX;
    xiaotai_http_t *client = NULL;
    xiaotai_err_t err = xiaotai_http_create(NULL, &client);
    if (err != XIAOTAI_OK) {
        result->transport = err;
        return err;
    }
    const xiaotai_http_request_t request = {.method = XIAOTAI_HTTP_GET, .url = address, .timeout_ms = timeout_ms};
    xiaotai_http_response_t response = {.body = (uint8_t *)body, .capacity = capacity};
    err = xiaotai_http_perform(client, &request, &response);
    xiaotai_http_destroy(client);
    result->transport = err;
    result->status = response.status;
    result->body_bytes = response.size;
    result->elapsed_ms = response.timing.total_ms;
    result->reused = response.reused;
    if (err == XIAOTAI_ERR_TIMEOUT || err == XIAOTAI_ERR_INVALID_SIZE || err == XIAOTAI_ERR_NO_MEM ||
        err == XIAOTAI_ERR_INVALID_ARG || err == XIAOTAI_ERR_NOT_SUPPORTED)
        return err;
    if (err != XIAOTAI_OK || response.status != 200 || response.redirect) return XIAOTAI_FAIL;
    return xiaotai_discovery_parse(body, response.size, required, required_count, out);
}
