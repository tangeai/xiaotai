// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_BLE_PROVISION_API_VERSION_MAJOR 1U
#define XIAOTAI_BLE_PROVISION_API_VERSION_MINOR 0U
#define XIAOTAI_BLE_PROVISION_API_VERSION_PATCH 0U

/* Optional task-only provisioning transport. features = 0, limit = maximum
 * concurrent open handles. One outstanding request per handle. The port owns
 * framing, reassembly, fragment expiry and checksum validation. It never
 * joins a network, persists credentials or logs them. */
typedef struct xiaotai_ble_provision xiaotai_ble_provision_t;

/* Caller sets struct_size. Explicit byte counts, no terminators, no embedded
 * zeroes. SSID 1..32 bytes, password 0..64. The network layer applies its
 * credential policy. Wipe both copies when consumed or abandoned. */
typedef struct {
    uint32_t struct_size;
    uint32_t request_id;
    uint32_t ssid_bytes;
    uint32_t password_bytes;
    uint8_t ssid[32];
    uint8_t password[64];
} xiaotai_ble_request_t;

#define XIAOTAI_BLE_PROVISION_REJECTED 0U
#define XIAOTAI_BLE_PROVISION_ACCEPTED 1U

typedef struct {
    xiaotai_err_t (*open)(xiaotai_ble_provision_t **out);
    /* Copy one complete request with a nonzero ID. No output on failure.
     * BUSY while a reply is pending. Disconnect discards partial frames and
     * invalidates reply routing, never the caller's copy of a complete frame. */
    xiaotai_err_t (*receive)(xiaotai_ble_provision_t *, xiaotai_ble_request_t *request,
                             uint32_t timeout_ms);
    /* Reply only to the originating peer using ACCEPTED or REJECTED. A stale
     * ID returns NOT_FOUND without touching a newer request. OK consumes the
     * ID. On timeout retain it for retry or close. Do not reuse a live ID. */
    xiaotai_err_t (*reply)(xiaotai_ble_provision_t *, uint32_t request_id, uint32_t result,
                           uint32_t timeout_ms);
    /* Cancel outstanding work and drain the transport. Only OK destroys
     * the handle. On timeout keep it for a close retry. */
    xiaotai_err_t (*close)(xiaotai_ble_provision_t *, uint32_t timeout_ms);
} xiaotai_ble_provision_ops_t;

#ifdef __cplusplus
}
#endif
