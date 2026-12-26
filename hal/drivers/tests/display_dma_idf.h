// SPDX-License-Identifier: MIT
/* Shared panel IO double. A held draw keeps the actual DMA address, not a
 * snapshot. Only the driver's registered ISR can satisfy a binary take. */
#pragma once

static struct {
    esp_lcd_panel_io_spi_config_t config;
    esp_lcd_panel_io_handle_t io;
    const void *pending;
    bool hold, signalled, reject;
    unsigned hold_at;
    unsigned submissions, waits;
} dma;

static void dma_complete(void)
{
    assert(dma.pending && !dma.signalled);
    dma.pending = NULL;
    dma.config.on_color_trans_done(dma.io, NULL, dma.config.user_ctx);
    assert(dma.signalled);
}

static esp_err_t dma_submit(const void *color)
{
    assert(!dma.pending && !dma.signalled);
    if (dma.reject) return ESP_FAIL;
    ++dma.submissions;
    dma.pending = color;
    if (!dma.hold && dma.submissions != dma.hold_at) dma_complete();
    return ESP_OK;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, unsigned ticks)
{
    assert(sem && ticks <= pdMS_TO_TICKS(1000));
    if (ticks) ++dma.waits;
    if (!dma.signalled) return pdFALSE;
    dma.signalled = false;
    return pdTRUE;
}

BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t sem, BaseType_t *woken)
{
    assert(sem && !dma.signalled);
    dma.signalled = true;
    *woken = pdFALSE;
    return pdTRUE;
}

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
    assert(d->present(d->self, &area, pixels) == XIAOTAI_ERR_TIMEOUT);
    assert(dma.submissions == sent + 1 && dma.pending != pixels && !memcmp(dma.pending, pixels, sizeof pixels));
    dma_complete();
    dma.hold = false;
    assert(!(d->desc.flags & XIAOTAI_DISPLAY_DMA_BUFFER));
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
