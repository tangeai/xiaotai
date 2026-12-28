// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/ble_provision.h"
#include <stdbool.h>
#include <stddef.h>

/* Single serialized owner, zero-initialize once. Use a fresh nonzero connection
 * generation, not a reusable ATT handle. Bind 0 on disconnect/close. Never
 * reinitialize the request counter when abandoning a connection. The owner
 * must filter stale disconnects before unbinding the current generation. */
typedef struct {
    uint32_t peer, sequence, last_ms;
    uint8_t used;
    bool ready, pending;
    uint8_t bytes[8 + 32 + 64];
} byle_ble_rx_t;

void byle_ble_rx_bind(byle_ble_rx_t *rx, uint32_t peer);
void byle_ble_rx_discard_partial(byle_ble_rx_t *rx);
void byle_ble_rx_expire(byle_ble_rx_t *rx, uint32_t now_ms);
/* One A040 write. OK accepts bytes, not credentials or a network connection.
 * The owner also calls expire on idle timeouts. No borrowed storage survives. */
xiaotai_err_t byle_ble_rx_feed(byle_ble_rx_t *rx, uint32_t peer, const uint8_t *data,
                               size_t size, uint32_t now_ms);
xiaotai_err_t byle_ble_rx_take(byle_ble_rx_t *rx, xiaotai_ble_request_t *out);
/* Check routing before dispatch. Consume only after a successful reply,
 * never after a timeout. These functions do not transmit the result. */
uint32_t byle_ble_rx_route(const byle_ble_rx_t *rx, uint32_t id);
xiaotai_err_t byle_ble_rx_complete(byle_ble_rx_t *rx, uint32_t peer, uint32_t id);
