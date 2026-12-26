// SPDX-License-Identifier: MIT
/* One owning worker, one preloaded model. The caller sees byte layouts and
 * borrowed data only. There is no sensor, model or task policy in this layer. */
#include "xiaotai/hal_tensor.h"
#include <stddef.h>

#if defined(XIAOTAI_HAL_TENSOR) && XIAOTAI_HAL_TENSOR
#include "integrated_streams.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/tensor.h"
#include <math.h>
#include <stdatomic.h>
#include <string.h>

struct xiaotai_hal_tensor {
    const xiaotai_tensor_ops_t *ops;
    xiaotai_tensor_t *handle;
    uint32_t count;
    bool closing;
    xiaotai_task_t owner;
    struct xiaotai_hal_tensor *next;
};

/* A refused rollback still owns one provider slot. Keep its original
 * worker identity in the reservation itself. Only list operations share
 * the lock; no driver, allocation or blocking close runs under it. */
static atomic_flag list_lock = ATOMIC_FLAG_INIT;
static xiaotai_hal_tensor_t *pending;

static void lock_pending(void)
{
    while (atomic_flag_test_and_set_explicit(&list_lock, memory_order_acquire))
        xiaotai_delay_ms(1);
}

static xiaotai_err_t rollback(xiaotai_hal_tensor_t *model)
{
    xiaotai_err_t rc = xiaotai_hal_tensor_close(model);
    if (rc) {
        lock_pending();
        model->next = pending;
        pending = model;
        atomic_flag_clear_explicit(&list_lock, memory_order_release);
    }
    return rc;
}

static xiaotai_err_t retry_rollback(void)
{
    lock_pending();
    xiaotai_hal_tensor_t **link = &pending;
    while (*link && !xiaotai_task_is_current(&(*link)->owner)) link = &(*link)->next;
    xiaotai_hal_tensor_t *model = *link;
    if (model) *link = model->next;
    atomic_flag_clear_explicit(&list_lock, memory_order_release);
    return model ? rollback(model) : XIAOTAI_OK;
}

static xiaotai_err_t describe(const xiaotai_tensor_desc_t *src, xiaotai_hal_tensor_format_t *dst)
{
    if (src->scalar != XIAOTAI_TENSOR_I8 && src->scalar != XIAOTAI_TENSOR_U8)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const bool signed_bytes = src->scalar == XIAOTAI_TENSOR_I8;
    const bool raw = !signed_bytes && src->scale == 0.0f && !src->zero_point;
    if (!raw && (!isfinite(src->scale) || src->scale <= 0.0f ||
        src->zero_point < (signed_bytes ? INT8_MIN : 0) ||
        src->zero_point > (signed_bytes ? INT8_MAX : UINT8_MAX)))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    const uint32_t *shape = src->shape;
    uint32_t bytes = 1, row = 0;
    if (shape[3]) {
        if (shape[0] != 1 || !shape[1] || !shape[2]) return XIAOTAI_ERR_INVALID_RESPONSE;
        if (shape[2] > UINT32_MAX / shape[3]) return XIAOTAI_ERR_INVALID_SIZE;
        const uint32_t visible = shape[2] * shape[3];
        row = src->pitch ? src->pitch : visible;
        if (row < visible || shape[1] > UINT32_MAX / row) return XIAOTAI_ERR_INVALID_SIZE;
        bytes = shape[1] * row;
    } else {
        if (src->pitch || !shape[0] || (!shape[1] && shape[2])) return XIAOTAI_ERR_INVALID_RESPONSE;
        for (size_t i = 0; i < 3 && shape[i]; ++i) {
            if (bytes > UINT32_MAX / shape[i]) return XIAOTAI_ERR_INVALID_SIZE;
            bytes *= shape[i];
        }
    }
    if (bytes != src->bytes) return XIAOTAI_ERR_INVALID_SIZE;
    *dst = (xiaotai_hal_tensor_format_t){
        .bytes = bytes, .row_bytes = row, .zero_point = src->zero_point,
        .scale = src->scale, .signed_bytes = signed_bytes,
    };
    memcpy(dst->shape, shape, sizeof(dst->shape));
    return XIAOTAI_OK;
}

static xiaotai_err_t describe_all(const xiaotai_tensor_layout_t *layout, uint32_t count,
                                  xiaotai_hal_tensor_input_t *input, xiaotai_hal_tensor_format_t *outputs)
{
    if (layout->struct_size != sizeof(*layout)) return XIAOTAI_ERR_INVALID_SIZE;
    if (layout->reserved || !layout->output_count) return XIAOTAI_ERR_INVALID_RESPONSE;
    if (layout->output_count != count) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!layout->writable || !layout->outputs || layout->work_used > layout->work_capacity)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    xiaotai_err_t rc = describe(&layout->input, &input->format);
    for (uint32_t i = 0; !rc && i < count; ++i) rc = describe(&layout->outputs[i], &outputs[i]);
    if (rc) return rc;
    input->data = layout->writable;
    input->workspace_used = layout->work_used;
    input->workspace_capacity = layout->work_capacity;
    return XIAOTAI_OK;
}
#endif

xiaotai_err_t xiaotai_hal_tensor_reclaim(void)
{
#if defined(XIAOTAI_HAL_TENSOR) && XIAOTAI_HAL_TENSOR
    return retry_rollback();
#else
    return XIAOTAI_OK;
#endif
}

xiaotai_err_t xiaotai_hal_tensor_open(uint32_t endpoint, xiaotai_hal_tensor_t **out,
                                     xiaotai_hal_tensor_input_t *input,
                                     xiaotai_hal_tensor_format_t *outputs, uint32_t count)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!input || !outputs || !count) return XIAOTAI_ERR_INVALID_ARG;
    if (count > UINT32_MAX / sizeof(*outputs)) return XIAOTAI_ERR_INVALID_SIZE;
#if defined(XIAOTAI_HAL_TENSOR) && XIAOTAI_HAL_TENSOR
    xiaotai_err_t rc = xiaotai_hal_tensor_reclaim();
    if (rc) return rc;
    const xiaotai_chip_cap_t *cap = integrated_processor(XIAOTAI_CHIP_TENSOR,
        XIAOTAI_TENSOR_API_VERSION_MAJOR, XIAOTAI_TENSOR_API_VERSION_MINOR, 0,
        sizeof(xiaotai_tensor_ops_t));
    const xiaotai_tensor_ops_t *ops = cap ? cap->ops : NULL;
    if (!ops || !ops->open || !ops->run || !ops->close) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_hal_tensor_t *model = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*model));
    if (!model) return XIAOTAI_ERR_NO_MEM;
    xiaotai_tensor_layout_t layout = {.struct_size = sizeof(layout)};
    rc = xiaotai_task_borrow_current(&model->owner);
    if (!rc) rc = ops->open(endpoint, &model->handle, &layout);
    if (rc) {
        xiaotai_mem_free(model);
        return rc == XIAOTAI_ERR_NOT_FOUND ? XIAOTAI_ERR_NOT_SUPPORTED : rc;
    }
    model->ops = ops;
    if (!model->handle) {
        xiaotai_mem_free(model);
        return XIAOTAI_ERR_INVALID_RESPONSE;
    }
    rc = describe_all(&layout, count, input, outputs);
    if (rc) {
        xiaotai_err_t close_rc = rollback(model);
        return close_rc ? close_rc : rc;
    }
    model->count = count;
    *out = model;
    return XIAOTAI_OK;
#else
    (void)endpoint;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_hal_tensor_run(xiaotai_hal_tensor_t *model, const void **outputs, uint32_t count)
{
    if (!model || !outputs || !count) return XIAOTAI_ERR_INVALID_ARG;
#if defined(XIAOTAI_HAL_TENSOR) && XIAOTAI_HAL_TENSOR
    if (model->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (model->count != count) return XIAOTAI_ERR_INVALID_SIZE;
    for (uint32_t i = 0; i < count; ++i) outputs[i] = NULL;
    xiaotai_err_t rc = model->ops->run(model->handle, outputs, count);
    if (rc) return rc;
    for (uint32_t i = 0; i < count; ++i)
        if (!outputs[i]) return XIAOTAI_ERR_INVALID_RESPONSE;
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_hal_tensor_close(xiaotai_hal_tensor_t *model)
{
    if (!model) return XIAOTAI_ERR_INVALID_ARG;
#if defined(XIAOTAI_HAL_TENSOR) && XIAOTAI_HAL_TENSOR
    model->closing = true;
    xiaotai_err_t rc = model->ops->close(model->handle);
    if (!rc) xiaotai_mem_free(model);
    return rc;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
