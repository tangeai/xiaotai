// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include "xiaotai/media_observation.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Optional ④b extension. The assembly links one constant analyzer or none.
 * Missing either callback makes OBSERVE unavailable (UNSUPPORTED). A named
 * core/media_plugins/<name>/ component has no access to pipeline control,
 * camera, HAL, transport, business or UI. No asynchronous work or I/O.
 *
 * [camera worker] Synchronous calls on the same task after returning the
 * hardware frame. No concurrent calls. All pointer arguments are required.
 * The pipeline owns a distinct, initially empty slot for each observation
 * session. A NULL slot address is INVALID. The plugin owns *state, may
 * initialize it on the first sample and must leave it closeable on error.
 *
 * sample: at most once per observation interval. Borrow top-down, tightly
 * packed RGB888 only for this call. Both sides check nonzero width/height,
 * width * 3 * height representable in size_t and bytes at least that large
 * before pixel access. INVALID for bad arguments, NO_MEMORY on allocation
 * failure, IO for processing errors. Retain neither rgb nor result.
 *
 * The pipeline zeros result, then sets version, bytes, generation, sequence
 * and sampled_ms. Leave those fields unchanged. Fill only flags, spatial,
 * temporal, count and regions per media_observation.h using the unpadded
 * source image. No match is OK with zero scores/count. Unused fields stay
 * zero. Both sides enforce count <= XIAOTAI_MEDIA_REGION_MAX and zero count
 * without REGIONS_READY. Only a valid OK result may be copied to an event.
 *
 * On sample error discard the result. On error, OFF, normal stop, generation
 * change or worker exit the same worker must close the state. A successful
 * close consumes and clears *state (already NULL is OK). Failure preserves
 * *state for close-only retries. No fallback, new sample, reuse or worker
 * exit until close succeeds. A same-generation restart after OFF begins
 * empty, with no prior detector state; event sequence numbers continue. */
typedef struct {
    xiaotai_media_status_t (*sample)(void **state, const uint8_t *rgb, size_t bytes,
                                     unsigned width, unsigned height, xiaotai_media_observation_t *result);
    xiaotai_media_status_t (*close)(void **state);
} xiaotai_media_analyzer_t;

extern const xiaotai_media_analyzer_t xiaotai_media_image_analyzer;

/* [same camera worker] Optional synchronous model execution. The executor
 * owns all hardware loans. Each output is a batch-one NHWC grid of signed
 * bytes. Value = (q - zero_point) * scale, with finite positive scale and
 * -128 <= zero_point <= 127. All dimensions are positive. Before lending,
 * the executor checks width * channels <= row_bytes and row_bytes * height
 * <= bytes in overflow-safe arithmetic. bytes covers the final padded row.
 * Array sizes and storage spans must fit size_t, grid spans also uint32_t. */
typedef struct xiaotai_media_image_model xiaotai_media_image_model_t;
typedef struct {
    unsigned width, height, channels, row_bytes;
    uint32_t bytes;
    int32_t zero_point;
    float scale;
} xiaotai_media_image_grid_t;

/* All pointers required. Pass an empty slot (*out == NULL), nonzero model
 * width/height and exactly count writable grids (count > 0). slot selects
 * an assembly-provided model with one raw unsigned RGB888 input (NHWC,
 * batch one, three channels). OK returns a runnable object and valid grids.
 * On failure ignore grids. A NULL result guarantees no pending resources
 * from this open. ANY unfinished acquisition or rollback MUST return a
 * non-NULL close-only object, even without a public device handle. The
 * original worker must finish closing before fallback, a new open, another
 * generation or exit. INVALID for bad arguments or incompatible layouts,
 * UNSUPPORTED for absent capability, BUSY at capacity, NO_MEMORY on
 * allocation failure, IO on executor failure. */
xiaotai_media_status_t xiaotai_media_image_model_open(
    xiaotai_media_image_model_t **out, unsigned slot, unsigned width, unsigned height,
    xiaotai_media_image_grid_t *grids, unsigned count);

/* All pointers required. Apply the same checked RGB888 bounds as sample.
 * Match model width, 0 < height <= model height. Center vertically without
 * scaling; fill every non-image byte, including row padding, with pad.
 * On OK, *top = floor((model height - height) / 2), so it never exceeds
 * model height - height. Subtract this offset and clip to source bounds.
 * Pass exactly count writable pointer slots matching open. On OK each
 * receives a non-NULL read-only buffer spanning its grid's bytes. Every
 * run or close attempt ends all earlier loans, even on failure. Ignore
 * all outputs on failure. INVALID for bad arguments, overflow, insufficient
 * bytes or a retiring model, IO on execution or missing output. */
xiaotai_media_status_t xiaotai_media_image_model_run(
    xiaotai_media_image_model_t *model, const uint8_t *rgb, size_t bytes,
    unsigned width, unsigned height, uint8_t pad, const void **outputs, unsigned count, unsigned *top);

/* A NULL slot address is INVALID. OK alone consumes the object and clears
 * *model (already NULL is OK). IO preserves the original object in its slot
 * for close-only retries on this worker until OK. */
xiaotai_media_status_t xiaotai_media_image_model_close(xiaotai_media_image_model_t **model);

#ifdef __cplusplus
}
#endif
