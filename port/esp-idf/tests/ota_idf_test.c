// SPDX-License-Identifier: MIT
#include <assert.h>
#include <string.h>
#include "esp_memory_utils.h"
#include "esp_ota_ops.h"
#include "psa/crypto.h"
#include "../include/bus_idf.h"
#include "bus_internal.h"
#include "xiaotai/port/ota.h"

/* Unrelated entries referenced by the real chip registry. */
const xiaotai_gpio_ops_t bus_gpio = {0};
const xiaotai_kv_ro_ops_t bus_kv_ro = {0};
const xiaotai_pwm_ops_t bus_pwm = {0};
const xiaotai_i2c_ops_t bus_i2c = {0};
const xiaotai_spi_ops_t bus_spi = {0};

enum { BLOCK = 4096, SLOT = 8192, WAIT = 100 };
static const uint8_t image[BLOCK + 3] = {0xe9, [BLOCK + 2] = 42};
static const uint8_t digest[32] = {
    0x63, 0x93, 0x08, 0x59, 0x6e, 0x6e, 0x3a, 0x48, 0x39, 0x8e, 0x34, 0x86, 0xcb, 0xc9, 0xc4, 0xc3,
    0xd4, 0x8d, 0x62, 0xb3, 0x1b, 0x4b, 0x58, 0x58, 0xc1, 0x03, 0x94, 0xca, 0x2e, 0x74, 0x43, 0xcc,
};
static const esp_partition_t slots[] = {
    {ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, 0x10000, SLOT, "ota_0"},
    {ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, 0x20000, SLOT, "ota_1"},
    {ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, 0xd000, 8192, "otadata"},
};
static const esp_partition_t *running = slots, *boot = slots;
static esp_ota_img_states_t states[] = {ESP_OTA_IMG_VALID, ESP_OTA_IMG_UNDEFINED};
static bool single, internal = true, active, validated;
static esp_err_t end_error, stage_error, mark_error, abort_error;
static esp_ota_handle_t serial;
static uint8_t flash[SLOT];
static size_t written, reads;
static int64_t now, write_delay, read_delay;
static const xiaotai_ota_ops_t *ota;

int64_t xiaotai_time_us(void) { return now; }
bool esp_ptr_internal(const void *p) { return p && internal; }
const esp_partition_t *esp_ota_get_running_partition(void) { return running; }
const esp_partition_t *esp_ota_get_boot_partition(void) { return boot; }

const esp_partition_t *esp_partition_find_first(esp_partition_type_t type,
                                                 esp_partition_subtype_t subtype, const char *label)
{
    for (unsigned i = 0; i < 3; ++i) {
        const esp_partition_t *p = &slots[i];
        if (single && i == 1)
            continue;
        if (p->type == type && (subtype == ESP_PARTITION_SUBTYPE_ANY || p->subtype == subtype) &&
            (!label || !strcmp(label, p->label)))
            return p;
    }
    return NULL;
}

const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *start)
{
    return !single && (start ? start : running) == slots ? slots + 1 : slots;
}

esp_err_t esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *state)
{
    assert(p == slots || p == slots + 1);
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

esp_err_t esp_ota_abort(esp_ota_handle_t handle)
{
    assert(internal && active && handle == serial);
    if (!abort_error)
        active = false;
    return abort_error;
}

esp_err_t esp_partition_read(const esp_partition_t *p, size_t offset, void *out, size_t size)
{
    assert(internal && p == esp_ota_get_next_update_partition(NULL));
    assert(offset <= SLOT && size <= SLOT - offset);
    memcpy(out, flash + offset, size);
    reads += size;
    now += read_delay;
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
psa_status_t psa_crypto_init(void) { return PSA_SUCCESS; }
psa_status_t psa_hash_setup(psa_hash_operation_t *op, psa_algorithm_t alg)
{
    assert(alg == PSA_ALG_SHA_256);
    *op = (psa_hash_operation_t){0};
    return PSA_SUCCESS;
}

psa_status_t psa_hash_update(psa_hash_operation_t *op, const uint8_t *data, size_t size)
{
    assert(size <= sizeof(image) - op->bytes);
    op->mismatch |= memcmp(data, image + op->bytes, size) != 0;
    op->bytes += size;
    return PSA_SUCCESS;
}

psa_status_t psa_hash_finish(psa_hash_operation_t *op, uint8_t *out, size_t size, size_t *length)
{
    assert(op->bytes == sizeof(image) && size >= sizeof(digest));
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
    single = true;
    assert(ota->begin(sizeof(image), digest, &other) == XIAOTAI_ERR_NOT_SUPPORTED);
    single = false;
    internal = false;
    assert(ota->begin(sizeof(image), digest, &other) == XIAOTAI_ERR_INVALID_STATE);
    internal = true;
    assert(ota->begin(0, digest, &other) != XIAOTAI_OK);
    assert(ota->begin(SLOT + 1, digest, &other) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!other && !serial);
    xiaotai_ota_t *old = begin();
    assert(ota->begin(sizeof(image), digest, &other) != XIAOTAI_OK && !other);
    assert(ota->write(old, 0, image, 1, WAIT) == XIAOTAI_OK);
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
    xiaotai_ota_t *h = begin();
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

static void test_trial(bool revert)
{
    xiaotai_ota_t *other = NULL;
    expect_state(XIAOTAI_OTA_STABLE);
    assert(ota->confirm() != XIAOTAI_OK && ota->rollback() != XIAOTAI_OK);
    xiaotai_ota_t *h = filled();
    assert(ota->verify(h, WAIT) == XIAOTAI_OK && reads >= sizeof(image) && boot == running);
    assert(ota->stage(h) == XIAOTAI_OK && boot != running);
    assert(ota->abort(h) != XIAOTAI_OK && ota->stage(h) != XIAOTAI_OK);
    expect_state(XIAOTAI_OTA_PENDING);
    assert(ota->begin(sizeof(image), digest, &other) != XIAOTAI_OK);
    assert(ota->confirm() != XIAOTAI_OK && ota->rollback() != XIAOTAI_OK);

    const esp_partition_t *previous = running;
    running = boot; /* Simulate bootloader selection, never an implicit reboot. */
    states[running - slots] = ESP_OTA_IMG_PENDING_VERIFY;
    expect_state(XIAOTAI_OTA_TRIAL);
    assert(ota->begin(sizeof(image), digest, &other) != XIAOTAI_OK);
    mark_error = ESP_FAIL;
    assert(ota->confirm() != XIAOTAI_OK && ota->rollback() != XIAOTAI_OK);
    mark_error = ESP_OK;
    expect_state(XIAOTAI_OTA_TRIAL);
    if (revert) {
        assert(ota->rollback() == XIAOTAI_OK && boot == previous);
        expect_state(XIAOTAI_OTA_REVERTING);
        running = boot;
    } else {
        assert(ota->confirm() == XIAOTAI_OK && boot == running);
    }
    expect_state(XIAOTAI_OTA_STABLE);
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_OTA);
    assert(cap && cap->struct_size >= sizeof(*cap));
    assert(cap->id == XIAOTAI_CHIP_OTA && cap->limit == 4096);
    assert(cap->ops && cap->ops_size >= sizeof(xiaotai_ota_ops_t));
    assert(cap->major == XIAOTAI_OTA_API_VERSION_MAJOR && (cap->features & XIAOTAI_OTA_ROLLBACK));
    ota = cap->ops;
    assert(ota->begin && ota->write && ota->verify && ota->stage && ota->abort);
    assert(ota->state && ota->confirm && ota->rollback);
    test_admission_and_cancel();
    test_boundaries();
    test_failures();
    test_trial(false);
    test_trial(true);
    return 0;
}
