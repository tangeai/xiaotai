// SPDX-License-Identifier: MIT
#pragma once

// Use the local transaction_t, pin and left. The caller owns CS and validates the payload.
static int transmit(transaction_t t, bool data, const uint8_t *p, uint32_t len)
{
    int e = pin(t, t.d->cfg.dc, data);
    while (!e && len) {
        uint32_t ms = left(t);
        if (t.ms && !ms) return XIAOTAI_ERR_TIMEOUT;
        uint32_t size = len < t.d->chunk ? len : t.d->chunk;
        xiaotai_spi_segment_t segment = {.tx = p, .bytes = size};
        e = t.d->spi->transfer(t.d->bus, &segment, 1, ms);
        p += size;
        len -= size;
    }
    return e;
}
