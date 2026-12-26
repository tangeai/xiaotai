// SPDX-License-Identifier: MIT
/* Preserve the two-field on-disk layout used by existing installations. */
#include "../kv_file.h"
#include "legacy_store.h"
#include <cjson/cJSON.h>
#include <string.h>

enum { ID_BYTES = 65, RECORD = ID_BYTES + 257 };

static void wipe(void *p, size_t n)
{
    volatile unsigned char *b = p;
    while (n--) *b++ = 0;
}

static bool valid_field(const char *p, size_t capacity)
{
    if (!p || !*p || strnlen(p,capacity) >= capacity) return false;
    for (; *p; p++) if ((unsigned char)*p <= 32 || *p == 127) return false;
    return true;
}

static bool decode(const char *text, size_t length, unsigned char *record)
{
    if (length < 2 || strstr(text, "\\u0000")) return false;
    cJSON *doc = cJSON_ParseWithOpts(text, NULL, 1);
    bool ok = false;
    if (cJSON_IsObject(doc) && cJSON_GetArraySize(doc) == 2) {
        cJSON *id = cJSON_GetObjectItemCaseSensitive(doc, "device_id");
        cJSON *key = cJSON_GetObjectItemCaseSensitive(doc, "device_key");
        if (cJSON_IsString(id) && cJSON_IsString(key) &&
            valid_field(id->valuestring, ID_BYTES) &&
            valid_field(key->valuestring, RECORD - ID_BYTES)) {
            memset(record, 0, RECORD);
            strcpy((char *)record, id->valuestring);
            strcpy((char *)record + ID_BYTES, key->valuestring);
            ok = true;
        }
    }
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, doc) {
        if (cJSON_IsString(item)) wipe(item->valuestring, strlen(item->valuestring));
    }
    cJSON_Delete(doc);
    return ok;
}

static size_t encode(const unsigned char *record, char *text, size_t capacity)
{
    const char *id = (const char *)record;
    const char *key = id + ID_BYTES;
    if (!valid_field(id, ID_BYTES) || !valid_field(key, RECORD - ID_BYTES)) return 0;
    cJSON *doc = cJSON_CreateObject();
    if (!doc) return 0;
    cJSON *secret = cJSON_AddStringToObject(doc, "device_key", key);
    cJSON *name = secret ? cJSON_AddStringToObject(doc, "device_id", id) : NULL;
    bool ok = name && cJSON_PrintPreallocated(doc, text, (int)capacity, 0);
    if (secret) wipe(secret->valuestring, strlen(secret->valuestring));
    if (name) wipe(name->valuestring, strlen(name->valuestring));
    cJSON_Delete(doc);
    return ok ? strlen(text) : 0;
}

bool xt_linux_map_legacy_storage(void)
{
    static const xt_linux_record_t record = {
        .space = "identity", .key = "identity", .file = "identity.json",
        .bytes = RECORD, .decode = decode, .encode = encode,
    };
    return xt_linux_kv_map(&record);
}
