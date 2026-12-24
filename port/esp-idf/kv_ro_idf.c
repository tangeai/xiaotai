// SPDX-License-Identifier: MIT
/* ESP-IDF read-only named NVS partition query (xiaotai/port/kv_ro.h).
 *
 * - Routes every NVS/Flash call onto a dedicated XIAOTAI_MEM_INTERNAL stack
 *   worker guarded by xiaotai_require_internal_stack(), so callers running on
 *   external (PSRAM) stacks never trigger ESP-IDF's flash cache stack assert.
 * - Initializes a named partition on demand via nvs_flash_init_partition() once
 *   and keeps it initialized (never calls nvs_flash_deinit_partition(), which
 *   has no refcount and would tear down active handles in s_nvs_handles).
 * - Opens NVS_READONLY only, never erases or falls back to default KV, copies
 *   into worker-owned slot storage before copying into caller out on success,
 *   marks timed-out jobs abandoned so a late worker never writes caller stack
 *   memory, wipes all temporary copies, and never logs values. */
#include "bus_internal.h"

#include <stdatomic.h>
#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

enum {
    KV_RO_SLOTS = 4U,
    KV_RO_INLINE_BYTES = 128U,
    KV_RO_STACK_BYTES = 3072U,
    KV_RO_PRIORITY = 1U,
    KV_RO_WORKER_EMPTY = 0U,
    KV_RO_WORKER_INIT = 1U,
    KV_RO_WORKER_READY = 2U,
};

typedef enum {
    KV_RO_SLOT_FREE = 0U,
    KV_RO_SLOT_QUEUED = 1U,
    KV_RO_SLOT_RUNNING = 2U,
    KV_RO_SLOT_DONE = 3U,
} kv_ro_slot_state_t;

typedef struct {
    uint8_t state;
    bool abandoned;
    char partition[NVS_PART_NAME_MAX_SIZE + 1U];
    char space[NVS_NS_NAME_MAX_SIZE];
    char key[NVS_KEY_NAME_MAX_SIZE];
    size_t capacity;
    size_t result_len;
    xiaotai_err_t result;
    char *large;
    size_t large_size;
    char inline_buf[KV_RO_INLINE_BYTES];
} kv_ro_slot_t;

static kv_ro_slot_t s_slots[KV_RO_SLOTS];
static xiaotai_signal_t s_done[KV_RO_SLOTS];
static xiaotai_queue_t s_queue;
static xiaotai_mutex_t s_mutex;
static xiaotai_task_t s_task;
static atomic_uint s_worker_state;

static void wipe_bytes(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0U;
    }
}

/* Wipes slot storage (and any large buffer) and returns large buffer for free
 * outside s_mutex. Caller holds s_mutex. */
static void *kv_ro_release_slot(kv_ro_slot_t *slot)
{
    char *large = slot->large;
    if (large) {
        wipe_bytes(large, slot->large_size);
    }
    wipe_bytes(slot, sizeof(*slot));
    return large;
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

/* Runs strictly on the internal-RAM-stack worker task. Never touches caller
 * buffers directly; reads only into slot-owned storage. */
static xiaotai_err_t kv_ro_run_nvs(kv_ro_slot_t *slot)
{
    const xiaotai_err_t stack_err = xiaotai_require_internal_stack("kv_ro.get_str");
    if (stack_err != XIAOTAI_OK) return stack_err;

    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open_from_partition(slot->partition, slot->space, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_INITIALIZED || err == ESP_ERR_NVS_PART_NOT_FOUND) {
        err = nvs_flash_init_partition(slot->partition);
        if (err == ESP_OK) {
            err = nvs_open_from_partition(slot->partition, slot->space, NVS_READONLY, &handle);
        }
    }
    if (err != ESP_OK) return kv_ro_from_esp(err);

    size_t required = 0U;
    err = nvs_get_str(handle, slot->key, NULL, &required);
    if (err != ESP_OK) {
        nvs_close(handle);
        return kv_ro_from_esp(err);
    }
    if (required == 0U) {
        nvs_close(handle);
        return XIAOTAI_FAIL;
    }
    if (required > BUS_KV_RO_LIMIT || required > slot->capacity) {
        nvs_close(handle);
        return XIAOTAI_ERR_INVALID_SIZE;
    }

    char *dst = slot->inline_buf;
    if (required > sizeof(slot->inline_buf)) {
        dst = (char *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, required);
        if (!dst) {
            nvs_close(handle);
            return XIAOTAI_ERR_NO_MEM;
        }
        slot->large = dst;
        slot->large_size = required;
    }

    size_t actual = required;
    err = nvs_get_str(handle, slot->key, dst, &actual);
    nvs_close(handle);
    if (err != ESP_OK) return kv_ro_from_esp(err);
    if (actual != required || dst[required - 1U] != '\0') return XIAOTAI_FAIL;

    slot->result_len = required;
    return XIAOTAI_OK;
}

static void kv_ro_worker(void *arg)
{
    (void)arg;
    for (;;) {
        uint8_t idx = 0U;
        if (!xiaotai_queue_receive(&s_queue, &idx, XIAOTAI_WAIT_FOREVER)) continue;
        if (idx >= KV_RO_SLOTS) continue;

        kv_ro_slot_t *slot = &s_slots[idx];
        xiaotai_mutex_lock(&s_mutex, XIAOTAI_WAIT_FOREVER);
        if (slot->abandoned) {
            void *large = kv_ro_release_slot(slot);
            xiaotai_mutex_unlock(&s_mutex);
            xiaotai_mem_free(large);
            continue;
        }
        slot->state = KV_RO_SLOT_RUNNING;
        xiaotai_mutex_unlock(&s_mutex);

        const xiaotai_err_t rc = kv_ro_run_nvs(slot);

        void *large = NULL;
        xiaotai_mutex_lock(&s_mutex, XIAOTAI_WAIT_FOREVER);
        if (slot->abandoned) {
            large = kv_ro_release_slot(slot);
        } else {
            slot->result = rc;
            slot->state = KV_RO_SLOT_DONE;
            xiaotai_signal_give(&s_done[idx]);
        }
        xiaotai_mutex_unlock(&s_mutex);
        xiaotai_mem_free(large);
    }
}

static xiaotai_err_t kv_ro_ensure_worker(bus_budget b)
{
    unsigned expected = KV_RO_WORKER_EMPTY;
    if (atomic_compare_exchange_strong_explicit(&s_worker_state, &expected, KV_RO_WORKER_INIT,
                                                memory_order_acq_rel, memory_order_acquire)) {
        xiaotai_err_t err = xiaotai_mutex_init(&s_mutex);
        const bool mutex_ready = (err == XIAOTAI_OK);
        unsigned signals = 0U;
        bool queue_ready = false;
        if (err == XIAOTAI_OK) {
            for (; signals < KV_RO_SLOTS; ++signals) {
                err = xiaotai_signal_init(&s_done[signals]);
                if (err != XIAOTAI_OK) break;
            }
        }
        if (err == XIAOTAI_OK) {
            err = xiaotai_queue_init(&s_queue, KV_RO_SLOTS, sizeof(uint8_t), XIAOTAI_MEM_INTERNAL);
            if (err == XIAOTAI_OK) queue_ready = true;
        }
        if (err == XIAOTAI_OK) {
            const xiaotai_task_config_t cfg = {
                .name = "xiaotai_kvro",
                .entry = kv_ro_worker,
                .arg = NULL,
                .stack_bytes = KV_RO_STACK_BYTES,
                .stack = XIAOTAI_MEM_INTERNAL,
                .priority = KV_RO_PRIORITY,
                .core = XIAOTAI_CORE_ANY,
            };
            err = xiaotai_task_create(&cfg, &s_task);
        }
        if (err != XIAOTAI_OK) {
            if (queue_ready) xiaotai_queue_deinit(&s_queue);
            while (signals > 0U) xiaotai_signal_deinit(&s_done[--signals]);
            if (mutex_ready) xiaotai_mutex_deinit(&s_mutex);
            atomic_store_explicit(&s_worker_state, KV_RO_WORKER_EMPTY, memory_order_release);
            return err;
        }
        atomic_store_explicit(&s_worker_state, KV_RO_WORKER_READY, memory_order_release);
        return XIAOTAI_OK;
    }

    while (atomic_load_explicit(&s_worker_state, memory_order_acquire) == KV_RO_WORKER_INIT) {
        if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1U);
        if (expired(b)) return XIAOTAI_ERR_TIMEOUT;
    }
    return atomic_load_explicit(&s_worker_state, memory_order_acquire) == KV_RO_WORKER_READY
               ? XIAOTAI_OK
               : XIAOTAI_ERR_BUSY;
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
    xiaotai_err_t rc = kv_ro_ensure_worker(b);
    if (rc != XIAOTAI_OK) return rc;
    if (xiaotai_task_is_current(&s_task)) return XIAOTAI_ERR_INVALID_STATE;

    uint8_t idx = KV_RO_SLOTS;
    for (;;) {
        if (!xiaotai_mutex_lock(&s_mutex, remaining(b))) return XIAOTAI_ERR_TIMEOUT;
        for (uint8_t i = 0U; i < KV_RO_SLOTS; ++i) {
            if (s_slots[i].state == KV_RO_SLOT_FREE) {
                idx = i;
                break;
            }
        }
        if (idx < KV_RO_SLOTS) {
            kv_ro_slot_t *slot = &s_slots[idx];
            slot->state = KV_RO_SLOT_QUEUED;
            slot->abandoned = false;
            strcpy(slot->partition, partition);
            strcpy(slot->space, space);
            strcpy(slot->key, key);
            slot->capacity = capacity;
            slot->result_len = 0U;
            slot->result = XIAOTAI_FAIL;
            slot->large = NULL;
            slot->large_size = 0U;
            (void)xiaotai_signal_take(&s_done[idx], 0U);
            if (!xiaotai_queue_send(&s_queue, &idx, 0U)) {
                (void)kv_ro_release_slot(slot);
                xiaotai_mutex_unlock(&s_mutex);
                return XIAOTAI_ERR_BUSY;
            }
            xiaotai_mutex_unlock(&s_mutex);
            break;
        }
        xiaotai_mutex_unlock(&s_mutex);
        if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1U);
        if (expired(b)) return XIAOTAI_ERR_TIMEOUT;
    }

    (void)xiaotai_signal_take(&s_done[idx], remaining(b));

    xiaotai_mutex_lock(&s_mutex, XIAOTAI_WAIT_FOREVER);
    kv_ro_slot_t *slot = &s_slots[idx];
    void *large = NULL;
    if (slot->state == KV_RO_SLOT_DONE) {
        (void)xiaotai_signal_take(&s_done[idx], 0U);
        if (expired(b)) {
            rc = XIAOTAI_ERR_TIMEOUT;
        } else {
            rc = slot->result;
            if (rc == XIAOTAI_OK) {
                const char *src = slot->large ? slot->large : slot->inline_buf;
                memcpy(out, src, slot->result_len);
            }
        }
        large = kv_ro_release_slot(slot);
    } else {
        /* Queued or running: leave slot owned by worker to wipe & release. */
        slot->abandoned = true;
        rc = XIAOTAI_ERR_TIMEOUT;
    }
    xiaotai_mutex_unlock(&s_mutex);
    xiaotai_mem_free(large);
    return rc;
}

const xiaotai_kv_ro_ops_t bus_kv_ro = {
    .get_str = idf_kv_ro_get_str,
};
