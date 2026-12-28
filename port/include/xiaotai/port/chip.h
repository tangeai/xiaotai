// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CHIP_API_VERSION_MAJOR 1U
#define XIAOTAI_CHIP_API_VERSION_MINOR 8U
#define XIAOTAI_CHIP_API_VERSION_PATCH 0U

#define XIAOTAI_SYSTEM_API_VERSION_MAJOR 1U
#define XIAOTAI_SYSTEM_API_VERSION_MINOR 0U
#define XIAOTAI_SYSTEM_API_VERSION_PATCH 0U

#define XIAOTAI_NETWORK_API_VERSION_MAJOR 1U
#define XIAOTAI_NETWORK_API_VERSION_MINOR 0U
#define XIAOTAI_NETWORK_API_VERSION_PATCH 0U

#define XIAOTAI_STORAGE_API_VERSION_MAJOR 1U
#define XIAOTAI_STORAGE_API_VERSION_MINOR 0U
#define XIAOTAI_STORAGE_API_VERSION_PATCH 0U

#define XIAOTAI_HTTP_API_VERSION_MAJOR 1U
#define XIAOTAI_HTTP_API_VERSION_MINOR 0U
#define XIAOTAI_HTTP_API_VERSION_PATCH 0U

/* Proposed v1. Normative lifetimes and limits: docs/framework/chip-interface.md.
 * Task context only. Timeouts in ms: zero polls, UINT32_MAX waits forever.
 * Check struct_size BEFORE other fields, then id/version and ops_size before
 * dereferencing ops. Both tables are immutable for the program lifetime. */
#define XIAOTAI_CHIP_DISCOVERY 0U
#define XIAOTAI_CHIP_SYSTEM 1U
#define XIAOTAI_CHIP_NETWORK 2U
#define XIAOTAI_CHIP_STORAGE 3U
#define XIAOTAI_CHIP_HTTP 4U
#define XIAOTAI_CHIP_MQTT 5U
#define XIAOTAI_CHIP_BLE_PROVISION 6U
#define XIAOTAI_CHIP_KV_RO 7U
#define XIAOTAI_CHIP_HASH 8U
#define XIAOTAI_CHIP_CACHE 9U
#define XIAOTAI_CHIP_COPROCESSOR 10U
#define XIAOTAI_CHIP_I2C 16U
#define XIAOTAI_CHIP_SPI 17U
#define XIAOTAI_CHIP_GPIO 18U
#define XIAOTAI_CHIP_PWM 19U
#define XIAOTAI_CHIP_DSI 20U
#define XIAOTAI_CHIP_PCM 32U
#define XIAOTAI_CHIP_DISPLAY 33U
#define XIAOTAI_CHIP_CAMERA 34U
#define XIAOTAI_CHIP_CODEC 35U
#define XIAOTAI_CHIP_KWS 36U
#define XIAOTAI_CHIP_AUDIO_READY 37U
#define XIAOTAI_CHIP_TOUCH 38U
#define XIAOTAI_CHIP_TENSOR 39U
#define XIAOTAI_CHIP_OTA 48U
#define XIAOTAI_CHIP_SLEEP 49U

#define XIAOTAI_CHIP_NETWORK_WIFI 1U
#define XIAOTAI_CHIP_NETWORK_WIRED 2U
#define XIAOTAI_CHIP_NETWORK_TLS 4U
#define XIAOTAI_CHIP_STORAGE_KV 1U
#define XIAOTAI_CHIP_STORAGE_FLASH 2U

typedef struct {
    uint32_t struct_size;
    uint32_t id;
    uint32_t major, minor, patch;
    uint32_t features;
    uint32_t limit;
    uint32_t ops_size;
    const void *ops;
} xiaotai_chip_cap_t;

/* Injected by the port at assembly. NULL result means absent. */
typedef const xiaotai_chip_cap_t *(*xiaotai_chip_query_t)(uint32_t id);

#ifdef __cplusplus
}
#endif
