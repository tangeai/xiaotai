// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Platform-neutral entry point for application assembly and startup.
 * url is the discovery URL. boot is an optional pre-assembly hook (NULL to skip). */
void xiaotai_app_start(const char *url, void (*boot)(void));

typedef enum {
    XIAOTAI_APP_OTA_PENDING = 0,
    XIAOTAI_APP_OTA_START_FAILED,
    XIAOTAI_APP_OTA_READY
} xiaotai_app_ota_health_t;

/* [any] Nonblocking, read-only. For a pending image, query after startup
 * returns, then at most once per second while pending. Only READY permits
 * confirmation; stop polling on START_FAILED. Unknown values never authorize.
 *
 * Reset to PENDING before each start. Require successful startup and known
 * initial binding and automatic reconnect facts. Missing binding or a
 * confirmed lack of any eligible network requires 10 seconds of boot uptime.
 * With a binding and any usable boot source (primary, read-only launcher or
 * read-only import), require cloud acceptance of this boot's device profile
 * for the current identity and network generation. Ignore stale completions;
 * offline, rejection or later unbinding cannot substitute for acceptance.
 * Pending, failed and unknown reads never count as absence: stay pending. */
xiaotai_app_ota_health_t xiaotai_app_ota_health(void);

/* Process builds only. The main thread lends the record, URL and context
 * until return. The foreground loop may call tick synchronously on that
 * thread only, and must stop all rendering before returning. */
typedef struct {
    const char *url;
    bool offline, probe, portrait;
    int (*foreground)(const void *context, void (*tick)(void));
    const void *context;
    void (*station_close)(void);
} xiaotai_app_process_t;

/* Once on the main thread. Probe skips foreground. Both probe and offline
 * skip the interactive surface and start with a NULL discovery URL.
 * Return 78 for NULL hooks, missing station_close or missing foreground
 * outside probe mode, without invoking callbacks. Otherwise close the
 * station once after framework and session teardown, including on failure.
 * Return 75 on startup, snapshot or foreground failure, 0 on success. */
int xiaotai_app_run_process(const xiaotai_app_process_t *hooks);

/* Build facts a desktop start-up project hands over by value, all but heading
 * from its generated xiaotai_product_config.h. Every string is required,
 * UTF-8 and NUL-terminated. */
typedef struct xiaotai_app_info {
    const char *heading;        /* title of the command list the user sees */
    const char *product;        /* XIAOTAI_PRODUCT_ID */
    const char *tier;           /* XIAOTAI_PRODUCT_TIER_NAME */
    const char *interaction;    /* XIAOTAI_PRODUCT_INTERACTION */
    const char *board;          /* XIAOTAI_BOARD_ID */
    const char *board_title;    /* XIAOTAI_BOARD_TITLE */
    const char *board_revision; /* XIAOTAI_BOARD_REVISION */
    const char *chip;           /* XIAOTAI_BOARD_TARGET */
    const char *version;        /* XIAOTAI_FIRMWARE_VERSION */
    uint32_t build;             /* XIAOTAI_FIRMWARE_BUILD */
    uint32_t needs;             /* XIAOTAI_PRODUCT_NEEDS_MASK (XIAOTAI_NEED_*) */
} xiaotai_app_info_t;

/* Command-line entry of a desktop sample, called instead of
 * xiaotai_app_start(). Defined by app/desk_console, not by the framework.
 *
 * Thread: the process's main thread, once per process, after platform setup
 * (such as the console code page). Reads commands from stdin and blocks until
 * "quit" or the end of input.
 * Ownership: info and its strings stay the caller's and must remain valid and
 * unchanged until this returns.
 * Returns the process exit code: 0 after a normal end; 1 when info is NULL, a
 * string is missing, or the start failed, with the reason printed on stdout. */
int xiaotai_app_run_console(const xiaotai_app_info_t *info);

#ifdef __cplusplus
}
#endif
