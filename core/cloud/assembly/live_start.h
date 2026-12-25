// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/app_start.h"
#include <stdbool.h>
#include <stdint.h>

#include "xiaotai/cloud_service.h"
#include "xiaotai/identity.h"
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Compatibility entry for existing startup glue. */
void xiaotai_esp_app_start(const char *url, void (*boot)(void));

/* [any] Last startup error recorded by xiaotai_app_start() (XIAOTAI_OK on success). */
xiaotai_err_t xiaotai_live_start_last_error(void);

/* [any] Configure #152 production first-binding with the real station MAC once known. */
xiaotai_err_t xiaotai_live_start_bind_fingerprint(const uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES]);

/* [any] Optional secondary-development switch (#311): configure whether first
 * binding requires explicit local physical key/touch confirmation
 * (XIAOTAI_UI_BIND_PENDING_CONFIRM). Defaults to false unless compiled with
 * XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1. */
void xiaotai_live_start_set_bind_local_confirm(bool require_local_confirm);

/* [any] Query live persistent MQTT connection / heartbeat / publish-failure counts. */
xiaotai_err_t xiaotai_live_start_online_stats(xiaotai_cloud_service_online_stats *out);

/* [host tests] Override contacts backoff retry base interval in ms (0 restores default). */
void xiaotai_live_start_set_contacts_retry_base_ms(uint32_t base_ms);

/* [host tests] Override factory-reset net credential-forget timeout in ms (0 restores default). */
void xiaotai_live_start_set_factory_reset_timeout_ms(uint32_t timeout_ms);

/* [host tests] Release assembly-owned cloud session and reset startup state. */
void xiaotai_live_start_reset(void);

#ifdef __cplusplus
}
#endif
