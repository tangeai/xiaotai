// SPDX-License-Identifier: MIT
#pragma once
// Included once by the selected digest backend after its stream_* adapters.
#include "hash_internal.h"
#include "digest_limits.h"
#include "xiaotai/port/mem.h"
#include <string.h>

struct xiaotai_hash {
    stream_context_t context;
    uint64_t bytes;
    bool poisoned;
};

static xiaotai_err_t hash_begin(xiaotai_hash_t **owner)
{
    if (!owner) return XIAOTAI_ERR_INVALID_ARG;
    if (*owner) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_hash_t *h = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*h));
    if (!h) return XIAOTAI_ERR_NO_MEM;
    xiaotai_err_t err = stream_start(&h->context);
    if (err != XIAOTAI_OK) {
        (void)stream_cancel(&h->context);
        xiaotai_mem_free(h);
        return err;
    }
    *owner = h;
    return XIAOTAI_OK;
}

// Argument errors precede handle state, then length. A failed live update
// always poisons the handle, even when no backend call was needed.
static xiaotai_err_t hash_update(xiaotai_hash_t *h, const void *data, uint32_t bytes)
{
    if (!data && bytes) {
        if (h) h->poisoned = true;
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (!h || h->poisoned) return XIAOTAI_ERR_INVALID_STATE;
    if (!bytes) return XIAOTAI_OK;
    if (bytes > HASH_UPDATE_LIMIT || !digest_length_fits(bytes, h->bytes)) {
        h->poisoned = true;
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    xiaotai_err_t err = stream_append(&h->context, data, bytes);
    if (err == XIAOTAI_OK) h->bytes += bytes;
    else h->poisoned = true;
    return err;
}

static xiaotai_err_t hash_abort(xiaotai_hash_t **owner)
{
    if (!owner) return XIAOTAI_ERR_INVALID_ARG;
    if (!*owner) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t err = stream_cancel(&(*owner)->context);
    xiaotai_mem_free(*owner);
    *owner = NULL;
    return err;
}

static xiaotai_err_t hash_finish(xiaotai_hash_t **owner, uint8_t *out)
{
    xiaotai_err_t err;
    if (!owner || !out) err = XIAOTAI_ERR_INVALID_ARG;
    else if (!*owner || (*owner)->poisoned) err = XIAOTAI_ERR_INVALID_STATE;
    else err = stream_finish(&(*owner)->context, out);

    if (err != XIAOTAI_OK) {
        if (out) memset(out, 0, XIAOTAI_SHA256_BYTES);
        if (owner && *owner) (void)hash_abort(owner);
        return err;
    }
    xiaotai_mem_free(*owner);
    *owner = NULL;
    return XIAOTAI_OK;
}

const xiaotai_hash_ops_t bus_hash = {hash_begin, hash_update, hash_finish, hash_abort};
