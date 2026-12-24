// SPDX-License-Identifier: MIT
/* Host read-only named partition KV store (xiaotai/port/kv_ro.h).
 * Completely isolated from default KV (port/host/kv_memory.c): never falls back
 * to default KV, honors timeout_ms budget (0 polls, UINT32_MAX waits forever),
 * never modifies caller output buffer on failure, and never logs stored values. */
#include "bus_internal.h"
#include "xiaotai_kv_host.h"

#include <pthread.h>
#include <string.h>
#include <time.h>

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

static pthread_once_t s_ro_once = PTHREAD_ONCE_INIT;
static xiaotai_mutex_t s_ro_mutex;
static xiaotai_err_t s_ro_init_err = XIAOTAI_OK;
static kv_ro_entry_t s_ro_entries[KV_RO_HOST_ENTRIES];
static xiaotai_err_t s_ro_fail = XIAOTAI_OK;

/* Test gate controls so concurrent timeout tests can hold s_ro_mutex. */
static pthread_mutex_t s_gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_gate_changed = PTHREAD_COND_INITIALIZER;
static bool s_gate_closed;
static bool s_gate_held;

static void ro_mutex_init_once(void)
{
    s_ro_init_err = xiaotai_mutex_init(&s_ro_mutex);
}

static xiaotai_err_t ro_lock(uint32_t timeout_ms)
{
    pthread_once(&s_ro_once, ro_mutex_init_once);
    if (s_ro_init_err != XIAOTAI_OK) return s_ro_init_err;
    return xiaotai_mutex_lock(&s_ro_mutex, timeout_ms) ? XIAOTAI_OK : XIAOTAI_ERR_TIMEOUT;
}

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

    const xiaotai_err_t lock_err = ro_lock(XIAOTAI_WAIT_FOREVER);
    if (lock_err != XIAOTAI_OK) return lock_err;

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
        xiaotai_mutex_unlock(&s_ro_mutex);
        return XIAOTAI_ERR_NO_MEM;
    }
    wipe_bytes(slot, sizeof(*slot));
    slot->used = true;
    strcpy(slot->partition, partition);
    strcpy(slot->space, space);
    strcpy(slot->key, key);
    memcpy(slot->value, value, len);
    slot->size = len;
    xiaotai_mutex_unlock(&s_ro_mutex);
    return XIAOTAI_OK;
}

void xiaotai_kv_ro_host_fail(xiaotai_err_t error)
{
    if (ro_lock(XIAOTAI_WAIT_FOREVER) != XIAOTAI_OK) return;
    s_ro_fail = error;
    xiaotai_mutex_unlock(&s_ro_mutex);
}

void xiaotai_kv_ro_host_gate(bool open)
{
    pthread_mutex_lock(&s_gate_lock);
    s_gate_closed = !open;
    pthread_cond_broadcast(&s_gate_changed);
    pthread_mutex_unlock(&s_gate_lock);
}

bool xiaotai_kv_ro_host_wait_held(uint32_t timeout_ms)
{
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += timeout_ms / 1000U;
    until.tv_nsec += (long)(timeout_ms % 1000U) * 1000000L;
    if (until.tv_nsec >= 1000000000L) {
        until.tv_sec += 1;
        until.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&s_gate_lock);
    while (!s_gate_held && pthread_cond_timedwait(&s_gate_changed, &s_gate_lock, &until) == 0) {
    }
    const bool held = s_gate_held;
    pthread_mutex_unlock(&s_gate_lock);
    return held;
}

void xiaotai_kv_ro_host_clear(void)
{
    xiaotai_kv_ro_host_gate(true);
    if (ro_lock(XIAOTAI_WAIT_FOREVER) != XIAOTAI_OK) return;
    wipe_bytes(s_ro_entries, sizeof(s_ro_entries));
    s_ro_fail = XIAOTAI_OK;
    xiaotai_mutex_unlock(&s_ro_mutex);
}

static xiaotai_err_t host_kv_ro_get_str(const char *partition, const char *space, const char *key,
                                        char *out, size_t capacity, uint32_t timeout_ms)
{
    if (!out || capacity == 0U || !valid_names(partition, space, key)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (xiaotai_in_isr()) {
        return XIAOTAI_ERR_INVALID_STATE;
    }

    const bus_budget b = budget_start(timeout_ms);
    xiaotai_err_t rc = ro_lock(remaining(b));
    if (rc != XIAOTAI_OK) return rc;

    /* Hold s_ro_mutex while test gate is closed to exercise concurrent timeout_ms. */
    pthread_mutex_lock(&s_gate_lock);
    while (s_gate_closed) {
        s_gate_held = true;
        pthread_cond_broadcast(&s_gate_changed);
        pthread_cond_wait(&s_gate_changed, &s_gate_lock);
    }
    s_gate_held = false;
    pthread_mutex_unlock(&s_gate_lock);

    if (expired(b)) {
        xiaotai_mutex_unlock(&s_ro_mutex);
        return XIAOTAI_ERR_TIMEOUT;
    }

    rc = s_ro_fail;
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
    xiaotai_mutex_unlock(&s_ro_mutex);
    return rc;
}

const xiaotai_kv_ro_ops_t bus_kv_ro = {
    .get_str = host_kv_ro_get_str,
};
