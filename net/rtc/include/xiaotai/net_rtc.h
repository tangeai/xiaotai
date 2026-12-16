// SPDX-License-Identifier: MIT
#pragma once
/* The TiRTC package a build links, as listed in net/rtc/sources.json.
 *
 * TiRTC stays behind this directory: its headers appear only under net/rtc/
 * and nothing above the network layer sees them. A build links only an
 * official package from the TiRTC release site whose SHA-256 matches the
 * manifest (tools/tirtc_sources.py); the repository carries no TiRTC library.
 *
 * Builds without TiRTC (host builds, a chip with no official package yet)
 * use the stub in host/, which reports XIAOTAI_ERR_NOT_SUPPORTED. */

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *id;      /* sources.json package id, e.g. "esp32s3-idf6.0" */
    const char *version; /* TiRTC release, e.g. "2.6.3" */
    const char *sha256;  /* hash of the official archive */
} xiaotai_net_rtc_package_t;

/* Fills *out with the linked package. XIAOTAI_ERR_INVALID_ARG for NULL;
 * XIAOTAI_ERR_NOT_SUPPORTED, with *out cleared, when the build has none. */
xiaotai_err_t xiaotai_net_rtc_package(xiaotai_net_rtc_package_t *out);

#ifdef __cplusplus
}
#endif
