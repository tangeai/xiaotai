// SPDX-License-Identifier: MIT
#include "alaw_framer.h"
#include <string.h>

bool xt_alaw_reset(AlawFramer *f, size_t frame, uint32_t start_ms)
{
    if (!f || !frame || frame > XT_ALAW_FRAME_MAX) return false;
    f->frame = frame;
    f->used = 0;
    f->next_ms = start_ms;
    f->remainder = 0;
    return true;
}

static bool ready(const AlawFramer *f, AlawSink sink)
{
    return f && sink && f->frame <= XT_ALAW_FRAME_MAX && f->used < f->frame;
}

static bool emit(AlawFramer *f, const uint8_t *data, size_t size, AlawSink sink, void *context)
{
    f->used = 0;
    if (!sink(context, data, size, f->next_ms)) {
        f->frame = 0;
        return false;
    }
    /* Carry sub-millisecond samples so each timestamp is start + offset / 8. */
    unsigned samples = f->remainder + (unsigned)size;
    f->next_ms += samples / 8U;
    f->remainder = samples % 8U;
    return true;
}

bool xt_alaw_push(AlawFramer *f, const uint8_t *bytes, size_t size, AlawSink sink, void *context)
{
    if (!ready(f, sink) || !bytes || !size || size > XT_ALAW_PACKET_MAX) return false;
    while (size) {
        size_t take = f->frame - f->used;
        if (take > size) take = size;
        if (take == f->frame) {
            if (!emit(f, bytes, take, sink, context)) return false;
        } else {
            memcpy(f->tail + f->used, bytes, take);
            f->used += take;
            if (f->used == f->frame && !emit(f, f->tail, f->used, sink, context)) return false;
        }
        bytes += take;
        size -= take;
    }
    return true;
}

bool xt_alaw_flush(AlawFramer *f, AlawSink sink, void *context)
{
    if (!ready(f, sink)) return false;
    return !f->used || emit(f, f->tail, f->used, sink, context);
}
