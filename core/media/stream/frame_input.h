// SPDX-License-Identifier: MIT
#pragma once
/* Internal destinations. Network and business callers never borrow a decoder. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
int xt_ingest_jpeg(uint64_t generation, uint32_t timestamp_ms, const void *data, size_t size);

#include "xiaotai/media_frame.h"
#include <errno.h>
static inline xiaotai_frame_result_t xt_submit_jpeg(uint64_t generation, const xiaotai_media_frame_t *frame)
{
    if (!generation || !frame || !frame->data || !frame->size || !frame->key ||
        frame->format != XIAOTAI_FRAME_MJPEG) return XIAOTAI_FRAME_INVALID;
    int rc = xt_ingest_jpeg(generation, frame->timestamp_ms, frame->data, frame->size);
    if (!rc) return XIAOTAI_FRAME_OK;
    if (rc == -EAGAIN) return XIAOTAI_FRAME_AGAIN;
    if (rc == -ESTALE || rc == -ESHUTDOWN) return XIAOTAI_FRAME_INACTIVE;
    if (rc == -EINVAL || rc == -EMSGSIZE || rc == -EBADMSG) return XIAOTAI_FRAME_INVALID;
    return XIAOTAI_FRAME_FAILED;
}
