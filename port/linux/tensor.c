// SPDX-License-Identifier: MIT
/* The application may run different slots on different workers. Opening
 * the same slot twice cannot replace the current owner's interpreter. */
#include "tensor_driver.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

struct xiaotai_tensor {
    uint32_t endpoint;
    const xt_tensor_driver_t *driver;
    atomic_bool claimed;
    void *ctx;
    uint32_t count;
};

#if !defined(XT_MICRO_SLOT) && !defined(XT_ACCELERATOR_SLOT)
#error "Select at least one tensor backend when building the tensor provider"
#endif
#if defined(XT_MICRO_SLOT) && defined(XT_ACCELERATOR_SLOT)
_Static_assert(XT_MICRO_SLOT != XT_ACCELERATOR_SLOT, "tensor slots must be distinct");
#endif

static xiaotai_tensor_t slots[] = {
#if defined(XT_MICRO_SLOT)
    {.endpoint = XT_MICRO_SLOT, .driver = &xt_micro_driver},
#endif
#if defined(XT_ACCELERATOR_SLOT)
    {.endpoint = XT_ACCELERATOR_SLOT, .driver = &xt_accelerator_driver},
#endif
};
#define SLOT_COUNT (sizeof(slots) / sizeof(slots[0]))

static xiaotai_err_t tensor_open(uint32_t endpoint, xiaotai_tensor_t **out,
                                 xiaotai_tensor_layout_t *layout)
{
    if (!out || !layout) return XIAOTAI_ERR_INVALID_ARG;
    const uint32_t capacity = layout->struct_size;
    if (capacity < XIAOTAI_TENSOR_LAYOUT_V1_SIZE) return XIAOTAI_ERR_INVALID_SIZE;
    for (size_t i = 0; i < SLOT_COUNT; ++i) {
        xiaotai_tensor_t *slot = &slots[i];
        if (slot->endpoint != endpoint) continue;
        if (atomic_exchange(&slot->claimed, true)) return XIAOTAI_ERR_BUSY;
        xiaotai_tensor_layout_t info = {.struct_size = sizeof(info)};
        void *ctx = NULL;
        xiaotai_err_t rc = slot->driver->create(&ctx, &info);
        if (!rc && info.struct_size != sizeof(info)) rc = XIAOTAI_ERR_INVALID_SIZE;
        if (rc || !ctx || info.reserved || !info.output_count || !info.outputs || !info.writable ||
            info.work_used > info.work_capacity) {
            if (ctx) slot->driver->destroy(ctx);
            atomic_store(&slot->claimed, false);
            return rc ? rc : XIAOTAI_ERR_INVALID_RESPONSE;
        }
        slot->ctx = ctx;
        slot->count = info.output_count;
        *out = slot;
        info.struct_size = capacity;
        *layout = info;
        return XIAOTAI_OK;
    }
    return XIAOTAI_ERR_NOT_FOUND;
}

static xiaotai_err_t tensor_run(xiaotai_tensor_t *slot, const void **outputs, uint32_t count)
{
    if (!slot || !outputs) return XIAOTAI_ERR_INVALID_ARG;
    if (!slot->ctx) return XIAOTAI_ERR_INVALID_STATE;
    if (count != slot->count) return XIAOTAI_ERR_INVALID_SIZE;
    for (uint32_t i = 0; i < count; ++i) outputs[i] = NULL;
    const xiaotai_err_t rc = slot->driver->execute(slot->ctx, outputs);
    if (rc) return rc;
    for (uint32_t i = 0; i < count; ++i)
        if (!outputs[i]) return XIAOTAI_ERR_INVALID_RESPONSE;
    return XIAOTAI_OK;
}

static xiaotai_err_t tensor_close(xiaotai_tensor_t *slot)
{
    if (!slot) return XIAOTAI_ERR_INVALID_ARG;
    if (!slot->ctx) return XIAOTAI_ERR_INVALID_STATE;
    slot->driver->destroy(slot->ctx);
    slot->ctx = NULL;
    slot->count = 0;
    atomic_store(&slot->claimed, false);
    return XIAOTAI_OK;
}

static const xiaotai_tensor_ops_t operations = {tensor_open, tensor_run, tensor_close};
const xiaotai_chip_cap_t xt_tensor_cap = {
    sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_TENSOR,
    XIAOTAI_TENSOR_API_VERSION_MAJOR, XIAOTAI_TENSOR_API_VERSION_MINOR,
    XIAOTAI_TENSOR_API_VERSION_PATCH, 0, SLOT_COUNT, sizeof(operations), &operations,
};
