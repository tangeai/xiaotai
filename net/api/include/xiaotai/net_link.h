// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Active link medium, independent of the board and driver implementation. */
typedef enum {
    XIAOTAI_NET_LINK_MEDIUM_UNKNOWN = 0, /**< Down or medium unavailable. */
    XIAOTAI_NET_LINK_MEDIUM_WIFI,        /**< Native or coprocessor Wi-Fi. */
    XIAOTAI_NET_LINK_MEDIUM_ETHERNET,
    XIAOTAI_NET_LINK_MEDIUM_CELLULAR,
    XIAOTAI_NET_LINK_MEDIUM_OTHER        /**< Known medium outside the above set. */
} xiaotai_net_link_medium_t;

/**
 * @brief Point-in-time link information, independent of cloud login.
 *
 * The snapshot owns all its data and contains no credentials or saved profiles.
 * When down, all fields except mac_valid and mac are zero. A zero-initialized
 * snapshot therefore represents a disconnected station with no known MAC.
 */
typedef struct xiaotai_net_link_info {
    /** Nonzero while up, zero while down. This is an address generation, not
     * a snapshot revision. Refresh all fields even for the same generation:
     * MAC, RSSI and IPv4 (e.g. late DHCP on a dual-stack link) may change. */
    uint32_t generation;
    xiaotai_net_link_medium_t medium; /**< Active medium, UNKNOWN when down. */
    bool up;             /**< Usable network link, including IPv6-only connectivity. */
    bool has_ipv4;       /**< True if ipv4 contains the current station address. */
    uint8_t ipv4[4];     /**< Octets in dotted-decimal order, all zero if absent. */
    char ssid[33];       /**< Up to 32 raw Wi-Fi SSID bytes, NUL-terminated and zero-padded.
                          * All zero if unavailable. Bytes need not be UTF-8. */
    bool rssi_valid;     /**< A recent signal sample is available. */
    int8_t rssi_dbm;     /**< Signal strength in dBm, zero without a sample. */
    uint8_t channel;     /**< Primary radio channel, zero if unknown. */
    bool mac_valid;      /**< True if the local interface MAC is known, possibly while down. */
    uint8_t mac[6];      /**< Local MAC in display order, never the AP BSSID. Zero if unknown. */
} xiaotai_net_link_info_t;

/**
 * @brief [any] Read one consistent cached link snapshot without blocking.
 *
 * Read at startup and on net.up, net.down, net.state and net.signal events.
 * Reentrant from tasks with separate outputs, never from an ISR. Does not
 * scan, request a connection or wait for the radio. Before initialization,
 * after shutdown and on boards without networking (stub), returns XIAOTAI_OK
 * with every field zero. On error, *out is unchanged.
 *
 * @param[out] out Caller-owned snapshot storage.
 * @retval XIAOTAI_OK Snapshot copied, including when disconnected.
 * @retval XIAOTAI_ERR_INVALID_ARG Null output pointer.
 * @retval XIAOTAI_ERR_BUSY Cache contended. No later link event is guaranteed.
 *         The caller must schedule a retry with bounded delay and a finite
 *         retry count, without spinning.
 */
xiaotai_err_t xiaotai_net_link_snapshot(xiaotai_net_link_info_t *out);

#ifdef __cplusplus
}
#endif
