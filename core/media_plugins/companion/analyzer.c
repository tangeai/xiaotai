// SPDX-License-Identifier: MIT
/* Optional companion analysis. This component owns the model layout and
 * feature extraction. Only the desk decides whether to notify anyone. */
#include "xiaotai/media_analysis.h"
#include "detector.h"
#include "vision_flame.h"
#include "xiaotai/port/mem.h"

typedef struct {
    VisionFlame features;
    xt_detector_t *model;
} Analyzer;

static xiaotai_media_status_t sample(void **state, const uint8_t *rgb, size_t bytes,
                                     unsigned width, unsigned height, xiaotai_media_observation_t *result)
{
    if (!state || !rgb || !result || !width || !height || width > bytes / height / 3U)
        return XIAOTAI_MEDIA_INVALID;
    Analyzer *a = *state;
    if (!a) {
        a = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*a));
        if (!a) return XIAOTAI_MEDIA_NO_MEMORY;
        *state = a;
        vision_flame_reset(&a->features);
        /* A missing detector leaves the spatial and temporal features
         * available. A failed rollback must be retired before reuse. */
        if (xt_detector_open(&a->model) && a->model) return XIAOTAI_MEDIA_IO;
    }
    _Static_assert(XT_DETECTIONS_MAX <= XIAOTAI_MEDIA_REGION_MAX, "observation capacity");
    xt_detection_t boxes[XT_DETECTIONS_MAX];
    int count = a->model ? xt_detector_run(a->model, rgb, width, height, boxes) : 0;
    if (count < 0 || count > XT_DETECTIONS_MAX) {
        if (xt_detector_close(&a->model)) return XIAOTAI_MEDIA_IO;
        count = 0;
    }
    VisionFlame *features = &a->features;
    result->temporal = vision_flame_update(features, rgb, width, height);
    result->spatial = features->candidate_score;
    /* Independent flags may be combined. Both scores are available even
     * without a region detector. A ready detector may report zero boxes. */
    if (features->same_source) result->flags |= XIAOTAI_MEDIA_OBSERVATION_CONTINUOUS;
    if (features->activity & 1u) result->flags |= XIAOTAI_MEDIA_OBSERVATION_CHANGED;
    if (features->flicker) result->flags |= XIAOTAI_MEDIA_OBSERVATION_PERIODIC;
    if (a->model) result->flags |= XIAOTAI_MEDIA_OBSERVATION_REGIONS_READY;
    result->count = (unsigned)count;
    for (int i = 0; i < count; ++i) {
        const xt_detection_t *b = &boxes[i];
        result->regions[i] = (xiaotai_media_region_t){b->x0, b->y0, b->x1, b->y1, b->score};
    }
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t retire(void **state)
{
    if (!state) return XIAOTAI_MEDIA_INVALID;
    Analyzer *a = *state;
    if (!a) return XIAOTAI_MEDIA_OK;
    if (xt_detector_close(&a->model)) return XIAOTAI_MEDIA_IO;
    xiaotai_mem_free(a);
    *state = NULL;
    return XIAOTAI_MEDIA_OK;
}

const xiaotai_media_analyzer_t xiaotai_media_image_analyzer = {.sample = sample, .close = retire};
