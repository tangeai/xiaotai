// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/ble_provision.h"

/* Private, opt-in exchange for a verified, keep-running BLE method. The
 * transport owner supplies a zero-initialized, long-lived method context.
 * Keep ops and the open handle fixed. Method close stops intake only: the
 * owner may close the handle after intake stops AND pending becomes false. */
typedef struct {
    const xiaotai_ble_provision_ops_t *ops;
    xiaotai_ble_provision_t *handle;
    /* Worker-local, nonblocking proof of a fresh lease for this exact join
     * and address. Publish before the associated ADDRESS, including updates. */
    bool (*dhcp_bound)(uint32_t token, uint32_t ipv4, void *ctx);
    void *ctx;

    atomic_uint state;
    uint32_t request_id;
    bool sending;
} net_ble_exchange_t;

/* [network worker] Poll one complete request without waiting. OK admits it
 * to verification. An invalid submission with a valid ID queues rejection. */
xiaotai_err_t net_ble_receive(net_ble_exchange_t *exchange);
/* [serialized transport owner] Attempt one final notification, never wait.
 * BUSY while verifying. Retry delivery on a later turn on transient failure.
 * OK and NOT_FOUND retire the ID, including when the peer disappeared. */
xiaotai_err_t net_ble_reply(net_ble_exchange_t *exchange);
bool net_ble_pending(net_ble_exchange_t *exchange);
