// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "chip_suite.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "bootloader_common.h"
#include "psa/crypto.h"
#include "../include/bus_idf.h"
#include "bus_internal.h"
#include "xiaotai/port/ota.h"
#include "xiaotai/port/os.h"

/* Unrelated entries referenced by the real chip registry. */
const xiaotai_gpio_ops_t bus_gpio = {0};
const xiaotai_kv_ro_ops_t bus_kv_ro = {0};
const xiaotai_pwm_config_ops_t bus_pwm = {0};
const xiaotai_i2c_ops_t bus_i2c = {0};
const xiaotai_spi_ops_t bus_spi = {0};

#ifdef XIAOTAI_TEST_NO_OTA
int main(void)
{
    assert(xiaotai_chip_query(XIAOTAI_CHIP_OTA) == NULL);
    return 0;
}
#else
enum { BLOCK = 4096, SLOT = 8192, WAIT = 100 };
static const uint8_t image[BLOCK + 3] = {0xe9, [BLOCK + 2] = 42};
static const uint8_t digest[32] = {
    0x63, 0x93, 0x08, 0x59, 0x6e, 0x6e, 0x3a, 0x48, 0x39, 0x8e, 0x34, 0x86, 0xcb, 0xc9, 0xc4, 0xc3,
    0xd4, 0x8d, 0x62, 0xb3, 0x1b, 0x4b, 0x58, 0x58, 0xc1, 0x03, 0x94, 0xca, 0x2e, 0x74, 0x43, 0xcc,
};
static esp_partition_t slots[] = {
    {ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, 0x10000, SLOT, "ota_0", BLOCK},
    {ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, 0x20000, SLOT, "ota_1", BLOCK},
    {ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, 0xd000, 8192, "otadata", BLOCK},
};
static const esp_partition_t *running = slots, *boot = slots;
static esp_ota_img_states_t states[] = {ESP_OTA_IMG_VALID, ESP_OTA_IMG_UNDEFINED};
static bool single, no_data, in_isr, internal = true, active, validated;
static esp_err_t state_error, end_error, stage_error, mark_error, abort_error;
static esp_err_t write_error, read_error, metadata_error;
static uint32_t image_len = sizeof(image);
static bool reenter;
static enum { HASH_OK, INIT_FAIL, SETUP_FAIL, UPDATE_FAIL, FINISH_FAIL } hash_fault;
static int64_t finish_delay;
static unsigned failures;
static unsigned delays;
static esp_ota_handle_t serial;
static uint8_t flash[SLOT];
static size_t written, reads;
static int64_t now, write_delay, read_delay;
static const xiaotai_ota_ops_t *ota;
static const xiaotai_ota_observe_ops_t *observer;
static bool missing[2], bad_crc, data_fault, confirm_during_read;

uint8_t esp_ota_get_app_partition_count(void) { return single ? 1 : 2; }
uint32_t bootloader_common_ota_select_crc(const esp_ota_select_entry_t *entry)
{
    return ~entry->ota_seq;
}

/* Report independent error mappings together, keeping fixture invariants fatal. */
static void expect_result(const char *name, xiaotai_err_t actual, xiaotai_err_t expected)
{
    if (actual != expected) {
        fprintf(stderr, "%s: got %d, expected %d\n", name, (int)actual, (int)expected);
        ++failures;
    }
}

int64_t xiaotai_time_us(void) { return now; }
bool xiaotai_in_isr(void) { return in_isr; }
xiaotai_err_t xiaotai_require_internal_stack(const char *operation)
{
    assert(operation && !in_isr);
    return internal ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}
void xiaotai_delay_ms(uint32_t ms)
{
    assert(ms && reads && reads < sizeof(image));
    ++delays;
    now += ms * 1000;
}
const esp_partition_t *esp_ota_get_running_partition(void) { return running; }
const esp_partition_t *esp_ota_get_boot_partition(void) { return boot; }

const esp_partition_t *esp_partition_find_first(esp_partition_type_t type,
                                                 esp_partition_subtype_t subtype, const char *label)
{
    for (unsigned i = 0; i < 3; ++i) {
        const esp_partition_t *p = &slots[i];
        if ((single && i == 1) || (no_data && i == 2))
            continue;
        if (p->type == type && (subtype == ESP_PARTITION_SUBTYPE_ANY || p->subtype == subtype) &&
            (!label || !strcmp(label, p->label)))
            return p;
    }
    return NULL;
}

const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *start)
{
    if (single) return running;
    return (start ? start : running) == slots ? slots + 1 : slots;
}

esp_err_t esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *state)
{
    assert(p == slots || p == slots + 1);
    if (state_error) return state_error;
    if (missing[p - slots]) return ESP_ERR_NOT_FOUND;
    *state = states[p - slots];
    return ESP_OK;
}

esp_err_t esp_ota_begin(const esp_partition_t *p, size_t size, esp_ota_handle_t *handle)
{
    assert(internal && !single && !active && boot == running);
    assert(p == esp_ota_get_next_update_partition(NULL) && size == OTA_WITH_SEQUENTIAL_WRITES);
    *handle = ++serial;
    active = true;
    validated = false;
    written = reads = 0;
    memset(flash, 0xff, SLOT);
    return ESP_OK;
}

esp_err_t esp_ota_write(esp_ota_handle_t handle, const void *data, size_t size)
{
    assert(internal && active && handle == serial && size && size <= SLOT - written);
    if (reenter) {
        uint32_t state;
        reenter = false;
        assert(ota->state(&state) == XIAOTAI_ERR_BUSY);
        xiaotai_ota_observation_t out = {.running_id = 9};
        assert(observer->observe(&out) == XIAOTAI_ERR_BUSY && !out.running_id);
    }
    if (write_error) return write_error;
    memcpy(flash + written, data, size);
    written += size;
    now += write_delay;
    return ESP_OK;
}

esp_err_t esp_ota_end(esp_ota_handle_t handle)
{
    assert(internal && active && handle == serial && written == sizeof(image));
    active = false; /* IDF consumes the handle even on image rejection. */
    validated = end_error == ESP_OK;
    return end_error;
}

esp_err_t esp_image_get_metadata(const esp_partition_pos_t *part, esp_image_metadata_t *metadata)
{
    assert(internal && validated && !active && part && metadata);
    assert(part->offset == esp_ota_get_next_update_partition(NULL)->address);
    assert(part->size == written);
    if (metadata_error) return metadata_error;
    metadata->image_len = image_len;
    return ESP_OK;
}

esp_err_t esp_ota_abort(esp_ota_handle_t handle)
{
    assert(internal && active && handle == serial);
    if (!abort_error)
        active = false;
    return abort_error;
}

esp_err_t esp_partition_read(const esp_partition_t *p, size_t offset, void *out, size_t size)
{
    if (p == slots + 2) {
        assert(internal && !in_isr && size == sizeof(esp_ota_select_entry_t));
        assert(offset == 0 || offset == p->erase_size);
        if (data_fault) return ESP_FAIL;
        /* Sector index is not the slot index. */
        unsigned index = offset ? 0 : 1;
        esp_ota_select_entry_t entry = {.ota_seq = index + 1, .ota_state = states[index]};
        entry.crc = bootloader_common_ota_select_crc(&entry) ^ (bad_crc && index == 1);
        if (missing[index]) memset(&entry, 0xff, sizeof entry);
        memcpy(out, &entry, size);
        if (confirm_during_read && !index) {
            confirm_during_read = false;
            assert(esp_ota_mark_app_valid_cancel_rollback() == ESP_OK);
        }
        return ESP_OK;
    }
    assert(internal && p == esp_ota_get_next_update_partition(NULL));
    assert(offset <= SLOT && size <= SLOT - offset);
    now += read_delay;
    if (read_error) return read_error;
    memcpy(out, flash + offset, size);
    reads += size;
    return ESP_OK;
}

esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p)
{
    assert(internal && validated && !active && p == esp_ota_get_next_update_partition(NULL));
    if (!stage_error) {
        boot = p;
        states[p - slots] = ESP_OTA_IMG_NEW;
    }
    return stage_error;
}

static esp_err_t mark(esp_ota_img_states_t state)
{
    assert(internal && states[running - slots] == ESP_OTA_IMG_PENDING_VERIFY);
    if (!mark_error) {
        states[running - slots] = state;
        if (state == ESP_OTA_IMG_INVALID)
            boot = esp_ota_get_next_update_partition(NULL);
    }
    return mark_error;
}

esp_err_t esp_ota_mark_app_valid_cancel_rollback(void) { return mark(ESP_OTA_IMG_VALID); }
esp_err_t esp_ota_mark_app_invalid_rollback(void) { return mark(ESP_OTA_IMG_INVALID); }

/* Fixed-vector PSA double: check every input byte, including the unaligned tail. */
psa_status_t psa_crypto_init(void) { return hash_fault == INIT_FAIL ? -1 : PSA_SUCCESS; }
psa_status_t psa_hash_setup(psa_hash_operation_t *op, psa_algorithm_t alg)
{
    assert(alg == PSA_ALG_SHA_256);
    if (hash_fault == SETUP_FAIL) return -1;
    *op = (psa_hash_operation_t){0};
    return PSA_SUCCESS;
}

psa_status_t psa_hash_update(psa_hash_operation_t *op, const uint8_t *data, size_t size)
{
    assert(size <= sizeof(image) - op->bytes);
    if (hash_fault == UPDATE_FAIL) return -1;
    op->mismatch |= memcmp(data, image + op->bytes, size) != 0;
    op->bytes += size;
    return PSA_SUCCESS;
}

psa_status_t psa_hash_finish(psa_hash_operation_t *op, uint8_t *out, size_t size, size_t *length)
{
    assert(op->bytes == sizeof(image) && size >= sizeof(digest));
    now += finish_delay;
    if (hash_fault == FINISH_FAIL) return -1;
    memcpy(out, digest, sizeof(digest));
    out[31] ^= op->mismatch;
    *length = sizeof(digest);
    return PSA_SUCCESS;
}

psa_status_t psa_hash_abort(psa_hash_operation_t *op)
{
    *op = (psa_hash_operation_t){0};
    return PSA_SUCCESS;
}

static void expect_state(uint32_t expected)
{
    uint32_t state = UINT32_MAX;
    assert(ota->state(&state) == XIAOTAI_OK && state == expected);
}

static xiaotai_ota_t *begin(void)
{
    xiaotai_ota_t *h = NULL;
    uint8_t expected[32];
    memcpy(expected, digest, sizeof(expected));
    assert(ota->begin(sizeof(image), expected, &h) == XIAOTAI_OK && h);
    memset(expected, 0, sizeof(expected)); /* The caller does not retain this buffer. */
    return h;
}

static xiaotai_ota_t *filled(void)
{
    xiaotai_ota_t *h = begin();
    assert(ota->write(h, 0, image, BLOCK, WAIT) == XIAOTAI_OK);
    assert(ota->write(h, BLOCK, image + BLOCK, 3, WAIT) == XIAOTAI_OK);
    assert(written == sizeof(image) && !memcmp(flash, image, written));
    return h;
}

static void abort_only(xiaotai_ota_t *h)
{
    size_t before = written;
    assert(ota->write(h, 0, image, 1, WAIT) != XIAOTAI_OK);
    assert(ota->verify(h, WAIT) != XIAOTAI_OK);
    assert(ota->stage(h) != XIAOTAI_OK);
    assert(boot == running && before == written);
    assert(ota->abort(h) == XIAOTAI_OK && !active);
}

static void test_admission_and_cancel(void)
{
    xiaotai_ota_t *other = NULL;
    uint32_t state;
    state_error = ESP_ERR_NOT_FOUND;
    expect_state(XIAOTAI_OTA_STABLE);
    no_data = true;
    assert(ota->state(&state) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(ota->begin(sizeof(image), digest, &other) == XIAOTAI_ERR_NOT_SUPPORTED);
    no_data = false;
    state_error = ESP_FAIL;
    assert(ota->state(&state) == XIAOTAI_FAIL);
    assert(ota->begin(sizeof(image), digest, &other) == XIAOTAI_FAIL);
    state_error = ESP_OK;
    in_isr = true;
    assert(ota->state(&state) == XIAOTAI_ERR_INVALID_STATE);
    assert(ota->begin(sizeof(image), digest, &other) == XIAOTAI_ERR_INVALID_STATE);
    in_isr = false;
    single = true;
    expect_result("single slot", ota->state(&state), XIAOTAI_ERR_NOT_SUPPORTED);
    assert(ota->begin(sizeof(image), digest, &other) == XIAOTAI_ERR_NOT_SUPPORTED);
    single = false;
    static const esp_partition_t factory = {
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, 0x30000, SLOT, "factory", BLOCK
    };
    running = boot = &factory;
    assert(ota->state(&state) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(ota->begin(sizeof(image), digest, &other) == XIAOTAI_ERR_NOT_SUPPORTED);
    running = boot = slots;
    internal = false;
    assert(ota->begin(sizeof(image), digest, &other) == XIAOTAI_ERR_INVALID_STATE);
    internal = true;
    assert(ota->begin(0, digest, &other) != XIAOTAI_OK);
    assert(ota->begin(SLOT + 1, digest, &other) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!other && !serial);
    xiaotai_ota_t *old = begin();
    assert(ota->begin(sizeof(image), digest, &other) == XIAOTAI_ERR_BUSY && !other);
    reenter = true;
    assert(ota->write(old, 0, image, 1, WAIT) == XIAOTAI_OK);
    assert(!reenter);
    abort_error = ESP_FAIL;
    assert(ota->abort(old) != XIAOTAI_OK && active);
    abort_error = ESP_OK;
    assert(ota->abort(old) == XIAOTAI_OK && !active && boot == running);
    xiaotai_ota_t *h = begin();
    assert(ota->write(old, 0, image, 1, WAIT) != XIAOTAI_OK);
    assert(ota->abort(old) != XIAOTAI_OK && active && !written);
    assert(ota->abort(h) == XIAOTAI_OK);
}

static void test_boundaries(void)
{
    xiaotai_ota_t *other = NULL;
    assert(ota->state(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(ota->begin(sizeof(image), NULL, &other) == XIAOTAI_ERR_INVALID_ARG && !other);
    assert(ota->begin(sizeof(image), digest, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(ota->write(NULL, 0, image, 1, WAIT) == XIAOTAI_ERR_INVALID_ARG);
    assert(ota->verify(NULL, WAIT) == XIAOTAI_ERR_INVALID_ARG);
    assert(ota->stage(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(ota->abort(NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_ota_t *h = begin();
    assert(ota->write(h, 0, NULL, 1, WAIT) == XIAOTAI_ERR_INVALID_ARG && !written);
    abort_only(h);
    h = begin();
    assert(ota->write(h, 1, image, 1, WAIT) == XIAOTAI_ERR_INVALID_STATE && !written);
    abort_only(h);
    h = begin();
    assert(ota->write(h, 0, image, 0, WAIT) == XIAOTAI_ERR_INVALID_SIZE);
    abort_only(h);
    h = begin();
    assert(ota->write(h, 0, image, BLOCK + 1, WAIT) == XIAOTAI_ERR_INVALID_SIZE && !written);
    abort_only(h);
    h = begin();
    assert(ota->write(h, 0, image, BLOCK, WAIT) == XIAOTAI_OK);
    assert(ota->write(h, BLOCK, image, 4, WAIT) == XIAOTAI_ERR_INVALID_SIZE && written == BLOCK);
    abort_only(h);
    h = begin();
    assert(ota->verify(h, WAIT) != XIAOTAI_OK);
    abort_only(h);
    h = filled();
    assert(ota->stage(h) != XIAOTAI_OK && boot == running);
    assert(ota->abort(h) == XIAOTAI_OK);
}

static void test_failures(void)
{
    xiaotai_ota_t *h = filled();
    flash[BLOCK + 2] ^= 1; /* Corruption after write must be detected by readback. */
    assert(ota->verify(h, WAIT) == XIAOTAI_ERR_INVALID_CRC);
    abort_only(h);
    h = filled();
    end_error = ESP_ERR_OTA_VALIDATE_FAILED;
    assert(ota->verify(h, WAIT) == XIAOTAI_ERR_INVALID_RESPONSE);
    end_error = ESP_OK;
    abort_only(h);
    h = filled();
    assert(ota->verify(h, WAIT) == XIAOTAI_OK);
    stage_error = ESP_FAIL;
    assert(ota->stage(h) != XIAOTAI_OK);
    stage_error = ESP_OK;
    abort_only(h);
    h = begin();
    write_delay = 2000;
    assert(ota->write(h, 0, image, 1, 1) == XIAOTAI_ERR_TIMEOUT);
    write_delay = 0;
    abort_only(h);
    h = filled();
    read_delay = 2000;
    assert(ota->verify(h, 1) == XIAOTAI_ERR_TIMEOUT);
    read_delay = 0;
    abort_only(h);
}

static void test_budgets(void)
{
    xiaotai_ota_t *h = begin();
    assert(ota->write(h, 0, image, BLOCK, 0) == XIAOTAI_ERR_TIMEOUT && !written);
    abort_only(h);
    h = filled();
    assert(ota->verify(h, 0) == XIAOTAI_ERR_TIMEOUT && active && !reads);
    abort_only(h);

    h = begin();
    write_delay = (int64_t)UINT32_MAX * 1000;
    assert(ota->write(h, 0, image, BLOCK, UINT32_MAX) == XIAOTAI_OK);
    write_delay = 0;
    assert(ota->write(h, BLOCK, image + BLOCK, 3, UINT32_MAX) == XIAOTAI_OK);
    read_delay = (int64_t)UINT32_MAX * 1000;
    assert(ota->verify(h, UINT32_MAX) == XIAOTAI_OK && reads == sizeof(image));
    read_delay = 0;
    assert(ota->abort(h) == XIAOTAI_OK);
}

static void test_sdk_errors(void)
{
    xiaotai_ota_t *h = begin();
    write_error = ESP_ERR_OTA_VALIDATE_FAILED;
    assert(ota->write(h, 0, image, BLOCK, WAIT) == XIAOTAI_ERR_INVALID_RESPONSE);
    write_error = ESP_OK;
    abort_only(h);
    h = begin();
    write_error = ESP_FAIL;
    assert(ota->write(h, 0, image, BLOCK, WAIT) == XIAOTAI_FAIL);
    write_error = ESP_OK;
    abort_only(h);

    h = filled();
    end_error = ESP_FAIL;
    expect_result("end I/O", ota->verify(h, WAIT), XIAOTAI_FAIL);
    end_error = ESP_OK;
    abort_only(h);
    h = filled();
    metadata_error = ESP_FAIL;
    expect_result("metadata read", ota->verify(h, WAIT), XIAOTAI_ERR_INVALID_RESPONSE);
    metadata_error = ESP_OK;
    abort_only(h);
    h = filled();
    /* Full-slot validation succeeds using old bytes beyond the signed download. */
    image_len = sizeof(image) + 1;
    expect_result("truncated download", ota->verify(h, WAIT), XIAOTAI_ERR_INVALID_RESPONSE);
    image_len = sizeof(image);
    abort_only(h);
    h = filled();
    assert(ota->verify(h, WAIT) == XIAOTAI_OK);
    stage_error = ESP_ERR_OTA_SMALL_SEC_VER;
    expect_result("anti-rollback", ota->stage(h), XIAOTAI_ERR_NOT_ALLOWED);
    stage_error = ESP_OK;
    abort_only(h);
}

static void test_readback_errors(void)
{
    for (hash_fault = INIT_FAIL; hash_fault <= FINISH_FAIL; ++hash_fault) {
        xiaotai_ota_t *h = filled();
        assert(ota->verify(h, WAIT) == XIAOTAI_FAIL);
        abort_only(h);
    }
    hash_fault = HASH_OK;
    xiaotai_ota_t *h = filled();
    read_error = ESP_FAIL;
    assert(ota->verify(h, WAIT) == XIAOTAI_FAIL);
    abort_only(h);
    h = filled();
    read_delay = 1000;
    expect_result("read at deadline", ota->verify(h, 1), XIAOTAI_FAIL);
    read_delay = 0;
    read_error = ESP_OK;
    abort_only(h);

    finish_delay = 1000;
    h = filled();
    hash_fault = FINISH_FAIL;
    expect_result("hash at deadline", ota->verify(h, 1), XIAOTAI_FAIL);
    hash_fault = HASH_OK;
    abort_only(h);
    h = filled();
    flash[BLOCK] ^= 1;
    expect_result("CRC at deadline", ota->verify(h, 1), XIAOTAI_ERR_INVALID_CRC);
    abort_only(h);
    h = filled();
    assert(ota->verify(h, 1) == XIAOTAI_ERR_TIMEOUT);
    finish_delay = 0;
    abort_only(h);
}

static void observation_error(xiaotai_err_t expected)
{
    xiaotai_ota_observation_t out;
    memset(&out, 0xff, sizeof out);
    assert(observer->observe(&out) == expected);
    assert(!out.running_id && !out.selected_id && !out.other_id && !out.running_state && !out.other_state);
}

static void test_observe(void)
{
    xiaotai_ota_observation_t out;
    assert(observer->observe(NULL) == XIAOTAI_ERR_INVALID_ARG);
    single = true;
    observation_error(XIAOTAI_ERR_NOT_SUPPORTED);
    single = false;
    internal = false;
    observation_error(XIAOTAI_ERR_INVALID_STATE);
    internal = true;
    in_isr = true;
    observation_error(XIAOTAI_ERR_INVALID_STATE);
    in_isr = false;
    boot = slots + 2;
    observation_error(XIAOTAI_FAIL);
    boot = running;
    assert(!observer->observe(&out));
    assert(out.running_id && out.other_id && out.running_id != out.other_id && out.selected_id == out.running_id);
    assert(out.running_state == XIAOTAI_OTA_RAW_VALID && out.other_state == XIAOTAI_OTA_RAW_UNDEFINED);
    state_error = ESP_ERR_NOT_FOUND; /* SDK mmap failure despite present entries */
    assert(!observer->observe(&out) && out.running_state == XIAOTAI_OTA_RAW_READ_FAILED);
    missing[0] = missing[1] = true;
    assert(!observer->observe(&out) && out.running_state == XIAOTAI_OTA_RAW_NO_ENTRY);
    data_fault = true;
    assert(!observer->observe(&out) && out.running_state == XIAOTAI_OTA_RAW_READ_FAILED);
    data_fault = false;
    state_error = ESP_OK;
    missing[0] = missing[1] = false;
    bad_crc = true;
    assert(!observer->observe(&out) && out.other_state == XIAOTAI_OTA_RAW_READ_FAILED);
    bad_crc = false;
    states[1] = 98;
    assert(!observer->observe(&out) && out.other_state == XIAOTAI_OTA_RAW_READ_FAILED);
    states[1] = ESP_OTA_IMG_ABORTED;
    assert(!observer->observe(&out) && out.other_state == XIAOTAI_OTA_RAW_ABORTED);
    states[1] = ESP_OTA_IMG_UNDEFINED;
    states[0] = ESP_OTA_IMG_PENDING_VERIFY;
    confirm_during_read = true;
    observation_error(XIAOTAI_FAIL);
    assert(!observer->observe(&out) && out.running_state == XIAOTAI_OTA_RAW_VALID);
}

static void test_trial(bool revert)
{
    xiaotai_ota_t *other = NULL;
    /* The first install has no record for the running slot, even after stage. */
    missing[running - slots] = !revert;
    expect_state(XIAOTAI_OTA_STABLE);
    assert(ota->confirm() != XIAOTAI_OK && ota->rollback() != XIAOTAI_OK);
    xiaotai_ota_t *h = filled();
    delays = 0;
    read_delay = 3000;
    assert(ota->verify(h, WAIT) == XIAOTAI_OK && reads >= sizeof(image) && boot == running);
    assert(delays > 0);
    read_delay = 0;
    xiaotai_ota_observation_t before, after;
    boot = NULL;
    observation_error(XIAOTAI_FAIL);
    boot = running;
    assert(!observer->observe(&before) && before.selected_id == before.running_id);
    assert(before.running_state == (revert ? XIAOTAI_OTA_RAW_VALID : XIAOTAI_OTA_RAW_NO_ENTRY));
    assert(ota->stage(h) == XIAOTAI_OK && boot != running);
    missing[boot - slots] = false;
    assert(!observer->observe(&after) && after.selected_id == before.other_id);
    assert(after.running_state == before.running_state && after.other_state == XIAOTAI_OTA_RAW_NEW);
    assert(ota->abort(h) != XIAOTAI_OK && ota->stage(h) != XIAOTAI_OK);
    expect_state(XIAOTAI_OTA_PENDING);
    assert(ota->begin(sizeof(image), digest, &other) != XIAOTAI_OK);
    assert(ota->confirm() != XIAOTAI_OK && ota->rollback() != XIAOTAI_OK);

    const esp_partition_t *previous = running;
    running = boot; /* Simulate bootloader selection, never an implicit reboot. */
    state_error = ESP_OK;
    states[running - slots] = ESP_OTA_IMG_PENDING_VERIFY;
    assert(!observer->observe(&after) && after.running_id == before.other_id && after.other_id == before.running_id);
    assert(after.running_state == XIAOTAI_OTA_RAW_PENDING_VERIFY);
    expect_state(XIAOTAI_OTA_TRIAL);
    assert(ota->begin(sizeof(image), digest, &other) != XIAOTAI_OK);
    mark_error = ESP_FAIL;
    assert(ota->confirm() != XIAOTAI_OK && ota->rollback() != XIAOTAI_OK);
    mark_error = ESP_OK;
    expect_state(XIAOTAI_OTA_TRIAL);
    if (revert) {
        assert(ota->rollback() == XIAOTAI_OK && boot == previous);
        assert(!observer->observe(&after) && after.running_state == XIAOTAI_OTA_RAW_INVALID);
        expect_state(XIAOTAI_OTA_REVERTING);
        running = boot;
    } else {
        assert(ota->confirm() == XIAOTAI_OK && boot == running);
    }
    expect_state(XIAOTAI_OTA_STABLE);
}

static void test_slot_bytes(const xiaotai_ota_slot_ops_t *ops)
{
    uint32_t bytes = UINT32_MAX;
    assert(ops->slot_bytes(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(!ops->slot_bytes(&bytes) && bytes == slots[1].size && !serial);
    slots[1].size = BLOCK - 1;
    xiaotai_ota_t *h = NULL;
    assert(ota->begin(sizeof image, digest, &h) == XIAOTAI_ERR_INVALID_SIZE && !serial && !h);
    assert(!ops->slot_bytes(&bytes) && bytes == BLOCK - 1);
    slots[1].size = 0;
    assert(ops->slot_bytes(&bytes) == XIAOTAI_ERR_NOT_SUPPORTED && !bytes);
    slots[1].size = SLOT;
    single = true;
    bytes = UINT32_MAX;
    assert(ops->slot_bytes(&bytes) == XIAOTAI_ERR_NOT_SUPPORTED && !bytes);
    single = false;
    no_data = true;
    bytes = UINT32_MAX;
    assert(ops->slot_bytes(&bytes) == XIAOTAI_ERR_NOT_SUPPORTED && !bytes);
    no_data = false;
    internal = false;
    bytes = UINT32_MAX;
    assert(ops->slot_bytes(&bytes) == XIAOTAI_ERR_INVALID_STATE && !bytes);
    internal = true;
    in_isr = true;
    bytes = UINT32_MAX;
    assert(ops->slot_bytes(&bytes) == XIAOTAI_ERR_INVALID_STATE && !bytes);
    in_isr = false;
    assert(!serial && !active && boot == running);
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_OTA);
    assert(chip_check_cap(cap, XIAOTAI_CHIP_OTA, 0) == XIAOTAI_OK);
    assert(cap && cap->struct_size >= sizeof(*cap));
    assert(cap->id == XIAOTAI_CHIP_OTA && cap->limit == 4096);
    assert(cap->ops && cap->ops_size >= sizeof(xiaotai_ota_ops_t));
    assert(cap->major == XIAOTAI_OTA_API_VERSION_MAJOR && (cap->features & XIAOTAI_OTA_ROLLBACK));
    ota = cap->ops;
    assert(ota->begin && ota->write && ota->verify && ota->stage && ota->abort);
    assert(ota->state && ota->confirm && ota->rollback);
    assert(cap->minor >= 1 && (cap->features & XIAOTAI_OTA_SLOT_BYTES));
    assert(cap->ops_size >= sizeof(xiaotai_ota_slot_ops_t));
    test_slot_bytes(cap->ops);
    assert(cap->minor >= 2 && (cap->features & XIAOTAI_OTA_OBSERVE));
    assert(cap->ops_size >= sizeof(*observer));
    observer = cap->ops;
    assert(observer->observe);
    test_observe();
    test_admission_and_cancel();
    test_boundaries();
    test_failures();
    test_budgets();
    test_sdk_errors();
    test_readback_errors();
    test_trial(false);
    test_trial(true);
    return failures != 0;
}
#endif
