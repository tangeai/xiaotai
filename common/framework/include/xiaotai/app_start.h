// SPDX-License-Identifier: MIT
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Platform-neutral entry point for application assembly and startup.
 * url is the discovery URL. boot is an optional pre-assembly hook (NULL to skip). */
void xiaotai_app_start(const char *url, void (*boot)(void));

#ifdef __cplusplus
}
#endif
