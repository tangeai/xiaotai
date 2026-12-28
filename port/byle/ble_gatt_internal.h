// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/ble_provision.h"

/* Private, nonblocking BR28 transport. One permanent BTstack owner task,
 * exclusively replacing the vendor ATT profile. Open after stack and timer
 * setup, before advertising. Close ends one session, not the SDK registration.
 * Reopen requires a new connection. No device discovery or radio startup. */
xiaotai_err_t byle_gatt_open(void);
xiaotai_err_t byle_gatt_take(xiaotai_ble_request_t *out);
/* Send one already encoded notification. A successful stack submission
 * consumes the request. Caller owns both payloads and wipes the request. */
xiaotai_err_t byle_gatt_notify(uint32_t id, uint8_t *frame, uint16_t bytes);
xiaotai_err_t byle_gatt_close(void);

/* Opt-in discovery only. Open/reply/close on the BTstack owner task.
 * Serialize all ops. Only receive may wait on a separate worker. */
const xiaotai_chip_cap_t *byle_ble_provision_cap(void);
