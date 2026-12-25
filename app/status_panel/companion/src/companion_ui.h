// SPDX-License-Identifier: MIT
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Invoke each function on the same rendering task. tick returns the next
 * requested poll interval in milliseconds. */
int app_ui_start(void);
unsigned app_ui_tick(void);
void app_ui_stop(void);

#ifdef __cplusplus
}
#endif
