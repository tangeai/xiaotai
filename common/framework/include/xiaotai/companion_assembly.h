// SPDX-License-Identifier: MIT
#pragma once
/* Fixed providers of the full-colour live application, called only by its
 * startup glue on the main task. No module registry, driver handles or
 * mutable application state cross these boundaries. */
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Device preparation reports hardware capabilities. Recovery is exclusive.
 * Return 0 on success, otherwise a process error. Brightness is a value
 * snapshot, 5..100. The display owner handles retries and deduplication. */
int xt_device_prepare(uint32_t *needs);
int xt_device_recover(void);
void xt_device_brightness(uint8_t percent);

/* Renderer steps run on the same task as open and close. A display failure
 * leaves the local command channel available. Only command runs on its
 * worker. Its two buffers are borrowed for one synchronous invocation. */
int app_ui_start(void);
unsigned app_ui_tick(void);
void app_ui_stop(void);
int xt_console_request(const char *command, long pid, char *reply, size_t capacity);

#ifdef __cplusplus
}
#endif
