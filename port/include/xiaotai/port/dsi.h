// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_DSI_API_VERSION_MAJOR 1U
#define XIAOTAI_DSI_API_VERSION_MINOR 0U
#define XIAOTAI_DSI_API_VERSION_PATCH 0U

typedef struct xiaotai_dsi xiaotai_dsi_t;

/* Optional MIPI DSI control bus. features = 0, limit = max parameter bytes
 * per DCS write (excluding the command). Task context, serialized per endpoint.
 * The port binds lane settings, PHY power and video timing to the same endpoint
 * as the display stream. Open control before the stream and close it last. */
typedef struct {
    /* Acquire PHY power and the command channel. BUSY if already open.
     * Failure leaves *out unchanged and releases partial acquisitions. */
    xiaotai_err_t (*open)(uint32_t endpoint, xiaotai_dsi_t **out);
    /* Synchronous 8-bit command. NULL params allowed only for zero bytes.
     * INVALID_ARG for missing data, INVALID_SIZE above limit. The parameter
     * loan ends on return, including TIMEOUT. Pixel data uses display.h. */
    xiaotai_err_t (*write_dcs)(xiaotai_dsi_t *, uint8_t command, const uint8_t *params,
                               uint32_t bytes, uint32_t timeout_ms);
    /* BUSY while scanning. Only OK releases the channel and its power lease. */
    xiaotai_err_t (*close)(xiaotai_dsi_t *);
} xiaotai_dsi_ops_t;

#ifdef __cplusplus
}
#endif
