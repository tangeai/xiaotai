// SPDX-License-Identifier: MIT
/* Host read-only named partition KV store (xiaotai/port/kv_ro.h).
 * Completely isolated from default KV (port/host/kv_memory.c): never falls back
 * to default KV, never modifies caller output buffer on failure, and never logs
 * stored values. */
#include "bus_internal.h"
#include "xiaotai_kv_host.h"

#include <pthread.h>
#include <string.h>

#define KV_RO_HOST_ENTRIES 16U
#define KV_RO_HOST_PART_MAX 16U
#define KV_RO_HOST_VALUE_STORAGE (BUS_KV_RO_LIMIT + 16U)

typedef struct {
    bool used;
    char partition[KV_RO_HOST_PART_MAX + 1U];
    char space[XIAOTAI_KV_NAME_MAX + 1U];
    char key[XIAOTAI_KV_NAME_MAX + 1U];
    size_t size; /* includes NUL */
    char value[KV_RO_HOST_VALUE_STORAGE];
} kv_ro_entry_t;

static pthread_mutex_t s_ro_lock = PTHREAD_MUTEX_INITIALIZER;
static kv_ro_entry_t s_ro_entries[KV_RO_HOST_ENTRIES];
static xiaotai_err_t s_ro_fail = XIAOTAI_OK;

static void wipe_bytes(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0U;
    }
}

static bool valid_names(const char *partition, const char *space, const char *key)
{
    if (!partition || !space || !key || !partition[0] || !space[0] || !key[0]) return false;
    if (strlen(partition) > KV_RO_HOST_PART_MAX) return false;
    if (strlen(space) > XIAOTAI_KV_NAME_MAX) return false;
    if (strlen(key) > XIAOTAI_KV_NAME_MAX) return false;
    return true;
}

xiaotai_err_t xiaotai_kv_ro_host_set_str(const char *partition, const char *space,
                                         const char *key, const char *value)
{
    if (!valid_names(partition, space, key) || !value) return XIAOTAI_ERR_INVALID_ARG;
    const size_t len = strlen(value) + 1U;
    if (len > KV_RO_HOST_VALUE_STORAGE) return XIAOTAI_ERR_INVALID_SIZE;

    pthread_mutex_lock(&s_ro_lock);
    kv_ro_entry_t *slot = NULL;
    for (unsigned i = 0U; i < KV_RO_HOST_ENTRIES; ++i) {
        if (s_ro_entries[i].used &&
            strcmp(s_ro_entries[i].partition, partition) == 0 &&
            strcmp(s_ro_entries[i].space, space) == 0 &&
            strcmp(s_ro_entries[i].key, key) == 0) {
            slot = &s_ro_entries[i];
            break;
        }
        if (!s_ro_entries[i].used && !slot) {
            slot = &s_ro_entries[i];
        }
    }
    if (!slot) {
        pthread_mutex_unlock(&s_ro_lock);
        return XIAOTAI_ERR_NO_MEM;
    }
    wipe_bytes(slot, sizeof(*slot));
    slot->used = true;
    strcpy(slot->partition, partition);
    strcpy(slot->space, space);
    strcpy(slot->key, key);
    memcpy(slot->value, value, len);
    slot->size = len;
    pthread_mutex_unlock(&s_ro_lock);
    return XIAOTAI_OK;
}

void xiaotai_kv_ro_host_fail(xiaotai_err_t error)
{
    pthread_mutex_lock(&s_ro_lock);
    s_ro_fail = error;
    pthread_mutex_unlock(&s_ro_lock);
}

void xiaotai_kv_ro_host_clear(void)
{
    pthread_mutex_lock(&s_ro_lock);
    wipe_bytes(s_ro_entries, sizeof(s_ro_entries));
    s_ro_fail = XIAOTAI_OK;
    pthread_mutex_unlock(&s_ro_lock);
}

static xiaotai_err_t host_kv_ro_get_str(const char *partition, const char *space, const char *key,
                                        char *out, size_t capacity, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (!out || capacity == 0U || !valid_names(partition, space, key)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (xiaotai_in_isr()) {
        return XIAOTAI_ERR_INVALID_STATE;
    }

    pthread_mutex_lock(&s_ro_lock);
    xiaotai_err_t rc = s_ro_fail;
    if (rc == XIAOTAI_OK) {
        rc = XIAOTAI_ERR_NOT_FOUND;
        for (unsigned i = 0U; i < KV_RO_HOST_ENTRIES; ++i) {
            if (!s_ro_entries[i].used) continue;
            if (strcmp(s_ro_entries[i].partition, partition) != 0 ||
                strcmp(s_ro_entries[i].space, space) != 0 ||
                strcmp(s_ro_entries[i].key, key) != 0) {
                continue;
            }
            if (s_ro_entries[i].size > BUS_KV_RO_LIMIT || s_ro_entries[i].size > capacity) {
                rc = XIAOTAI_ERR_INVALID_SIZE;
            } else {
                memcpy(out, s_ro_entries[i].value, s_ro_entries[i].size);
                rc = XIAOTAI_OK;
            }
            break;
        }
    }
    pthread_mutex_unlock(&s_ro_lock);
    return rc;
}

const xiaotai_kv_ro_ops_t bus_kv_ro = {
    .get_str = host_kv_ro_get_str,
};
