// SPDX-License-Identifier: MIT
#include "alaw_framer.h"
#include "xiaotai/media_frame.h"
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); return 1; } } while (0)

static uint8_t input[8192];
typedef struct {
    size_t offset, frame, calls, reject;
    uint32_t start;
} Replay;

static bool collect(void *context, const uint8_t *data, size_t size, uint32_t ms)
{
    Replay *r = context;
    ++r->calls;
    if (r->calls == r->reject || !size || size > r->frame || size > sizeof(input) - r->offset ||
        ms != r->start + (uint32_t)(r->offset / 8) || memcmp(data, input + r->offset, size)) return false;
    r->offset += size;
    return true;
}

static xiaotai_frame_result_t accept_slice(void *context, const xiaotai_media_frame_t *slice)
{
    if (!context) return slice->size == 1 ? XIAOTAI_FRAME_OK : XIAOTAI_FRAME_FAILED;
    Replay *r = context;
    if (slice->format != XIAOTAI_FRAME_PCMA || slice->key ||
        slice->size != (sizeof input - r->offset < 320 ? sizeof input - r->offset : 320))
        return XIAOTAI_FRAME_FAILED;
    return collect(r, slice->data, slice->size, slice->timestamp_ms) ? XIAOTAI_FRAME_OK : XIAOTAI_FRAME_AGAIN;
}

static int packets(void)
{
    Replay r = {.frame = 320, .start = UINT32_MAX - 12};
    CHECK(xiaotai_media_split_pcma_downlink(NULL, 1, 0, accept_slice, &r) == XIAOTAI_FRAME_INVALID);
    CHECK(xiaotai_media_split_pcma_downlink(input, 0, 0, accept_slice, &r) == XIAOTAI_FRAME_INVALID);
    CHECK(xiaotai_media_split_pcma_downlink(input, 8193, 0, accept_slice, &r) == XIAOTAI_FRAME_INVALID);
    CHECK(xiaotai_media_split_pcma_downlink(input, SIZE_MAX, 0, accept_slice, &r) == XIAOTAI_FRAME_INVALID);
    CHECK(xiaotai_media_split_pcma_downlink(input, 1, 0, NULL, &r) == XIAOTAI_FRAME_INVALID);
    CHECK(!r.calls);
    CHECK(xiaotai_media_split_pcma_downlink(input, 1, 0, accept_slice, NULL) == XIAOTAI_FRAME_OK);
    CHECK(xiaotai_media_split_pcma_downlink(input, sizeof input, r.start, accept_slice, &r) == XIAOTAI_FRAME_OK);
    CHECK(r.calls == 26 && r.offset == sizeof input);
    for (unsigned i = 1; i <= 26; ++i) {
        r = (Replay){.frame = 320, .reject = i};
        CHECK(xiaotai_media_split_pcma_downlink(input, sizeof input, 0, accept_slice, &r) == XIAOTAI_FRAME_AGAIN);
        CHECK(r.calls == i && r.offset == (i - 1) * 320);
    }
    return 0;
}

int main(void)
{
    for (size_t i = 0; i < sizeof(input); ++i) input[i] = (uint8_t)(i % 251);
    CHECK(!packets());
    AlawFramer f = {0};
    Replay r = {.frame = 160, .start = UINT32_MAX - 9};
    CHECK(!xt_alaw_push(&f, input, 1, collect, &r));
    CHECK(!xt_alaw_reset(NULL, 160, 0));
    CHECK(!xt_alaw_reset(&f, 0, 0));
    CHECK(!xt_alaw_reset(&f, 321, 0));
    CHECK(!xt_alaw_reset(&f, SIZE_MAX, 0));
    CHECK(xt_alaw_reset(&f, 160, r.start));
    CHECK(xt_alaw_push(&f, input, 3, collect, &r));
    CHECK(!xt_alaw_push(&f, NULL, 1, collect, &r));
    CHECK(!xt_alaw_push(&f, input, 0, collect, &r));
    CHECK(!xt_alaw_push(&f, input, SIZE_MAX, collect, &r));
    CHECK(!xt_alaw_push(&f, input, 8193, collect, &r));
    CHECK(!xt_alaw_push(&f, input, 1, NULL, &r));
    CHECK(xt_alaw_push(&f, input + 3, 156, collect, &r) && !r.calls);
    CHECK(xt_alaw_push(&f, input + 159, 161, collect, &r));
    CHECK(r.offset == 320 && r.calls == 2);
    CHECK(xt_alaw_flush(&f, collect, &r) && r.calls == 2);
    CHECK(xt_alaw_push(&f, input, 159, collect, &r));
    r = (Replay){.frame = 320, .start = 400};
    CHECK(xt_alaw_reset(&f, 320, r.start));
    CHECK(xt_alaw_push(&f, input, sizeof(input), collect, &r));
    CHECK(r.calls == 25 && r.offset == 8000);
    CHECK(xt_alaw_flush(&f, collect, &r) && r.calls == 26 && r.offset == sizeof(input));
    CHECK(xt_alaw_flush(&f, collect, &r) && r.calls == 26);

    r = (Replay){.frame = 13, .reject = 3};
    CHECK(xt_alaw_reset(&f, 13, 0));
    CHECK(!xt_alaw_push(&f, input, 200, collect, &r));
    CHECK(r.calls == 3 && r.offset == 26);
    CHECK(!xt_alaw_flush(&f, collect, &r) && r.calls == 3);
    CHECK(!xt_alaw_push(&f, input, 1, collect, &r));
    CHECK(xt_alaw_reset(&f, 13, 0));
    r = (Replay){.frame = 13};
    CHECK(xt_alaw_push(&f, input, 80, collect, &r));
    CHECK(xt_alaw_flush(&f, collect, &r) && r.offset == 80 && r.calls == 7);
    CHECK(xt_alaw_reset(&f, 320, 0));
    r = (Replay){.frame = 320, .reject = 1};
    CHECK(xt_alaw_push(&f, input, 1, collect, &r));
    CHECK(!xt_alaw_flush(&f, collect, &r) && r.calls == 1);
    CHECK(!xt_alaw_flush(&f, collect, &r) && r.calls == 1);
    return 0;
}
