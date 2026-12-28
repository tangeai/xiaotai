// SPDX-License-Identifier: MIT
#pragma once
#include "panel_fake.h"

static void test_dma_lifetime(const xiaotai_display_t *d, bool panel_backlight)
{
    const xiaotai_rect_t area = {.width = 2, .height = 2};
    const uint16_t original[] = {1, 2, 3, 4};
    uint16_t pixels[4];
    memcpy(pixels, original, sizeof pixels);
    dma.hold = true;
    unsigned waits = dma.waits;
    assert(d->present(d->self, &area, pixels) == XIAOTAI_ERR_TIMEOUT);
    assert(dma.waits == waits + 1 && dma.pending);
    memset(pixels, 0xa5, sizeof pixels);
    assert(!memcmp(dma.pending, original, sizeof pixels));
    unsigned sent = dma.submissions;
    assert(d->open(d->self, NULL) == XIAOTAI_ERR_TIMEOUT);
    if (panel_backlight)
        assert(d->set_backlight(d->self, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(d->present(d->self, &area, pixels) == XIAOTAI_ERR_TIMEOUT);
    assert(dma.submissions == sent && !memcmp(dma.pending, original, sizeof pixels));

    /* The late completion retires only the old strip, not this new one. */
    dma_complete();
    dma.stall_drain = true;
    assert(d->present(d->self, &area, pixels) == XIAOTAI_ERR_TIMEOUT);
    assert(dma.cancels && dma.pending && !memcmp(dma.pending, original, sizeof pixels));
    dma.stall_drain = false;
    assert(d->present(d->self, &area, pixels) == XIAOTAI_ERR_TIMEOUT);
    assert(dma.submissions == sent + 1 && dma.pending != pixels && !memcmp(dma.pending, pixels, sizeof pixels));
    dma_complete();
    dma.hold = false;
    assert(!(d->desc.flags & XIAOTAI_DISPLAY_DMA_BUFFER));
    dma.result = XIAOTAI_ERR_INVALID_RESPONSE;
    assert(d->present(d->self, &area, pixels) == XIAOTAI_ERR_INVALID_RESPONSE);
    dma.result = 0;
    ++sent;
    dma.reject = true;
    assert(d->present(d->self, &area, pixels) == XIAOTAI_FAIL);
    dma.reject = false;
    for (unsigned i = 0; i < 100; ++i)
        assert(d->present(d->self, &area, pixels) == XIAOTAI_OK);
    assert(dma.submissions == sent + 101 && !dma.pending && !dma.signalled);

    /* Stall in the middle of a full-width refresh. The last submitted row
     * must survive immediate release of the renderer's temporary buffer. */
    const xiaotai_rect_t band = {.width = d->desc.width, .height = 16};
    const size_t bytes = (size_t)band.width * band.height * 2u;
    uint8_t *frame = malloc(bytes);
    assert(frame);
    memset(frame, 0x72, bytes);
    dma.hold_at = dma.submissions + 2;
    assert(d->present(d->self, &band, frame) == XIAOTAI_ERR_TIMEOUT);
    free(frame);
    assert(dma.submissions == dma.hold_at && *(const uint8_t *)dma.pending == 0x72);
    dma_complete();
    assert(d->present(d->self, &area, pixels) == XIAOTAI_OK);
}

void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size)
{
    void *block = xiaotai_mem_calloc(kind, 1, size);
    assert(!((uintptr_t)block % alignment));
    return block;
}
