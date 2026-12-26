// SPDX-License-Identifier: MIT
#include "xiaotai/ota_writer.h"
#include "xiaotai/port/kv.h"
#include "xiaotai/port/ota.h"

#include <assert.h>
#include <stdbool.h>
#include <string.h>

static const xiaotai_ota_writer_t *writer;
static const xiaotai_ota_image_t image = {.image_bytes = 6, .sha256 = {1, 2, 3, [31] = 7}};
static const uint8_t data[6] = {1, 2, 3, 4, 5, 6};

/* Reuse the very same backend address across transactions. The backend
 * deliberately does not enforce phases or latch failures for the adapter. */
static struct xiaotai_ota { bool live; } slot;
static uint32_t capacity = 8, state, accepted, budget;
static int starts, calls, aborts;
static bool reenter;
static xiaotai_err_t slot_err, state_err, begin_err, io_err, abort_err;

static xiaotai_err_t get_capacity(uint32_t *out)
{
    *out = capacity;
    return slot_err;
}

static xiaotai_err_t get_state(uint32_t *out)
{
    *out = state;
    return state_err;
}

static xiaotai_err_t start(uint32_t size, const uint8_t sha[32], xiaotai_ota_t **out)
{
    assert(!slot.live && size == image.image_bytes && !memcmp(sha, image.sha256, 32));
    if (reenter) {
        reenter = false;
        xiaotai_ota_txn_t *other = NULL;
        assert(writer->begin(&image, &other) == XIAOTAI_ERR_BUSY && !other);
    }
    ++starts;
    accepted = 0;
    slot.live = begin_err == XIAOTAI_OK;
    *out = slot.live ? &slot : NULL;
    return begin_err;
}

static xiaotai_err_t put(xiaotai_ota_t *handle, uint32_t offset, const uint8_t *buf,
                         uint32_t size, uint32_t timeout)
{
    assert(handle == &slot && slot.live && offset == accepted && size && size <= 4);
    assert(size <= sizeof(data) - offset && buf == data + offset);
    ++calls;
    budget = timeout;
    if (!io_err) accepted += size;
    return io_err;
}

static xiaotai_err_t check(xiaotai_ota_t *handle, uint32_t timeout)
{
    assert(handle == &slot && slot.live && accepted == sizeof(data));
    ++calls;
    budget = timeout;
    return io_err;
}

static xiaotai_err_t select_boot(xiaotai_ota_t *handle)
{
    assert(handle == &slot && slot.live);
    ++calls;
    if (!io_err) slot.live = false;
    return io_err;
}

static xiaotai_err_t cancel(xiaotai_ota_t *handle)
{
    assert(handle == &slot && slot.live);
    ++aborts;
    if (!abort_err) slot.live = false;
    return abort_err;
}

static xiaotai_err_t forbidden(void)
{
    assert(false);
    return XIAOTAI_FAIL;
}

static const xiaotai_ota_ops_t v1 = {
    start, put, check, select_boot, cancel, get_state, forbidden, forbidden
};
static xiaotai_ota_slot_ops_t ops;
static xiaotai_chip_cap_t cap;
static bool registered;
static xiaotai_chip_cap_t protocol = {.struct_size = sizeof(protocol), .id = XIAOTAI_CHIP_DISCOVERY, .major = 1};

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    if (id == XIAOTAI_CHIP_DISCOVERY) return &protocol;
    assert(id == XIAOTAI_CHIP_OTA);
    return registered ? &cap : NULL;
}

static void unavailable(xiaotai_err_t error)
{
    xiaotai_ota_writer_caps_t limits = {77, 88};
    xiaotai_ota_txn_t *txn = (void *)&slot;
    assert(writer->query(&limits) == error);
    assert(!limits.max_image_bytes && !limits.max_chunk_bytes);
    assert(writer->begin(&image, &txn) == error && !txn && !starts);
}

static void discovery(void)
{
    const xiaotai_chip_cap_t full = {
        .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_OTA, .major = 1, .minor = 1,
        .features = XIAOTAI_OTA_ROLLBACK | XIAOTAI_OTA_SLOT_BYTES,
        .limit = 4, .ops_size = sizeof(ops), .ops = &ops
    };
    ops = (xiaotai_ota_slot_ops_t){v1, get_capacity};
    cap = full;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    registered = true;
    protocol.major = 2;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    protocol.major = 1;
    reenter = true;
    cap.struct_size--;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    cap = full;
    cap.id = XIAOTAI_CHIP_SLEEP;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    cap = full;
    cap.major++;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    cap = full;
    cap.ops = NULL;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    cap.ops = &v1;
    cap.ops_size = sizeof(v1);
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    cap = full;
    cap.ops_size--;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    cap = full;
    cap.minor = 0;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    cap = full;
    cap.features = XIAOTAI_OTA_ROLLBACK;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = XIAOTAI_OTA_SLOT_BYTES;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    cap = full;
    cap.limit = 0;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    cap = full;
    ops.ota.rollback = NULL;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    ops.ota = v1;
    ops.slot_bytes = NULL;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    ops.slot_bytes = get_capacity;
    slot_err = XIAOTAI_ERR_TIMEOUT;
    unavailable(slot_err);
    slot_err = XIAOTAI_OK;
    capacity = 0;
    unavailable(XIAOTAI_ERR_NOT_SUPPORTED);
    capacity = 8;
    xiaotai_ota_writer_caps_t limits;
    assert(writer->query(&limits) == XIAOTAI_OK);
    assert(limits.max_image_bytes == 8 && limits.max_chunk_bytes == 4 && !starts);
}

static void admission(void)
{
    xiaotai_ota_txn_t *txn = (void *)&slot;
    assert(writer->query(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(writer->begin(&image, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(writer->begin(NULL, &txn) == XIAOTAI_ERR_INVALID_ARG && !txn);
    assert(writer->begin(&(xiaotai_ota_image_t){0}, &txn) == XIAOTAI_ERR_INVALID_SIZE && !txn);
    capacity = 5;
    assert(writer->begin(&image, &txn) == XIAOTAI_ERR_INVALID_SIZE && !txn);
    capacity = 6;
    for (state = XIAOTAI_OTA_PENDING; state <= XIAOTAI_OTA_REVERTING; ++state)
        assert(writer->begin(&image, &txn) == XIAOTAI_ERR_INVALID_STATE && !txn);
    state = XIAOTAI_OTA_STABLE;
    state_err = XIAOTAI_FAIL;
    assert(writer->begin(&image, &txn) == state_err && !txn && !starts);
    state_err = XIAOTAI_OK;
    begin_err = XIAOTAI_ERR_TIMEOUT;
    assert(writer->begin(&image, &txn) == begin_err && !txn && starts == 1);
    begin_err = XIAOTAI_OK;
    assert(writer->write(NULL, 0, data, 1, 1) == XIAOTAI_ERR_INVALID_ARG);
    assert(writer->verify(NULL, 1) == XIAOTAI_ERR_INVALID_ARG);
    assert(writer->stage(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(writer->abort(NULL) == XIAOTAI_ERR_INVALID_ARG);
}

static xiaotai_ota_txn_t *open_txn(void)
{
    xiaotai_ota_txn_t *txn = NULL;
    xiaotai_ota_image_t input = image;
    assert(writer->begin(&input, &txn) == XIAOTAI_OK && txn);
    memset(&input, 0, sizeof(input));
    xiaotai_ota_txn_t *other = txn;
    assert(writer->begin(&image, &other) == XIAOTAI_ERR_BUSY && !other);
    return txn;
}

static void fill(xiaotai_ota_txn_t *txn)
{
    assert(writer->write(txn, 0, data, 4, UINT32_MAX) == XIAOTAI_OK && budget == UINT32_MAX);
    assert(writer->write(txn, 4, data + 4, 2, 17) == XIAOTAI_OK && budget == 17);
}

static void rejected(xiaotai_ota_txn_t *txn)
{
    int before = calls;
    assert(writer->write(txn, 0, data, 1, 1) == XIAOTAI_ERR_INVALID_STATE);
    assert(writer->verify(txn, 1) == XIAOTAI_ERR_INVALID_STATE);
    assert(writer->stage(txn) == XIAOTAI_ERR_INVALID_STATE);
    assert(calls == before);
}

static void cleanup(xiaotai_ota_txn_t *txn)
{
    rejected(txn);
    int before = aborts;
    assert(writer->abort(txn) == XIAOTAI_OK && aborts == before + 1);
    assert(writer->abort(txn) == XIAOTAI_ERR_INVALID_STATE);
}

static void bad_sequence(void)
{
    xiaotai_ota_txn_t *t = open_txn();
    assert(writer->write(t, 0, NULL, 2, 1) == XIAOTAI_ERR_INVALID_ARG);
    cleanup(t);
    t = open_txn();
    assert(writer->write(t, 0, data, 0, 1) == XIAOTAI_ERR_INVALID_SIZE);
    cleanup(t);
    t = open_txn();
    assert(writer->write(t, 0, data, 5, 1) == XIAOTAI_ERR_INVALID_SIZE);
    cleanup(t);
    t = open_txn();
    assert(writer->write(t, 1, data, 1, 1) == XIAOTAI_ERR_INVALID_STATE);
    cleanup(t);
    t = open_txn();
    assert(writer->write(t, 0, data, 4, 1) == XIAOTAI_OK);
    assert(writer->write(t, 0, data, 1, 1) == XIAOTAI_ERR_INVALID_STATE);
    cleanup(t);
    t = open_txn();
    assert(writer->write(t, 0, data, 4, 1) == XIAOTAI_OK);
    assert(writer->write(t, 4, data + 4, 3, 1) == XIAOTAI_ERR_INVALID_SIZE);
    cleanup(t);
    t = open_txn();
    assert(writer->verify(t, 1) == XIAOTAI_ERR_INVALID_STATE);
    cleanup(t);
    t = open_txn();
    fill(t);
    assert(writer->stage(t) == XIAOTAI_ERR_INVALID_STATE);
    cleanup(t);
    t = open_txn();
    fill(t);
    assert(writer->verify(t, 1) == XIAOTAI_OK);
    assert(writer->write(t, 6, data, 1, 1) == XIAOTAI_ERR_INVALID_STATE);
    cleanup(t);
    t = open_txn();
    fill(t);
    assert(writer->verify(t, 1) == XIAOTAI_OK);
    assert(writer->verify(t, 1) == XIAOTAI_ERR_INVALID_STATE);
    cleanup(t);
}

static void failures(void)
{
    xiaotai_ota_txn_t *t = open_txn();
    io_err = XIAOTAI_ERR_TIMEOUT;
    assert(writer->write(t, 0, data, 1, 0) == io_err && budget == 0);
    io_err = XIAOTAI_OK;
    cleanup(t);
    t = open_txn();
    fill(t);
    io_err = XIAOTAI_ERR_TIMEOUT;
    assert(writer->verify(t, 0) == io_err && budget == 0);
    io_err = XIAOTAI_OK;
    cleanup(t);
    t = open_txn();
    fill(t);
    io_err = XIAOTAI_ERR_INVALID_CRC;
    assert(writer->verify(t, 31) == io_err && budget == 31);
    io_err = XIAOTAI_OK;
    cleanup(t);
    t = open_txn();
    fill(t);
    assert(writer->verify(t, 1) == XIAOTAI_OK);
    io_err = XIAOTAI_FAIL;
    assert(writer->stage(t) == io_err);
    io_err = XIAOTAI_OK;
    cleanup(t);
    t = open_txn();
    abort_err = XIAOTAI_ERR_TIMEOUT;
    assert(writer->abort(t) == abort_err && slot.live);
    xiaotai_ota_txn_t *other = t;
    assert(writer->begin(&image, &other) == XIAOTAI_ERR_BUSY && !other);
    abort_err = XIAOTAI_OK;
    cleanup(t);
}

static xiaotai_ota_observation_t observed;
static uint8_t record[64];
static size_t used;
static unsigned reads, updates, erases;
static bool fail_read, fail_write, fail_erase;

static xiaotai_err_t observe(xiaotai_ota_observation_t *out)
{
    *out = observed;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_get_blob_strict(const char *ns, const char *key, void *out, size_t *size, uint32_t ms)
{
    assert(ns && key && out && size && ms);
    ++reads;
    if (fail_read) return XIAOTAI_ERR_TIMEOUT;
    if (!used) return XIAOTAI_ERR_NOT_FOUND;
    assert(*size >= used);
    memcpy(out, record, used);
    *size = used;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_commit(const char *ns, const xiaotai_kv_op_t *op, size_t count, uint32_t ms)
{
    assert(ns && op && count == 1 && ms && op->kind == XIAOTAI_KV_OP_SET);
    assert(op->size == 40 && op->key && op->data);
    ++updates;
    if (fail_write) return XIAOTAI_FAIL;
    memcpy(record, op->data, op->size);
    used = op->size;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_kv_erase(const char *ns, const char *key, uint32_t ms)
{
    assert(ns && key && ms);
    ++erases;
    if (fail_erase) return XIAOTAI_FAIL;
    used = 0;
    return XIAOTAI_OK;
}

static void boot_observation(const char *test)
{
    const xiaotai_ota_release_t old = {"3.0.1", 1}, next = {"3.0.2", 2};
    const xiaotai_ota_observer_t *observer = xiaotai_hal_ota_observer();
    assert(observer && observer->read && observer->record);
    xiaotai_ota_observe_ops_t table = {{v1, get_capacity}, observe};
    registered = true;
    cap = (xiaotai_chip_cap_t){sizeof cap, XIAOTAI_CHIP_OTA, 1, 2, 0,
        XIAOTAI_OTA_ROLLBACK | XIAOTAI_OTA_SLOT_BYTES, 4, sizeof table, &table};
    assert(observer->read(NULL) == XIAOTAI_OTA_BOOT_UNKNOWN);
    assert(observer->read(&old) == XIAOTAI_OTA_BOOT_UNSUPPORTED);
    cap.features |= XIAOTAI_OTA_OBSERVE;
    --cap.ops_size;
    assert(observer->read(&old) == XIAOTAI_OTA_BOOT_UNSUPPORTED);
    ++cap.ops_size;
    observed = (xiaotai_ota_observation_t){1, 1, 2, XIAOTAI_OTA_RAW_VALID, XIAOTAI_OTA_RAW_ABORTED};
    assert(observer->read(&old) == XIAOTAI_OTA_BOOT_NORMAL);
    fail_read = true;
    assert(observer->read(&old) == XIAOTAI_OTA_BOOT_UNKNOWN);
    fail_read = false;
    xiaotai_ota_txn_t *txn = open_txn();
    assert(observer->record(txn, &next) == XIAOTAI_ERR_INVALID_STATE);
    fill(txn);
    assert(writer->verify(txn, 20) == XIAOTAI_OK);
    assert(observer->record(txn, NULL) == XIAOTAI_ERR_INVALID_ARG);
    fail_write = !strcmp(test, "missing");
    assert(observer->record(txn, &next) == (fail_write ? XIAOTAI_FAIL : XIAOTAI_OK));
    assert(observer->record(txn, &next) == XIAOTAI_ERR_INVALID_STATE && updates == 1);
    assert(writer->stage(txn) == XIAOTAI_OK);
    assert(observer->record(txn, &next) == XIAOTAI_ERR_INVALID_STATE);
    /* The old slot's rejection alone cannot prove a new rollback. */
    if (!strcmp(test, "prepared")) {
        assert(observer->read(&old) == XIAOTAI_OTA_BOOT_UNKNOWN);
        return;
    }
    observed = (xiaotai_ota_observation_t){2, 2, 1, XIAOTAI_OTA_RAW_PENDING_VERIFY, XIAOTAI_OTA_RAW_VALID};
    if (!strcmp(test, "stale")) {
        observed.running_state = XIAOTAI_OTA_RAW_VALID;
        assert(observer->read(&next) == XIAOTAI_OTA_BOOT_UNKNOWN);
        return;
    }
    assert(observer->read(&next) == XIAOTAI_OTA_BOOT_TRIAL_PENDING);
    /* A failed confirmation leaves no transition and does not rewrite the marker. */
    assert(observer->read(&next) == XIAOTAI_OTA_BOOT_TRIAL_PENDING);
    if (fail_write) {
        observed.running_state = XIAOTAI_OTA_RAW_VALID;
        assert(observer->read(&next) == XIAOTAI_OTA_BOOT_NORMAL && !used);
        return;
    }
    assert(updates == 2 && used && !erases);
    const bool rolled = !strcmp(test, "rollback");
    if (rolled)
        observed = (xiaotai_ota_observation_t){1, 1, 2, XIAOTAI_OTA_RAW_VALID, XIAOTAI_OTA_RAW_ABORTED};
    else observed.running_state = XIAOTAI_OTA_RAW_VALID;
    fail_erase = !strcmp(test, "cleanup");
    const xiaotai_ota_release_t *running = rolled ? &old : &next;
    if (fail_erase) {
        assert(observer->read(running) == XIAOTAI_OTA_BOOT_UNKNOWN && used);
        return;
    }
    const xiaotai_ota_boot_result_t result = rolled ? XIAOTAI_OTA_BOOT_ROLLED_BACK :
                                                      XIAOTAI_OTA_BOOT_TRIAL_CONFIRMED;
    assert(observer->read(running) == result && !used && erases == 1);
    const unsigned before = reads;
    assert(observer->read(running) == result && reads == before && erases == 1);
}

int main(int argc, char **argv)
{
    writer = xiaotai_hal_ota_writer();
    assert(writer);
    if (argc == 2) {
        boot_observation(argv[1]);
        return 0;
    }
    discovery();
    admission();
    bad_sequence();
    failures();
    xiaotai_ota_txn_t *old = open_txn();
    assert(writer->abort(old) == XIAOTAI_OK);
    xiaotai_ota_txn_t *first = old;
    for (unsigned i = 0; i < 100; ++i) {
        xiaotai_ota_txn_t *t = open_txn();
        rejected(first);
        rejected(old);
        assert(writer->abort(old) == XIAOTAI_ERR_INVALID_STATE);
        fill(t);
        assert(writer->verify(t, 7) == XIAOTAI_OK && budget == 7);
        assert(writer->stage(t) == XIAOTAI_OK && !slot.live);
        rejected(t);
        old = t;
    }
    return 0;
}
