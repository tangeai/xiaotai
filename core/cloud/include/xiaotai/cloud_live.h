// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/net_api_live.h"

#ifdef __cplusplus
extern "C" {
#endif

/* [glue] Optional, once before startup. Copy all four service callbacks
 * by value. Keep providers callable until reset. NULL or incomplete table:
 * INVALID_ARG. Repeat or late binding: INVALID_STATE. Errors preserve the
 * previous selection. Local action validation and events stay with L2. */
xiaotai_err_t xiaotai_live_station_bind(const xiaotai_station_service_t *service);

/* [glue] Serialize begin -> prepare -> finish on the startup thread.
 * On success, before the boot hook, install AT board identity, clear health
 * to pending and seal station selection. A prior binding wins. Otherwise
 * copy defaults by value (callbacks valid through reset).
 *
 * Check in order. Each rejection sets xiaotai_live_start_last_error() to
 * the returned code, preserves health and bindings, and requires the caller
 * to skip both boot and finish for the rejected call:
 * - INVALID_STATE: framework active or attempt unfinished. STARTED stays
 *   STARTED (OTA READY is not revoked). An unfinished attempt still owes
 *   its own finish, which publishes its result in place of this error.
 * - INVALID_ARG: incomplete defaults or NULL when a station is required
 *   and none is bound. Do not attempt cleanup.
 * - BUSY: retained cleanup from an earlier failure could not drain. Keep
 *   ownership for reset or another begin. Unlike BUSY from finish, this
 *   new rejection replaces the previous startup error in last_error. */
xiaotai_err_t xiaotai_cloud_live_begin(const xiaotai_station_service_t *defaults);

#define XIAOTAI_CLOUD_LIVE_URL_MAX 256U /* includes NUL */
typedef struct {
    uint32_t available_needs; /* prepared XIAOTAI_NEED_* mask, zero is valid */
    char url[XIAOTAI_CLOUD_LIVE_URL_MAX]; /* empty for NULL/empty discovery URL */
} xiaotai_cloud_live_input_t;

/* Process builds only. Providers stay callable through foreground shutdown
 * and surface teardown. The process copies callbacks, never the table pointer. */
typedef struct {
    int (*open)(xiaotai_ui_surface_t *);
    xiaotai_err_t (*install)(const xiaotai_ui_surface_t *, xiaotai_live_video_generation_fn,
                             xiaotai_live_video_copy_fn);
    void (*uninstall)(void);
    void (*close)(void);
    xiaotai_live_video_generation_fn generation;
    xiaotai_live_video_copy_fn copy;
} xiaotai_cloud_live_surface_t;

/* [main] Optional, serialized with startup and reset. Validate first:
 * NULL table, missing open/install/uninstall/close or only one video callback
 * returns INVALID_ARG. Outside an interactive run (including probe/offline)
 * a valid table is an OK no-op. During interactive xiaotai_app_run_process
 * the caller installs UI input first. Accept once between successful begin
 * and the first prepare or finish. Outside this window, on reentry, repeat
 * (even after provider failure) or active framework return INVALID_STATE.
 * Rejections make no calls and preserve any lease.
 *
 * Call open then install synchronously on this thread. Nonzero open returns
 * NOT_SUPPORTED without a lease. Otherwise forward both video callbacks to
 * install and return its result unchanged. On every exit, including startup
 * failure, the process first stops and joins rendering, then calls uninstall
 * once if installed and close once if opened, on this thread before framework
 * reset. Clear the selection before the next run. No manual unregister.
 * No lifecycle reentry from providers. No last_error or health change here.
 * The root reports the first startup failure through finish. */
xiaotai_err_t xiaotai_cloud_live_surface(const xiaotai_cloud_live_surface_t *io);

/* [glue] Once after capabilities are known and before framework start.
 * Copy input, configure legacy identity if selected, then local choices if
 * enabled. Return identity and live descriptors by value for registration
 * around the network module, in that order. Keep the copies through framework
 * reset. Names, priorities and callbacks have static lifetime. Only the
 * framework invokes callbacks. No caller pointers are retained.
 * NULL arguments or aliased outputs: INVALID_ARG. Missing NUL: INVALID_SIZE
 * (caller must also reject overlong sources without truncating). Repeated or
 * out of sequence: INVALID_STATE. Propagate configuration errors unchanged.
 * On error neither output changes. Report the error via finish. */
xiaotai_err_t xiaotai_cloud_live_prepare(const xiaotai_cloud_live_input_t *input,
                                         xiaotai_module_t *identity, xiaotai_module_t *live);

/* [glue] Exactly once per accepted begin, including failures before prepare.
 * Pass OK only after successful prepare and framework start, otherwise the
 * first startup error. Publish that result for last_error and health.
 * Failure rolls back cloud resources here alone, after framework unwind:
 * stop and join workers, detach hooks, destroy each acquired session once.
 * BUSY retains ownership for reset or next begin without replacing the
 * original startup error. Return OK for a recorded result, BUSY for deferred
 * cleanup, INVALID_STATE for duplicate/out-of-order reports (no mutation).
 * Never repeat finish to retry cleanup. The root releases its own tables. */
xiaotai_err_t xiaotai_cloud_live_finish(xiaotai_err_t result);

enum {
    XIAOTAI_CLOUD_LIVE_PENDING = 0,
    XIAOTAI_CLOUD_LIVE_STARTED = 1,
    XIAOTAI_CLOUD_LIVE_FAILED = 2
};
enum {
    XIAOTAI_CLOUD_LIVE_UNKNOWN = 0,
    XIAOTAI_CLOUD_LIVE_UNBOUND = 1,
    XIAOTAI_CLOUD_LIVE_BOUND = 2
};
typedef struct {
    uint8_t startup; /* pending, started or failed */
    uint8_t binding; /* initial binding only. Read errors remain unknown. */
    uint8_t profile_accepted; /* 1 only for acceptance in this boot's current
                               * identity, network and login generation, else 0 */
} xiaotai_cloud_live_health_t;

/* [any] Nonblocking coherent value, zero before begin and after reset.
 * Stale replies cannot set acceptance. The root applies network source and
 * uptime policy. Reading never confirms an image or performs I/O. */
xiaotai_cloud_live_health_t xiaotai_cloud_live_health(void);

/* [glue] Read after startup returns, before reset. OK indicates success. */
xiaotai_err_t xiaotai_live_start_last_error(void);

/* [glue] Cloud phase of live_start_reset. Serialize on the teardown thread
 * with begin/prepare/finish and framework reset, never from a callback or
 * worker. An unfinished attempt or outstanding process surface lease
 * returns INVALID_STATE without mutation. Never race foreground teardown.
 * After foreground and surface teardown, stop and join cloud workers, detach
 * hooks and drain session users before destruction. Clear last_error to OK
 * and publish zero health even on BUSY. Concurrent health readers see whole
 * snapshots. Late completions cannot restore cleared state.
 *
 * OK if drained (also on repeat), BUSY retains outstanding ownership for
 * reset or begin. Never destroy an already released session. For an early
 * stop while the framework is active, quiesce callers first and retain
 * station bindings and borrowed tables. Repeat after framework reset to
 * release station bindings. Only the root releases its tables and video
 * binding, after OK or BUSY with the framework inactive. */
xiaotai_err_t xiaotai_cloud_live_reset(void);

/* [glue] After stopping the foreground loop and resetting the framework,
 * release remaining startup bindings and clear health and last_error.
 * Retry only outstanding cleanup, retaining busy sessions for a later
 * reset or begin. Never destroy a session already released by finish. */
void xiaotai_live_start_reset(void);

#ifdef __cplusplus
}
#endif
