// SPDX-License-Identifier: MIT
#include "bus_host.h"
#include "xiaotai/port/hash.h"
#include "xiaotai_mem_host.h"
#include <assert.h>
#include <string.h>

static const xiaotai_hash_ops_t *ops;

static void vectors(uint32_t limit)
{
    static const uint8_t empty[] = {
        0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,0x9a,0xfb,0xf4,0xc8,0x99,0x6f,0xb9,0x24,
        0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55};
    static const uint8_t abc[] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad};
    uint8_t out[XIAOTAI_SHA256_BYTES], expected[sizeof(out)];
    xiaotai_hash_t *h = NULL, *other = NULL;
    assert(ops->begin(&h) == XIAOTAI_OK && h);
    assert(ops->begin(&h) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops->update(h, "a", 1) == XIAOTAI_OK);
    assert(ops->begin(&other) == XIAOTAI_OK && other);
    assert(ops->finish(&other, out) == XIAOTAI_OK && !other);
    assert(!memcmp(out, empty, sizeof(out)));
    assert(ops->update(h, NULL, 0) == XIAOTAI_OK);
    assert(ops->update(h, "bc", 2) == XIAOTAI_OK);
    assert(ops->finish(&h, out) == XIAOTAI_OK && !h);
    assert(!memcmp(out, abc, sizeof(out)));

    uint8_t data[8193];
    for (size_t i = 0; i < sizeof(data); ++i) data[i] = (uint8_t)i;
    assert(xiaotai_sha256(data, sizeof(data), expected) == XIAOTAI_OK);
    assert(ops->begin(&h) == XIAOTAI_OK);
    uint32_t allocations = xiaotai_mem_host_allocations();
    for (uint32_t offset = 0; offset < sizeof(data);) {
        uint32_t part = sizeof(data) - offset;
        if (part > limit) part = limit;
        assert(ops->update(h, data + offset, part) == XIAOTAI_OK);
        offset += part;
    }
    assert(xiaotai_mem_host_allocations() == allocations);
    assert(ops->finish(&h, out) == XIAOTAI_OK && !h);
    assert(!memcmp(out, expected, sizeof(out)));
}

static void failed_finish(xiaotai_hash_t **owner, xiaotai_err_t error)
{
    uint8_t out[XIAOTAI_SHA256_BYTES], zero[sizeof(out)] = {0};
    memset(out, 0xa5, sizeof(out));
    assert(ops->finish(owner, out) == error);
    assert(!owner || !*owner);
    assert(!memcmp(out, zero, sizeof(out)));
}

static void errors(uint32_t limit)
{
    xiaotai_hash_t *h = NULL;
    assert(ops->begin(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->abort(NULL) == XIAOTAI_ERR_INVALID_ARG);
    failed_finish(NULL, XIAOTAI_ERR_INVALID_ARG);
    assert(ops->update(NULL, NULL, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops->update(NULL, NULL, 1) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->finish(&h, NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_mem_host_fail_nth(1);
    assert(ops->begin(&h) == XIAOTAI_ERR_NO_MEM && !h);
    assert(ops->begin(&h) == XIAOTAI_OK);
    assert(ops->update(h, NULL, 1) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->update(h, "x", 1) == XIAOTAI_ERR_INVALID_STATE);
    failed_finish(&h, XIAOTAI_ERR_INVALID_STATE);
    assert(ops->begin(&h) == XIAOTAI_OK);
    assert(ops->update(h, "x", limit + 1) == XIAOTAI_ERR_INVALID_SIZE);
    assert(ops->update(h, NULL, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops->abort(&h) == XIAOTAI_OK && !h);
    assert(ops->abort(&h) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops->update(h, "x", 1) == XIAOTAI_ERR_INVALID_STATE);
    failed_finish(&h, XIAOTAI_ERR_INVALID_STATE);
    assert(ops->begin(&h) == XIAOTAI_OK);
    assert(ops->finish(&h, NULL) == XIAOTAI_ERR_INVALID_ARG && !h);
    assert(ops->begin(&h) == XIAOTAI_OK);
    assert(ops->update(h, NULL, limit + 1) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->finish(&h, NULL) == XIAOTAI_ERR_INVALID_ARG && !h);
    assert(ops->begin(&h) == XIAOTAI_OK);
    assert(ops->abort(&h) == XIAOTAI_OK && !h);
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_HASH);
    assert(cap && cap->struct_size >= sizeof(*cap) && cap->id == 8U);
    assert(cap->major == XIAOTAI_HASH_API_VERSION_MAJOR && cap->ops_size >= sizeof(*ops));
    assert((cap->features & XIAOTAI_HASH_SHA256) && cap->limit && cap->limit < UINT32_MAX);
    ops = cap->ops;
    assert(ops && ops->begin && ops->update && ops->finish && ops->abort);
    vectors(cap->limit);
    errors(cap->limit);
    assert(xiaotai_mem_host_outstanding() == 0);
    return 0;
}
