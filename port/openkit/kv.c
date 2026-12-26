// SPDX-License-Identifier: MIT
/* Private files for the framework's settings. Identity, audio preferences,
 * UI assets and recordings continue to use their original storage owners.
 * The common KV worker serializes transactions, including multi-key commits. */
#include "kv_backend.h"
#include "liot_fs_api.h"
#include <string.h>

enum { CAPACITY = 4096, PREFIX = 4, HEADER = 4, BLOB = 1, TEXT, INTEGER };
static const uint8_t signature[PREFIX] = {'X', 'K', 'V', 1};
static const char temporary[] = "xt3_kv.tmp";
static struct {
    uint8_t bytes[CAPACITY];
    size_t used;
    char file[5 + 2 * XIAOTAI_KV_NAME_MAX];
    bool writable;
    uint32_t handle;
} tx;
static uint32_t serial;

static size_t length(const uint8_t *entry)
{
    return (size_t)entry[2] | (size_t)entry[3] << 8;
}

static size_t span(const uint8_t *entry)
{
    return HEADER + entry[0] + length(entry);
}

static bool validate(void)
{
    if (tx.used < PREFIX || memcmp(tx.bytes, signature, PREFIX)) return false;
    for (size_t pos = PREFIX; pos < tx.used;) {
        const uint8_t *e = tx.bytes + pos;
        if (tx.used - pos < HEADER || !e[0] || e[0] > XIAOTAI_KV_NAME_MAX ||
            !e[1] || e[1] > INTEGER + XIAOTAI_KV_I64 || length(e) > XIAOTAI_KV_VALUE_MAX ||
            span(e) > tx.used - pos || memchr(e + HEADER, 0, e[0])) return false;
        if (e[1] >= INTEGER && length(e) != sizeof(int64_t)) return false;
        if (e[1] == TEXT) {
            const uint8_t *p = e + HEADER + e[0];
            if (!length(e) || memchr(p, 0, length(e)) != p + length(e) - 1) return false;
        }
        pos += span(e);
    }
    return true;
}

xiaotai_err_t xiaotai_kv_backend_init(void)
{
    return liot_internal_fs_free_size_get() < 0 ? XIAOTAI_FAIL : XIAOTAI_OK;
}

bool xiaotai_kv_backend_recovery_error(xiaotai_err_t err)
{
    return err == XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_kv_backend_open(const char *space, bool write, xiaotai_kv_handle_t *handle)
{
    static const char hex[] = "0123456789abcdef";
    if (tx.handle) return XIAOTAI_ERR_BUSY;
    if (!space || !space[0] || strlen(space) > XIAOTAI_KV_NAME_MAX || !handle) return XIAOTAI_ERR_INVALID_ARG;
    memcpy(tx.file, "xt3_", 4);
    char *p = tx.file + 4;
    while (*space) {
        uint8_t c = (uint8_t)*space++;
        *p++ = hex[c >> 4];
        *p++ = hex[c & 15];
    }
    *p = 0;
    int exists = liot_file_exist(tx.file);
    if (exists < 0) return XIAOTAI_FAIL;
    if (!exists) {
        if (!write) return XIAOTAI_ERR_NOT_FOUND;
        memcpy(tx.bytes, signature, PREFIX);
        tx.used = PREFIX;
    } else {
        LFILE fd = liot_fopen(tx.file, "rb");
        if (fd < 0) return XIAOTAI_FAIL;
        int size = liot_fsize(fd);
        bool ok = size >= PREFIX && size <= CAPACITY && liot_fread(tx.bytes, (size_t)size, 1, fd) == size;
        if (liot_fclose(fd) || !ok) return XIAOTAI_FAIL;
        tx.used = (size_t)size;
        if (!validate()) return XIAOTAI_FAIL;
    }
    tx.writable = write;
    if (!++serial) ++serial;
    *handle = tx.handle = serial;
    return XIAOTAI_OK;
}

void xiaotai_kv_backend_close(xiaotai_kv_handle_t handle)
{
    if (tx.handle == handle) memset(&tx, 0, sizeof(tx));
}

static uint8_t *find(const char *key)
{
    size_t n = strlen(key);
    for (size_t pos = PREFIX; pos < tx.used; pos += span(tx.bytes + pos)) {
        uint8_t *e = tx.bytes + pos;
        if (e[0] == n && !memcmp(e + HEADER, key, n)) return e;
    }
    return NULL;
}

static xiaotai_err_t read_key(uint32_t h, const char *key, unsigned kind, bool strict, void *data, size_t *size)
{
    if (!h || h != tx.handle) return XIAOTAI_ERR_INVALID_STATE;
    const uint8_t *e = find(key);
    if (!e) return XIAOTAI_ERR_NOT_FOUND;
    if (e[1] != kind) return strict ? XIAOTAI_ERR_INVALID_ARG : XIAOTAI_ERR_NOT_FOUND;
    size_t capacity = *size;
    *size = length(e);
    if (*size > capacity) return XIAOTAI_ERR_INVALID_SIZE;
    if (*size) memcpy(data, e + HEADER + e[0], *size);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_get(uint32_t h, const char *key, bool text, void *data, size_t *size)
{
    return read_key(h, key, text ? TEXT : BLOB, false, data, size);
}

xiaotai_err_t xiaotai_kv_backend_get_blob_strict(uint32_t h, const char *key, void *data, size_t *size)
{
    return read_key(h, key, BLOB, true, data, size);
}

xiaotai_err_t xiaotai_kv_backend_get_str_strict(uint32_t h, const char *key, void *data, size_t *size)
{
    return read_key(h, key, TEXT, true, data, size);
}

xiaotai_err_t xiaotai_kv_backend_get_int(uint32_t h, const char *key, xiaotai_kv_int_t type, int64_t *value)
{
    size_t n = sizeof(*value);
    return read_key(h, key, INTEGER + type, false, value, &n);
}

xiaotai_err_t xiaotai_kv_backend_erase(uint32_t h, const char *key)
{
    if (!h || h != tx.handle || !tx.writable) return XIAOTAI_ERR_INVALID_STATE;
    uint8_t *e = find(key);
    if (e) {
        size_t size = span(e);
        tx.used -= size;
        memmove(e, e + size, tx.used - (size_t)(e - tx.bytes));
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_erase_all(uint32_t h)
{
    if (!h || h != tx.handle || !tx.writable) return XIAOTAI_ERR_INVALID_STATE;
    tx.used = PREFIX;
    return XIAOTAI_OK;
}

static xiaotai_err_t put(uint32_t h, const char *key, unsigned kind, const void *data, size_t size)
{
    size_t n = strlen(key);
    if (!n || n > XIAOTAI_KV_NAME_MAX || size > XIAOTAI_KV_VALUE_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    if (!h || h != tx.handle || !tx.writable) return XIAOTAI_ERR_INVALID_STATE;
    const uint8_t *previous = find(key);
    size_t reclaimable = previous ? span(previous) : 0;
    if (HEADER + n + size > CAPACITY - tx.used + reclaimable) return XIAOTAI_ERR_NO_MEM;
    (void)xiaotai_kv_backend_erase(h, key);
    uint8_t *e = tx.bytes + tx.used;
    e[0] = (uint8_t)n;
    e[1] = (uint8_t)kind;
    e[2] = (uint8_t)size;
    e[3] = (uint8_t)(size >> 8);
    memcpy(e + HEADER, key, n);
    if (size) memcpy(e + HEADER + n, data, size);
    tx.used += span(e);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_backend_set(uint32_t h, const char *key, bool text, const void *data, size_t size)
{
    return put(h, key, text ? TEXT : BLOB, data, size);
}

xiaotai_err_t xiaotai_kv_backend_set_int(uint32_t h, const char *key, xiaotai_kv_int_t type, int64_t value)
{
    return put(h, key, INTEGER + type, &value, sizeof(value));
}

xiaotai_err_t xiaotai_kv_backend_commit(uint32_t h)
{
    if (!h || h != tx.handle || !tx.writable || !validate()) return XIAOTAI_ERR_INVALID_STATE;
    LFILE fd = liot_fopen(temporary, "wb");
    if (fd < 0) return XIAOTAI_FAIL;
    bool ok = liot_fwrite(tx.bytes, tx.used, 1, fd) == (int)tx.used && !liot_fsync(fd);
    if (liot_fclose(fd) || !ok || liot_rename(temporary, tx.file)) {
        (void)liot_remove(temporary);
        return XIAOTAI_FAIL;
    }
    return XIAOTAI_OK;
}
