// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_TENSOR_API_VERSION_MAJOR 1U
#define XIAOTAI_TENSOR_API_VERSION_MINOR 0U
#define XIAOTAI_TENSOR_API_VERSION_PATCH 0U

#define XIAOTAI_TENSOR_U8 1U
#define XIAOTAI_TENSOR_I8 2U

/* Optional static, single-input model executor. Does not acquire any sensor.
 * features = 0, limit = maximum simultaneous open instances. The image
 * selects model slots at build time. An endpoint is neither a path nor a
 * model class. A slot may be absent. No file or code supplied by a caller. */
typedef struct xiaotai_tensor xiaotai_tensor_t;

/* Fixed v1 array element, no tail extensions. 1..4 positive dimensions in
 * storage order, unused trailing entries zero. 4D = NHWC, N = 1. Only 4D
 * permits row padding. pitch is the byte distance between rows or zero for
 * dense layout. bytes includes padding after the final row. On both input
 * and output, raw U8 uses scale = zero_point = 0. Otherwise the scale must
 * be finite and positive, zero_point must fit the scalar (U8: 0..255,
 * I8: -128..127), and real = (sample - zero_point) * scale. */
typedef struct {
    uint32_t scalar;
    uint32_t shape[4];
    uint32_t pitch;
    uint32_t bytes;
    int32_t zero_point;
    float scale;
} xiaotai_tensor_desc_t;

/* Caller zeroes the layout and sets struct_size to its available bytes.
 * The v1 prefix is fixed even if a later version appends fields. The
 * provider preserves struct_size and any unknown tail. Borrow until close.
 * Formats and output_count (at least one) stay fixed. writable has
 * input.bytes bytes, owned by the provider. work_used <= work_capacity,
 * in bytes at open, or both zero if unknown. */
typedef struct {
    uint32_t struct_size;
    xiaotai_tensor_desc_t input;
    const xiaotai_tensor_desc_t *outputs;
    uint8_t *writable;
    uint32_t output_count;
    uint32_t work_used, work_capacity;
    uint32_t reserved; /* zero, part of v1 */
} xiaotai_tensor_layout_t;

#define XIAOTAI_TENSOR_LAYOUT_V1_SIZE (56U + 2U * sizeof(void *))

/* [engine] One worker owns one handle. Synchronous. Never use in interrupts,
 * callbacks or real-time audio paths. No callback or retained caller buffer.
 * Required pointers must be non-null (INVALID_ARG). No allocation in run. */
typedef struct {
    /* Check struct_size before any other field. Below XIAOTAI_TENSOR_LAYOUT_V1_SIZE:
     * INVALID_SIZE without inspecting the rest or reserving the endpoint.
     * Reserve model and buffers. Failure leaves both outputs untouched.
     * Missing slot: NOT_FOUND. Unsupported layout: NOT_SUPPORTED. Full: BUSY. */
    xiaotai_err_t (*open)(uint32_t endpoint, xiaotai_tensor_t **out, xiaotai_tensor_layout_t *layout);
    /* Caller fills writable including padding before each call. count must
     * equal output_count (INVALID_SIZE). On success fill all count pointers
     * with non-null read-only loans until the next run, even a failed one, or close.
     * On failure ignore all results. The instance can be retried or closed. */
    xiaotai_err_t (*run)(xiaotai_tensor_t *model, const void **outputs, uint32_t count);
    /* After the last run returns. OK releases the slot and all buffers.
     * Failure keeps the instance solely for a close retry. */
    xiaotai_err_t (*close)(xiaotai_tensor_t *model);
} xiaotai_tensor_ops_t;

#ifdef __cplusplus
}
#endif
