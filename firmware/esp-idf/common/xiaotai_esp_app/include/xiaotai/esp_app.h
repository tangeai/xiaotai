// SPDX-License-Identifier: MIT
#pragma once
/* Shared 3.0 ESP-IDF entry declaration (transition header for board main.c).
 * The single strong upper-layer definition lives in core/cloud/assembly/live_start.c. */
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start the 3.0 live application stack, running optional board boot hook first. */
void xiaotai_esp_app_start(const char *discovery_url, void (*boot)(void));

#ifdef __cplusplus
}
#endif
