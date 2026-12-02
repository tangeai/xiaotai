#include "xiaotai_ota_offer.h"
#include "cJSON.h"
#include <ctype.h>
#include <stdbool.h>
#include <string.h>

static bool version_parts(const char *p, uint32_t parts[3])
{
    if (!p) return false;
    for (int i = 0; i < 3; i++) {
        uint32_t value = 0;
        if (*p < '0' || *p > '9') return false;
        do {
            unsigned digit = (unsigned)(*p++ - '0');
            if (value > (UINT32_MAX - digit) / 10) return false;
            value = value * 10 + digit;
        } while (*p >= '0' && *p <= '9');
        parts[i] = value;
        if (i < 2 && *p++ != '.') return false;
    }
    return *p == 0;
}

static bool newer(const char *target, uint32_t build, const char *running, uint32_t current)
{
    uint32_t a[3], b[3];
    if (!version_parts(target, a) || !version_parts(running, b)) return false;
    for (int i = 0; i < 3; i++) {
        if (a[i] != b[i]) return a[i] > b[i];
    }
    return build > current;
}

static uint32_t positive_integer(const cJSON *item)
{
    if (!cJSON_IsNumber(item)) return 0;
    double n = item->valuedouble;
    if (!(n >= 1 && n <= UINT32_MAX)) return 0;
    uint32_t integer = (uint32_t)n;
    return integer == n ? integer : 0;
}

static bool valid_url(const char *url)
{
    if (!url) return false;
    const char *host;
    if (strncmp(url, "https://", 8) == 0) host = url + 8;
    else if (strncmp(url, "http://", 7) == 0) host = url + 7;
    else return false;
    if (!*host || strchr("/?#:", *host)) return false;
    for (const char *p = host; *p; p++) {
        if ((unsigned char)*p <= 32 || *p == '\\' || *p == 127) return false;
    }
    return true;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = (char)tolower((unsigned char)c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

int xiaotai_ota_parse_offer(const char *json, const char *running_version,
                           uint32_t running_build, size_t capacity,
                           xiaotai_ota_offer_t *out)
{
    if (!json || !out) return -1;
    cJSON *root = cJSON_ParseWithOpts(json, NULL, true);
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    const cJSON *update = cJSON_GetObjectItemCaseSensitive(data, "has_update");
    int result = -1;
    if (!cJSON_IsNumber(code) || (code->valuedouble != 0 && code->valuedouble != 200) ||
        !cJSON_IsObject(data) || !cJSON_IsBool(update)) goto done;
    if (cJSON_IsFalse(update)) {
        result = 0;
        goto done;
    }
    const char *version = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, "firmware_version"));
    const char *url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, "url"));
    const char *digest = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(data, "sha256"));
    uint32_t size = positive_integer(cJSON_GetObjectItemCaseSensitive(data, "size"));
    uint32_t build = positive_integer(cJSON_GetObjectItemCaseSensitive(data, "build_number"));
    if (!version || strlen(version) >= sizeof(out->version) || !build ||
        !newer(version, build, running_version, running_build) || !size || size > capacity ||
        !valid_url(url) || strlen(url) >= sizeof(out->url) || !digest || strlen(digest) != 64)
        goto done;
    uint8_t bytes[32];
    for (size_t i = 0; i < sizeof(bytes); i++) {
        int a = hex_digit(digest[2*i]), b = hex_digit(digest[2*i+1]);
        if (a < 0 || b < 0) goto done;
        bytes[i] = (uint8_t)(16*a + b);
    }
    strcpy(out->url, url);
    strcpy(out->version, version);
    memcpy(out->digest, bytes, sizeof(bytes));
    out->size = size;
    out->build = build;
    result = 1;
done:
    cJSON_Delete(root);
    return result;
}
