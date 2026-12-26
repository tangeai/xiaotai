// SPDX-License-Identifier: MIT
#include "ota_writer_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/ota.h"

extern const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

/* One serialized worker. Public handles are identity tokens, never storage
 * addresses: a port may reuse its handle immediately after stage or abort. */
static uintptr_t generation;
static atomic_bool reserved;
static struct {
    xiaotai_ota_txn_t *token;
    const xiaotai_ota_ops_t *ops;
    xiaotai_ota_t *handle;
    xiaotai_ota_image_t image;
    uint32_t limit, written;
    bool noted;
    enum { WRITING, VERIFIED, ABORT_ONLY } phase;
} active;

static xiaotai_err_t discover(xiaotai_ota_writer_caps_t *out, const xiaotai_ota_ops_t **ops)
{
    *out = (xiaotai_ota_writer_caps_t){0};
    const xiaotai_chip_cap_t *protocol = xiaotai_chip_query(XIAOTAI_CHIP_DISCOVERY);
    if (!protocol || protocol->struct_size < sizeof *protocol || protocol->id != XIAOTAI_CHIP_DISCOVERY ||
        protocol->major != XIAOTAI_CHIP_API_VERSION_MAJOR)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const uint32_t required = XIAOTAI_OTA_ROLLBACK | XIAOTAI_OTA_SLOT_BYTES;
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_OTA);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_OTA ||
        cap->major != XIAOTAI_OTA_API_VERSION_MAJOR || cap->minor < 1 ||
        (cap->features & required) != required || !cap->limit || !cap->ops ||
        cap->ops_size < sizeof(xiaotai_ota_slot_ops_t)) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    const xiaotai_ota_slot_ops_t *table = cap->ops;
    const xiaotai_ota_ops_t *ota = &table->ota;
    if (!table->slot_bytes || !ota->begin || !ota->write || !ota->verify || !ota->stage ||
        !ota->abort || !ota->state || !ota->confirm || !ota->rollback) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    uint32_t capacity = 0;
    xiaotai_err_t err = table->slot_bytes(&capacity);
    if (err != XIAOTAI_OK) return err;
    if (!capacity) return XIAOTAI_ERR_NOT_SUPPORTED;
    out->max_image_bytes = capacity;
    out->max_chunk_bytes = cap->limit;
    *ops = ota;
    return XIAOTAI_OK;
}

static xiaotai_err_t writer_query(xiaotai_ota_writer_caps_t *out)
{
    const xiaotai_ota_ops_t *ops;
    return out ? discover(out, &ops) : XIAOTAI_ERR_INVALID_ARG;
}

static xiaotai_err_t open_slot(const xiaotai_ota_image_t *image, xiaotai_ota_txn_t **out)
{
    if (!image->image_bytes) return XIAOTAI_ERR_INVALID_SIZE;
    if (generation == UINTPTR_MAX) return XIAOTAI_ERR_NO_MEM; /* Never wrap to a stale token. */

    xiaotai_ota_writer_caps_t caps;
    const xiaotai_ota_ops_t *ops;
    xiaotai_err_t err = discover(&caps, &ops);
    if (err != XIAOTAI_OK) return err;
    uint32_t state = UINT32_MAX;
    err = ops->state(&state);
    if (err != XIAOTAI_OK) return err;
    if (state != XIAOTAI_OTA_STABLE) return XIAOTAI_ERR_INVALID_STATE;
    if (image->image_bytes > caps.max_image_bytes) return XIAOTAI_ERR_INVALID_SIZE;

    active.image = *image;
    xiaotai_ota_t *handle = NULL;
    err = ops->begin(active.image.image_bytes, active.image.sha256, &handle);
    if (err != XIAOTAI_OK) return err; /* The port publishes ownership only on success. */
    if (!handle) return XIAOTAI_ERR_INVALID_RESPONSE;

    active.handle = handle;
    active.ops = ops;
    active.limit = caps.max_chunk_bytes;
    active.written = 0;
    active.noted = false;
    active.phase = WRITING;
    active.token = (xiaotai_ota_txn_t *)(++generation);
    *out = active.token;
    return XIAOTAI_OK;
}

static xiaotai_err_t writer_begin(const xiaotai_ota_image_t *image, xiaotai_ota_txn_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!image) return XIAOTAI_ERR_INVALID_ARG;
    /* Reserve before discovery or any potentially blocking backend call. */
    if (atomic_exchange(&reserved, true)) return XIAOTAI_ERR_BUSY;
    const xiaotai_err_t err = open_slot(image, out);
    if (err) atomic_store(&reserved, false);
    return err;
}

static xiaotai_err_t writer_write(xiaotai_ota_txn_t *txn, uint32_t offset, const uint8_t *data,
                                  uint32_t bytes, uint32_t timeout_ms)
{
    if (!txn) return XIAOTAI_ERR_INVALID_ARG;
    if (txn != active.token || active.phase == ABORT_ONLY) return XIAOTAI_ERR_INVALID_STATE;
    /* Fail closed, including local argument/sequence errors. */
    bool writable = active.phase == WRITING;
    active.phase = ABORT_ONLY;
    if (!data) return XIAOTAI_ERR_INVALID_ARG;
    if (!writable || offset != active.written) return XIAOTAI_ERR_INVALID_STATE;
    if (!bytes || bytes > active.limit || bytes > active.image.image_bytes - active.written)
        return XIAOTAI_ERR_INVALID_SIZE;

    xiaotai_err_t err = active.ops->write(active.handle, offset, data, bytes, timeout_ms);
    if (err == XIAOTAI_OK) {
        active.written += bytes;
        active.phase = WRITING;
    }
    return err;
}

static xiaotai_err_t writer_verify(xiaotai_ota_txn_t *txn, uint32_t timeout_ms)
{
    if (!txn) return XIAOTAI_ERR_INVALID_ARG;
    if (txn != active.token) return XIAOTAI_ERR_INVALID_STATE;
    bool complete = active.phase == WRITING && active.written == active.image.image_bytes;
    active.phase = ABORT_ONLY;
    if (!complete) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t err = active.ops->verify(active.handle, timeout_ms);
    if (err == XIAOTAI_OK) active.phase = VERIFIED;
    return err;
}

bool ota_writer_claim_note(xiaotai_ota_txn_t *txn)
{
    if (!txn || txn != active.token || active.phase != VERIFIED || active.noted) return false;
    active.noted = true;
    return true;
}

static xiaotai_err_t finish(xiaotai_ota_txn_t *txn, bool stage)
{
    if (!txn) return XIAOTAI_ERR_INVALID_ARG;
    if (txn != active.token) return XIAOTAI_ERR_INVALID_STATE;
    bool verified = active.phase == VERIFIED;
    active.phase = ABORT_ONLY;
    if (stage && !verified) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t err = stage ? active.ops->stage(active.handle) : active.ops->abort(active.handle);
    if (err == XIAOTAI_OK) {
        active.token = NULL;
        active.handle = NULL;
        atomic_store(&reserved, false);
    }
    return err;
}

static xiaotai_err_t writer_stage(xiaotai_ota_txn_t *txn)
{
    return finish(txn, true);
}

static xiaotai_err_t writer_abort(xiaotai_ota_txn_t *txn)
{
    return finish(txn, false);
}

const xiaotai_ota_writer_t *xiaotai_hal_ota_writer(void)
{
    static const xiaotai_ota_writer_t writer = {
        .query = writer_query,
        .begin = writer_begin,
        .write = writer_write,
        .verify = writer_verify,
        .stage = writer_stage,
        .abort = writer_abort,
    };
    return &writer;
}
