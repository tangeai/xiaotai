// SPDX-License-Identifier: MIT
/* ESP-IDF read-only named NVS partition query (xiaotai/port/kv_ro.h).
 * Reads only the named partition in NVS_READONLY mode, never creates, erases,
 * or falls back to default KV, preserves caller out on every failure, and
 * never logs or retains temporary copies of read values. */
#include "bus_internal.h"

#include <stdatomic.h>
#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

enum { KV_RO_LOCK_EMPTY = 0U, KV_RO_LOCK_INIT = 1U, KV_RO_LOCK_READY = 2U };
static atomic_uint s_kv_ro_lock_state;
static xiaotai_mutex_t s_kv_ro_mutex;

static void wipe_bytes(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0U;
    }
}

static xiaotai_err_t kv_ro_lock(bus_budget b)
{
    unsigned expected = KV_RO_LOCK_EMPTY;
    if (atomic_compare_exchange_strong_explicit(&s_kv_ro_lock_state, &expected, KV_RO_LOCK_INIT,
                                                memory_order_acq_rel, memory_order_acquire)) {
        const xiaotai_err_t err = xiaotai_mutex_init(&s_kv_ro_mutex);
        if (err != XIAOTAI_OK) {
            atomic_store_explicit(&s_kv_ro_lock_state, KV_RO_LOCK_EMPTY, memory_order_release);
            return err;
        }
        atomic_store_explicit(&s_kv_ro_lock_state, KV_RO_LOCK_READY, memory_order_release);
    } else if (expected != KV_RO_LOCK_READY) {
        while (atomic_load_explicit(&s_kv_ro_lock_state, memory_order_acquire) == KV_RO_LOCK_INIT) {
            if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
            xiaotai_delay_ms(1U);
        }
        if (atomic_load_explicit(&s_kv_ro_lock_state, memory_order_acquire) != KV_RO_LOCK_READY) {
            return XIAOTAI_ERR_BUSY;
        }
    }
    if (!xiaotai_mutex_lock(&s_kv_ro_mutex, remaining(b))) return XIAOTAI_ERR_TIMEOUT;
    if (expired(b)) {
        xiaotai_mutex_unlock(&s_kv_ro_mutex);
        return XIAOTAI_ERR_TIMEOUT;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t kv_ro_from_esp(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return XIAOTAI_OK;
    case ESP_ERR_INVALID_ARG:
    case ESP_ERR_NVS_INVALID_NAME:
    case ESP_ERR_NVS_KEY_TOO_LONG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_ERR_NOT_FOUND:
    case ESP_ERR_NVS_NOT_FOUND:
    case ESP_ERR_NVS_PART_NOT_FOUND:
    case ESP_ERR_NVS_TYPE_MISMATCH: return XIAOTAI_ERR_NOT_FOUND;
    case ESP_ERR_NVS_INVALID_LENGTH:
    case ESP_ERR_NVS_VALUE_TOO_LONG: return XIAOTAI_ERR_INVALID_SIZE;
    case ESP_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_ERR_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    default: return XIAOTAI_FAIL;
    }
}

static xiaotai_err_t idf_kv_ro_get_str(const char *partition, const char *space, const char *key,
                                       char *out, size_t capacity, uint32_t timeout_ms)
{
    if (!partition || !space || !key || !out || capacity == 0U ||
        partition[0] == '\0' || space[0] == '\0' || key[0] == '\0') {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (strlen(partition) > NVS_PART_NAME_MAX_SIZE ||
        strlen(space) >= NVS_NS_NAME_MAX_SIZE ||
        strlen(key) >= NVS_KEY_NAME_MAX_SIZE) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (xiaotai_in_isr()) {
        return XIAOTAI_ERR_INVALID_STATE;
    }

    const bus_budget b = budget_start(timeout_ms);
    xiaotai_err_t rc = kv_ro_lock(b);
    if (rc != XIAOTAI_OK) return rc;

    nvs_handle_t handle = 0;
    bool inited_here = false;
    esp_err_t err = nvs_open_from_partition(partition, space, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_INITIALIZED || err == ESP_ERR_NVS_PART_NOT_FOUND) {
        err = nvs_flash_init_partition(partition);
        if (err == ESP_OK) {
            inited_here = true;
            err = nvs_open_from_partition(partition, space, NVS_READONLY, &handle);
        }
    }

    if (err != ESP_OK) {
        rc = kv_ro_from_esp(err);
    } else {
        size_t required = 0U;
        err = nvs_get_str(handle, key, NULL, &required);
        if (err != ESP_OK) {
            rc = kv_ro_from_esp(err);
        } else if (required == 0U) {
            rc = XIAOTAI_FAIL;
        } else if (required > BUS_KV_RO_LIMIT || required > capacity) {
            rc = XIAOTAI_ERR_INVALID_SIZE;
        } else {
            char stack_buf[128];
            char *tmp = required <= sizeof(stack_buf)
                            ? stack_buf
                            : (char *)xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, required);
            if (!tmp) {
                rc = XIAOTAI_ERR_NO_MEM;
            } else {
                size_t actual = required;
                err = nvs_get_str(handle, key, tmp, &actual);
                if (err != ESP_OK) {
                    rc = kv_ro_from_esp(err);
                } else if (actual != required || tmp[required - 1U] != '\0') {
                    rc = XIAOTAI_FAIL;
                } else if (expired(b)) {
                    rc = XIAOTAI_ERR_TIMEOUT;
                } else {
                    memcpy(out, tmp, required);
                    rc = XIAOTAI_OK;
                }
                wipe_bytes(tmp, required);
                if (tmp != stack_buf) {
                    xiaotai_mem_free(tmp);
                }
            }
        }
        nvs_close(handle);
    }

    if (inited_here) {
        (void)nvs_flash_deinit_partition(partition);
    }
    xiaotai_mutex_unlock(&s_kv_ro_mutex);
    return rc;
}

const xiaotai_kv_ro_ops_t bus_kv_ro = {
    .get_str = idf_kv_ro_get_str,
};
