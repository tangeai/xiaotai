// SPDX-License-Identifier: MIT
/* Full-duplex terminal profile of the standard media frame port. */
#include "xiaotai/media_frame.h"
#include "frame_input.h"
#include <errno.h>

xiaotai_frame_result_t xiaotai_media_submit(uint64_t generation, const xiaotai_media_frame_t *frame)
{
    if (!generation || !frame || !frame->data || !frame->size) return XIAOTAI_FRAME_INVALID;
    if (generation > UINT32_MAX) return XIAOTAI_FRAME_INACTIVE;
    int rc;
    switch (frame->format) {
    case XIAOTAI_FRAME_MJPEG:
        if (!frame->key) return XIAOTAI_FRAME_INVALID;
        rc = xt_ingest_jpeg((uint32_t)generation, frame->timestamp_ms, frame->data, frame->size);
        break;
    case XIAOTAI_FRAME_PCMA:
    case XIAOTAI_FRAME_OPUS_16K:
        if (frame->key || (frame->format == XIAOTAI_FRAME_PCMA && frame->size > XIAOTAI_PCMA_DOWN_MAX))
            return XIAOTAI_FRAME_INVALID;
        rc = xt_ingest_audio((uint32_t)generation, frame->format == XIAOTAI_FRAME_OPUS_16K,
                             frame->timestamp_ms, frame->data, frame->size);
        break;
    default:
        return XIAOTAI_FRAME_INVALID;
    }
    if (!rc) return XIAOTAI_FRAME_OK;
    if (rc == -EAGAIN) return XIAOTAI_FRAME_AGAIN;
    if (rc == -ESTALE || rc == -ESHUTDOWN) return XIAOTAI_FRAME_INACTIVE;
    if (rc == -EINVAL || rc == -EMSGSIZE || rc == -EBADMSG) return XIAOTAI_FRAME_INVALID;
    return XIAOTAI_FRAME_FAILED;
}
