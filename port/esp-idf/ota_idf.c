// SPDX-License-Identifier: MIT
/* One update transaction, on the inactive application partition only. */
#include "xiaotai/port/ota.h"
#include "xiaotai/port/os.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "psa/crypto.h"

#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>

enum { BLOCK_LIMIT = 4096 };
enum phase { EMPTY, WRITING, VERIFIED, FAILED };
static struct {
    const esp_partition_t *slot;
    esp_ota_handle_t writer;
    bool open;
    enum phase phase;
    uint32_t size, offset;
    uint8_t digest[32];
} update;

/* Opaque non-dereferenced tokens prevent a consumed handle from matching
 * the next transaction. The guard never waits for a flash operation. */
static uintptr_t serial;
static atomic_flag in_use = ATOMIC_FLAG_INIT;

static xiaotai_err_t enter(void)
{
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t err = xiaotai_require_internal_stack("ota");
    if (err) return err;
    return atomic_flag_test_and_set(&in_use) ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

static xiaotai_err_t leave(xiaotai_err_t err)
{
    atomic_flag_clear(&in_use);
    return err;
}

static bool current(xiaotai_ota_t *handle)
{
    return update.phase != EMPTY && handle == (xiaotai_ota_t *)serial;
}

static xiaotai_err_t fail(xiaotai_err_t err)
{
    update.phase = FAILED;
    return leave(err);
}

static bool is_slot(const esp_partition_t *p)
{
    return p && p->type == ESP_PARTITION_TYPE_APP && p->subtype >= ESP_PARTITION_SUBTYPE_APP_OTA_MIN &&
           p->subtype < ESP_PARTITION_SUBTYPE_APP_OTA_MAX;
}

/* The running partition still identifies a rejected trial after rollback
 * has changed the boot selection, until the caller actually reboots. */
static xiaotai_err_t boot_state(uint32_t *out, const esp_partition_t **inactive)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    if (!is_slot(running) || !esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const esp_partition_t *other = esp_ota_get_next_update_partition(running);
    if (!is_slot(other) || other->address == running->address || !other->size)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!boot) return XIAOTAI_FAIL;
    esp_ota_img_states_t state;
    const esp_err_t err = esp_ota_get_state_partition(running, &state);
    /* The serially installed slot has no select entry, even after the
     * first stage writes an entry for the other slot. */
    if (err == ESP_ERR_NOT_FOUND) state = ESP_OTA_IMG_UNDEFINED;
    else if (err != ESP_OK) return XIAOTAI_FAIL;
    if (state == ESP_OTA_IMG_INVALID || state == ESP_OTA_IMG_ABORTED) *out = XIAOTAI_OTA_REVERTING;
    else if (boot->address != running->address || state == ESP_OTA_IMG_NEW) *out = XIAOTAI_OTA_PENDING;
    else if (state == ESP_OTA_IMG_PENDING_VERIFY) *out = XIAOTAI_OTA_TRIAL;
    else if (state == ESP_OTA_IMG_VALID || state == ESP_OTA_IMG_UNDEFINED) *out = XIAOTAI_OTA_STABLE;
    else return XIAOTAI_FAIL;
    if (inactive) *inactive = other;
    return XIAOTAI_OK;
}

static xiaotai_err_t state(uint32_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t err = enter();
    if (err) return err;
    return leave(boot_state(out, NULL));
}

static xiaotai_err_t slot_bytes(uint32_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = 0;
    xiaotai_err_t err = enter();
    if (err) return err;
    const esp_partition_t *slot;
    uint32_t status;
    err = boot_state(&status, &slot);
    if (!err) *out = slot->size;
    return leave(err);
}

static xiaotai_err_t begin(uint32_t size, const uint8_t digest[32], xiaotai_ota_t **out)
{
    if (!digest || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (!size) return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_err_t err = enter();
    if (err) return err;
    if (update.phase != EMPTY) return leave(XIAOTAI_ERR_BUSY);
    uint32_t status;
    const esp_partition_t *slot;
    err = boot_state(&status, &slot);
    if (err) return leave(err);
    if (status != XIAOTAI_OTA_STABLE) return leave(XIAOTAI_ERR_INVALID_STATE);
    if (size > slot->size) return leave(XIAOTAI_ERR_INVALID_SIZE);
    const esp_err_t opened = esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &update.writer);
    if (opened != ESP_OK) return leave(opened == ESP_ERR_NO_MEM ? XIAOTAI_ERR_NO_MEM : XIAOTAI_FAIL);
    update.slot = slot;
    update.size = size;
    update.offset = 0;
    update.phase = WRITING;
    update.open = true;
    memcpy(update.digest, digest, sizeof update.digest);
    if (++serial == 0) ++serial;
    *out = (xiaotai_ota_t *)serial;
    return leave(XIAOTAI_OK);
}

static bool expired(int64_t start, uint32_t ms)
{
    /* A zero budget never starts blocking I/O; UINT32_MAX has no deadline. */
    return ms != UINT32_MAX && xiaotai_time_us() - start >= (int64_t)ms * 1000;
}

static xiaotai_err_t write_block(xiaotai_ota_t *handle, uint32_t offset, const uint8_t *data,
                                uint32_t bytes, uint32_t ms)
{
    const int64_t start = xiaotai_time_us();
    if (!handle) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t err = enter();
    if (err) return err;
    if (!current(handle)) return leave(XIAOTAI_ERR_INVALID_STATE);
    if (update.phase != WRITING || offset != update.offset) return fail(XIAOTAI_ERR_INVALID_STATE);
    if (!data) return fail(XIAOTAI_ERR_INVALID_ARG);
    if (!bytes || bytes > BLOCK_LIMIT || bytes > update.size - offset) return fail(XIAOTAI_ERR_INVALID_SIZE);
    if (expired(start, ms)) return fail(XIAOTAI_ERR_TIMEOUT);
    const esp_err_t result = esp_ota_write(update.writer, data, bytes);
    if (result != ESP_OK) return fail(result == ESP_ERR_OTA_VALIDATE_FAILED ? XIAOTAI_ERR_INVALID_RESPONSE : XIAOTAI_FAIL);
    if (expired(start, ms)) return fail(XIAOTAI_ERR_TIMEOUT);
    update.offset += bytes;
    return leave(XIAOTAI_OK);
}

/* Hash the readback, not the download buffer or SDK alignment padding. */
static xiaotai_err_t verify_readback(int64_t start, uint32_t ms)
{
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    if (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS)
        return XIAOTAI_FAIL;
    uint8_t block[512], digest[32];
    size_t length = 0;
    int64_t last_yield = xiaotai_time_us();
    xiaotai_err_t err = XIAOTAI_FAIL;
    for (uint32_t offset = 0; offset < update.size;) {
        if (expired(start, ms)) {
            err = XIAOTAI_ERR_TIMEOUT;
            goto done;
        }
        uint32_t bytes = update.size - offset;
        if (bytes > sizeof block) bytes = sizeof block;
        if (esp_partition_read(update.slot, offset, block, bytes) != ESP_OK ||
            psa_hash_update(&hash, block, bytes) != PSA_SUCCESS) goto done;
        offset += bytes;
        if (offset < update.size && xiaotai_time_us() - last_yield >= 20000 && !expired(start, ms)) {
            xiaotai_delay_ms(1);
            last_yield = xiaotai_time_us();
        }
    }
    if (psa_hash_finish(&hash, digest, sizeof digest, &length) == PSA_SUCCESS && length == sizeof digest)
        err = memcmp(digest, update.digest, sizeof digest) ? XIAOTAI_ERR_INVALID_CRC : XIAOTAI_OK;
done:
    (void)psa_hash_abort(&hash);
    return !err && expired(start, ms) ? XIAOTAI_ERR_TIMEOUT : err;
}

static xiaotai_err_t verify(xiaotai_ota_t *handle, uint32_t ms)
{
    const int64_t start = xiaotai_time_us();
    if (!handle) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = enter();
    if (err) return err;
    if (!current(handle)) return leave(XIAOTAI_ERR_INVALID_STATE);
    if (update.phase != WRITING || update.offset != update.size) return fail(XIAOTAI_ERR_INVALID_STATE);
    if (expired(start, ms)) return fail(XIAOTAI_ERR_TIMEOUT);
    /* IDF consumes its handle even on validation failure. */
    const esp_err_t result = esp_ota_end(update.writer);
    update.open = false;
    if (result != ESP_OK) return fail(result == ESP_ERR_OTA_VALIDATE_FAILED ? XIAOTAI_ERR_INVALID_RESPONSE : XIAOTAI_FAIL);
    if (expired(start, ms)) return fail(XIAOTAI_ERR_TIMEOUT);
    /* IDF validates the entire slot. Do not allow an unwritten suffix left
     * by a previous install to complete an otherwise truncated image. */
    const esp_partition_pos_t part = {.offset = update.slot->address, .size = update.size};
    esp_image_metadata_t metadata = {0};
    if (esp_image_get_metadata(&part, &metadata) != ESP_OK || !metadata.image_len || metadata.image_len > update.size)
        return fail(XIAOTAI_ERR_INVALID_RESPONSE);
    err = verify_readback(start, ms);
    if (err) return fail(err);
    update.phase = VERIFIED;
    return leave(XIAOTAI_OK);
}

static xiaotai_err_t finish(xiaotai_ota_t *handle, bool stage)
{
    if (!handle) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t err = enter();
    if (err) return err;
    if (!current(handle)) return leave(XIAOTAI_ERR_INVALID_STATE);
    if (stage) {
        if (update.phase != VERIFIED) return fail(XIAOTAI_ERR_INVALID_STATE);
        const esp_err_t result = esp_ota_set_boot_partition(update.slot);
        if (result == ESP_ERR_OTA_SMALL_SEC_VER) return fail(XIAOTAI_ERR_NOT_ALLOWED);
        if (result != ESP_OK) return fail(XIAOTAI_FAIL);
    } else if (update.open && esp_ota_abort(update.writer) != ESP_OK) {
        return fail(XIAOTAI_FAIL);
    }
    memset(&update, 0, sizeof update);
    return leave(XIAOTAI_OK);
}

static xiaotai_err_t stage(xiaotai_ota_t *handle) { return finish(handle, true); }
static xiaotai_err_t cancel(xiaotai_ota_t *handle) { return finish(handle, false); }

static xiaotai_err_t resolve_trial(bool accept)
{
    xiaotai_err_t err = enter();
    if (err) return err;
    uint32_t status;
    err = boot_state(&status, NULL);
    if (err) return leave(err);
    if (status != XIAOTAI_OTA_TRIAL) return leave(XIAOTAI_ERR_INVALID_STATE);
    const esp_err_t result = accept ? esp_ota_mark_app_valid_cancel_rollback() : esp_ota_mark_app_invalid_rollback();
    return leave(result == ESP_OK ? XIAOTAI_OK : XIAOTAI_FAIL);
}

static xiaotai_err_t confirm(void) { return resolve_trial(true); }
static xiaotai_err_t rollback(void) { return resolve_trial(false); }

const xiaotai_ota_slot_ops_t bus_ota = {
    .ota = {.begin = begin, .write = write_block, .verify = verify, .stage = stage, .abort = cancel,
            .state = state, .confirm = confirm, .rollback = rollback},
    .slot_bytes = slot_bytes,
};
