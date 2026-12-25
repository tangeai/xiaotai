// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/terminal_snapshot.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Extension to ui_contract.h for full-panel fields only. All non-null
 * destinations receive copies. No pointer is retained. Each publisher is
 * sampled once, without holding another publisher's lock. Request unrelated
 * services separately when their availability matters. */
typedef struct {
    AppUiSnapshot *state;
    AppVisionAlarmSnapshot *alarm;
    AppRecognitionSnapshot *recognition;
    AppWakewordSnapshot *wake;
    VisionMonitorSnapshot *vision;
    AppNetworkSnapshot *network;
} AppUiRead;
int xiaotai_ui_companion_read(const AppUiRead *read);

/* Query even a hidden network by exact identity. No credentials are returned. */
int xiaotai_ui_network_known(const char *ssid, AppWifiSecurity security);

/* Submit one local extension with the ticket the user saw. Storage is
 * borrowed until return. Quick WeChat returns -ENOENT for confirmed empty,
 * -ENODATA for refresh without a future dial. Hiding the room page pauses
 * media without leaving. Releasing PTT is unconditional under backpressure. */
int xiaotai_ui_companion_post(const AppUiRequest *request);

#ifdef __cplusplus
}
#endif
