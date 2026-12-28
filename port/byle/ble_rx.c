// SPDX-License-Identifier: MIT
/* A040 writes, serialized by the transport owner. No radio, storage or join. */
#include "ble_rx_internal.h"
#include "byle_startup.h"
#include <string.h>

enum { FRAGMENT_MS = 2000, PREFIX = 5, MIN_FRAME = 9 };

_Static_assert(sizeof(byle_ble_rx_t) == 120 && _Alignof(byle_ble_rx_t) == 4, "BR28 BLE receiver");
_Static_assert(sizeof(((byle_ble_rx_t *)0)->bytes) ==
               8 + sizeof(((xiaotai_ble_request_t *)0)->ssid) +
                   sizeof(((xiaotai_ble_request_t *)0)->password), "A040 frame capacity");

static void discard(byle_ble_rx_t *rx)
{
    volatile uint8_t *bytes = rx->bytes;
    for (size_t i = 0; i < rx->used; ++i) bytes[i] = 0;
    rx->used = 0;
    rx->ready = false;
    rx->last_ms = 0;
}

void byle_ble_rx_bind(byle_ble_rx_t *rx, uint32_t peer)
{
    if (peer && peer == rx->peer) return;
    discard(rx);
    rx->pending = false;
    rx->peer = peer;
}

void byle_ble_rx_discard_partial(byle_ble_rx_t *rx)
{
    if (!rx->ready) discard(rx);
}

void byle_ble_rx_expire(byle_ble_rx_t *rx, uint32_t now_ms)
{
    if (rx->used && !rx->ready && now_ms - rx->last_ms >= FRAGMENT_MS) discard(rx);
}

static xiaotai_err_t validate(byle_ble_rx_t *rx)
{
    const uint8_t *p = rx->bytes;
    if ((p[0] != 0xaa && p[0] != 0x55) || (rx->used > 1 && (p[0] ^ p[1]) != 0xff))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    if (rx->used < 3) return XIAOTAI_OK;

    const size_t total = p[2] + 4U;
    if (total < MIN_FRAME || total > sizeof rx->bytes || rx->used > total)
        return XIAOTAI_ERR_INVALID_SIZE;
    if (rx->used < total) return XIAOTAI_OK;
    unsigned sum = 0;
    for (size_t i = 2; i < total; ++i) sum += p[i];
    if (sum & 0xffU) return XIAOTAI_ERR_INVALID_CRC;
    if ((p[3] != 0x30 && p[3] != 0x0e) || p[4] != 1) return XIAOTAI_ERR_NOT_SUPPORTED;

    /* Length-prefixed byte strings, followed by the checksum. Policy lives
     * above the transport. Empty passwords are valid on this wire. */
    const uint8_t *payload = p + PREFIX;
    const size_t ssid = payload[0];
    if (!ssid || ssid > 32 || ssid + 8 > total) return XIAOTAI_ERR_INVALID_SIZE;
    const size_t pass = payload[1 + ssid];
    if (pass > 64 || ssid + pass + 8 != total) return XIAOTAI_ERR_INVALID_SIZE;
    if (memchr(payload + 1, 0, ssid) || memchr(payload + 2 + ssid, 0, pass))
        return XIAOTAI_ERR_INVALID_RESPONSE;
    rx->ready = true;
    return XIAOTAI_OK;
}

xiaotai_err_t byle_ble_rx_feed(byle_ble_rx_t *rx, uint32_t peer, const uint8_t *data,
                               size_t size, uint32_t now_ms)
{
    if (!peer || rx->peer != peer) return XIAOTAI_ERR_NOT_FOUND;
    if (rx->ready || rx->pending) return XIAOTAI_ERR_BUSY;
    byle_ble_rx_expire(rx, now_ms);
    if (!data || !size || size > sizeof rx->bytes - rx->used) {
        discard(rx);
        return !data ? XIAOTAI_ERR_INVALID_ARG : XIAOTAI_ERR_INVALID_SIZE;
    }
    memcpy(rx->bytes + rx->used, data, size);
    rx->used = (uint8_t)(rx->used + size);
    rx->last_ms = now_ms;
    const xiaotai_err_t result = validate(rx);
    if (result) discard(rx);
    return result;
}

xiaotai_err_t byle_ble_rx_take(byle_ble_rx_t *rx, xiaotai_ble_request_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->struct_size < sizeof *out) return XIAOTAI_ERR_INVALID_SIZE;
    if (rx->pending) return XIAOTAI_ERR_BUSY;
    if (!rx->ready) return XIAOTAI_ERR_TIMEOUT;
    const uint8_t *payload = rx->bytes + PREFIX;
    if (++rx->sequence == 0) ++rx->sequence;
    *out = (xiaotai_ble_request_t){
        .struct_size = out->struct_size, .request_id = rx->sequence,
        .ssid_bytes = payload[0], .password_bytes = payload[1 + payload[0]],
    };
    memcpy(out->ssid, payload + 1, out->ssid_bytes);
    memcpy(out->password, payload + 2 + out->ssid_bytes, out->password_bytes);
    discard(rx);
    rx->pending = true;
    return XIAOTAI_OK;
}

uint32_t byle_ble_rx_route(const byle_ble_rx_t *rx, uint32_t id)
{
    return rx->pending && rx->sequence == id ? rx->peer : 0;
}

xiaotai_err_t byle_ble_rx_complete(byle_ble_rx_t *rx, uint32_t peer, uint32_t id)
{
    if (!peer || byle_ble_rx_route(rx, id) != peer) return XIAOTAI_ERR_NOT_FOUND;
    rx->pending = false;
    return XIAOTAI_OK;
}

/* Isolated boot diagnostic. A synthetic vector never enters a live receiver. */
__attribute__((noinline)) bool byle_ble_rx_check(void)
{
    static const uint8_t frame[] = {0xaa, 0x55, 5, 0x30, 1, 1, 0x41, 0, 0x88};
    byle_ble_rx_t rx = {.peer = 1};
    xiaotai_ble_request_t out = {.struct_size = sizeof out};
    return !byle_ble_rx_feed(&rx, 1, frame, 2, 0) &&
           !byle_ble_rx_feed(&rx, 1, frame + 2, sizeof frame - 2, 1) &&
           !byle_ble_rx_take(&rx, &out) && out.ssid_bytes == 1 && out.ssid[0] == 0x41 &&
           !out.password_bytes && byle_ble_rx_take(&rx, &out) == XIAOTAI_ERR_BUSY &&
           !byle_ble_rx_complete(&rx, 1, out.request_id);
}
