// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Optional byte-tensor algorithm adapter. Caller supplies a configured slot,
 * never a filename, callback, vendor context or peripheral. No recording,
 * model selection, feature extraction or interpretation of results here. */
typedef struct xiaotai_hal_tensor xiaotai_hal_tensor_t;

/* Same rules for input and output. Raw unsigned bytes require both
 * scale and zero_point to be zero. For affine bytes the scale is finite
 * and positive and zero_point fits the scalar (I8: -128..127, U8: 0..255).
 * An NHWC row always has at least W * C bytes, including when the device
 * uses a zero pitch to indicate dense storage. */
typedef struct {
    uint32_t shape[4];  /* storage order, trailing zeroes for unused axes */
    uint32_t bytes;     /* total storage including last row padding */
    uint32_t row_bytes; /* NHWC: pitch or W * C if dense. Zero for ranks 1..3. */
    int32_t zero_point;
    float scale;        /* real = (sample - zero_point) * scale, 0 for raw U8 */
    bool signed_bytes;
} xiaotai_hal_tensor_format_t;

typedef struct {
    xiaotai_hal_tensor_format_t format;
    uint8_t *data;  /* writable input, borrowed until close */
    uint32_t workspace_used, workspace_capacity; /* bytes, or both zero */
} xiaotai_hal_tensor_input_t;

/* [engine] All calls are synchronous on one owning worker, never in an
 * interrupt, callback or real-time sampling path. All pointers are required.
 * Supply an output format array of exactly count entries (count > 0).
 * On success all descriptors are value copies. The worker checks the shape,
 * quantization and byte order against its model before using the buffers.
 * Clear *out whenever out is non-null. On failure ignore other outputs.
 * If layout validation fails, close the unused instance. If rollback fails,
 * return that close error and keep the reservation private to this worker.
 * Its next valid open retries the close before making any new reservation.
 * NOT_SUPPORTED for missing slot or incompatible model, BUSY at capacity,
 * INVALID_ARG for a null pointer or zero count, INVALID_SIZE for insufficient
 * storage or overflow, INVALID_RESPONSE for malformed provider metadata. */
xiaotai_err_t xiaotai_hal_tensor_open(uint32_t endpoint, xiaotai_hal_tensor_t **out,
                                     xiaotai_hal_tensor_input_t *input,
                                     xiaotai_hal_tensor_format_t *outputs, uint32_t count);

/* [engine] After a failed open with no handle, call on that same worker
 * before fallback or exit. Retry only a pending internal rollback, once,
 * without opening a provider. OK means this worker has no pending rollback
 * (also when tensor support is disabled). On a provider close error return
 * that error and retain the reservation. Retry here on the original worker.
 * Never affects another worker or consumes a handle returned to a caller. */
xiaotai_err_t xiaotai_hal_tensor_reclaim(void);

/* [engine] Fill every input byte including padding before each call.
 * No allocations. Same count as open (otherwise INVALID_SIZE). On success
 * outputs receives count non-null read-only buffers matching the formats,
 * valid until the next run (including failure) or close. Ignore outputs on
 * error. INVALID_ARG for a null pointer or zero count, INVALID_STATE after
 * failed close, INVALID_RESPONSE for a missing result on provider success. */
xiaotai_err_t xiaotai_hal_tensor_run(xiaotai_hal_tensor_t *model, const void **outputs, uint32_t count);

/* [engine] After the final run returns, even if it failed. OK consumes the
 * handle and all loans. NULL returns INVALID_ARG. On failure keep the handle
 * on its owning worker and retry close only. Do not access the buffers. */
xiaotai_err_t xiaotai_hal_tensor_close(xiaotai_hal_tensor_t *model);

#ifdef __cplusplus
}
#endif
