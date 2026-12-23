// SPDX-License-Identifier: MIT
#pragma once
/* Private live startup assembly interface (core/cloud/assembly/live_start.c).
 * Provides the single strong upper-layer definition of xiaotai_esp_app_start()
 * matching firmware/esp-idf/common/xiaotai_esp_app/include/xiaotai/esp_app.h
 * without including esp_app.h, net.h, hal.h, or any L1 app header. */
#include <stdint.h>

#include "xiaotai/cloud_service.h"
#include "xiaotai/identity.h"
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* [glue] Production live startup entry point:
 *   1. boot() once before HAL init (when non-NULL);
 *   2. xiaotai_hal_live_prepare(&available_needs, &display);
 *   3. xiaotai_net_live_pump_get(&pump);
 *   4. xiaotai_live_ui_install(&display);
 *   5. xiaotai_live_business_install(xiaotai_net_live_snapshot, &pump);
 *   6. Assemble modules (identity, net, live) & applications (live_ui,
 *      live_console) and invoke xiaotai_framework_start() with available_needs. */
void xiaotai_esp_app_start(const char *url, void (*boot)(void));

/* [any] Last startup error recorded by xiaotai_esp_app_start() (XIAOTAI_OK on success). */
xiaotai_err_t xiaotai_live_start_last_error(void);

/* [any] Configure #152 production first-binding with the real station MAC once known. */
xiaotai_err_t xiaotai_live_start_bind_fingerprint(const uint8_t mac[XIAOTAI_IDENTITY_MAC_BYTES]);

/* [any] Query live persistent MQTT connection / heartbeat / publish-failure counts. */
xiaotai_err_t xiaotai_live_start_online_stats(xiaotai_cloud_service_online_stats *out);

/* [host tests] Override contacts backoff retry base interval in ms (0 restores default). */
void xiaotai_live_start_set_contacts_retry_base_ms(uint32_t base_ms);

/* [host tests] Release assembly-owned cloud session and reset startup state. */
void xiaotai_live_start_reset(void);

#ifdef __cplusplus
}
#endif
