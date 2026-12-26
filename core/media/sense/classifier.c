// SPDX-License-Identifier: MIT
#include "classifier.h"
#include "kws_features.h"
#include "xiaotai/hal_tensor.h"
#include <errno.h>
#include <math.h>
#include <string.h>

/* Serialized by the existing microphone analysis worker. No recording or
 * background inference starts just because the model was opened. */
static xiaotai_hal_tensor_t *model;
static xiaotai_hal_tensor_input_t features;
static bool closing, rollback;

static bool matches(const xiaotai_hal_tensor_format_t *format, uint32_t n,
                    uint32_t m, float scale, int zero)
{
    return format->signed_bytes && format->shape[0] == 1 && format->shape[1] == n &&
           format->shape[2] == m && !format->shape[3] && !format->row_bytes &&
           format->bytes == n * (m ? m : 1U) && format->zero_point == zero &&
           fabsf(format->scale - scale) <= 1e-8f;
}

int xt_classifier_close(void)
{
    if (rollback) {
        if (xiaotai_hal_tensor_reclaim()) return -EIO;
        rollback = false;
    }
    if (model) {
        closing = xiaotai_hal_tensor_close(model) != XIAOTAI_OK;
        if (closing) return -EIO;
        model = NULL;
        features = (xiaotai_hal_tensor_input_t){0};
    }
    return 0;
}

int xt_classifier_open(size_t *used, size_t *capacity)
{
    if (!used || !capacity) return -EINVAL;
    if (model || rollback) return -EBUSY;
    xiaotai_hal_tensor_format_t scores;
    xiaotai_err_t rc = xiaotai_hal_tensor_open(XT_FEATURE_MODEL_SLOT, &model, &features, &scores, 1);
    if (rc) {
        /* A failed open can own a private rollback even when no handle
         * escaped. The listener drains this on its own task before exit. */
        rollback = true;
        if (xt_classifier_close()) return -EIO;
        if (rc == XIAOTAI_ERR_NO_MEM) return -ENOMEM;
        if (rc == XIAOTAI_ERR_BUSY) return -EBUSY;
        return rc == XIAOTAI_ERR_NOT_SUPPORTED ? -ENOTSUP : -EIO;
    }
    if (!matches(&features.format, KWS_FEATURE_FRAMES, KWS_FEATURE_MELS,
                 KWS_FEATURE_INPUT_SCALE, KWS_FEATURE_INPUT_ZERO) ||
        !matches(&scores, KWS_FEATURE_OUTPUT_SIZE, 0, KWS_FEATURE_OUTPUT_SCALE, KWS_FEATURE_OUTPUT_ZERO)) {
        return xt_classifier_close() ? -EIO : -EPROTO;
    }
    *used = features.workspace_used;
    *capacity = features.workspace_capacity;
    return 0;
}

int xt_classifier_run(const int8_t *input, size_t n, int8_t *output, size_t count)
{
    if (!model || closing) return -ENODEV;
    if (!input || !output || n != KWS_FEATURE_INPUT_SIZE || count != KWS_FEATURE_OUTPUT_SIZE)
        return -EINVAL;
    memcpy(features.data, input, n);
    const void *result = NULL;
    if (xiaotai_hal_tensor_run(model, &result, 1)) {
        memset(output, 0, count);
        return -EIO;
    }
    memcpy(output, result, count);
    return 0;
}
