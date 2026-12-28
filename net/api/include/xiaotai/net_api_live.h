// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_ui_network_view_value;
struct xiaotai_ui_wifi_view_value;
struct xiaotai_ui_wifi_row_value;
struct xiaotai_ui_wifi_profile_value;

/* Optional station service. No radio waits or credentials in read results.
 * [owner] profiles copies cached values on entry and network notifications.
 * Leave submission_error, signal_bars, cloud_connected, time_synced and
 * service_host zero for the owner.
 * [any] row reads one index at the returned nonzero list revision.
 * Reads leave outputs untouched on error (INVALID_ARG for NULL or zero
 * revision, INVALID_STATE for stopped/stale, NOT_FOUND for absent index,
 * BUSY for contention). Malformed cached values (invalid security, SSID
 * or inconsistent rejection state) return XIAOTAI_ERR_INVALID_RESPONSE.
 * [owner] After local authorization, submit (0, 0, NULL) for scan or a
 * borrowed profile with its action value and revision (zero only for a
 * hidden join). Copy needed fields before return and wipe temporary keys.
 * Caller wipes its copy. OK means accepted. Invalid input, stale selection
 * and full queue return INVALID_ARG, INVALID_STATE and BUSY respectively.
 * [owner] retry follows the normal recovery policy. */
typedef struct {
    xiaotai_err_t (*profiles)(struct xiaotai_ui_wifi_view_value *profiles,
                              struct xiaotai_ui_network_view_value *link);
    xiaotai_err_t (*row)(uint64_t revision, uint16_t index, struct xiaotai_ui_wifi_row_value *out);
    xiaotai_err_t (*submit)(uint64_t revision, uint32_t value,
                            const struct xiaotai_ui_wifi_profile_value *profile);
    xiaotai_err_t (*retry)(void);
} xiaotai_station_service_t;

/* [glue] Export L4a generation-scoped media frame pump callbacks into *out by
 * value before xiaotai_framework_start(), without exposing raw sessions or
 * bridge handles. Returns XIAOTAI_ERR_INVALID_ARG on NULL out; errors leave
 * *out untouched. */
xiaotai_err_t xiaotai_net_live_pump_get(xiaotai_live_pump_t *out);

#ifdef __cplusplus
}
#endif
