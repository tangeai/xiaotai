// SPDX-License-Identifier: MIT
#include "cloud_ota_offer.h"
#include "xiaotai/json.h"
#include <string.h>

static bool digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool alnum_ascii(char c)
{
    return digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool decimal(const char **cursor, uint32_t limit, uint32_t *value)
{
    const char *p = *cursor;
    uint32_t n = 0;
    if (!digit(*p) || (*p == '0' && digit(p[1]))) return false;
    do {
        unsigned d = (unsigned)(*p++ - '0');
        if (n > (limit - d) / 10) return false;
        n = n * 10 + d;
    } while (digit(*p));
    *cursor = p;
    *value = n;
    return true;
}

static bool patch_number(const char *version, uint32_t *patch)
{
    if (strncmp(version, "3.0.", 4)) return false;
    version += 4;
    return decimal(&version, UINT32_MAX, patch) && !*version;
}

static bool identifier(const char *s, size_t capacity)
{
    if (!*s) return false;
    for (size_t i = 0; i < capacity; ++i) {
        if (!s[i]) return true;
        if (!alnum_ascii(s[i]) && !strchr("-_.", s[i])) return false;
    }
    return false;
}

xiaotai_cloud_ota_result cloud_ota_validate(const xiaotai_cloud_ota_query_fields *in)
{
    uint32_t patch;
    if (!in || !in->build_number || !in->max_image_bytes ||
        !identifier(in->board_model, sizeof(in->board_model)) ||
        !identifier(in->chip_model, sizeof(in->chip_model)) ||
        !identifier(in->firmware_family, sizeof(in->firmware_family)) ||
        !memchr(in->firmware_version, 0, sizeof(in->firmware_version)) ||
        !patch_number(in->firmware_version, &patch))
        return XIAOTAI_CLOUD_OTA_INVALID_ARG;
    return XIAOTAI_CLOUD_OTA_OK;
}

static int hex_digit(char c)
{
    if (digit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool digest_bytes(const char *s, uint8_t bytes[32])
{
    if (strlen(s) != 64) return false;
    unsigned any = 0;
    for (size_t i = 0; i < 32; ++i) {
        int hi = hex_digit(s[2*i]), lo = hex_digit(s[2*i+1]);
        if (hi < 0 || lo < 0) return false;
        bytes[i] = (uint8_t)(hi * 16 + lo);
        any |= bytes[i];
    }
    return any != 0;
}

/* DNS authority only. Keep the signed path and query byte-for-byte intact. */
bool cloud_ota_https_url(const char *url)
{
    if (strncmp(url, "https://", 8)) return false;
    const char *host = url + 8, *p = host;
    for (;;) {
        const char *label = p;
        if (!alnum_ascii(*p)) return false;
        while (alnum_ascii(*p) || *p == '-') ++p;
        if (p - label > 63 || p[-1] == '-') return false;
        if (*p != '.') break;
        ++p;
    }
    if (p - host > 253) return false;
    if (*p == ':') {
        uint32_t port;
        ++p;
        if (!decimal(&p, 65535, &port) || !port) return false;
    }
    if (*p && *p != '/' && *p != '?') return false;
    for (; *p; ++p) {
        if (alnum_ascii(*p) || strchr("-._~!$&'()*+,;=:@/?", *p)) continue;
        if (*p != '%' || !p[1] || !p[2]) return false;
        int hi = hex_digit(p[1]), lo = hex_digit(p[2]);
        if (hi < 0 || lo < 0) return false;
        int byte = hi * 16 + lo;
        if (byte < 32 || byte == 127 || byte == '\\') return false;
        p += 2;
    }
    return true;
}

/* Public lookup returns the first matching decoded key. Each key must
 * therefore resolve to its own immediately following value, even for escapes. */
static bool unambiguous(const xiaotai_json_doc_t *doc)
{
    for (int i = 1; i < (int)doc->count; ++i) {
        const xiaotai_json_token_t *t = &doc->tokens[i];
        if (t->type != XIAOTAI_JSON_STRING) continue;
        char key[64];
        xiaotai_err_t err = xiaotai_json_string(doc, i, key, sizeof(key), NULL);
        if (doc->tokens[t->parent].type == XIAOTAI_JSON_OBJECT) {
            if (err != XIAOTAI_OK || xiaotai_json_get(doc, t->parent, key) != i + 1)
                return false;
        } else if (err != XIAOTAI_OK && err != XIAOTAI_ERR_INVALID_SIZE) {
            return false;
        }
    }
    return true;
}

static bool identity_matches(const xiaotai_json_doc_t *doc, int data, const char *key,
                             const char *expected, bool required)
{
    const int field = xiaotai_json_get(doc, data, key);
    return field < 0 ? !required : xiaotai_json_equals(doc, field, expected);
}

/* A uniform response may include status text and empty candidate defaults,
 * but must not describe a download while declaring there is no update. */
static bool no_candidate(const xiaotai_json_doc_t *doc, int data)
{
    static const char *const strings[] = {"url", "sha256", "firmware_version", "release_id", "signature"};
    static const char *const numbers[] = {"size", "build_number", "expires_in", "expires_at"};
    for (size_t i = 0; i < sizeof(strings)/sizeof(*strings); ++i) {
        const int field = xiaotai_json_get(doc, data, strings[i]);
        if (field >= 0 && doc->tokens[field].type != XIAOTAI_JSON_NULL &&
            !xiaotai_json_equals(doc, field, "")) return false;
    }
    for (size_t i = 0; i < sizeof(numbers)/sizeof(*numbers); ++i) {
        const int field = xiaotai_json_get(doc, data, numbers[i]);
        int64_t n;
        if (field >= 0 && doc->tokens[field].type != XIAOTAI_JSON_NULL &&
            (xiaotai_json_int(doc, field, &n) != XIAOTAI_OK || n != 0)) return false;
    }
    const int force = xiaotai_json_get(doc, data, "force");
    bool forced;
    return force < 0 || doc->tokens[force].type == XIAOTAI_JSON_NULL ||
           (xiaotai_json_bool(doc, force, &forced) == XIAOTAI_OK && !forced);
}

static bool positive(const xiaotai_json_doc_t *doc, int data, const char *key, uint32_t *out)
{
    int64_t n;
    if (xiaotai_json_int(doc, xiaotai_json_get(doc, data, key), &n) != XIAOTAI_OK ||
        n < 1 || n > UINT32_MAX) return false;
    *out = (uint32_t)n;
    return true;
}

xiaotai_cloud_ota_result cloud_ota_parse(const xiaotai_cloud_ota_query_fields *in,
                                        const char *json, size_t size,
                                        xiaotai_cloud_ota_candidate *out,
                                        char *url, size_t capacity, OtaExpiry *expiry)
{
    if (out) memset(out, 0, sizeof(*out));
    if (url && capacity) url[0] = 0;
    if (!out || !url || !capacity || !json || !expiry || cloud_ota_validate(in) != XIAOTAI_CLOUD_OTA_OK)
        return XIAOTAI_CLOUD_OTA_INVALID_ARG;

    xiaotai_json_doc_t doc;
    xiaotai_json_token_t tokens[64];
    size_t count;
    int64_t code;
    if (xiaotai_json_parse(json, size, tokens, sizeof(tokens)/sizeof(*tokens), &count, &doc) != XIAOTAI_OK ||
        !unambiguous(&doc) ||
        xiaotai_json_int(&doc, xiaotai_json_get(&doc, 0, "code"), &code) != XIAOTAI_OK)
        return XIAOTAI_CLOUD_OTA_MISMATCH;
    if (code != 0 && code != 200) return XIAOTAI_CLOUD_OTA_TRANSFER_FAILED;

    int data = xiaotai_json_get(&doc, 0, "data");
    bool update;
    if (xiaotai_json_bool(&doc, xiaotai_json_get(&doc, data, "has_update"), &update) != XIAOTAI_OK ||
        !identity_matches(&doc, data, "board_model", in->board_model, update) ||
        !identity_matches(&doc, data, "chip_model", in->chip_model, update) ||
        !identity_matches(&doc, data, "firmware_family", in->firmware_family, update))
        return XIAOTAI_CLOUD_OTA_MISMATCH;
    if (!update)
        return no_candidate(&doc, data) ? XIAOTAI_CLOUD_OTA_NO_UPDATE : XIAOTAI_CLOUD_OTA_MISMATCH;

    xiaotai_cloud_ota_candidate candidate = {0};
    OtaExpiry validity = {0};
    const int absolute = xiaotai_json_get(&doc, data, "expires_at");
    const int relative = xiaotai_json_get(&doc, data, "expires_in");
    if (absolute >= 0 && (relative >= 0 || xiaotai_json_int(&doc, absolute, &validity.unix_s) ||
                          validity.unix_s <= 0))
        return XIAOTAI_CLOUD_OTA_MISMATCH;
    if (relative >= 0 && !positive(&doc, data, "expires_in", &validity.ttl_s))
        return XIAOTAI_CLOUD_OTA_MISMATCH;
    uint32_t current, target;
    char digest[65];
    if (!positive(&doc, data, "build_number", &candidate.build_number) ||
        !positive(&doc, data, "size", &candidate.image_bytes) ||
        candidate.image_bytes > in->max_image_bytes)
        return XIAOTAI_CLOUD_OTA_MISMATCH;

    if (xiaotai_json_string(&doc, xiaotai_json_get(&doc, data, "firmware_version"),
                            candidate.firmware_version, sizeof(candidate.firmware_version), NULL) != XIAOTAI_OK ||
        !patch_number(in->firmware_version, &current) ||
        !patch_number(candidate.firmware_version, &target) ||
        target < current || (target == current && candidate.build_number <= in->build_number))
        return XIAOTAI_CLOUD_OTA_MISMATCH;

    if (xiaotai_json_string(&doc, xiaotai_json_get(&doc, data, "sha256"),
                            digest, sizeof(digest), NULL) != XIAOTAI_OK ||
        !digest_bytes(digest, candidate.sha256) ||
        xiaotai_json_string(&doc, xiaotai_json_get(&doc, data, "url"), url, capacity, NULL) != XIAOTAI_OK ||
        !*url)
        return XIAOTAI_CLOUD_OTA_MISMATCH;

    if (!cloud_ota_https_url(url)) {
        memset(url, 0, strlen(url));
        return XIAOTAI_CLOUD_OTA_NOT_ALLOWED;
    }
    *out = candidate;
    *expiry = validity;
    return XIAOTAI_CLOUD_OTA_AVAILABLE;
}
