// SPDX-License-Identifier: MIT
#pragma once
/* Outside net, only the composition root may include this header. */
#include "xiaotai/live_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* [any] Default L4a read-only network state snapshot provider matching
 * xiaotai_live_snapshot_fn. Copies one consistent network state snapshot into
 * *out by value without blocking. Returns XIAOTAI_ERR_INVALID_ARG on NULL out,
 * XIAOTAI_ERR_BUSY on contention; errors leave *out untouched. */
xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *out);

/* Optional multi-profile extension to the live network provider. Only
 * link these calls when both the local controls and the network provider
 * support saved profiles. Reuse the value types in ui_contract.h without
 * exposing the driver ABI or giving the provider any UI entry points.
 * The business owner authorizes local requests and publishes UI revisions.
 * Read on entry and on net.profiles, net.state and net.signal notifications.
 * Never put a credential in a notification, snapshot or intent. */
struct xiaotai_ui_network_view_value;
struct xiaotai_ui_wifi_view_value;
struct xiaotai_ui_wifi_row_value;
struct xiaotai_ui_wifi_profile_value;

/* [owner] Copy cached profile results and station address information.
 * Do not wait for the radio. Leave submission_error, signal_bars,
 * cloud_connected, time_synced and service_host zero for the owner.
 * [any] Fetch a single row using the nonzero list_revision of that copy.
 * Null output or zero row revision: INVALID_ARG. Contention: BUSY.
 * Service stopped or stale row: INVALID_STATE. No such index: NOT_FOUND.
 * Leave all outputs untouched on error. No keys in either result. */
xiaotai_err_t xiaotai_net_live_profiles(struct xiaotai_ui_wifi_view_value *profiles,
                                        struct xiaotai_ui_network_view_value *link);
xiaotai_err_t xiaotai_net_live_profile_row(uint64_t revision, uint16_t index,
                                           struct xiaotai_ui_wifi_row_value *out);

/* [owner] Admit a scan with (0, 0, NULL). Otherwise pass the exact list
 * revision, a WIFI_PROFILE value (JOIN, REUSE or FORGET) and the corresponding
 * borrowed profile from ui_contract.h. Only a hidden JOIN permits zero
 * revision. Check both SSID and security, and require explicit confirmation
 * to forget the current network. Copy only the fields needed by the worker
 * before return and wipe temporary key material on every path. The caller
 * wipes its own copy. OK means accepted, not completed. Invalid combination:
 * INVALID_ARG. Stale selection: INVALID_STATE. Queue full: BUSY. Report
 * completion through the existing profile sequences and net.profiles.
 * Retry uses the network engine's normal recovery and fault policy. */
xiaotai_err_t xiaotai_net_live_profile_submit(uint64_t revision, uint32_t value,
                                              const struct xiaotai_ui_wifi_profile_value *profile);
xiaotai_err_t xiaotai_net_live_retry(void);

/* [init] On the owner after network init and before network start. Copy
 * the immutable result captured by network init, without blocking, reading
 * storage again or consulting mutable worker state. Repeated calls in this
 * window are idempotent and do not consume the result.
 * Only the application's configured primary station store counts. Neither
 * a launcher fallback nor a later import_space lookup (including wifi_cfg)
 * nor later provisioning changes it. XIAOTAI_OK writes true for a usable
 * saved record, false only for confirmed absence in the primary store.
 * NULL returns XIAOTAI_ERR_INVALID_ARG; before initialization or after reset
 * return XIAOTAI_ERR_INVALID_STATE. Propagate storage/validation failures.
 * Errors leave *out untouched and mean unknown, never absence. */
xiaotai_err_t xiaotai_net_live_boot_wifi_saved(bool *out);

/* [any] Nonblocking, atomic observation of the automatic reconnect source
 * for this boot. No I/O, credentials, write-back or consumption. Unlike
 * boot_wifi_saved, this includes fallback selection on the network worker
 * after driver start. Before initialization, after reset and while awaiting
 * selection return PENDING. Publish one terminal result per boot.
 *
 * Prefer the primary record; only on confirmed absence consider the
 * launcher, then the configured import. A forget or provisioning flag
 * suppressing fallback excludes that source. A failed required read is
 * ERROR, never absence. Neither link success/failure nor later provisioning,
 * forgetting or reconnecting changes the frozen result. */
xiaotai_live_boot_network_t xiaotai_net_live_boot_network(void);

/* [glue] L4a production network module descriptor provider. Internally wraps
 * xiaotai_net_configure() and xiaotai_engine_net_init/start, filling *out by
 * value before xiaotai_framework_start(). Returns XIAOTAI_ERR_INVALID_ARG on
 * NULL out; errors leave *out untouched. */
xiaotai_err_t xiaotai_net_live_module(const char *url, xiaotai_module_t *out);

#ifdef __cplusplus
}
#endif
